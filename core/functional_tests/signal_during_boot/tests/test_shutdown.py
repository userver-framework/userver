import signal

import pytest
from pytest_userver.utils import tskv


def _shutdown_test_config(config, _config_vars):
    manager = config['components_manager']
    # The startup task must yield before any of the shutdown tasks can finish.
    manager['task_processors']['main-task-processor']['worker_threads'] = 1
    manager['components']['logging']['loggers']['default']['level'] = 'info'


@pytest.mark.uservice_oneshot(config_hooks=[_shutdown_test_config])
async def test_shutdown_order_during_startup(booting_service, service_logfile_path):
    async with booting_service(shutdown_signal=signal.SIGTERM):
        shutdown_offset = service_logfile_path.stat().st_size

    # Scope exit sends SIGTERM and waits for the process to finish.
    with service_logfile_path.open() as logfile:
        logfile.seek(shutdown_offset)
        events = [tskv.parse_line(line)['lifecycle_event'] for line in logfile if '\tlifecycle_event=' in line]

    assert events == [
        'startup callback cancelled',
        'slow component stopped',
        'dependency stopped',
        'slow component destroyed',
        'dependency destroyed',
    ]
