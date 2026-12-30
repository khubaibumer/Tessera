// SPDX-License-Identifier: GPL-3.0-only OR LicenseRef-Tessera-Commercial

#include <gtest/gtest.h>

#include "tessera/driver/mock_driver.hpp"
#include "tessera/dialect/mysql_dialect.hpp"
#include "tessera/dialect/postgres_dialect.hpp"
#include "tessera/tessera.hpp"

#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <vector>

namespace
{
    struct RelCustomer
    {
        int64_t id{};
        std::string name;
        std::string region;
    };

    struct RelOrder
    {
        int64_t id{};
        int64_t customerId{};
        double total{};
    };

    struct RelInvoice
    {
        int64_t id{};
        int64_t orderId{};
        std::string code;
        bool paid{};
    };

    struct RelPayment
    {
        int64_t id{};
        std::optional<int64_t> invoiceId;
        double amount{};
    };

    // Multi-FK scenario: Shipment references Address twice (origin & destination)
    struct RelAddress
    {
        int64_t id{};
        std::string city;
    };

    struct RelShipment
    {
        int64_t id{};
        int64_t originAddressId{};
        std::optional<int64_t> destAddressId;
        std::string trackingCode;
    };

    // Composite FK scenario: TenantAccount(tenantId, accountCode) -> TenantOrder(tenantId, accountCode)
    struct TenantAccount
    {
        int64_t tenantId{};
        std::string accountCode;
        std::string displayName;
    };

    struct TenantOrder
    {
        int64_t id{};
        int64_t tenantId{};
        std::string accountCode;
        int32_t quantity{};
    };

    // DTOs for join projections
    struct CustomerOrderDto
    {
        std::string customerName;
        int64_t orderId{};
        double total{};
    };

    struct FullReportDto
    {
        std::string customerName;
        int64_t orderId{};
        std::optional<std::string> invoiceCode;
        std::optional<double> paymentAmount;
    };

    struct TenantOrderDto
    {
        std::string displayName;
        int64_t orderId{};
        int32_t quantity{};
    };
} // namespace

TESSERA_TABLE(RelCustomer, "rel_customers",
              TESSERA_FIELD(&RelCustomer::id, tessera::PRIMARY_KEY, tessera::AUTOINCREMENT),
              TESSERA_FIELD(&RelCustomer::name, tessera::NOT_NULL),
              TESSERA_FIELD(&RelCustomer::region, tessera::NOT_NULL))

TESSERA_TABLE(RelOrder, "rel_orders",
              TESSERA_FIELD(&RelOrder::id, tessera::PRIMARY_KEY, tessera::AUTOINCREMENT),
              TESSERA_FIELD(&RelOrder::customerId, "customer_id", tessera::NOT_NULL),
              TESSERA_FIELD(&RelOrder::total, tessera::NOT_NULL))
TESSERA_CONSTRAINTS(RelOrder,
                    TESSERA_FOREIGN_KEY(&RelOrder::customerId, &RelCustomer::id,
                                        tessera::ReferentialAction::Cascade,
                                        tessera::ReferentialAction::NoAction))

TESSERA_TABLE(RelInvoice, "rel_invoices",
              TESSERA_FIELD(&RelInvoice::id, tessera::PRIMARY_KEY, tessera::AUTOINCREMENT),
              TESSERA_FIELD(&RelInvoice::orderId, "order_id", tessera::NOT_NULL),
              TESSERA_FIELD(&RelInvoice::code, tessera::NOT_NULL),
              TESSERA_FIELD(&RelInvoice::paid, tessera::NOT_NULL))
TESSERA_CONSTRAINTS(RelInvoice,
                    TESSERA_FOREIGN_KEY(&RelInvoice::orderId, &RelOrder::id,
                                        tessera::ReferentialAction::Cascade,
                                        tessera::ReferentialAction::NoAction))

TESSERA_TABLE(RelPayment, "rel_payments",
              TESSERA_FIELD(&RelPayment::id, tessera::PRIMARY_KEY, tessera::AUTOINCREMENT),
              TESSERA_FIELD(&RelPayment::invoiceId, "invoice_id"),
              TESSERA_FIELD(&RelPayment::amount, tessera::NOT_NULL))
TESSERA_CONSTRAINTS(RelPayment,
                    TESSERA_FOREIGN_KEY(&RelPayment::invoiceId, &RelInvoice::id,
                                        tessera::ReferentialAction::SetNull,
                                        tessera::ReferentialAction::NoAction))

TESSERA_TABLE(RelAddress, "rel_addresses",
              TESSERA_FIELD(&RelAddress::id, tessera::PRIMARY_KEY, tessera::AUTOINCREMENT),
              TESSERA_FIELD(&RelAddress::city, tessera::NOT_NULL))

TESSERA_TABLE(RelShipment, "rel_shipments",
              TESSERA_FIELD(&RelShipment::id, tessera::PRIMARY_KEY, tessera::AUTOINCREMENT),
              TESSERA_FIELD(&RelShipment::originAddressId, "origin_address_id", tessera::NOT_NULL),
              TESSERA_FIELD(&RelShipment::destAddressId, "dest_address_id"),
              TESSERA_FIELD(&RelShipment::trackingCode, "tracking_code", tessera::NOT_NULL))
TESSERA_CONSTRAINTS(RelShipment,
                    TESSERA_FOREIGN_KEY(&RelShipment::originAddressId, &RelAddress::id,
                                        tessera::ReferentialAction::Restrict,
                                        tessera::ReferentialAction::NoAction),
                    TESSERA_FOREIGN_KEY(&RelShipment::destAddressId, &RelAddress::id,
                                        tessera::ReferentialAction::SetNull,
                                        tessera::ReferentialAction::NoAction))

TESSERA_TABLE(TenantAccount, "tenant_accounts",
              TESSERA_FIELD(&TenantAccount::tenantId, "tenant_id", tessera::PRIMARY_KEY, tessera::NOT_NULL),
              TESSERA_FIELD(&TenantAccount::accountCode, "account_code", tessera::PRIMARY_KEY, tessera::NOT_NULL),
              TESSERA_FIELD(&TenantAccount::displayName, "display_name", tessera::NOT_NULL))

TESSERA_TABLE(TenantOrder, "tenant_orders",
              TESSERA_FIELD(&TenantOrder::id, tessera::PRIMARY_KEY, tessera::AUTOINCREMENT),
              TESSERA_FIELD(&TenantOrder::tenantId, "tenant_id", tessera::NOT_NULL),
              TESSERA_FIELD(&TenantOrder::accountCode, "account_code", tessera::NOT_NULL),
              TESSERA_FIELD(&TenantOrder::quantity, tessera::NOT_NULL))
TESSERA_CONSTRAINTS(TenantOrder,
                    TESSERA_FOREIGN_KEY(tessera::FkColumns(&TenantOrder::tenantId, &TenantOrder::accountCode),
                                        tessera::FkColumns(&TenantAccount::tenantId, &TenantAccount::accountCode),
                                        tessera::ReferentialAction::Cascade,
                                        tessera::ReferentialAction::Restrict))

TESSERA_TABLE(CustomerOrderDto, "customer_order_dto",
              TESSERA_FIELD(&CustomerOrderDto::customerName),
              TESSERA_FIELD(&CustomerOrderDto::orderId),
              TESSERA_FIELD(&CustomerOrderDto::total))

TESSERA_TABLE(FullReportDto, "full_report_dto",
              TESSERA_FIELD(&FullReportDto::customerName),
              TESSERA_FIELD(&FullReportDto::orderId),
              TESSERA_FIELD(&FullReportDto::invoiceCode),
              TESSERA_FIELD(&FullReportDto::paymentAmount))

TESSERA_TABLE(TenantOrderDto, "tenant_order_dto",
              TESSERA_FIELD(&TenantOrderDto::displayName),
              TESSERA_FIELD(&TenantOrderDto::orderId),
              TESSERA_FIELD(&TenantOrderDto::quantity))

// =============================================================================
// Tier 1: Composite FKs, Multi-Dialect DDL & Strict FK Inspection
// =============================================================================

TEST(Phase9RelationsJoinsTest, Tier1CompositeForeignKeyDdlAndEnforcement)
{
    const std::string sqliteDdl = tessera::detail::SchemaGenerator<TenantOrder, tessera::SqliteDialect>::CreateTableDdl();
    EXPECT_NE(sqliteDdl.find("FOREIGN KEY (\"tenant_id\", \"account_code\") REFERENCES \"tenant_accounts\" "
                             "(\"tenant_id\", \"account_code\") ON DELETE CASCADE ON UPDATE RESTRICT"),
              std::string::npos);

    const std::string mysqlDdl = tessera::detail::SchemaGenerator<TenantOrder, tessera::MysqlDialect>::CreateTableDdl();
    EXPECT_NE(mysqlDdl.find("`account_code` VARCHAR(255) NOT NULL"), std::string::npos);
    EXPECT_NE(mysqlDdl.find("FOREIGN KEY (`tenant_id`, `account_code`) REFERENCES `tenant_accounts` "
                            "(`tenant_id`, `account_code`) ON DELETE CASCADE ON UPDATE RESTRICT"),
              std::string::npos);

    const std::string pgDdl = tessera::detail::SchemaGenerator<TenantOrder, tessera::PostgresDialect>::CreateTableDdl();
    EXPECT_NE(pgDdl.find("FOREIGN KEY (\"tenant_id\", \"account_code\") REFERENCES \"tenant_accounts\" "
                         "(\"tenant_id\", \"account_code\") ON DELETE CASCADE ON UPDATE RESTRICT"),
              std::string::npos);

    tessera::SqliteOptions opts;
    opts.strictConstraintValidation = true;
    tessera::Database db(":memory:", opts);
    db.Initialize<TenantAccount>();
    db.Initialize<TenantOrder>();

    // InspectForeignKeys returns exact composite FK metadata
    const auto fks = db.Backend().InspectForeignKeys("tenant_orders");
    ASSERT_EQ(fks.size(), 1U);
    EXPECT_EQ(fks[0].referencedTable, "tenant_accounts");
    EXPECT_EQ(fks[0].columns, (std::vector<std::string>{"tenant_id", "account_code"}));
    EXPECT_EQ(fks[0].referencedColumns, (std::vector<std::string>{"tenant_id", "account_code"}));
    EXPECT_EQ(fks[0].onDelete, tessera::ReferentialAction::Cascade);
    EXPECT_EQ(fks[0].onUpdate, tessera::ReferentialAction::Restrict);

    // Re-initializing with strictConstraintValidation passes
    EXPECT_NO_THROW(db.Initialize<TenantOrder>());

    auto accounts = db.Table<TenantAccount>();
    auto orders = db.Table<TenantOrder>();
    accounts.Write(TenantAccount{10, "ACC-1", "Alpha"});

    TenantOrder validOrder{0, 10, "ACC-1", 5};
    orders.Write(validOrder);
    EXPECT_EQ(orders.Count(), 1);

    // Violating composite FK throws ConstraintViolation
    try
    {
        orders.Write(TenantOrder{0, 10, "MISSING", 1});
        FAIL() << "Expected ConstraintViolation";
    }
    catch (const tessera::DatabaseError &err)
    {
        EXPECT_EQ(err.Category(), tessera::ErrorCategory::ConstraintViolation);
    }

    // ON DELETE CASCADE deletes dependent TenantOrders
    EXPECT_TRUE(accounts.Remove(TenantAccount{10, "ACC-1", "Alpha"}));
    EXPECT_EQ(orders.Count(), 0);
}

TEST(Phase9RelationsJoinsTest, Tier1StrictForeignKeyValidationDetectsMismatch)
{
    tessera::SqliteOptions opts;
    opts.strictConstraintValidation = true;
    tessera::Database db(":memory:", opts);
    db.Initialize<RelCustomer>();

    // Create rel_orders WITHOUT its declared FOREIGN KEY
    db.ExecRaw("CREATE TABLE \"rel_orders\" (\"id\" INTEGER PRIMARY KEY AUTOINCREMENT, "
               "\"customer_id\" INTEGER NOT NULL, \"total\" REAL NOT NULL);");

    try
    {
        db.Initialize<RelOrder>();
        FAIL() << "Expected SchemaMismatch for missing foreign key";
    }
    catch (const tessera::DatabaseError &err)
    {
        EXPECT_EQ(err.Category(), tessera::ErrorCategory::SchemaMismatch);
    }

    // Create rel_orders WITH mismatched ON DELETE action (RESTRICT instead of CASCADE)
    db.DropTable<RelOrder>();
    db.ExecRaw("CREATE TABLE \"rel_orders\" (\"id\" INTEGER PRIMARY KEY AUTOINCREMENT, "
               "\"customer_id\" INTEGER NOT NULL, \"total\" REAL NOT NULL, "
               "FOREIGN KEY (\"customer_id\") REFERENCES \"rel_customers\" (\"id\") ON DELETE RESTRICT);");

    try
    {
        db.Initialize<RelOrder>();
        FAIL() << "Expected SchemaMismatch for mismatched ON DELETE action";
    }
    catch (const tessera::DatabaseError &err)
    {
        EXPECT_EQ(err.Category(), tessera::ErrorCategory::SchemaMismatch);
    }
}

// =============================================================================
// Tier 2: FK-Inferred Joins, FindRelated, FindParent & Batched Preload
// =============================================================================

TEST(Phase9RelationsJoinsTest, Tier2FindRelatedFindParentAndPreload)
{
    tessera::Database db(":memory:");
    db.Initialize<RelCustomer>();
    db.Initialize<RelOrder>();
    db.Initialize<RelInvoice>();
    db.Initialize<RelPayment>();

    auto customers = db.Table<RelCustomer>();
    auto orders = db.Table<RelOrder>();
    auto invoices = db.Table<RelInvoice>();
    auto payments = db.Table<RelPayment>();

    RelCustomer alice{0, "Alice", "EU"};
    RelCustomer bob{0, "Bob", "US"};
    RelCustomer carol{0, "Carol", "APAC"};
    customers.Write(alice);
    customers.Write(bob);
    customers.Write(carol);

    RelOrder o1{0, alice.id, 100.0};
    RelOrder o2{0, alice.id, 250.0};
    RelOrder o3{0, bob.id, 75.0};
    orders.Write(o1);
    orders.Write(o2);
    orders.Write(o3);

    RelInvoice inv1{0, o1.id, "INV-001", true};
    invoices.Write(inv1);

    RelPayment p1{0, inv1.id, 100.0};
    RelPayment pUnlinked{0, std::nullopt, 50.0};
    payments.Write(p1);
    payments.Write(pUnlinked);

    // FindRelated (1 -> N)
    const auto aliceOrders = db.FindRelated<RelOrder>(alice);
    ASSERT_EQ(aliceOrders.size(), 2U);
    EXPECT_DOUBLE_EQ(aliceOrders[0].total + aliceOrders[1].total, 350.0);
    EXPECT_TRUE(db.FindRelated<RelOrder>(carol).empty());

    // FindParent (N -> 1), including nullable FK returning std::nullopt
    const auto parentOfO1 = db.FindParent<RelCustomer>(o1);
    ASSERT_TRUE(parentOfO1.has_value());
    EXPECT_EQ(parentOfO1->name, "Alice");

    const auto invOfP1 = db.FindParent<RelInvoice>(p1);
    ASSERT_TRUE(invOfP1.has_value());
    EXPECT_EQ(invOfP1->code, "INV-001");
    EXPECT_FALSE(db.FindParent<RelInvoice>(pUnlinked).has_value());

    // Batched Preload (parents -> grouped children, including duplicate parent entry)
    const std::vector<RelCustomer> parentBatch{alice, carol, bob, alice};
    const auto preloaded = db.Preload<RelOrder>(parentBatch);
    ASSERT_EQ(preloaded.size(), 4U);
    EXPECT_EQ(preloaded[0].size(), 2U);
    EXPECT_TRUE(preloaded[1].empty());
    ASSERT_EQ(preloaded[2].size(), 1U);
    EXPECT_DOUBLE_EQ(preloaded[2][0].total, 75.0);
    EXPECT_EQ(preloaded[3].size(), 2U);

    // Batched PreloadParents (children -> optional parents)
    const std::vector<RelPayment> paymentBatch{p1, pUnlinked};
    const auto preloadedInvoices = db.PreloadParents<RelInvoice>(paymentBatch);
    ASSERT_EQ(preloadedInvoices.size(), 2U);
    ASSERT_TRUE(preloadedInvoices[0].has_value());
    EXPECT_EQ(preloadedInvoices[0]->code, "INV-001");
    EXPECT_FALSE(preloadedInvoices[1].has_value());

    // Empty vectors return empty results cleanly
    EXPECT_TRUE(db.Preload<RelOrder>(std::vector<RelCustomer>{}).empty());
    EXPECT_TRUE(db.PreloadParents<RelInvoice>(std::vector<RelPayment>{}).empty());

    // FK-inferred joins (both directions + Table convenience overloads)
    const auto inferred1 = db.Join<RelCustomer, RelOrder>()
                               .OrderBy(&RelOrder::id)
                               .Select(&RelCustomer::name, &RelOrder::id, &RelOrder::total)
                               .As<CustomerOrderDto>();
    ASSERT_EQ(inferred1.size(), 3U);
    EXPECT_EQ(inferred1[0].customerName, "Alice");
    EXPECT_EQ(inferred1[2].customerName, "Bob");

    const auto inferredReverse = orders.InnerJoin<RelCustomer>()
                                     .Where(tessera::Col(&RelCustomer::region) == "EU")
                                     .OrderBy(&RelOrder::total, tessera::SortOrder::Descending)
                                     .Select(&RelCustomer::name, &RelOrder::id, &RelOrder::total)
                                     .As<CustomerOrderDto>();
    ASSERT_EQ(inferredReverse.size(), 2U);
    EXPECT_DOUBLE_EQ(inferredReverse[0].total, 250.0);
}

TEST(Phase9RelationsJoinsTest, Tier2CompositeAndDisambiguatedMultiFkRelations)
{
    tessera::Database db(":memory:");
    db.Initialize<TenantAccount>();
    db.Initialize<TenantOrder>();
    db.Initialize<RelAddress>();
    db.Initialize<RelShipment>();

    auto accounts = db.Table<TenantAccount>();
    auto tenantOrders = db.Table<TenantOrder>();

    TenantAccount a1{1, "A", "Tenant1-A"};
    TenantAccount a2{1, "B", "Tenant1-B"};
    TenantAccount a3{2, "A", "Tenant2-A"};
    accounts.Write(std::vector<TenantAccount>{a1, a2, a3});

    TenantOrder to1{0, 1, "A", 10};
    TenantOrder to2{0, 1, "A", 20};
    TenantOrder to3{0, 2, "A", 30};
    tenantOrders.Write(to1);
    tenantOrders.Write(to2);
    tenantOrders.Write(to3);

    // Composite FK FindRelated, FindParent, Preload, PreloadParents, and FK-inferred Join
    const auto a1Orders = db.FindRelated<TenantOrder>(a1);
    ASSERT_EQ(a1Orders.size(), 2U);
    EXPECT_EQ(a1Orders[0].quantity + a1Orders[1].quantity, 30);

    const auto parentAcc = db.FindParent<TenantAccount>(to3);
    ASSERT_TRUE(parentAcc.has_value());
    EXPECT_EQ(parentAcc->displayName, "Tenant2-A");

    const auto grouped = db.Preload<TenantOrder>(std::vector<TenantAccount>{a1, a2, a3});
    ASSERT_EQ(grouped.size(), 3U);
    EXPECT_EQ(grouped[0].size(), 2U);
    EXPECT_TRUE(grouped[1].empty());
    ASSERT_EQ(grouped[2].size(), 1U);
    EXPECT_EQ(grouped[2][0].quantity, 30);

    const auto preloadedParents = db.PreloadParents<TenantAccount>(std::vector<TenantOrder>{to1, to3});
    ASSERT_EQ(preloadedParents.size(), 2U);
    ASSERT_TRUE(preloadedParents[0].has_value());
    EXPECT_EQ(preloadedParents[0]->displayName, "Tenant1-A");
    ASSERT_TRUE(preloadedParents[1].has_value());
    EXPECT_EQ(preloadedParents[1]->displayName, "Tenant2-A");

    const auto joined = db.Join<TenantAccount, TenantOrder>()
                            .OrderBy(&TenantOrder::quantity)
                            .Select(&TenantAccount::displayName, &TenantOrder::id, &TenantOrder::quantity)
                            .As<TenantOrderDto>();
    ASSERT_EQ(joined.size(), 3U);
    EXPECT_EQ(joined[0].displayName, "Tenant1-A");
    EXPECT_EQ(joined[2].displayName, "Tenant2-A");

    // Multi-FK disambiguation (Shipment -> Address via origin vs destination)
    auto addresses = db.Table<RelAddress>();
    auto shipments = db.Table<RelShipment>();
    RelAddress berlin{0, "Berlin"};
    RelAddress munich{0, "Munich"};
    addresses.Write(berlin);
    addresses.Write(munich);

    RelShipment s1{0, berlin.id, munich.id, "TRK-1"};
    RelShipment s2{0, berlin.id, std::nullopt, "TRK-2"};
    shipments.Write(s1);
    shipments.Write(s2);

    const auto fromBerlin = db.FindRelated<RelShipment>(berlin, &RelShipment::originAddressId, &RelAddress::id);
    EXPECT_EQ(fromBerlin.size(), 2U);
    const auto toMunich = db.FindRelated<RelShipment>(munich, &RelShipment::destAddressId, &RelAddress::id);
    ASSERT_EQ(toMunich.size(), 1U);
    EXPECT_EQ(toMunich[0].trackingCode, "TRK-1");

    const auto destOfS1 = db.FindParent<RelAddress>(s1, &RelShipment::destAddressId, &RelAddress::id);
    ASSERT_TRUE(destOfS1.has_value());
    EXPECT_EQ(destOfS1->city, "Munich");
    EXPECT_FALSE(db.FindParent<RelAddress>(s2, &RelShipment::destAddressId, &RelAddress::id).has_value());

    const auto preloadedOrigins = db.PreloadParents<RelAddress>(
        std::vector<RelShipment>{s1, s2}, &RelShipment::originAddressId, &RelAddress::id);
    ASSERT_EQ(preloadedOrigins.size(), 2U);
    EXPECT_EQ(preloadedOrigins[0]->city, "Berlin");
    EXPECT_EQ(preloadedOrigins[1]->city, "Berlin");
}

// =============================================================================
// Tier 3: Variadic Multi-Table (3+ / 4-Table) Chained Joins & ReadOnly Support
// =============================================================================

TEST(Phase9RelationsJoinsTest, Tier3FourTableChainedJoinWithWhereOrderCountAndReadOnly)
{
    const auto tmpPath =
        (std::filesystem::temp_directory_path() / "tessera_phase9_relations_test.db").string();
    std::error_code ec;
    std::filesystem::remove(tmpPath, ec);
    std::filesystem::remove(tmpPath + "-wal", ec);
    std::filesystem::remove(tmpPath + "-shm", ec);

    {
        tessera::Database db(tmpPath);
        db.Initialize<RelCustomer>();
        db.Initialize<RelOrder>();
        db.Initialize<RelInvoice>();
        db.Initialize<RelPayment>();

        auto customers = db.Table<RelCustomer>();
        auto orders = db.Table<RelOrder>();
        auto invoices = db.Table<RelInvoice>();
        auto payments = db.Table<RelPayment>();

        RelCustomer alice{0, "Alice", "EU"};
        RelCustomer bob{0, "Bob", "US"};
        customers.Write(alice);
        customers.Write(bob);

        RelOrder o1{0, alice.id, 100.0};
        RelOrder o2{0, alice.id, 200.0};
        RelOrder o3{0, bob.id, 300.0};
        orders.Write(o1);
        orders.Write(o2);
        orders.Write(o3);

        RelInvoice inv1{0, o1.id, "INV-1", true};
        RelInvoice inv3{0, o3.id, "INV-3", false};
        invoices.Write(inv1);
        invoices.Write(inv3);

        RelPayment pay1{0, inv1.id, 100.0};
        payments.Write(pay1);

        // 4-table chain: Customer -> Order -> LEFT Invoice -> LEFT Payment (mixing inferred + explicit)
        using tessera::Col;
        auto chain = db.From<RelCustomer>()
                         .InnerJoin<RelOrder>()
                         .LeftJoin<RelInvoice>(&RelOrder::id, &RelInvoice::orderId)
                         .LeftJoin<RelPayment>()
                         .Where(Col(&RelOrder::total) >= 100.0)
                         .Where(Col(&RelCustomer::region).In({"EU", "US"}));

        EXPECT_EQ(chain.Count(), 3);
        EXPECT_TRUE(chain.Exists());

        const auto report = chain.OrderBy(&RelOrder::id)
                                .Select(&RelCustomer::name, &RelOrder::id, &RelInvoice::code, &RelPayment::amount)
                                .As<FullReportDto>();
        ASSERT_EQ(report.size(), 3U);

        EXPECT_EQ(report[0].customerName, "Alice");
        EXPECT_EQ(report[0].orderId, o1.id);
        ASSERT_TRUE(report[0].invoiceCode.has_value());
        EXPECT_EQ(*report[0].invoiceCode, "INV-1");
        ASSERT_TRUE(report[0].paymentAmount.has_value());
        EXPECT_DOUBLE_EQ(*report[0].paymentAmount, 100.0);

        EXPECT_EQ(report[1].customerName, "Alice");
        EXPECT_EQ(report[1].orderId, o2.id);
        EXPECT_FALSE(report[1].invoiceCode.has_value());
        EXPECT_FALSE(report[1].paymentAmount.has_value());

        EXPECT_EQ(report[2].customerName, "Bob");
        EXPECT_EQ(report[2].orderId, o3.id);
        ASSERT_TRUE(report[2].invoiceCode.has_value());
        EXPECT_EQ(*report[2].invoiceCode, "INV-3");
        EXPECT_FALSE(report[2].paymentAmount.has_value());

        // Limit + Offset on 4-table join
        const auto paged = db.From<RelCustomer>()
                               .InnerJoin<RelOrder>()
                               .LeftJoin<RelInvoice>()
                               .LeftJoin<RelPayment>()
                               .OrderBy(&RelOrder::id)
                               .Limit(1)
                               .Offset(1)
                               .Select(&RelCustomer::name, &RelOrder::id, &RelInvoice::code, &RelPayment::amount)
                               .As<FullReportDto>();
        ASSERT_EQ(paged.size(), 1U);
        EXPECT_EQ(paged[0].orderId, o2.id);

        // Verify ReadOnlyDatabase forwards From, Join<>(), FindRelated, FindParent, Preload, PreloadParents
        tessera::ReadOnlyDatabase<> roDb(tmpPath);
        EXPECT_EQ(roDb.From<RelCustomer>().InnerJoin<RelOrder>().LeftJoin<RelInvoice>().Count(), 3);
        const auto roOrders = roDb.FindRelated<RelOrder>(alice);
        EXPECT_EQ(roOrders.size(), 2U);
        const auto roParent = roDb.FindParent<RelCustomer>(o3);
        ASSERT_TRUE(roParent.has_value());
        EXPECT_EQ(roParent->name, "Bob");
        const auto roPreloaded = roDb.Preload<RelOrder>(std::vector<RelCustomer>{alice, bob});
        ASSERT_EQ(roPreloaded.size(), 2U);
        EXPECT_EQ(roPreloaded[0].size(), 2U);
        EXPECT_EQ(roPreloaded[1].size(), 1U);
        const auto roParents = roDb.PreloadParents<RelCustomer>(std::vector<RelOrder>{o1, o3});
        ASSERT_EQ(roParents.size(), 2U);
        EXPECT_EQ(roParents[0]->name, "Alice");
        EXPECT_EQ(roParents[1]->name, "Bob");
    }

    std::filesystem::remove(tmpPath, ec);
    std::filesystem::remove(tmpPath + "-wal", ec);
    std::filesystem::remove(tmpPath + "-shm", ec);
}

TEST(Phase9RelationsJoinsTest, MultiDialectSqlVerificationForChainedJoinsAndPreload)
{
    // PostgreSQL dialect: verify $1, $2, ... numbered placeholders & composite ON clauses
    tessera::Database<tessera::MockDriver<tessera::PostgresDialect>> pgDb("mock://pg");
    using tessera::Col;

    (void)pgDb.From<RelCustomer>()
        .InnerJoin<RelOrder>()
        .LeftJoin<RelInvoice>()
        .Where(Col(&RelCustomer::region) == "EU" && Col(&RelOrder::total) > 50.0)
        .OrderBy(&RelInvoice::code)
        .Limit(5)
        .Offset(2)
        .Select(&RelCustomer::name, &RelOrder::id, &RelOrder::total)
        .As<CustomerOrderDto>();

    ASSERT_EQ(pgDb.Backend().History().size(), 1U);
    const std::string &joinSql = pgDb.Backend().History()[0].sql;
    EXPECT_NE(joinSql.find("FROM \"public\".\"rel_customers\" INNER JOIN \"public\".\"rel_orders\" ON "
                           "\"rel_customers\".\"id\" = \"rel_orders\".\"customer_id\" LEFT JOIN "
                           "\"public\".\"rel_invoices\" ON \"rel_orders\".\"id\" = \"rel_invoices\".\"order_id\""),
              std::string::npos);
    EXPECT_NE(joinSql.find("WHERE (\"rel_customers\".\"region\" = $1 AND \"rel_orders\".\"total\" > $2)"),
              std::string::npos);
    EXPECT_NE(joinSql.find("LIMIT 5 OFFSET 2;"), std::string::npos);

    // Preload emits exactly 1 query with numbered $1, $2 placeholders (no N+1)
    pgDb.Backend().ClearHistory();
    (void)pgDb.Preload<RelOrder>(std::vector<RelCustomer>{{1, "A", "EU"}, {2, "B", "US"}, {1, "A", "EU"}});
    ASSERT_EQ(pgDb.Backend().History().size(), 1U);
    EXPECT_NE(pgDb.Backend().History()[0].sql.find("WHERE \"customer_id\" IN ($1, $2);"), std::string::npos);

    // FindParent on null optional FK issues 0 SQL statements
    pgDb.Backend().ClearHistory();
    EXPECT_FALSE(pgDb.FindParent<RelInvoice>(RelPayment{1, std::nullopt, 10.0}).has_value());
    EXPECT_TRUE(pgDb.Backend().History().empty());

    // MySQL dialect: backtick-quoted composite FK join
    tessera::Database<tessera::MockDriver<tessera::MysqlDialect>> myDb("mock://mysql");
    (void)myDb.Join<TenantAccount, TenantOrder>()
        .Select(&TenantAccount::displayName, &TenantOrder::id, &TenantOrder::quantity)
        .As<TenantOrderDto>();
    ASSERT_EQ(myDb.Backend().History().size(), 1U);
    EXPECT_NE(myDb.Backend().History()[0].sql.find(
                  "FROM `tenant_accounts` INNER JOIN `tenant_orders` ON `tenant_accounts`.`tenant_id` = "
                  "`tenant_orders`.`tenant_id` AND `tenant_accounts`.`account_code` = `tenant_orders`.`account_code`"),
              std::string::npos);
}
