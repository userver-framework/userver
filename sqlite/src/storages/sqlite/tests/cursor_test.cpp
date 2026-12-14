#include <userver/utest/utest.hpp>

#include <gtest/gtest.h>

#include <userver/utest/assert_macros.hpp>
#include <userver/utils/uuid4.hpp>

#include <storages/sqlite/tests/utils_test.hpp>

USERVER_NAMESPACE_BEGIN

namespace storages::sqlite::tests {

namespace {

class SQLiteCursorTest : public SQLiteCompositeFixture<SQLiteInMemoryConnection> {
    void PreInitialize(const ClientPtr& client) final {
        UEXPECT_NO_THROW(
            client->Execute(OperationType::kReadWrite, "CREATE TABLE test (id INTEGER PRIMARY KEY, value TEXT)")
        );
    }

    void CleanUp(const ClientPtr& client) final {
        UEXPECT_NO_THROW(client->Execute(OperationType::kReadWrite, "DROP TABLE test"));
    }
};

}  // namespace

UTEST_F(SQLiteCursorTest, Works) {
    ClientPtr client;
    UEXPECT_NO_THROW(client = CreateClient()) << "Connect to in-memory database";

    constexpr std::size_t rows_count = 20;
    std::vector<Row> rows_to_insert;
    rows_to_insert.reserve(rows_count);

    for (std::size_t i = 0; i < rows_count; ++i) {
        rows_to_insert.push_back({static_cast<std::int32_t>(i), utils::generators::GenerateUuid()});
        client->ExecuteDecompose(OperationType::kReadWrite, "INSERT INTO test VALUES (?, ?)", rows_to_insert.back());
    }

    std::vector<Row> cursor_rows;
    cursor_rows.reserve(rows_count);

    client->GetCursor<Row>(OperationType::kReadOnly, 7, "SELECT * FROM test").ForEach([&cursor_rows](Row&& row) {
        cursor_rows.push_back(std::move(row));
    });
    EXPECT_EQ(cursor_rows, rows_to_insert);

    const auto db_rows = client->Execute(OperationType::kReadOnly, "SELECT * FROM test").AsVector<Row>();
    EXPECT_EQ(cursor_rows, db_rows);
}

UTEST_F(SQLiteCursorTest, ReadsUncommittedRowsFromTransactionAndSavepoint) {
    auto client = CreateClient();
    auto transaction = client->Begin(OperationType::kReadWrite, {});
    transaction.Execute("INSERT INTO test VALUES (1, 'first')").AsExecutionResult();

    std::vector<Row> rows;
    const auto collect = [&rows](Row&& row) { rows.push_back(std::move(row)); };
    transaction.GetCursor<Row>(1, "SELECT id, value FROM test WHERE id = ?", 1).ForEach(collect);

    auto savepoint = transaction.Save("cursor_test");
    savepoint.Execute("INSERT INTO test VALUES (2, 'second')").AsExecutionResult();
    savepoint.GetCursor<Row>(1, "SELECT id, value FROM test WHERE id = ?", 2).ForEach(collect);

    const std::vector<Row> expected{{1, "first"}, {2, "second"}};
    EXPECT_EQ(rows, expected);
    savepoint.Release();
    transaction.Commit();
}

}  // namespace storages::sqlite::tests

USERVER_NAMESPACE_END
