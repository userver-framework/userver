#include "helpers.hpp"

#include <cstdint>
#include <optional>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#include <gmock/gmock.h>

#include <userver/storages/postgres/exceptions.hpp>
#include <userver/storages/postgres/transaction.hpp>
#include <userver/utest/utest.hpp>

#include <input/pg_mock.hpp>
#include <input/sql_queries.hpp>

namespace sqldto_tests {

using namespace input;
using namespace input::tests;
using namespace testing;

namespace {

using Color = SmokeColor;

SmokeProfile MakeProfile() {
    return SmokeProfile{
        .display_name = "Alice",
        .age = 30,
        .favourite = Color::kGreen,
        .contacts =
            std::vector<SmokeContact>{
                SmokeContact{
                    .kind = "email",
                    .value = "alice@example.com",
                    .is_primary = true,
                },
                SmokeContact{
                    .kind = "phone",
                    .value = "+1-111-111-1111",
                    .is_primary = false,
                },
            },
    };
}

class PgSmokeTest : public PgSmokeTestBase {};

}  // namespace

UTEST(MockPgClient, SharedExpectation) {
    // [SQLDTO mock transaction]
    StrictMock<MockPgClient> mock;
    EXPECT_CALL(mock, SelectItemCount(_)).Times(2).WillRepeatedly(Return(3));

    EXPECT_EQ(mock.SelectItemCount(pg::ClusterHostType::kMaster), 3);
    auto trx = mock.Begin(pg::Transaction::RW);
    EXPECT_EQ(trx.SelectItemCount(), 3);
    trx.Commit();

    ASSERT_EQ(mock.Transactions().size(), 1U);
    EXPECT_EQ(mock.Transactions().front().state, TransactionState::kCommitted);
    // [SQLDTO mock transaction]
}

UTEST(MockPgClient, HostMatchersOnlyMatchDirectCalls) {
    const auto host = pg::ClusterHostType::kMaster;
    const CallLocation direct{host};
    const CallLocation transactional{std::nullopt};

    EXPECT_THAT(direct, QueryOnHost(host));
    EXPECT_THAT(direct, Not(QueryOnHost(pg::ClusterHostType::kSlave)));
    EXPECT_THAT(direct, Not(InTransaction()));
    EXPECT_THAT(transactional, InTransaction());
    EXPECT_THAT(transactional, Not(QueryOnHost(host)));
}

UTEST(MockPgClient, RecordsTransactionsInBeginOrder) {
    StrictMock<MockPgClient> mock;
    const auto host = pg::ClusterHostType::kMaster;
    EXPECT_CALL(mock, SelectItemCount(QueryOnHost(host))).WillOnce(Return(1));
    EXPECT_CALL(mock, SelectItemCount(InTransaction())).WillOnce(Return(2));
    EXPECT_CALL(mock, UpdateItemColor(InTransaction(), Optional(42), Optional(Color::kBlue)));

    auto first = mock.Begin(host, pg::Transaction::RW);
    auto second = mock.Begin(pg::Transaction::RO);
    EXPECT_EQ(mock.SelectItemCount(host), 1);
    EXPECT_EQ(second.SelectItemCount(), 2);
    second.Rollback();
    first.UpdateItemColor(42, Color::kBlue);
    first.Commit();
    first.Rollback();

    const auto& transactions = mock.Transactions();
    ASSERT_EQ(transactions.size(), 2U);
    EXPECT_EQ(transactions.front().host_type, host);
    EXPECT_EQ(transactions.front().state, TransactionState::kCommitted);
    EXPECT_EQ(transactions.back().options, pg::Transaction::RO);
    EXPECT_EQ(transactions.back().state, TransactionState::kRolledBack);
    EXPECT_THROW(first.SelectItemCount(), pg::NotInTransaction);
    EXPECT_THROW(second.Commit(), pg::NotInTransaction);
}

UTEST(MockPgClient, RollbackOnScopeExitAfterMove) {
    StrictMock<MockPgClient> mock;
    {
        auto trx = mock.Begin({});
        auto moved = std::move(trx);
        trx.Rollback();
        EXPECT_THROW(moved.GetTransaction(), std::logic_error);
        EXPECT_THROW(trx.Commit(), pg::NotInTransaction);
        ASSERT_EQ(mock.Transactions().size(), 1U);
        EXPECT_EQ(mock.Transactions().front().state, TransactionState::kActive);
    }
    EXPECT_EQ(mock.Transactions().front().state, TransactionState::kRolledBack);
}

UTEST(MockPgClient, MoveAssignmentRollsBackReplacedTransaction) {
    StrictMock<MockPgClient> mock;
    EXPECT_CALL(mock, SelectItemCount(InTransaction())).WillOnce(Return(42));

    {
        auto first = mock.Begin({});
        auto second = mock.Begin({});
        first = std::move(second);

        ASSERT_EQ(mock.Transactions().size(), 2U);
        EXPECT_EQ(mock.Transactions().front().state, TransactionState::kRolledBack);
        EXPECT_THROW(second.SelectItemCount(), pg::NotInTransaction);
        EXPECT_EQ(first.SelectItemCount(), 42);
        first.Commit();
    }
    EXPECT_EQ(mock.Transactions().back().state, TransactionState::kCommitted);
}

UTEST_F(PgSmokeTest, InsertAndCount) {
    const auto host = pg::ClusterHostType::kMaster;

    client_->InsertItem(host, "first", Color::kRed, std::vector<std::string>{"a", "b"}, MakeProfile());
    client_->InsertItem(host, "second", Color::kGreen, std::nullopt, std::nullopt);
    client_->InsertItem(host, "third", Color::kBlue, std::vector<std::string>{"c"}, std::nullopt);

    const auto count = client_->SelectItemCount(host);
    ASSERT_TRUE(count.has_value());
    EXPECT_EQ(*count, 3);
}

UTEST_F(PgSmokeTest, BeginQueryAndTransaction) {
    EXPECT_EQ(client_->Begin_(pg::ClusterHostType::kMaster), 42);

    auto trx = client_->Begin({});
    EXPECT_EQ(trx.Begin_(), 42);
    trx.Commit();
}

UTEST_F(PgSmokeTest, TransactionCommit) {
    // [SQLDTO transaction]
    auto trx = client_->Begin(pg::Transaction::RW);

    const auto id = trx.InsertItem("item", Color::kRed, std::nullopt, std::nullopt);
    trx.UpdateItemColor(id, Color::kBlue);
    trx.Commit();
    // [SQLDTO transaction]

    const auto row = client_->SelectItemById(pg::ClusterHostType::kMaster, id);
    ASSERT_TRUE(row.has_value());
    EXPECT_EQ(row->color, Color::kBlue);
}

UTEST_F(PgSmokeTest, TransactionRollback) {
    const auto host = pg::ClusterHostType::kMaster;
    auto trx = client_->Begin(host, pg::Transaction::RW);

    const auto id = trx.InsertItem("item", Color::kRed, std::nullopt, std::nullopt);
    trx.GetTransaction().Execute(sql::kUpdateItemColor, id, Color::kGreen);
    const auto row = trx.SelectItemById(id);
    ASSERT_TRUE(row.has_value());
    EXPECT_EQ(row->color, Color::kGreen);

    trx.Rollback();
    EXPECT_FALSE(client_->SelectItemById(host, id).has_value());
}

UTEST_F(PgSmokeTest, TransactionScopeExitRollsBackAfterMove) {
    {
        auto trx = client_->Begin({});
        trx.InsertItem("item", Color::kRed, std::nullopt, std::nullopt);
        auto moved = std::move(trx);
        trx.Rollback();
        EXPECT_THROW(trx.GetTransaction(), pg::NotInTransaction);
        EXPECT_EQ(moved.SelectAllItems().size(), 1U);
    }
    EXPECT_TRUE(client_->SelectAllItems(pg::ClusterHostType::kMaster).empty());
}

UTEST_F(PgSmokeTest, MoveAssignmentSwitchesExecutors) {
    StrictMock<MockPgClient> mock;
    EXPECT_CALL(mock, SelectItemCount(InTransaction())).WillOnce(Return(42));

    auto trx = mock.Begin({});
    trx = client_->Begin({});
    ASSERT_EQ(mock.Transactions().size(), 1U);
    EXPECT_EQ(mock.Transactions().front().state, TransactionState::kRolledBack);

    trx.InsertItem("item", Color::kRed, std::nullopt, std::nullopt);
    trx = mock.Begin({});
    EXPECT_TRUE(client_->SelectAllItems(pg::ClusterHostType::kMaster).empty());
    EXPECT_EQ(trx.SelectItemCount(), 42);
    trx.Commit();
    EXPECT_EQ(mock.Transactions().back().state, TransactionState::kCommitted);
}

UTEST_F(PgSmokeTest, SelectAllAndArrays) {
    const auto host = pg::ClusterHostType::kMaster;

    client_->InsertItem(host, "first", Color::kRed, std::vector<std::string>{"tag1", "tag2"}, std::nullopt);
    client_->InsertItem(host, "second", Color::kGreen, std::nullopt, std::nullopt);

    const auto all = client_->SelectAllItems(host);
    ASSERT_EQ(all.size(), 2U);

    EXPECT_EQ(all[0].name.value_or(""), "first");
    EXPECT_EQ(all[0].color.value_or(Color{}), Color::kRed);

    const auto& tags = all[0].tags;
    ASSERT_TRUE(tags.has_value());
    ASSERT_EQ(tags->size(), 2U);
    EXPECT_EQ((*tags)[0], "tag1");
    EXPECT_EQ((*tags)[1], "tag2");

    EXPECT_EQ(all[1].name.value_or(""), "second");
    EXPECT_EQ(all[1].color.value_or(Color{}), Color::kGreen);
    EXPECT_FALSE(all[1].tags.has_value());
}

UTEST_F(PgSmokeTest, CompositeRoundTrip) {
    const auto host = pg::ClusterHostType::kMaster;

    const auto id = client_->InsertItem(host, "withprofile", Color::kBlue, std::nullopt, MakeProfile());
    ASSERT_TRUE(id.has_value());

    const auto row = client_->SelectItemById(host, id);
    ASSERT_TRUE(row.has_value());

    const auto& profile = row->profile;
    ASSERT_TRUE(profile.has_value());
    EXPECT_EQ(profile->display_name.value_or(""), "Alice");
    EXPECT_EQ(profile->age.value_or(0), 30);
    EXPECT_EQ(profile->favourite.value_or(Color{}), Color::kGreen);

    const auto& contacts = profile->contacts;
    ASSERT_TRUE(contacts.has_value());
    ASSERT_EQ(contacts->size(), 2U);
    EXPECT_EQ((*contacts)[0].kind.value_or(""), "email");
    EXPECT_EQ((*contacts)[0].value.value_or(""), "alice@example.com");
    EXPECT_EQ((*contacts)[0].is_primary.value_or(false), true);
    EXPECT_EQ((*contacts)[1].kind.value_or(""), "phone");
    EXPECT_EQ((*contacts)[1].is_primary.value_or(true), false);
}

UTEST_F(PgSmokeTest, SelectByIdMiss) {
    const auto host = pg::ClusterHostType::kMaster;

    const auto missing = client_->SelectItemById(host, std::int64_t{-1});
    EXPECT_FALSE(missing.has_value());
}

UTEST_F(PgSmokeTest, UpdateColor) {
    const auto host = pg::ClusterHostType::kMaster;

    const auto id = client_->InsertItem(host, "item", Color::kRed, std::nullopt, std::nullopt);
    ASSERT_TRUE(id.has_value());
    client_->UpdateItemColor(host, id, Color::kBlue);

    const auto row = client_->SelectItemById(host, id);
    ASSERT_TRUE(row.has_value());
    EXPECT_EQ(row->color.value_or(Color{}), Color::kBlue);
}

UTEST_F(PgSmokeTest, DeleteReturning) {
    const auto host = pg::ClusterHostType::kMaster;

    const auto id = client_->InsertItem(host, "doomed", Color::kRed, std::nullopt, std::nullopt);
    ASSERT_TRUE(id.has_value());

    const auto deleted = client_->DeleteItem(host, id);
    ASSERT_TRUE(deleted.has_value());
    EXPECT_EQ(deleted->id, id);
    EXPECT_EQ(deleted->name.value_or(""), "doomed");

    const auto again = client_->DeleteItem(host, id);
    EXPECT_FALSE(again.has_value());

    const auto count = client_->SelectItemCount(host);
    ASSERT_TRUE(count.has_value());
    EXPECT_EQ(*count, 0);
}

UTEST_F(PgSmokeTest, CountByColor) {
    const auto host = pg::ClusterHostType::kMaster;

    client_->InsertItem(host, "r1", Color::kRed, std::nullopt, std::nullopt);
    client_->InsertItem(host, "r2", Color::kRed, std::nullopt, std::nullopt);
    client_->InsertItem(host, "g1", Color::kGreen, std::nullopt, std::nullopt);

    const auto stats = client_->CountItemsByColor(host);
    ASSERT_EQ(stats.size(), 2U);

    EXPECT_EQ(stats[0].color.value_or(Color{}), Color::kRed);
    EXPECT_EQ(stats[0].amount.value_or(0), 2);
    EXPECT_EQ(stats[1].color.value_or(Color{}), Color::kGreen);
    EXPECT_EQ(stats[1].amount.value_or(0), 1);
}

}  // namespace sqldto_tests
