import pytest
from pytest_userver.utils import tskv

_LOGGER_NAME = 'http-access-tskv'
_REASON_FIELD = 'upstream_http_x_yataxi_ratelimit_reason'
_BY_FIELD = 'upstream_http_x_yataxi_ratelimited_by'
_HANDLER_FIELD = 'handler_field'
_REASON_HEADER = 'X-YaTaxi-Ratelimit-Reason'
_BY_HEADER = 'X-YaTaxi-Ratelimited-By'

pytestmark = pytest.mark.uservice_oneshot(config_hooks=['http_access_log_config'])


@pytest.fixture(scope='session')
def http_access_log_path(service_tmpdir):
    return service_tmpdir / 'http-access-tskv.log'


@pytest.fixture(scope='session')
def http_access_log_config(http_access_log_path):
    def patch_config(config, _config_vars):
        components = config['components_manager']['components']
        components['congestion-control']['load-enabled'] = True
        components['logging']['loggers'][_LOGGER_NAME] = {
            'file_path': str(http_access_log_path),
            'format': 'raw',
            'level': 'info',
            'truncate-on-start': True,
        }
        components['server'].update({
            'logger_access_tskv': _LOGGER_NAME,
            'logger_access_tskv_extra_fields': {_REASON_FIELD: {}, _BY_FIELD: {}, _HANDLER_FIELD: {}},
            'allow-set-response-ratelimited-by': True,
        })

    return patch_config


@pytest.fixture(scope='session')
def disable_ratelimited_by():
    def patch_config(config, _config_vars):
        config['components_manager']['components']['server']['allow-set-response-ratelimited-by'] = False

    return patch_config


@pytest.fixture(scope='session')
def limit_pending_responses():
    def patch_config(config, _config_vars):
        config['components_manager']['components']['server']['max_response_size_in_flight'] = 0

    return patch_config


@pytest.fixture(scope='session')
def disable_access_log_extra_fields():
    def patch_config(config, _config_vars):
        config['components_manager']['components']['server'].pop('logger_access_tskv_extra_fields')

    return patch_config


@pytest.fixture
def set_rps_limit(service_client, testpoint):
    async def set_limit(limit):
        @testpoint('congestion-control-sensor')
        def congestion_control_sensor(_data):
            return {}

        @testpoint('congestion-control')
        def congestion_control(_data):
            return {'force-rps-limit': limit}

        await service_client.enable_testpoints()
        await congestion_control.wait_call()

        # Observe apply only after a cycle has received the forced limit.
        @testpoint('congestion-control-apply')
        def congestion_control_apply(_data):
            return {}

        await service_client.enable_testpoints()
        await congestion_control_apply.wait_call()

    return set_limit


@pytest.fixture
def access_log_entry(service_client, http_access_log_path):
    async def read_entry(request_url):
        await service_client.log_flush(logger_name=_LOGGER_NAME)
        with open(http_access_log_path) as log_file:
            entries = [tskv.parse_line(line) for line in log_file]
        [entry] = [entry for entry in entries if entry.get('request') == request_url]
        return entry

    return read_entry


async def test_congestion_control_logs_response_headers(service_client, set_rps_limit, access_log_entry):
    await set_rps_limit(0)
    request_url = '/chaos/httpserver?type=common&access_log=congestion_control'

    response = await service_client.post(request_url)
    entry = await access_log_entry(request_url)

    assert response.status_code == 429
    assert response.headers[_REASON_HEADER] == 'congestion-control'
    assert entry[_REASON_FIELD] == response.headers[_REASON_HEADER]
    assert entry[_BY_FIELD] == response.headers[_BY_HEADER]


@pytest.mark.uservice_oneshot(config_hooks=['http_access_log_config', 'disable_ratelimited_by'])
async def test_congestion_control_logs_default_for_disabled_header(service_client, set_rps_limit, access_log_entry):
    await set_rps_limit(0)
    request_url = '/chaos/httpserver?type=common&access_log=disabled_header'

    response = await service_client.post(request_url)
    entry = await access_log_entry(request_url)

    assert response.status_code == 429
    assert response.headers[_REASON_HEADER] == 'congestion-control'
    assert _BY_HEADER not in response.headers
    assert entry[_REASON_FIELD] == response.headers[_REASON_HEADER]
    assert entry[_BY_FIELD] == '-'


@pytest.mark.uservice_oneshot(config_hooks=['http_access_log_config', 'limit_pending_responses'])
async def test_pending_responses_limit_logs_response_headers(service_client, set_rps_limit, access_log_entry):
    await set_rps_limit(None)
    request_url = '/chaos/httpserver?type=common&access_log=pending_responses'

    response = await service_client.post(request_url)
    entry = await access_log_entry(request_url)

    assert response.status_code == 429
    assert response.headers[_REASON_HEADER] == 'too-many-pending-responses'
    assert entry[_REASON_FIELD] == response.headers[_REASON_HEADER]
    assert entry[_BY_FIELD] == response.headers[_BY_HEADER]


@pytest.mark.uservice_oneshot(config_hooks=['http_access_log_config', 'disable_access_log_extra_fields'])
async def test_congestion_control_omits_unregistered_fields(service_client, set_rps_limit, access_log_entry):
    await set_rps_limit(0)
    request_url = '/chaos/httpserver?type=common&access_log=unregistered_fields'

    response = await service_client.post(request_url)
    entry = await access_log_entry(request_url)

    assert response.status_code == 429
    assert response.headers[_REASON_HEADER] == 'congestion-control'
    assert _REASON_FIELD not in entry
    assert _BY_FIELD not in entry


async def test_admitted_request_logs_defaults(service_client, set_rps_limit, access_log_entry):
    await set_rps_limit(None)
    request_url = '/chaos/httpserver?type=common&access_log=admitted_request'

    response = await service_client.post(request_url)
    entry = await access_log_entry(request_url)

    assert response.status_code == 200
    assert entry[_HANDLER_FIELD] == 'handler_value'
    assert entry[_REASON_FIELD] == '-'
    assert entry[_BY_FIELD] == '-'
