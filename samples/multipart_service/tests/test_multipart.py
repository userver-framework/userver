# /// [Functional test]
import json
import zlib

import aiohttp
import pytest


@pytest.mark.parametrize('compression', [None, 'gzip'], ids=['identity', 'gzip'])
async def test_ok(service_client, load_binary, compression):
    form_data = aiohttp.FormData()

    # Uploading file
    image = load_binary('logo_in_circle.png')
    form_data.add_field('profileImage', image, filename='logo_in_circle.png')

    # Adding JSON payload
    address = {'street': '3, Garden St', 'city': 'Hillsbery, UT'}
    form_data.add_field(
        'address',
        json.dumps(address),
        content_type='application/json',
    )

    # Making a request and checking the result
    response = await service_client.post('/v1/multipart', data=form_data, compress=compression)
    assert response.status == 200
    assert 'application/json' in response.headers['Content-Type']
    assert response.text == f'city={address["city"]} image_size={len(image)}'
    # /// [Functional test]


async def test_bad_content_type(service_client):
    response = await service_client.post('/v1/multipart', data='{}')
    assert response.status == 400
    assert response.content == b"Expected 'multipart/form-data' content type"


async def test_malformed_multipart_after_decompression(service_client):
    response = await service_client.post(
        '/v1/multipart',
        headers={'Content-Type': 'multipart/form-data; boundary=example'},
        data=b'missing multipart boundary',
        compress='gzip',
    )
    assert response.status == 400
    assert response.content == b'Expecting PNG image format'


def _make_gzip_with_stored_blocks(blocks):
    # TPS-87947: a gzip stream made of uncompressed (stored) deflate blocks
    # keeps its payload visible verbatim in the compressed body.
    gzip_header = b'\x1f\x8b\x08\x00\x00\x00\x00\x00\x00\x03'
    payload = b''.join(blocks)

    def make_stored_block(data, is_final):
        assert len(data) <= 0xFFFF
        return bytes([is_final]) + len(data).to_bytes(2, 'little') + (len(data) ^ 0xFFFF).to_bytes(2, 'little') + data

    deflate_blocks = b''.join(
        make_stored_block(block, is_final=(index == len(blocks) - 1)) for index, block in enumerate(blocks)
    )
    gzip_trailer = (zlib.crc32(payload) & 0xFFFFFFFF).to_bytes(4, 'little')
    gzip_trailer += (len(payload) & 0xFFFFFFFF).to_bytes(4, 'little')
    return gzip_header + deflate_blocks + gzip_trailer


async def test_gzip_multipart_body_is_parsed_after_decompression(service_client, load_binary):
    # TPS-87947: the compressed body itself is a valid multipart form. Parsing
    # it before decompression leaves form_data_args pointing into the freed
    # compressed body.
    boundary = 'B1337'
    image = load_binary('logo_in_circle.png')
    address = json.dumps({'street': '3, Garden St', 'city': 'Hillsbery, UT'}).encode()
    form_head = (
        (
            f'\r\n--{boundary}\r\n'
            'Content-Disposition: form-data; name="profileImage"; filename="logo_in_circle.png"\r\n'
            'Content-Type: image/png\r\n\r\n'
        ).encode()
        + image
        + (
            f'\r\n--{boundary}\r\n'
            'Content-Disposition: form-data; name="address"\r\n'
            'Content-Type: application/json\r\n\r\n'
        ).encode()
    )
    form_tail = (
        f'\r\n--{boundary}\r\nContent-Disposition: form-data; name="count"\r\n\r\n123\r\n--{boundary}--\r\n'
    ).encode()

    # Split the JSON between two stored deflate blocks. A parser that reads the
    # compressed body sees the binary block header inside the value and fails
    # to parse it, while a parser that reads the decompressed body succeeds.
    split = len(address) // 2
    gzip_body = _make_gzip_with_stored_blocks([form_head + address[:split], address[split:] + form_tail])

    response = await service_client.post(
        '/v1/multipart',
        headers={
            'Content-Type': f'multipart/form-data; boundary={boundary}',
            'Content-Encoding': 'gzip',
        },
        data=gzip_body,
    )
    assert response.status == 200
    assert response.text == f'city=Hillsbery, UT image_size={len(image)}'


def _use_minimal_pipeline(config_yaml, _config_vars):
    server = config_yaml['components_manager']['components']['server']
    server['middleware-pipeline-builder'] = 'minimal-server-middleware-pipeline-builder'


@pytest.mark.uservice_oneshot(config_hooks=[_use_minimal_pipeline])
async def test_gzip_multipart_without_decompression_middleware(service_client):
    form_data = aiohttp.FormData()
    form_data.add_field('address', '{}', content_type='application/json')
    response = await service_client.post('/v1/multipart', data=form_data, compress='gzip')
    assert response.status == 415


MULTIPART_CONTENT_TYPE = 'multipart/form-data; boundary=zzz'
PNG_MAGIC_BYTES = b'\x89PNG\r\n\x1a\n'


async def test_malformed_body_is_rejected_by_the_handler(service_client):
    response = await service_client.post(
        '/v1/multipart',
        data=b'this is not a multipart/form-data body',
        headers={'Content-Type': MULTIPART_CONTENT_TYPE},
    )

    assert response.status == 400
    assert response.content == b'Expecting PNG image format'


async def test_partially_parsed_body_exposes_no_args(service_client):
    # The parser fills in 'profileImage' from the first part and only then fails
    # on the truncated second one, so this pins that a partially parsed form is
    # never handed to the handler.
    body = (
        b'--zzz\r\n'
        b'Content-Disposition: form-data; name="profileImage"; filename="x.png"\r\n'
        b'\r\n' + PNG_MAGIC_BYTES + b'\r\n'
        b'--zzz\r\n'
        b'Content-Disposition: form-data; name="address"\r\n'
    )

    response = await service_client.post(
        '/v1/multipart',
        data=body,
        headers={'Content-Type': MULTIPART_CONTENT_TYPE},
    )

    assert response.status == 400
    assert response.content == b'Expecting PNG image format'
