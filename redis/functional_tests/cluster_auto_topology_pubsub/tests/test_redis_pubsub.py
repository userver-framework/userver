import asyncio
import time
import uuid

import pytest
import pytest_userver.utils.sync as sync
import redis

# Some messages may be lost (it's a Redis limitation). *_failover tests require more than 100 retries on slow CI
REQUESTS_RETRIES = 9000
REQUESTS_RELAX_TIME = 1.0

# Target channel. Same constant in c++ code
INPUT_CHANNEL_PREFIX = 'input_channel@'
SHARDED_INPUT_CHANNEL_PREFIX = 'input_sharded_channel@'
INPUT_CHANNELS_COUNT = 5
OUTPUT_CHANNEL_NAME = 'output_channel'
OUTPUT_SCHANNELS_COUNT = 10


def _publish_callback(redis_db, channel, message):
    redis_db.publish(channel, message)


def _spublish_callback(redis_db, channel, message):
    redis_db.spublish(channel, message)


async def _validate_pubsub(
    redis_db,
    service_client,
    channel_prefix,
    msg,
    publish_method,
):
    """
    publish to redis_db and expect data accessible in service via handler
    """
    url = '/redis-cluster'

    for i in range(INPUT_CHANNELS_COUNT):
        channel_name = channel_prefix + str(i)
        message = msg + str(i)

        async def check_ready():
            publish_method(redis_db, channel_name, message)

            response = await service_client.get(
                url,
                params={'read': channel_name},
            )

            assert response.status == 200
            data = response.json()['data']

            if data:
                assert message in data
                await service_client.delete(url)
                return

            raise sync.NotReady()

        await sync.wait_until(check_ready)


async def _test_service_subscription(service_client, node, prefix):
    msg = f'{prefix}_{node.get_address()}'
    db = node.get_client()
    await _validate_pubsub(
        db,
        service_client,
        INPUT_CHANNEL_PREFIX,
        msg,
        _publish_callback,
    )


async def _test_service_sharded_subscription(
    service_client,
    cluster_client,
    prefix,
):
    msg = f'{prefix}'
    await _validate_pubsub(
        cluster_client,
        service_client,
        SHARDED_INPUT_CHANNEL_PREFIX,
        msg,
        _spublish_callback,
    )


async def _validate_service_publish(service_client, nodes, shards_count=0):
    """
    Check publishing by service with 'publish' command in each shard is heard from any node from any shard
    """
    redis_clients = [(node, node.get_client()) for node in nodes]

    async def _get_message(pubsub, retries=5, delay=0.5):
        async def check_ready():
            ret = pubsub.get_message()
            if ret is not None:
                return ret
            raise sync.NotReady()

        return await sync.wait_until(check_ready)

    async def _ensure_published(
        pubsub,
        expected_message,
        retries=5,
        delay=0.5,
    ):
        for _ in range(retries):
            ret = pubsub.get_message()
            if (
                ret is not None
                and ret['type'] == 'message'
                and ret['channel'] == OUTPUT_CHANNEL_NAME.encode()
                and ret['data'] == expected_message
            ):
                return
            await asyncio.sleep(delay)
        assert False, 'Retries exceeded'

    async def _validate(service_client, pubsub, prefix):
        index = 1

        async def check_ready():
            nonlocal index
            index = index + 1
            msg = prefix + str(index)

            try:
                response = await service_client.get(url, params={'publish': msg})
                assert response.status == 200

                await _ensure_published(pubsub, msg.encode())
                return
            except Exception as exc:  # pylint: disable=broad-except
                print(f'Pubsub validation failed for shard zero: {exc}')
                raise sync.NotReady()

        await sync.wait_until(check_ready)

    async def _validate_round_robin(service_client, pubsub, prefix):
        successes = list()
        for index in range(REQUESTS_RETRIES):
            msg = prefix + str(index)
            try:
                response = await service_client.get(url, params={'publish': msg, 'round_robin': 'true'})
                assert response.status == 200

                await _ensure_published(pubsub, msg.encode())
                successes.append(True)
            except Exception:  # pylint: disable=broad-except
                successes.append(False)

            if len(successes) > shards_count and sum(successes) > (len(successes) // 2):
                # More than a half of publishes via different shards succeed
                return

        assert False, (
            f'Failed! {sum(successes)} successes out of {len(successes)} attempts '
            f'for {shards_count} shards: {successes}'
        )

    for node, redis_client in redis_clients:
        pubsub = redis_client.pubsub()
        pubsub.subscribe(OUTPUT_CHANNEL_NAME)
        subscribe_message = await _get_message(
            pubsub,
            retries=REQUESTS_RETRIES,
        )
        assert subscribe_message['type'] == 'subscribe'

        url = '/redis-cluster'
        if shards_count > 0:
            msg = f'test_roundrobin_{node.get_address()}'
            await _validate_round_robin(service_client, pubsub, msg)
        else:
            msg = f'test_shard0_{node.get_address()}'
            await _validate(service_client, pubsub, msg)


async def _validate_service_spublish(service_client, nodes):
    """
    Check publishing by service with 'spublish' command in each shard is heard
    by redis
    """

    async def _get_message(pubsub, retries=5, delay=0.5):
        async def check_ready():
            ret = pubsub.get_sharded_message()
            if ret is not None:
                return ret
            raise sync.NotReady()

        return await sync.wait_until(check_ready)

    async def _ensure_published(
        pubsub,
        channel,
        expected_message,
        retries=5,
        delay=0.5,
    ):
        for _ in range(retries):
            ret = pubsub.get_sharded_message()
            if (
                ret is not None
                and ret['type'] == 'smessage'
                and ret['channel'] == channel
                and ret['data'] == expected_message
            ):
                return
            await asyncio.sleep(delay)
        assert False, 'Retries exceeded'

    async def _validate(service_client, pubsub, msg, channel_name):
        for _ in range(REQUESTS_RETRIES):
            try:
                response = await service_client.get(
                    '/redis-cluster',
                    params={'spublish': msg, 'channel': channel_name},
                )
                assert response.status == 200

                await _ensure_published(
                    pubsub,
                    channel_name.encode(),
                    msg.encode(),
                )
                return
            except Exception as exc:  # pylint: disable=broad-except
                print(f'Spubsub validation failed for {channel_name}: {exc}')
            await asyncio.sleep(REQUESTS_RELAX_TIME)
        assert False, f'Retries exceeded: shard={channel_name}'

    # create redis cluster client
    for node in nodes:
        try:
            redis_cluster = redis.RedisCluster(host=node.host, port=node.port)
        except redis.exceptions.RedisClusterException:
            pass

    for i in range(OUTPUT_SCHANNELS_COUNT):
        channel_name = OUTPUT_CHANNEL_NAME + str(i)
        channel_name_bytes = channel_name.encode()
        pubsub = redis_cluster.pubsub()
        pubsub.ssubscribe(channel_name)
        subscribed_msg = await _get_message(pubsub)
        assert subscribed_msg == {
            'type': 'ssubscribe',
            'pattern': None,
            'channel': channel_name_bytes,
            'data': 1,
        }
        await _validate(service_client, pubsub, channel_name, channel_name)


async def _check_shard_count(service_client, expected_shard_count):
    """
    Check redis_cluster_client knows how many shard has redis cluster
    """
    expected = f'{expected_shard_count}'.encode()
    for _ in range(REQUESTS_RETRIES):
        try:
            response = await service_client.get(
                '/redis-cluster',
                params={'shard_count': 'aaa'},
            )
            assert response.status == 200
            if response.content == expected:
                return
        except Exception as exc:  # pylint: disable=broad-except
            print(f'Exception in _check_shard_count: {exc}')
        await asyncio.sleep(REQUESTS_RELAX_TIME)
    assert False, 'Retries exceeded'


def _get_alive_shards_by_service(master_nodes):
    """
    Get alive shard numbers (service numeration)
    """
    # find first alive node
    alive_node = None
    for node in master_nodes:
        if node.started:
            alive_node = node
            break
    client = alive_node.get_client()

    # find shard numbers for master as it is in service
    slots = client.cluster('slots')
    masters_shards = dict()
    i = 0
    for _, _, master, _ in slots:
        master_addr = f'{master[0].decode()}:{master[1]}'
        if master_addr not in masters_shards:
            masters_shards[master_addr] = i
            i += 1
    return [masters_shards[x.get_address()] for x in master_nodes if x.started and x.get_address() in masters_shards]


async def test_cluster_happy_path(service_client, redis_cluster_topology):
    """
    Check service can receive messages published on any of cluster's node
    """

    await service_client.delete('/redis-cluster')

    # test initial config
    for node in redis_cluster_topology.nodes:
        await _test_service_subscription(service_client, node, 'initial_')

    await _check_shard_count(service_client, 3)
    await _validate_service_publish(
        service_client,
        redis_cluster_topology.nodes,
        3,
    )
    await _validate_service_spublish(
        service_client,
        redis_cluster_topology.nodes,
    )
    await _test_service_sharded_subscription(
        service_client,
        redis_cluster_topology.get_client(),
        'ssubscription_',
    )


async def test_cluster_add_shard(service_client, redis_cluster_topology):
    """
    Check service still can receive messages published on any of cluster's node even after addition of new shard
    """

    await service_client.delete('/redis-cluster')

    # Add shard
    await redis_cluster_topology.add_shard()

    # The new shard owns three disjoint ranges, but is still a single master/replica pair.
    node = redis_cluster_topology.added_master
    assert len(node.get_primary_addresses()) == 4
    assert len(node.get_replica_addresses()) == 4

    for node in redis_cluster_topology.nodes:
        await _test_service_subscription(service_client, node, 'extended_')

    await _check_shard_count(service_client, 4)
    await _validate_service_publish(
        service_client,
        redis_cluster_topology.nodes,
        4,
    )
    await _test_service_sharded_subscription(
        service_client,
        redis_cluster_topology.get_client(),
        'ssubscription_extended_',
    )

    # restore initial config
    await redis_cluster_topology.remove_shard()
    assert len(redis_cluster_topology.get_masters()) == 3
    assert len(redis_cluster_topology.get_replicas()) == 3
    await _check_shard_count(service_client, 3)

    for node in redis_cluster_topology.nodes:
        await _test_service_subscription(service_client, node, 'restored_')

    await _validate_service_publish(
        service_client,
        redis_cluster_topology.nodes,
        3,
    )
    await _test_service_sharded_subscription(
        service_client,
        redis_cluster_topology.get_client(),
        'ssubscription_restored_',
    )


# kill first three shards and leave only fourth shard
async def test_cluster_failover_pubsub(service_client, redis_cluster_topology):
    await service_client.delete('/redis-cluster')

    original_masters = redis_cluster_topology.get_masters()
    original_replicas = redis_cluster_topology.get_replicas()
    original_nodes = original_masters + original_replicas

    await _check_shard_count(service_client, 3)

    # Add shard
    await redis_cluster_topology.add_shard()
    await _check_shard_count(service_client, 4)

    # All discovery seeds will stop; the publisher must already know the final shard0 mapping.
    script = f'return "{uuid.uuid4()}"'

    async def publisher_topology_ready():
        response = await service_client.get('/redis-cluster', params={'load_shard0_script': script})
        assert response.status == 200, response.content
        async with redis_cluster_topology.added_master.get_async_client() as client:
            return (await client.script_exists(response.content))[0]

    await sync.wait(publisher_topology_ready, failure_msg='Publisher shard0 still points to an old master')

    # kill all nodes from first three shards
    for node in original_nodes:
        await node.stop()

    # should work due to ClusterSintinelImpl (Publish)
    new_nodes = [
        redis_cluster_topology.added_master,
        redis_cluster_topology.added_replica,
    ]

    await _validate_service_publish(service_client, new_nodes)

    # should work due to ClusterSubscriptionStorage (Subscribe)
    for node in new_nodes:
        await _test_service_subscription(
            service_client,
            node,
            'the_last_shard',
        )


# kill all replicas
async def test_cluster_failover_pubsub2(
    service_client,
    redis_cluster_topology,
):
    """
    killing replicas do not trigger cluster update (topology does not change)
    """
    await service_client.delete('/redis-cluster')

    masters = redis_cluster_topology.get_masters()
    replicas = redis_cluster_topology.get_replicas()

    await _check_shard_count(service_client, 3)

    # kill all replicas
    for node in replicas:
        await node.stop()

    await _validate_service_publish(service_client, masters)
    await _validate_service_publish(service_client, masters, 3)

    # should work due to ClusterSubscriptionStorage
    for node in masters:
        await _test_service_subscription(service_client, node, 'only_masters_')
    await _test_service_sharded_subscription(
        service_client,
        redis_cluster_topology.get_client(),
        'ssubscription_only_masters_',
    )


@pytest.mark.parametrize(('layout', 'mode'), [('legacy', 'cpu'), ('unified', 'net'), ('shared', 'cpu')])
async def test_load_balancing_modes(service_client, monitor_client, redis_cluster_topology, mode, layout):
    suffix = mode if layout == 'legacy' else f'{layout}_{mode}'
    await service_client.delete('/redis-cluster')
    database = f'redis-cluster-load-{mode}' if layout == 'legacy' else f'redis-cluster-load-{layout}-{mode}'

    async def load_sampled():
        metrics = await monitor_client.metrics(
            prefix='redis-pubsub.balancing',
            labels={'redis_database': database},
            sliced=True,
        )
        expected_nodes = len(redis_cluster_topology.nodes)
        if (
            metrics.value_at('nodes.total', default=0) != expected_nodes
            or metrics.value_at('nodes.valid', default=0) != expected_nodes
        ):
            raise sync.NotReady()
        return metrics

    before = await sync.wait_until(load_sampled)
    if layout == 'legacy':
        expected_series = {
            (name, None)
            for name in (
                'active-pools',
                'sessions-started',
                'attempts',
                'completed',
                'errors',
                'nodes.total',
                'nodes.valid',
                'poll-errors',
                'load.min',
                'load.max',
                'load.average',
                'load.max-age-seconds',
            )
        }
        expected_series.update(('sessions-stopped', reason) for reason in ('target', 'timeout'))
        expected_series.update(
            ('skipped', reason)
            for reason in ('inactive', 'missing_load', 'low_load', 'no_migration_pair', 'probability')
        )
        assert {
            (name, metric.labels.get('reason')) for name, metrics in before.items() for metric in metrics
        } == expected_series
        assert sum(map(len, before.values())) == 19
    started = time.monotonic()
    node = redis_cluster_topology.nodes[0].get_client()
    cluster = redis_cluster_topology.get_client()
    for subscription_type, client, publish in (
        ('channel', node, _publish_callback),
        ('pattern', node, _publish_callback),
        ('sharded', cluster, _spublish_callback),
    ):
        await _validate_pubsub(
            client,
            service_client,
            f'load_{suffix}_{subscription_type}@',
            f'balanced_{mode}_{subscription_type}_',
            publish,
        )

    async def all_nodes_resampled():
        # Use the request start so time spent fetching metrics cannot make an old sample look new.
        elapsed = time.monotonic() - started
        metrics = await load_sampled()
        if metrics.value_at('load.max-age-seconds') >= elapsed:
            raise sync.NotReady()
        return metrics

    await sync.wait_until(all_nodes_resampled)


@pytest.mark.parametrize('unified_net_metrics_level', ['basic', 'off'], indirect=True)
async def test_sharded_subscription_moves_from_loaded_node(
    service_client, monitor_client, redis_cluster_topology, unified_net_metrics_level
):
    await service_client.delete('/redis-cluster')
    channel = 'load_unified_net_sharded@0'
    slot = redis.crc.key_slot(channel.encode())
    slots = await redis_cluster_topology.nodes[0].get_async_client().cluster('SLOTS')
    shard_nodes = next(nodes for first, last, *nodes in slots if first <= slot <= last)
    clients = {node.port: node.get_async_client() for node in redis_cluster_topology.nodes}
    master, replica = [clients[node[1]] for node in shard_nodes]

    async def subscriber_count(client):
        _, count = await client.execute_command('PUBSUB', 'SHARDNUMSUB', channel)
        return count

    async def initial_subscription():
        counts = await asyncio.gather(subscriber_count(master), subscriber_count(replica))
        if counts == [1, 0]:
            return master, replica
        if counts == [0, 1]:
            return replica, master
        raise sync.NotReady()

    async def balancing_metrics():
        return await monitor_client.metrics(
            prefix='redis-pubsub.balancing', labels={'redis_database': 'redis-cluster-load-unified-net'}, sliced=True
        )

    before = await balancing_metrics()
    if unified_net_metrics_level == 'basic':
        assert set(before) == {'completed'}
    else:
        assert not before
    source, target = await sync.wait_until(initial_subscription)
    payload = b'x' * (512 * 1024)

    async def subscription_moved():
        # ECHO raises the outgoing traffic measured by INFO STATS on this node.
        await source.echo(payload)
        source_stats, target_stats = await asyncio.gather(source.info('stats'), target.info('stats'))
        if source_stats['instantaneous_output_kbps'] <= target_stats['instantaneous_output_kbps']:
            raise sync.NotReady()
        counts = await asyncio.gather(subscriber_count(source), subscriber_count(target))
        if counts != [0, 1]:
            raise sync.NotReady()

    await sync.wait_until(subscription_moved, relax_period_seconds=0.02)
    redis_cluster_topology.get_client().spublish(channel, 'after-load-migration')

    async def message_delivered():
        response = await service_client.get('/redis-cluster', params={'read': channel})
        assert response.status == 200
        if 'after-load-migration' not in response.json()['data']:
            raise sync.NotReady()

    await sync.wait_until(message_delivered)
    after = await balancing_metrics()
    if unified_net_metrics_level == 'basic':
        assert set(after) == {'completed'}
        assert after.value_at('completed') > before.value_at('completed')
    else:
        assert not after
