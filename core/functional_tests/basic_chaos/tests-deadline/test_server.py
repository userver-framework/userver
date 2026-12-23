import asyncio
import datetime
from typing import Any

import pytest

from testsuite.utils import http

HEADERS = {'Connection': 'keep-alive'}
DEFAULT_TIMEOUT = 5.0
DEFAULT_DATA = {'hello': 'world'}

DP_TIMEOUT_MS = 'X-YaTaxi-Client-TimeoutMs'
DP_DEADLINE_EXPIRED = 'X-YaTaxi-Deadline-Expired'
DP_ABSOLUTE_DEADLINE = 'X-Request-Deadline'


def _make_deadline_epoch_us(offset_seconds: float) -> str:
    deadline_utc = datetime.datetime.now(datetime.timezone.utc) + datetime.timedelta(
        seconds=offset_seconds,
    )
    unix_epoch_utc = datetime.datetime(1970, 1, 1, tzinfo=datetime.timezone.utc)
    one_microsecond = datetime.timedelta(microseconds=1)
    microseconds_since_epoch = (deadline_utc - unix_epoch_utc) // one_microsecond
    return str(microseconds_since_epoch)


@pytest.fixture(name='call')
def _call(service_client):
    async def _call(
        htype: str = 'common',
        data: Any = None,
        timeout: float = DEFAULT_TIMEOUT,
        headers: dict[str, str] | None = None,
    ) -> http.ClientResponse:
        if not data:
            data = DEFAULT_DATA
        if headers is None:
            headers = HEADERS
        return await service_client.get(
            '/chaos/httpserver',
            headers=headers,
            timeout=timeout,
            params={'type': htype},
            data=data,
        )

    return _call


def _check_deadline_propagation_response(response):
    assert isinstance(response, http.ClientResponse)
    assert DP_DEADLINE_EXPIRED in response.headers
    # Check that the status code is taken from deadline_expired_status_code.
    assert response.status == 504
    # Check that the error format is customizable
    # by GetFormattedExternalErrorBody.
    assert 'application/json' in response.headers['content-type']
    assert response.json()['message'] == 'Deadline expired'


@pytest.fixture(name='handler_metrics')
async def _handler_metrics(monitor_client):
    return monitor_client.metrics_diff(
        prefix='http.handler.total',
        diff_gauge=True,
    )


async def test_deadline_expired(
    call,
    testpoint,
    service_client,
    handler_metrics,
):
    @testpoint('testpoint_request')
    async def test(_data):
        pass

    # Avoid 'prepare' being accounted in the client metrics diff.
    await service_client.update_server_state()

    async with handler_metrics:
        response = await call(htype='sleep', headers={DP_TIMEOUT_MS: '150'})
        _check_deadline_propagation_response(response)
        assert test.times_called == 1, 'Control flow SHOULD enter the handler body'

    assert handler_metrics.value_at('rps') == 1
    assert (
        handler_metrics.value_at(
            'reply-codes',
            {'http_code': '504', 'version': '2'},
        )
        == 1
    )
    assert handler_metrics.value_at('deadline-received') == 1
    assert handler_metrics.value_at('cancelled-by-deadline') == 1


@pytest.mark.parametrize(
    'timeout_ms',
    [
        str(10 * 365 * 24 * 60 * 60 * 1000),
        str(2**63),
        str(2**64 - 1),
    ],
)
async def test_too_large_timeout_ignored(call, service_client, handler_metrics, timeout_ms):
    await service_client.update_server_state()
    async with handler_metrics:
        response = await call(headers={**HEADERS, DP_TIMEOUT_MS: timeout_ms})
        assert response.status == 200
        assert DP_DEADLINE_EXPIRED not in response.headers

    assert handler_metrics.value_at('deadline-received') == 0


@pytest.mark.config(USERVER_DEADLINE_PROPAGATION_ENABLED=False)
async def test_deadline_propagation_disabled_dynamically(call):
    response = await call(htype='sleep', headers={DP_TIMEOUT_MS: '10'})
    assert isinstance(response, http.ClientResponse)
    assert response.status == 200


async def test_absolute_deadline_used(call):
    response = await call(
        headers={
            **HEADERS,
            DP_TIMEOUT_MS: '1',
            DP_ABSOLUTE_DEADLINE: _make_deadline_epoch_us(5.0),
        },
    )
    assert response.status == 200


async def test_absolute_deadline_expired(call):
    response = await call(
        headers={
            **HEADERS,
            DP_ABSOLUTE_DEADLINE: _make_deadline_epoch_us(-120.0),
        },
    )
    _check_deadline_propagation_response(response)


async def test_absolute_deadline_expired_with_sleep(call):
    response = await call(
        htype='sleep',
        headers={
            **HEADERS,
            DP_ABSOLUTE_DEADLINE: _make_deadline_epoch_us(-120.0),
        },
    )
    _check_deadline_propagation_response(response)


@pytest.mark.config(USERVER_DEADLINE_PROPAGATION_ABSOLUTE_TIMESTAMP_ENABLED=False)
async def test_absolute_deadline_disabled_dynamically(call):
    response = await call(
        headers={
            **HEADERS,
            DP_TIMEOUT_MS: '5000',
            DP_ABSOLUTE_DEADLINE: _make_deadline_epoch_us(-1.0),
        },
    )
    assert response.status == 200


async def test_absolute_deadline_clock_skew_fallback(call):
    response = await call(
        headers={
            **HEADERS,
            DP_TIMEOUT_MS: '5000',
            DP_ABSOLUTE_DEADLINE: _make_deadline_epoch_us(5.0 + 120.0),
        },
    )
    assert response.status == 200


async def test_absolute_deadline_clock_skew_fallback_when_negative_skew(call):
    response = await call(
        headers={
            **HEADERS,
            DP_TIMEOUT_MS: '5000',
            DP_ABSOLUTE_DEADLINE: _make_deadline_epoch_us(-120.0),
        },
    )
    assert response.status == 200


@pytest.mark.config(USERVER_DEADLINE_PROPAGATION_CLOCK_SKEW_THRESHOLD_MS=0)
async def test_absolute_deadline_threshold_zero_disables_skew_check(call):
    response = await call(
        headers={
            **HEADERS,
            DP_TIMEOUT_MS: '5000',
            DP_ABSOLUTE_DEADLINE: _make_deadline_epoch_us(-120.0),
        },
    )
    _check_deadline_propagation_response(response)


async def test_absolute_deadline_invalid_format(call):
    response = await call(
        headers={
            **HEADERS,
            DP_TIMEOUT_MS: '5000',
            DP_ABSOLUTE_DEADLINE: 'not-a-timestamp',
        },
    )
    assert response.status == 200


@pytest.mark.parametrize('deadline_us', [str(2**63), str(2**64 - 1)])
async def test_absolute_deadline_out_of_range_ignored(call, service_client, handler_metrics, deadline_us):
    await service_client.update_server_state()
    async with handler_metrics:
        response = await call(headers={**HEADERS, DP_ABSOLUTE_DEADLINE: deadline_us})
        assert response.status == 200
        assert DP_DEADLINE_EXPIRED not in response.headers

    assert handler_metrics.value_at('deadline-received') == 0


async def test_absolute_deadline_out_of_range_falls_back_to_duration(call, service_client, handler_metrics):
    await service_client.update_server_state()
    async with handler_metrics:
        response = await call(
            headers={
                **HEADERS,
                DP_TIMEOUT_MS: '0',
                DP_ABSOLUTE_DEADLINE: str(2**64 - 1),
            },
        )
        _check_deadline_propagation_response(response)

    assert handler_metrics.value_at('deadline-received') == 1


async def test_cancellable(service_client, testpoint):
    @testpoint('testpoint_cancel')
    def cancel_testpoint(data):
        pass

    less_than_handler_sleep_time = 1.0
    with pytest.raises(asyncio.TimeoutError):
        await service_client.get(
            '/chaos/httpserver',
            params={'type': 'cancel'},
            timeout=less_than_handler_sleep_time,
        )
    await cancel_testpoint.wait_call()
