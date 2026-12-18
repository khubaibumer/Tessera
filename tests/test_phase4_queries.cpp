// SPDX-License-Identifier: GPL-3.0-only OR LicenseRef-Tessera-Commercial

#include <gtest/gtest.h>

#include "tessera/dialect/postgres_dialect.hpp"
#include "tessera/driver/mock_driver.hpp"
#include "tessera/orm/database.hpp"
#include "tessera/orm/table.hpp"
#include "tessera/query/union_all_builder.hpp"

#include <algorithm>
#include <cstdint>
#include <optional>
#include <stdexcept>
#include <string>
#include <variant>
#include <vector>

namespace
{
    enum class Status
    {
        Open,
        Closed,
        Pending
    };

    struct Customer
    {
        int64_t id{};
        std::string name;
        std::string region;
        int32_t tier{};
        std::optional<std::string> note;
    };

    struct Order
    {
        int64_t id{};
        int64_t customerId{};
        double amount{};
        double discount{};
        Status status{Status::Open};
    };

    struct RegionStatsDTO
    {
        std::string region;
        int64_t totalCount{};
        int64_t sumTier{};
        double avgTier{};
        int32_t minTier{};
        int32_t maxTier{};
    };

    struct CustomerOrderDTO
    {
        std::string customerName;
        std::optional<double> amount;
        std::optional<Status> status;
    };

    // Heterogeneous event tables for UnionAll
    struct AlarmRow
    {
        int64_t seq{};
        int32_t severity{};
        Status state{Status::Open};
    };

    struct AuditRow
    {
        int64_t seq{};
        std::string actor;
        std::string action;
        std::optional<std::string> detail;
    };

    struct HeartbeatRow
    {
        int64_t seq{};
        int64_t uptimeMs{};
    };

    struct AlarmDTO
    {
        int64_t seq{};
        int32_t severity{};
        Status state{Status::Open};
    };

    struct AuditDTO
    {
        int64_t seq{};
        std::string actor;
        std::optional<std::string> detail;
    };

    struct HeartbeatDTO
    {
        int64_t seq{};
        int64_t uptimeMs{};
    };
} // namespace

TESSERA_ENUM_MAP(Status,
                 {Status::Open, "Open"},
                 {Status::Closed, "Closed"},
                 {Status::Pending, "Pending"})

TESSERA_TABLE(Customer, "customers",
              TESSERA_FIELD(&Customer::id, tessera::PRIMARY_KEY, tessera::AUTOINCREMENT),
              TESSERA_FIELD(&Customer::name, tessera::NOT_NULL),
              TESSERA_FIELD(&Customer::region, tessera::NOT_NULL),
              TESSERA_FIELD(&Customer::tier, tessera::NOT_NULL),
              TESSERA_FIELD(&Customer::note))

TESSERA_TABLE(Order, "orders",
              TESSERA_FIELD(&Order::id, tessera::PRIMARY_KEY, tessera::AUTOINCREMENT),
              TESSERA_FIELD(&Order::customerId, "customer_id", tessera::NOT_NULL),
              TESSERA_FIELD(&Order::amount, tessera::NOT_NULL),
              TESSERA_FIELD(&Order::discount, tessera::NOT_NULL),
              TESSERA_FIELD(&Order::status, tessera::NOT_NULL, tessera::EnumTextCodec{}))

TESSERA_TABLE(RegionStatsDTO, "region_stats_dto",
              TESSERA_FIELD(&RegionStatsDTO::region),
              TESSERA_FIELD(&RegionStatsDTO::totalCount),
              TESSERA_FIELD(&RegionStatsDTO::sumTier),
              TESSERA_FIELD(&RegionStatsDTO::avgTier),
              TESSERA_FIELD(&RegionStatsDTO::minTier),
              TESSERA_FIELD(&RegionStatsDTO::maxTier))

TESSERA_TABLE(CustomerOrderDTO, "customer_order_dto",
              TESSERA_FIELD(&CustomerOrderDTO::customerName),
              TESSERA_FIELD(&CustomerOrderDTO::amount),
              TESSERA_FIELD(&CustomerOrderDTO::status))

TESSERA_TABLE(AlarmRow, "alarms",
              TESSERA_FIELD(&AlarmRow::seq, tessera::PRIMARY_KEY),
              TESSERA_FIELD(&AlarmRow::severity, tessera::NOT_NULL),
              TESSERA_FIELD(&AlarmRow::state, tessera::NOT_NULL, tessera::EnumTextCodec{}))

TESSERA_TABLE(AuditRow, "audits",
              TESSERA_FIELD(&AuditRow::seq, tessera::PRIMARY_KEY),
              TESSERA_FIELD(&AuditRow::actor, tessera::NOT_NULL),
              TESSERA_FIELD(&AuditRow::action, tessera::NOT_NULL),
              TESSERA_FIELD(&AuditRow::detail))

TESSERA_TABLE(HeartbeatRow, "heartbeats",
              TESSERA_FIELD(&HeartbeatRow::seq, tessera::PRIMARY_KEY),
              TESSERA_FIELD(&HeartbeatRow::uptimeMs, tessera::NOT_NULL))

TESSERA_TABLE(AlarmDTO, "alarm_dto",
              TESSERA_FIELD(&AlarmDTO::seq),
              TESSERA_FIELD(&AlarmDTO::severity),
              TESSERA_FIELD(&AlarmDTO::state))

TESSERA_TABLE(AuditDTO, "audit_dto",
              TESSERA_FIELD(&AuditDTO::seq),
              TESSERA_FIELD(&AuditDTO::actor),
              TESSERA_FIELD(&AuditDTO::detail))

TESSERA_TABLE(HeartbeatDTO, "heartbeat_dto",
              TESSERA_FIELD(&HeartbeatDTO::seq),
              TESSERA_FIELD(&HeartbeatDTO::uptimeMs))

// =============================================================================
// Phase 4 Tests
// =============================================================================

TEST(Phase4QueriesTest, ExpressionsOrderingPagingAggregatesAndProjections)
{
    tessera::Database db(":memory:");
    db.Initialize<Customer>();
    auto customers = db.Table<Customer>();

    // Empty-table aggregates return nullopt
    EXPECT_FALSE(customers.Sum(&Customer::tier).has_value());
    EXPECT_FALSE(customers.Avg(&Customer::tier).has_value());
    EXPECT_FALSE(customers.Min(&Customer::tier).has_value());
    EXPECT_FALSE(customers.Max(&Customer::tier).has_value());

    customers.Write(std::vector<Customer>{
        {0, "Alice", "EU", 1, "vip"},
        {0, "Bob", "EU", 3, std::nullopt},
        {0, "Carol", "US", 2, "beta"},
        {0, "Dave", "US", 4, std::nullopt},
        {0, "Eve", "APAC", 2, "vip"},
    });

    // Complex boolean AST: &&, ||, !, Between, Like, IsNull, In, NotIn
    using tessera::Col;
    const auto filtered = customers
                              .Where((Col(&Customer::tier).Between(2, 4) && Col(&Customer::region).In({"EU", "US"})) &&
                                     !Col(&Customer::name).Like("D%"))
                              .OrderBy(&Customer::tier, tessera::SortOrder::Descending)
                              .All();
    ASSERT_EQ(filtered.size(), 2U);
    EXPECT_EQ(filtered[0].name, "Bob");
    EXPECT_EQ(filtered[1].name, "Carol");

    // Empty IN -> 0 rows; empty NOT IN -> all rows
    EXPECT_TRUE(customers.Where(Col(&Customer::region).In(std::vector<std::string>{})).All().empty());
    EXPECT_EQ(customers.Where(Col(&Customer::region).NotIn(std::vector<std::string>{})).Count(), 5);

    // IsNull / IsNotNull
    EXPECT_EQ(customers.Where(Col(&Customer::note).IsNull()).Count(), 2);
    EXPECT_EQ(customers.Where(Col(&Customer::note).IsNotNull()).Count(), 3);

    // Offset without Limit
    const auto skipped = customers.OrderBy(&Customer::name).Offset(3).All();
    ASSERT_EQ(skipped.size(), 2U);
    EXPECT_EQ(skipped[0].name, "Dave");
    EXPECT_EQ(skipped[1].name, "Eve");

    // Aggregates
    EXPECT_EQ(customers.Count(&Customer::note), 3);
    EXPECT_EQ(customers.CountDistinct(&Customer::region), 3);
    EXPECT_EQ(customers.Sum(&Customer::tier), 12);
    EXPECT_DOUBLE_EQ(customers.Avg(&Customer::tier).value(), 2.4);
    EXPECT_EQ(customers.Min(&Customer::tier), 1);
    EXPECT_EQ(customers.Max(&Customer::tier), 4);

    // GroupBy + Aggregate DTO projection
    const auto stats = customers
                           .Where(Col(&Customer::region).In({"EU", "US"}))
                           .GroupBy(&Customer::region)
                           .OrderBy(&Customer::region)
                           .Select(&Customer::region,
                                   tessera::AggCount(),
                                   tessera::AggSum(&Customer::tier),
                                   tessera::AggAvg(&Customer::tier),
                                   tessera::AggMin(&Customer::tier),
                                   tessera::AggMax(&Customer::tier))
                           .As<RegionStatsDTO>();
    ASSERT_EQ(stats.size(), 2U);
    EXPECT_EQ(stats[0].region, "EU");
    EXPECT_EQ(stats[0].totalCount, 2);
    EXPECT_EQ(stats[0].sumTier, 4);
    EXPECT_DOUBLE_EQ(stats[0].avgTier, 2.0);
    EXPECT_EQ(stats[0].minTier, 1);
    EXPECT_EQ(stats[0].maxTier, 3);

    EXPECT_EQ(stats[1].region, "US");
    EXPECT_EQ(stats[1].sumTier, 6);

    // Scalar projection
    const auto names = customers.Where(Col(&Customer::region) == "US")
                           .OrderBy(&Customer::name)
                           .Select(&Customer::name)
                           .As<std::string>();
    ASSERT_EQ(names.size(), 2U);
    EXPECT_EQ(names[0], "Carol");
    EXPECT_EQ(names[1], "Dave");

    // Filtered Update & Delete
    const int64_t updated = customers.Where(Col(&Customer::region) == "EU")
                                .Update(tessera::Set(&Customer::tier, 5), tessera::Set(&Customer::note, "upgraded"));
    EXPECT_EQ(updated, 2);
    EXPECT_EQ(customers.Where(Col(&Customer::tier) == 5).Count(), 2);

    const int64_t deleted = customers.Where(Col(&Customer::region) == "APAC").Delete();
    EXPECT_EQ(deleted, 1);
    EXPECT_EQ(customers.Count(), 4);
}

TEST(Phase4QueriesTest, CodecQueryGuardsColumnComparisonsAndWhereInTemp)
{
    tessera::Database db(":memory:");
    db.Initialize<Order>();
    auto orders = db.Table<Order>();

    orders.Write(std::vector<Order>{
        {0, 1, 100.0, 10.0, Status::Open},
        {0, 1, 50.0, 60.0, Status::Pending},
        {0, 2, 200.0, 0.0, Status::Closed},
    });

    using tessera::Col;

    // Equality, IN, scalar projection, and COUNT work on codec fields
    EXPECT_EQ(orders.Where(Col(&Order::status) == Status::Open).Count(), 1);
    EXPECT_EQ(orders.Where(Col(&Order::status).In({Status::Open, Status::Closed})).Count(), 2);
    EXPECT_EQ(orders.Count(&Order::status), 3);

    const auto statuses = orders.Where(Col(&Order::customerId) == int64_t{1})
                              .OrderBy(&Order::id)
                              .Select(&Order::status)
                              .As<Status>();
    ASSERT_EQ(statuses.size(), 2U);
    EXPECT_EQ(statuses[0], Status::Open);
    EXPECT_EQ(statuses[1], Status::Pending);

    // Column-to-column comparison on non-codec columns
    const auto discounted = orders.Where(Col(&Order::discount) > Col(&Order::amount)).All();
    ASSERT_EQ(discounted.size(), 1U);
    EXPECT_DOUBLE_EQ(discounted[0].discount, 60.0);

    // Conservative codec query restrictions throw std::invalid_argument before SQL execution
    EXPECT_THROW((void)orders.Where(Col(&Order::status) < Status::Closed).All(), std::invalid_argument);
    EXPECT_THROW((void)orders.Where(Col(&Order::status).Between(Status::Open, Status::Closed)).All(),
                 std::invalid_argument);
    EXPECT_THROW((void)orders.Where(Col(&Order::status).Like("O%")).All(), std::invalid_argument);
    EXPECT_THROW((void)orders.OrderBy(&Order::status), std::invalid_argument);
    EXPECT_THROW((void)orders.Min(&Order::status), std::invalid_argument);
    EXPECT_THROW((void)orders.Where(Col(&Order::status) == Col(&Order::status)).All(), std::invalid_argument);
    EXPECT_THROW((void)db.Join(&Order::status, &AlarmRow::state), std::invalid_argument);

    // WhereInTemp with large key list (> 1000 keys) + duplicates + codec column
    db.Initialize<HeartbeatRow>();
    auto beats = db.Table<HeartbeatRow>();
    db.MakeTransaction([&]
    {
        for (int64_t i = 1; i <= 1500; ++i)
        {
            beats.Stage(HeartbeatRow{i, i * 10});
        }
    });

    std::vector<int64_t> lookupKeys;
    lookupKeys.reserve(1200);
    for (int64_t i = 1; i <= 1100; ++i)
    {
        lookupKeys.push_back(i);
    }
    lookupKeys.push_back(1); // duplicate ignored cleanly
    lookupKeys.push_back(99999);

    const auto matched = beats.WhereInTemp(Col(&HeartbeatRow::seq), lookupKeys);
    EXPECT_EQ(matched.size(), 1100U);

    // WhereInTemp also encodes codec values properly
    const auto openOrders = orders.WhereInTemp(Col(&Order::status), std::vector<Status>{Status::Open, Status::Closed});
    EXPECT_EQ(openOrders.size(), 2U);
}

TEST(Phase4QueriesTest, InnerAndLeftJoinsWithWhereOrderAndCodecs)
{
    tessera::Database db(":memory:");
    db.Initialize<Customer>();
    db.Initialize<Order>();

    auto customers = db.Table<Customer>();
    auto orders = db.Table<Order>();

    Customer c1{0, "Alice", "EU", 1, std::nullopt};
    Customer c2{0, "Bob", "US", 2, std::nullopt};
    Customer c3{0, "Carol", "EU", 3, std::nullopt};
    customers.Write(c1);
    customers.Write(c2);
    customers.Write(c3); // has no orders

    orders.Write(Order{0, c1.id, 120.0, 0.0, Status::Open});
    orders.Write(Order{0, c1.id, 80.0, 0.0, Status::Closed});
    orders.Write(Order{0, c2.id, 50.0, 0.0, Status::Pending});

    using tessera::Col;

    // INNER JOIN with WHERE across both tables + ORDER BY + codec projection
    const auto inner = db.Join(&Customer::id, &Order::customerId)
                           .Where(Col(&Customer::region) == "EU" && Col(&Order::amount) >= 100.0)
                           .OrderBy(&Order::amount, tessera::SortOrder::Descending)
                           .Select(&Customer::name, &Order::amount, &Order::status)
                           .As<CustomerOrderDTO>();
    ASSERT_EQ(inner.size(), 1U);
    EXPECT_EQ(inner[0].customerName, "Alice");
    EXPECT_EQ(inner[0].amount, 120.0);
    EXPECT_EQ(inner[0].status, Status::Open);

    // LEFT JOIN keeps Carol with std::nullopt for right-side columns
    const auto left = db.LeftJoin(&Customer::id, &Order::customerId)
                          .Where(Col(&Customer::region) == "EU")
                          .OrderBy(&Customer::name)
                          .OrderBy(&Order::id)
                          .Select(&Customer::name, &Order::amount, &Order::status)
                          .As<CustomerOrderDTO>();
    ASSERT_EQ(left.size(), 3U);
    EXPECT_EQ(left[0].customerName, "Alice");
    EXPECT_EQ(left[0].status, Status::Open);
    EXPECT_EQ(left[1].customerName, "Alice");
    EXPECT_EQ(left[1].status, Status::Closed);
    EXPECT_EQ(left[2].customerName, "Carol");
    EXPECT_FALSE(left[2].amount.has_value());
    EXPECT_FALSE(left[2].status.has_value());
}

TEST(Phase4QueriesTest, HeterogeneousUnionAllWithGlobalOrderAndPagination)
{
    tessera::Database db(":memory:");
    db.Initialize<AlarmRow>();
    db.Initialize<AuditRow>();
    db.Initialize<HeartbeatRow>();

    db.Table<AlarmRow>().Write(std::vector<AlarmRow>{
        {1, 5, Status::Open},
        {4, 2, Status::Closed},
    });
    db.Table<AuditRow>().Write(std::vector<AuditRow>{
        {2, "root", "login", "ok"},
        {5, "ops", "restart", std::nullopt},
    });
    db.Table<HeartbeatRow>().Write(std::vector<HeartbeatRow>{
        {3, 60000},
    });

    using Event = std::variant<AlarmDTO, AuditDTO, HeartbeatDTO>;
    using tessera::Col;

    const auto stream = db.UnionAll(
                              db.Table<AlarmRow>()
                                  .Where(Col(&AlarmRow::severity) >= 2)
                                  .Select(&AlarmRow::seq, &AlarmRow::severity, &AlarmRow::state),
                              db.Table<AuditRow>()
                                  .Where(Col(&AuditRow::actor) != "nobody")
                                  .Select(&AuditRow::seq, &AuditRow::actor, &AuditRow::detail),
                              db.Table<HeartbeatRow>().Select(&HeartbeatRow::seq, &HeartbeatRow::uptimeMs))
                            .OrderBy<0>(tessera::SortOrder::Descending)
                            .Limit(3)
                            .Offset(1)
                            .As<Event>();

    // Full descending sequence is: 5 (Audit), 4 (Alarm), 3 (Heartbeat), 2 (Audit), 1 (Alarm)
    // Offset 1, Limit 3 -> seq 4 (Alarm), 3 (Heartbeat), 2 (Audit)
    ASSERT_EQ(stream.size(), 3U);

    ASSERT_TRUE(std::holds_alternative<AlarmDTO>(stream[0]));
    EXPECT_EQ(std::get<AlarmDTO>(stream[0]).seq, 4);
    EXPECT_EQ(std::get<AlarmDTO>(stream[0]).state, Status::Closed);

    ASSERT_TRUE(std::holds_alternative<HeartbeatDTO>(stream[1]));
    EXPECT_EQ(std::get<HeartbeatDTO>(stream[1]).seq, 3);
    EXPECT_EQ(std::get<HeartbeatDTO>(stream[1]).uptimeMs, 60000);

    ASSERT_TRUE(std::holds_alternative<AuditDTO>(stream[2]));
    EXPECT_EQ(std::get<AuditDTO>(stream[2]).seq, 2);
    EXPECT_EQ(std::get<AuditDTO>(stream[2]).actor, "root");
    EXPECT_EQ(std::get<AuditDTO>(stream[2]).detail, std::optional<std::string>("ok"));
}

TEST(Phase4QueriesTest, PostgresDialectNumberedPlaceholdersAcrossUpdateJoinAndUnionAll)
{
    using PgMock = tessera::MockDriver<tessera::PostgresDialect>;
    tessera::Database<PgMock> pgDb("postgresql://mock/app");
    using tessera::Col;

    // 1. Filtered UPDATE: $1, $2 in SET; $3, $4, $5 in WHERE
    (void)pgDb.Table<Customer>()
        .Where(Col(&Customer::tier) >= 2 && Col(&Customer::region).In({"EU", "US"}))
        .Update(tessera::Set(&Customer::name, "Updated"), tessera::Set(&Customer::tier, 9));

    ASSERT_EQ(pgDb.Backend().History().size(), 1U);
    EXPECT_EQ(
        pgDb.Backend().History()[0].sql,
        R"(UPDATE "public"."customers" SET "name" = $1, "tier" = $2 WHERE ("tier" >= $3 AND "region" IN ($4, $5));)");

    // 2. LEFT JOIN with WHERE + ORDER BY + OFFSET (no LIMIT -1!)
    pgDb.Backend().ClearHistory();
    (void)pgDb.LeftJoin(&Customer::id, &Order::customerId)
        .Where(Col(&Customer::region) == "EU" && Col(&Order::amount) > 10.0)
        .OrderBy(&Customer::name)
        .Offset(5)
        .Select(&Customer::name, &Order::amount, &Order::status)
        .As<CustomerOrderDTO>();

    ASSERT_EQ(pgDb.Backend().History().size(), 1U);
    EXPECT_EQ(
        pgDb.Backend().History()[0].sql,
        R"(SELECT "customers"."name", "orders"."amount", "orders"."status" FROM "public"."customers" LEFT JOIN "public"."orders" ON "customers"."id" = "orders"."customer_id" WHERE ("customers"."region" = $1 AND "orders"."amount" > $2) ORDER BY "customers"."name" ASC OFFSET 5;)");

    // 3. UNION ALL monotonically numbers $1, $2 across separate branches
    pgDb.Backend().ClearHistory();
    using PairEvent = std::variant<AlarmDTO, HeartbeatDTO>;
    (void)pgDb.UnionAll(
                  pgDb.Table<AlarmRow>()
                      .Where(Col(&AlarmRow::severity) >= 3)
                      .Select(&AlarmRow::seq, &AlarmRow::severity, &AlarmRow::state),
                  pgDb.Table<HeartbeatRow>()
                      .Where(Col(&HeartbeatRow::uptimeMs) > int64_t{1000})
                      .Select(&HeartbeatRow::seq, &HeartbeatRow::uptimeMs))
        .OrderBy<0>()
        .Limit(10)
        .As<PairEvent>();

    ASSERT_EQ(pgDb.Backend().History().size(), 1U);
    const std::string &unionSql = pgDb.Backend().History()[0].sql;
    EXPECT_NE(unionSql.find(R"("severity" >= $1)"), std::string::npos);
    EXPECT_NE(unionSql.find(R"("uptimeMs" > $2)"), std::string::npos);
    ASSERT_EQ(pgDb.Backend().History()[0].boundParams.size(), 2U);
    EXPECT_EQ(pgDb.Backend().History()[0].boundParams[0].intVal, 3);
    EXPECT_EQ(pgDb.Backend().History()[0].boundParams[1].intVal, 1000);
}
