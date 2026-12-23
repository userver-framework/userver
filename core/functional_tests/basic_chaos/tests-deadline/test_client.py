import asyncio
import datetime

import pytest
import pytest_userver.client
from pytest_userver.utils import sync

DP_TIMEOUT_MS = 'X-YaTaxi-Client-TimeoutMs'
DP_DEADLINE_EXPIRED = 'X-YaTaxi-Deadline-Expired'
DP_ABSOLUTE_DEADLINE = 'X-Request-Deadline'
VERSION = {'version': '2'}
TIMEOUT_OR_CANCELLED_ERROR_MESSAGES = {
    'timeout': 'Timeout was reached',
    'cancelled': 'Operation canceled',
}
METRICS_POLL_INTERVAL_SECONDS = 0.05
METRICS_WAIT_TIMEOUT_SECONDS = 10
RETRY_TEST_REQUEST_TIMEOUT_MS = 10000
RETRY_TEST_PROPAGATED_DEADLINE_MS = 60000


def _make_deadline_epoch_us(offset_seconds: float) -> str:
    deadline_utc = datetime.datetime.now(datetime.timezone.utc) + datetime.timedelta(
        seconds=offset_seconds,
    )
    unix_epoch_utc = datetime.datetime(1970, 1, 1, tzinfo=datetime.timezone.utc)
    one_microsecond = datetime.timedelta(microseconds=1)
    microseconds_since_epoch = (deadline_utc - unix_epoch_utc) // one_microsecond
    return str(microseconds_since_epoch)


@pytest.fixture(name='call')
def _call(service_client, mockserver_info):
    async def _call(htype='common', headers=None, **args):
        return await service_client.get(
            '/chaos/httpclient',
            params={'type': htype, 'port': str(mockserver_info.port), **args},
            headers=headers or {},
        )

    return _call


@pytest.fixture(name='ok_mock')
def _ok_mock(mockserver):
    @mockserver.handler('/test')
    async def mock(_request):
        return mockserver.make_response('OK!')

    return mock


@pytest.fixture(name='slow_mock')
def _slow_mock(mockserver):
    @mockserver.handler('/test')
    async def mock(request):
        assert DP_TIMEOUT_MS in request.headers
        await asyncio.sleep(0.3)  # 300ms
        return mockserver.make_response('OK!')

    return mock


@pytest.fixture(name='client_metrics')
async def _client_metrics(service_client, monitor_client):
    # Give metrics and logs from the previous tests some time
    # to be written out asynchronously.
    await asyncio.sleep(0.1)
    # Avoid 'prepare' being accounted in the client metrics diff.
    await service_client.update_server_state()
    return monitor_client.metrics_diff(prefix='httpclient', diff_gauge=True)


@pytest.mark.parametrize('timeout,deadline', [(2000, 3000), (3000, 2000)])
async def test_deadline_ok(call, client_metrics, slow_mock, timeout, deadline):
    async with client_metrics:
        response = await call(
            headers={DP_TIMEOUT_MS: str(deadline)},
            timeout=timeout,
        )
        assert response.status == 200
        assert response.text == 'OK!'

    assert client_metrics.value_at('cancelled-by-deadline', VERSION) == 0
    assert client_metrics.value_at('errors', {'http_error': 'ok', **VERSION}) == 1
    assert client_metrics.value_at('errors', {'http_error': 'timeout', **VERSION}) == 0


def get_handler_exception_logs(capture):
    return [log for log in capture.select() if log['text'].startswith("exception in 'handler-chaos-httpclient'")]


async def _wait_for_error_metrics(
    client_metrics: pytest_userver.client.MetricsDiffer,
    expected_count: int,
    error_types: tuple[str, ...],
) -> None:
    async def has_expected_errors() -> bool:
        client_metrics.current = await client_metrics.fetch()
        counts = {
            error: client_metrics.value_at('errors', {'http_error': error, **VERSION}, default=0)
            for error in error_types
        }
        return sum(counts.values()) == expected_count

    await sync.wait(
        has_expected_errors,
        failure_msg=f'Expected {expected_count} httpclient errors of types {error_types} in metrics',
        relax_period_seconds=METRICS_POLL_INTERVAL_SECONDS,
        total_wait_seconds=METRICS_WAIT_TIMEOUT_SECONDS,
    )


@pytest.mark.parametrize(
    'timeout,deadline,attempts',
    [(100, 2000, 1), (100, 2000, 1), (200, 2000, 2)],
)
async def test_timeout_expired(
    service_client,
    call,
    client_metrics,
    slow_mock,
    timeout,
    deadline,
    attempts,
):
    async with service_client.capture_logs(log_level='INFO') as capture:
        async with client_metrics:
            response = await call(
                headers={DP_TIMEOUT_MS: str(deadline)},
                timeout=timeout,
                attempts=attempts,
            )
            assert response.status == 500
            assert response.text == ''

            await _wait_for_error_metrics(client_metrics, attempts, ('timeout',))

    assert client_metrics.value_at('cancelled-by-deadline', VERSION) == 0
    assert client_metrics.value_at('errors', {'http_error': 'ok', **VERSION}) == 0
    # Client metrics are counted per attempt.
    assert client_metrics.value_at('errors', {'http_error': 'timeout', **VERSION}) == attempts

    logs = capture.select(stopwatch_name='GET localhost')
    assert len(logs) == 1
    assert logs[0]['error'] == '1'
    assert logs[0]['http.request.resend_count'] == str(attempts)
    assert logs[0]['http.request.max_resend_count'] == str(attempts)
    assert logs[0].get('cancelled_by_deadline', '0') == '0'
    assert logs[0]['error_msg'] == 'Timeout was reached'
    assert logs[0]['timeout_ms'] == str(timeout)
    assert logs[0]['propagated_timeout_ms'] == str(timeout)

    logs = get_handler_exception_logs(capture)
    assert len(logs) == 1
    assert 'clients::http::TimeoutException' in logs[0]['text']


@pytest.mark.parametrize(
    'timeout,deadline,reuse_attempts',
    [(100, 2000, 2), (100, 2000, 3), (200, 2000, 2)],
)
async def test_timeout_expired_with_reuse(
    service_client,
    call,
    client_metrics,
    slow_mock,
    timeout,
    deadline,
    reuse_attempts,
):
    async with service_client.capture_logs(log_level='INFO') as capture:
        async with client_metrics:
            response = await call(
                headers={DP_TIMEOUT_MS: str(deadline)},
                timeout=timeout,
                reuse_attempts=reuse_attempts,
            )
            assert response.status == 500
            assert response.text == ''

            await _wait_for_error_metrics(
                client_metrics,
                reuse_attempts,
                tuple(TIMEOUT_OR_CANCELLED_ERROR_MESSAGES),
            )

    assert client_metrics.value_at('cancelled-by-deadline', VERSION) == 0
    assert client_metrics.value_at('errors', {'http_error': 'ok', **VERSION}) == 0

    logs = capture.select(stopwatch_name='GET localhost')
    assert len(logs) == reuse_attempts
    for log in logs:
        assert log['error'] == '1'
        assert log['http.request.resend_count'] == '1'
        assert log['http.request.max_resend_count'] == '1'
        assert log.get('cancelled_by_deadline', '0') == '0'
        assert log['error_msg'] in TIMEOUT_OR_CANCELLED_ERROR_MESSAGES.values()
        assert log['timeout_ms'] == str(timeout)
        assert log['propagated_timeout_ms'] == str(timeout)

    for error_type, error_message in TIMEOUT_OR_CANCELLED_ERROR_MESSAGES.items():
        expected_count = sum(log['error_msg'] == error_message for log in logs)
        assert client_metrics.value_at('errors', {'http_error': error_type, **VERSION}) == expected_count

    logs = get_handler_exception_logs(capture)
    assert len(logs) == 1
    assert 'clients::http::TimeoutException' in logs[0]['text']


@pytest.mark.parametrize(
    'timeout,deadline,attempts',
    [
        (400, 100, 1),
        (200, 100, 1),
        # Note: together with exponential backoff, 3rd attempt will start
        # at around 500ms from the complete request start.
        (200, 600, 3),
        # Deadline will most of the time be reached between 1st and
        # 2nd attempts during the exponential backoff delay. If the service
        # lags, deadline will be reached during the 2nd attempt.
        (200, 215, 2),
    ],
)
async def test_deadline_expired(
    service_client,
    call,
    client_metrics,
    slow_mock,
    timeout,
    deadline,
    attempts,
):
    async with service_client.capture_logs(log_level='INFO') as capture:
        async with client_metrics:
            response = await call(
                headers={DP_TIMEOUT_MS: str(deadline)},
                timeout=timeout,
                attempts=attempts,
            )
            assert response.status == 504
            assert response.text == 'Deadline expired'

            # If deadline fires before timeout, metrics and logs will only
            # be written upon hitting timeout.
            await asyncio.sleep(timeout / 1000 + 0.1)

    # There might have been >1 attempts, but only 1 of them was cancelled.
    assert client_metrics.value_at('cancelled-by-deadline', VERSION) == 1
    assert client_metrics.value_at('errors', {'http_error': 'ok', **VERSION}) == 0

    timed_out = client_metrics.value_at(
        'errors',
        {'http_error': 'timeout', **VERSION},
    )
    if deadline == 215:
        # See the note on the corresponding 'deadline' parameter above.
        assert 1 <= timed_out <= 2
    else:
        # Client metrics are counted per attempt.
        assert timed_out == attempts

    logs = capture.select(stopwatch_name='GET localhost')
    assert len(logs) == 1
    assert logs[0]['error'] == '1'
    assert logs[0]['http.request.max_resend_count'] == str(attempts)
    assert logs[0]['cancelled_by_deadline'] == '1'
    assert logs[0]['error_msg'] == 'Timeout was reached'
    assert logs[0]['timeout_ms'] == str(timeout)
    assert 0 <= int(logs[0]['propagated_timeout_ms']) <= deadline

    logs = get_handler_exception_logs(capture)
    assert len(logs) == 1
    assert 'clients::http::CancelException' in logs[0]['text']


@pytest.mark.parametrize(
    'timeout,deadline,reuse_attempts',
    [
        (400, 100, 2),
        (200, 100, 3),
    ],
)
async def test_deadline_expired_with_reuse(
    service_client,
    call,
    client_metrics,
    slow_mock,
    timeout,
    deadline,
    reuse_attempts,
):
    async with service_client.capture_logs(log_level='INFO') as capture:
        async with client_metrics:
            response = await call(
                headers={DP_TIMEOUT_MS: str(deadline)},
                timeout=timeout,
                reuse_attempts=reuse_attempts,
            )
            assert response.status == 504
            assert response.text == 'Deadline expired'

            # With the given test parameters all subsequent "reuse" requests are immediately exprired.
            # So, we do not need to wait for the last "reuse" request completion

    assert client_metrics.value_at('cancelled-by-deadline', VERSION) == reuse_attempts
    assert client_metrics.value_at('errors', {'http_error': 'ok', **VERSION}) == 0
    # With the given test parameters timeout happens only on the first request.
    # All subsequent "reuse" requests are immediately exprired
    assert client_metrics.value_at('errors', {'http_error': 'timeout', **VERSION}) == 1

    logs = capture.select(stopwatch_name='GET localhost')
    assert len(logs) == reuse_attempts
    for i in range(reuse_attempts):
        log = logs[i]
        assert log['error'] == '1'
        assert log['http.request.max_resend_count'] == '1'
        assert log['cancelled_by_deadline'] == '1'
        if i == 0:
            # With the given test parameters timeout happens only on the first request.
            # All subsequent requests are immediately exprired
            assert log['error_msg'] == 'Timeout was reached'
        else:
            assert log.get('error_msg') is None
        assert log['timeout_ms'] == str(timeout)

    logs = get_handler_exception_logs(capture)
    assert len(logs) == 1
    assert 'clients::http::CancelException' in logs[0]['text']


@pytest.fixture(name='fake_deadline_expired_mock')
def _fake_deadline_expired_mock(mockserver):
    @mockserver.handler('/test')
    async def mock(request):
        assert DP_TIMEOUT_MS in request.headers
        # We've estimated the time, which is required to handle the request,
        # against the passed deadline and decided that we definitely will not
        # be able to respond in time.
        return mockserver.make_response(
            status=504,
            headers={DP_DEADLINE_EXPIRED: '1'},
        )

    return mock


async def test_fake_deadline_expired_with_exception(
    service_client,
    call,
    fake_deadline_expired_mock,
    mockserver,
):
    async with service_client.capture_logs() as capture:
        response = await call(
            headers={DP_TIMEOUT_MS: '300'},
            timeout=500,
            attempts=3,
        )
        assert response.status == 504
        assert response.text == 'Deadline expired'

    errors = capture.select(level='ERROR')
    warnings = capture.select(level='WARNING')
    assert len(errors) == 0
    assert len(warnings) == 2

    exception_warning = warnings[0]
    deadline_warning = warnings[1]

    assert exception_warning['text'].startswith(
        f"exception in 'handler-chaos-httpclient' handler: Timeout happened (deadline propagation), "
        f'url: {mockserver.url("test")}',
    )

    assert deadline_warning['body'] == 'Deadline expired'
    assert deadline_warning['meta_code'] == '504'


async def test_fake_deadline_expired(
    service_client,
    call,
    client_metrics,
    fake_deadline_expired_mock,
):
    async with service_client.capture_logs() as capture:
        async with client_metrics:
            response = await call(
                headers={DP_TIMEOUT_MS: '300'},
                timeout=500,
                attempts=3,
            )
            assert response.status == 504
            assert response.text == 'Deadline expired'

    assert fake_deadline_expired_mock.times_called == 1

    assert client_metrics.value_at('cancelled-by-deadline', VERSION) == 1
    assert client_metrics.value_at('errors', {'http_error': 'ok', **VERSION}) == 0
    assert client_metrics.value_at('errors', {'http_error': 'timeout', **VERSION}) == 1

    logs = capture.select(stopwatch_name='GET localhost')
    assert len(logs) == 1
    assert logs[0]['error'] == '1'
    assert logs[0]['http.request.resend_count'] == '1'
    assert logs[0]['http.request.max_resend_count'] == '3'
    assert logs[0]['cancelled_by_deadline'] == '1'
    assert logs[0]['error_msg'] == 'Timeout was reached'
    assert logs[0]['timeout_ms'] == '500'
    assert 200 <= int(logs[0]['propagated_timeout_ms']) <= 300

    logs = get_handler_exception_logs(capture)
    assert len(logs) == 1
    assert 'clients::http::CancelException' in logs[0]['text']


@pytest.mark.parametrize(
    'retry_network_errors,retries_performed',
    [(True, 3), (False, 1)],
)
async def test_dp_timeout_not_retried(
    call,
    fake_deadline_expired_mock,
    retry_network_errors,
    retries_performed,
):
    # If the called service (fake_deadline_expired_mock in this case) returns
    # DP_DEADLINE_EXPIRED header, and our service did not spend the rest of its
    # deadline on the request, then userver HTTP client should retry
    # the request if and only if it should retry a timeout.
    response = await call(
        headers={DP_TIMEOUT_MS: str(RETRY_TEST_PROPAGATED_DEADLINE_MS)},
        timeout=RETRY_TEST_REQUEST_TIMEOUT_MS,
        attempts=3,
        retry_network_errors=int(retry_network_errors),
    )
    assert response.status == 500
    assert response.text == ''

    assert fake_deadline_expired_mock.times_called == retries_performed


async def test_absolute_deadline_propagated_as_is(call, mockserver):
    epoch_us_deadline = _make_deadline_epoch_us(10.0)
    captured_headers = None

    @mockserver.handler('/test')
    async def mock(request):
        nonlocal captured_headers
        captured_headers = dict(request.headers)
        return mockserver.make_response('OK!')

    response = await call(
        headers={
            DP_TIMEOUT_MS: '500',
            DP_ABSOLUTE_DEADLINE: epoch_us_deadline,
        },
    )
    assert response.status == 200
    assert captured_headers is not None
    assert captured_headers.get(DP_ABSOLUTE_DEADLINE) == epoch_us_deadline


async def test_absolute_deadline_out_of_range_not_forwarded(call, mockserver):
    @mockserver.handler('/test')
    async def mock(request):
        assert DP_ABSOLUTE_DEADLINE not in request.headers
        return mockserver.make_response('OK!')

    response = await call(headers={DP_ABSOLUTE_DEADLINE: str(2**64 - 1)})
    assert response.status == 200
    assert mock.times_called == 1


async def test_absolute_deadline_synthesized_when_only_duration_propagated(call, mockserver):
    captured_headers = None

    @mockserver.handler('/test')
    async def mock(request):
        nonlocal captured_headers
        captured_headers = dict(request.headers)
        return mockserver.make_response('OK!')

    response = await call(
        headers={DP_TIMEOUT_MS: '500'},
    )
    assert captured_headers is not None
    assert response.status == 200
    assert DP_ABSOLUTE_DEADLINE in captured_headers
