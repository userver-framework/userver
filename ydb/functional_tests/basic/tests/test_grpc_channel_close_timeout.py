import asyncio
from concurrent import futures
import os
import threading

import grpc
import pytest

from ydb import _apis


@pytest.fixture(scope='session')
def discovery_server():
    describe_started = threading.Event()
    remove_endpoint = threading.Event()

    def list_endpoints(request, context):
        if request.snapshot_hash == b'initial' and not remove_endpoint.wait(timeout=10):
            context.abort(grpc.StatusCode.DEADLINE_EXCEEDED, 'Waiting for endpoint removal')

        snapshot = _apis.ydb_discovery.ListEndpointsResult(snapshot_hash=b'removed')
        if not remove_endpoint.is_set():
            snapshot.snapshot_hash = b'initial'
            snapshot.endpoints.add(address='127.0.0.1', port=port, node_id=1)
        response = _apis.ydb_discovery.ListEndpointsResponse()
        response.operation.ready = True
        response.operation.status = _apis.StatusIds.SUCCESS
        response.operation.result.Pack(snapshot)
        return response

    def describe_path(_request, context):
        completed = threading.Event()
        if context.add_callback(completed.set):
            describe_started.set()
            completed.wait(timeout=15)
        return b''

    with futures.ThreadPoolExecutor(max_workers=4) as executor:
        server = grpc.server(executor)
        port = server.add_insecure_port('127.0.0.1:0')
        discovery = grpc.method_handlers_generic_handler(
            'Ydb.Discovery.V1.DiscoveryService',
            {
                'ListEndpoints': grpc.unary_unary_rpc_method_handler(
                    list_endpoints,
                    request_deserializer=_apis.ydb_discovery.ListEndpointsRequest.FromString,
                    response_serializer=_apis.ydb_discovery.ListEndpointsResponse.SerializeToString,
                ),
            },
        )
        scheme = grpc.method_handlers_generic_handler(
            'Ydb.Scheme.V1.SchemeService',
            {'DescribePath': grpc.unary_unary_rpc_method_handler(describe_path)},
        )
        server.add_generic_rpc_handlers((discovery, scheme))
        server.start()
        try:
            yield port, describe_started, remove_endpoint
        finally:
            remove_endpoint.set()
            server.stop(0).wait(timeout=15)


@pytest.fixture(scope='session')
def configure_discovery(discovery_server):
    port, _, _ = discovery_server

    def patch_config(config, _config_vars):
        databases = config['components_manager']['components']['ydb']['databases']
        databases['discovery-test'] = {
            'endpoint': f'127.0.0.1:{port}',
            'database': '/local',
            'sync_start': False,
            'grpc-channel-close-timeout': '0ms',
        }

    return patch_config


@pytest.mark.skipif(
    os.getenv('USERVER_YDB_SKIP_ENDPOINT_DRAIN_TEST'), reason='Requires the SDK endpoint cancellation API'
)
@pytest.mark.uservice_oneshot(config_hooks=['configure_discovery'])
async def test_removed_endpoint_cancels_active_rpc(service_client, discovery_server):
    _, describe_started, remove_endpoint = discovery_server
    request = asyncio.create_task(service_client.post('/ydb/describe-path', json={}))
    try:
        assert await asyncio.to_thread(describe_started.wait, 8)
        remove_endpoint.set()
        response = await asyncio.wait_for(request, timeout=12)
        assert response.status_code == 200
        assert response.json() == {'client_cancelled': True}
    finally:
        if not request.done():
            request.cancel()
            await asyncio.gather(request, return_exceptions=True)
