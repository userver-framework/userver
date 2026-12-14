import os
import signal

import pytest_userver.utils.sync as sync

TIMEOUT = 60


def stderr_handler(line: str):
    pass


async def test_boot_logs(booting_service, _service_logfile_path):
    async with booting_service(stderr_handler=stderr_handler) as daemon:
        os.remove(_service_logfile_path)
        assert not os.path.exists(_service_logfile_path)

        daemon.process.send_signal(signal.SIGUSR1)

        async def check_ready():
            if not os.path.exists(_service_logfile_path):
                raise sync.NotReady()

        await sync.wait_until(check_ready)
