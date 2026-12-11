import os
import subprocess

from common import generate_messages_to_consume
import pytest
import yaml

from utils import consume
from utils import consume_topic_messages

TOPIC1 = 'test-topic-consume-1'
TOPIC2 = 'test-topic-consume-2'


async def test_consume_one_message_one_topic(
    service_client,
    testpoint,
    kafka_producer,
):
    @testpoint('tp_kafka-consumer')
    def received_messages_func(_data):
        pass

    await service_client.enable_testpoints()

    await kafka_producer.send(TOPIC1, 'test-key', 'test-value')

    await received_messages_func.wait_call()

    consumed = await consume(service_client, TOPIC1)
    assert consumed == {
        'messages': [
            {'topic': TOPIC1, 'key': 'test-key', 'payload': 'test-value'},
        ],
    }


async def test_consume_many_messages_many_topics(
    service_client,
    testpoint,
    kafka_producer,
):
    @testpoint('tp_kafka-consumer')
    def received_messages_func(_data):
        pass

    await service_client.enable_testpoints()

    topics = [TOPIC1, TOPIC2]
    messages: dict[str, list[dict[str, str]]] = generate_messages_to_consume(
        topics=topics,
        cnt=15,
    )

    for topic in topics:
        for message in messages[topic]:
            await kafka_producer.send(
                message['topic'],
                message['key'],
                message['payload'],
            )

    while sum([len(messages[topic]) for topic in topics]) > 0:
        await received_messages_func.wait_call()

        for topic in topics:
            await consume_topic_messages(service_client, topic, messages)


@pytest.mark.uservice_oneshot
@pytest.mark.parametrize(
    ('option', 'value', 'diagnostic', 'minimum'),
    [
        ('max_batch_size', 0, "max_batch_size' to be >=", '1'),
        ('poll_timeout', '0ms', 'poll_timeout must be at least', '1ms'),
    ],
    ids=['max_batch_size', 'poll_timeout'],
)
def test_rejects_zero_consumer_option_at_startup(
    option,
    value,
    diagnostic,
    minimum,
    service_binary,
    service_config_path_temp,
    service_env,
    service_start_timeout,
    tmp_path,
):
    config = yaml.safe_load(service_config_path_temp.read_text())
    config['components_manager']['components']['kafka-consumer'][option] = value
    config_path = tmp_path / 'config.yaml'
    config_path.write_text(yaml.safe_dump(config))

    result = subprocess.run(
        [service_binary, '--config', config_path],
        env={**os.environ, **service_env},
        stderr=subprocess.PIPE,
        text=True,
        timeout=service_start_timeout,
    )
    assert result.returncode == 1, result.stderr
    assert diagnostic in result.stderr, result.stderr
    details = result.stderr.split(diagnostic, 1)[1]
    assert details.split()[0] == minimum, result.stderr
