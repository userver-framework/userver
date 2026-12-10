import asyncio
import contextlib

import pytest

pytest_plugins = ['pytest_userver.plugins.core']


@pytest.fixture
def booting_service(
    service_binary,
    service_config_path_temp,
    service_env,
    create_daemon_scope,
    ensure_daemon_started,
    testpoint,
):
    component_loading = asyncio.Event()

    @testpoint('slow-component-loading')
    def on_component_loading(_data):
        component_loading.set()

    async def during_startup(*, session, process):
        return component_loading.is_set()

    @contextlib.asynccontextmanager
    async def start(**kwargs):
        async with create_daemon_scope(
            args=[str(service_binary), '--config', str(service_config_path_temp)],
            env=service_env,
            health_check=during_startup,
            **kwargs,
        ) as scope:
            yield await ensure_daemon_started(scope)

    return start
