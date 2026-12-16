import contextlib
from types import SimpleNamespace
from unittest.mock import Mock

import pytest
from pytest_userver.plugins.ydb import client
from pytest_userver.plugins.ydb import ydbsupport
from ydb.scheme import SchemeEntry
from ydb.scheme import SchemeEntryType


def test_cleanup_propagates_errors():
    client = Mock()
    client.execute.side_effect = RuntimeError('Failed to clear records')

    @contextlib.contextmanager
    def client_pool():
        yield client

    request = SimpleNamespace(node=SimpleNamespace(iter_markers=lambda name: []))
    with pytest.raises(RuntimeError, match='Failed to clear records'):
        ydbsupport._ydb_init.__wrapped__(
            request=request,
            _ydb_client=client,
            _ydb_state=None,
            ydb_service_settings=None,
            _ydb_prepare=None,
            _ydb_tables=('records',),
            _ydb_client_pool=client_pool,
            load=None,
        )
    client.execute.assert_called_once_with('DELETE FROM `records`')


def test_fetch_row_table_names(monkeypatch):
    def entry(name, entry_type):
        return SchemeEntry(name, '', entry_type, [], [], 0)

    directories = {
        '/local': [
            entry('records', SchemeEntryType.TABLE),
            entry('nested', SchemeEntryType.DIRECTORY),
            entry('.sys', SchemeEntryType.DIRECTORY),
            entry('goose_db_version', SchemeEntryType.TABLE),
            entry('events', SchemeEntryType.TOPIC),
            entry('analytics', SchemeEntryType.COLUMN_TABLE),
        ],
        '/local/nested': [entry('records', SchemeEntryType.TABLE)],
    }

    def list_directory(path):
        return SimpleNamespace(children=directories[path])

    primary_driver = Mock()
    discovery_driver = Mock()
    discovery_driver.scheme_client.list_directory.side_effect = list_directory

    init_driver = Mock(side_effect=[primary_driver, discovery_driver])
    monkeypatch.setattr(client.YdbClient, '_init_driver', init_driver)

    ydb_client = client.YdbClient('localhost:2135', '/local/tenant')
    assert set(ydbsupport._ydb_fetch_table_names(ydb_client)) == {'records', 'nested/records'}

    assert [request.args for request in init_driver.call_args_list] == [
        ('localhost:2135', '/local/tenant'),
        ('localhost:2135', '/local'),
    ]
    discovery_driver.stop.assert_called_once_with()


def test_driver_stops_when_discovery_fails(monkeypatch):
    driver = Mock()
    driver.wait.side_effect = TimeoutError('YDB discovery timed out')
    monkeypatch.setattr(client.ydb_native_client, 'Driver', lambda _config: driver)

    with pytest.raises(TimeoutError, match='YDB discovery timed out'):
        client.YdbClient('localhost:2135', '/local')

    driver.stop.assert_called_once_with()
