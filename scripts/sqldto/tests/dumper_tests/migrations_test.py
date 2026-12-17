import pathlib

from sqldto.dumper.postgres import catalog_analyzer
from sqldto.dumper.postgres import runner
from sqldto.shared.loaders import migrations


def test_nontransactional_indexes_preserve_next_transaction(tmp_path: pathlib.Path) -> None:
    (tmp_path / 'V001__items.sql').write_text('CREATE TABLE items (id INT, name TEXT);')
    (tmp_path / 'V002__NONTRANSACTIONAL_indexes.sql').write_text("""
        CREATE INDEX CONCURRENTLY items_id_idx ON items (id);
        CREATE INDEX CONCURRENTLY items_name_idx ON items (name);
    """)
    (tmp_path / 'V003__drop_index.sql').write_text('DROP INDEX items_name_idx;')

    with runner.create_pg_runner() as pg, pg.connection() as connection, connection.cursor() as cursor:
        catalog_analyzer.PgCatalogAnalyzer().apply_migrations(cursor, migrations.load(tmp_path))

        indexes = "SELECT indexname FROM pg_indexes WHERE tablename = 'items' ORDER BY indexname"
        cursor.execute(indexes)
        assert cursor.fetchall() == [('items_id_idx',)]
        connection.rollback()
        cursor.execute(indexes)
        assert cursor.fetchall() == [('items_id_idx',), ('items_name_idx',)]
