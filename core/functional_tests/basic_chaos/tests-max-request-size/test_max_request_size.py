import gzip

import pytest


async def test_request_size_success(service_client):
    response = await service_client.get('/ping')
    assert response.status == 200


async def test_request_size_fail(service_client):
    response = await service_client.get('/ping', params={'arg': 'x' * 1000})
    assert response.status == 413
    assert response.text == 'too large request'


async def test_compressed_body_size_success(service_client):
    data = gzip.compress(b'x' * 1000)
    assert len(data) < 200
    response = await service_client.post('/ping', data=data, headers={'Content-Encoding': 'gzip'})
    assert response.status == 200


async def test_compressed_body_size_fail(service_client):
    data = gzip.compress(b'x' * 1001)
    assert len(data) < 200
    response = await service_client.post('/ping', data=data, headers={'Content-Encoding': 'gzip'})
    assert response.status == 413


# Generated with ZSTD_compressStream2 on repeated 'x' without a pledged content
# size, using ZSTD_c_windowLog 23 or 24. The Python zstd bindings differ by build.
# The handler allows 1000 bytes of output independently of the 8 MiB HTTP window.
@pytest.mark.parametrize(
    ('frame', 'expected_status'),
    [
        pytest.param('28b52ffd00684d00001078780100e32b8005', 200, id='8MiB-window-1000-bytes'),
        pytest.param('28b52ffd00704d00001078780100e32b8005', 400, id='16MiB-window-1000-bytes'),
        pytest.param('28b52ffd00684d00001078780100e42b8005', 413, id='8MiB-window-1001-bytes'),
    ],
)
async def test_zstd_stream_limits(service_client, frame, expected_status):
    response = await service_client.post('/ping', data=bytes.fromhex(frame), headers={'Content-Encoding': 'zstd'})
    assert response.status == expected_status
