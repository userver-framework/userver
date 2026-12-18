import asyncio
import ssl

import aiohttp


async def test_monitor_listener_https(service_client, monitor_tls_port, ssl_context):
    connector = aiohttp.TCPConnector(ssl=ssl_context)
    async with aiohttp.ClientSession(connector=connector) as session:
        response = await session.get(f'https://localhost:{monitor_tls_port}/service/monitor?format=json')
        assert response.status == 200


async def test_monitor_listener_plain_port(service_client, monitor_port):
    async with aiohttp.ClientSession() as session:
        response = await session.get(f'http://localhost:{monitor_port}/service/monitor?format=json')
        assert response.status == 200


async def test_monitor_listener_alpn_uses_monitor_http_version(
    service_client,
    service_port,
    monitor_tls_port,
    service_source_dir,
):
    ssl_context = ssl.create_default_context()
    ssl_context.load_verify_locations(str(service_source_dir / 'cert.crt'))
    ssl_context.set_alpn_protocols(['h2', 'http/1.1'])

    async def negotiated_alpn(port):
        _, writer = await asyncio.open_connection('localhost', port, ssl=ssl_context)
        try:
            return writer.get_extra_info('ssl_object').selected_alpn_protocol()
        finally:
            writer.close()
            await writer.wait_closed()

    assert await negotiated_alpn(monitor_tls_port) == 'h2'
    assert await negotiated_alpn(service_port) == 'http/1.1'
