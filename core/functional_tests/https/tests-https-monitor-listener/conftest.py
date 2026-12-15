import ssl

import aiohttp
import pytest
import pytest_userver.config

pytest_plugins = ['pytest_userver.plugins.core']


@pytest.fixture(scope='session')
def monitor_tls_port(get_free_port):
    return get_free_port()


@pytest.fixture(scope='session')
@pytest_userver.config.patch
def userver_config_monitor_tls(service_source_dir, monitor_port, monitor_tls_port):
    def patch_config(config_yaml, config_vars) -> None:
        components = config_yaml['components_manager']['components']
        tls = {
            'cert': str(service_source_dir / 'cert.crt'),
            'private-key': str(service_source_dir / 'private_key.key'),
            'private-key-passphrase-name': 'tls',
        }

        server = components['server']
        server['listener']['tls'] = tls

        # A plain and a TLS port on the monitor listener. HTTP/2 there (the main
        # listener stays HTTP/1.1) shows that the monitor ports advertise the
        # monitor listener's own version via ALPN.
        monitor = server['listener-monitor']
        monitor.pop('port', None)
        monitor['connection'] = {'http-version': '2'}
        monitor['ports'] = [
            {'port': monitor_port},
            {'port': monitor_tls_port, 'tls': tls},
        ]

        components['default-secdist-provider']['config'] = str(
            service_source_dir / 'secdist.json',
        )

    return patch_config


@pytest.fixture(scope='session')
def ssl_context(service_source_dir):
    context = ssl.create_default_context()
    context.load_verify_locations(str(service_source_dir / 'cert.crt'))
    return context


@pytest.fixture(scope='session')
def service_baseurl(service_port) -> str:
    return f'https://localhost:{service_port}/'


@pytest.fixture(scope='session')
def service_client_session_factory(ssl_context):
    def make_session(**kwargs):
        kwargs['connector'] = aiohttp.TCPConnector(ssl=ssl_context)
        return aiohttp.ClientSession(**kwargs)

    return make_session
