import pytest
from pytest_userver.utils import sync
from pytest_userver.utils import tskv

import samples.greeter_pb2 as greeter_pb2


@pytest.fixture(scope='session')
def grpc_access_log_path(service_tmpdir):
    return service_tmpdir / 'grpc-access-tskv.log'


@pytest.fixture(scope='session')
def configure_grpc_access_log(grpc_access_log_path):
    def patch_config(config, _config_vars):
        components = config['components_manager']['components']
        components['logging']['loggers']['grpc-access-tskv'].update({
            'file_path': str(grpc_access_log_path),
            'format': 'raw',
            'truncate-on-start': True,
        })

    return patch_config


def _register_greeting(config, _config_vars):
    config['components_manager']['components']['grpc-server-access-log']['logger_access_tskv_extra_fields'] = {
        'greeting': {},
    }


def _disable_grpc_access_log(config, _config_vars):
    config['components_manager']['components']['grpc-server-access-log']['load-enabled'] = False


async def _read_access_log_entry(service_client, grpc_access_log_path):
    async def read_entry():
        await service_client.log_flush(logger_name='grpc-access-tskv')
        for line in grpc_access_log_path.read_text().splitlines():
            entry = tskv.parse_line(line)
            if entry.get('request') == 'samples.api.GreeterService/SayHello':
                return entry
        raise sync.NotReady()

    return await sync.wait_until(read_entry, relax_period_seconds=0.01, total_wait_seconds=1)


@pytest.mark.uservice_oneshot(config_hooks=['configure_grpc_access_log', _register_greeting])
async def test_registered_key(grpc_client, service_client, grpc_access_log_path):
    request = greeter_pb2.GreetingRequest(name='test_access_log_field')
    response = await grpc_client.SayHello(request)
    assert response.greeting == 'known'

    entry = await _read_access_log_entry(service_client, grpc_access_log_path)
    assert entry['greeting'] == request.name


@pytest.mark.uservice_oneshot(config_hooks=['configure_grpc_access_log'])
async def test_unknown_key(grpc_client, service_client, grpc_access_log_path):
    response = await grpc_client.SayHello(greeter_pb2.GreetingRequest(name='test_access_log_field'))
    assert response.greeting == 'unknown'

    entry = await _read_access_log_entry(service_client, grpc_access_log_path)
    assert 'greeting' not in entry


@pytest.mark.uservice_oneshot(config_hooks=['configure_grpc_access_log', _register_greeting, _disable_grpc_access_log])
async def test_disabled_access_log(grpc_client, service_daemon_instance, grpc_access_log_path):
    response = await grpc_client.SayHello(greeter_pb2.GreetingRequest(name='test_access_log_field'))
    assert response.greeting == 'unknown'

    await service_daemon_instance.aclose()
    assert grpc_access_log_path.read_bytes() == b''
