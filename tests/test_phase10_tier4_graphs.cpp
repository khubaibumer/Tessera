// SPDX-License-Identifier: GPL-3.0-only OR LicenseRef-Tessera-Commercial

#include <gtest/gtest.h>

#include "tessera/dialect/mysql_dialect.hpp"
#include "tessera/dialect/postgres_dialect.hpp"
#include "tessera/driver/mock_driver.hpp"
#include "tessera/tessera.hpp"

#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <vector>

namespace
{
    struct GCustomer
    {
        int64_t id{};
        std::string name;
    };

    struct GOrder
    {
        int64_t id{};
        int64_t customerId{};
        std::string code;
        double amount{};
    };

    struct GInvoice
    {
        int64_t id{};
        int64_t orderId{};
        std::string invoiceNo;
    };

    struct GNote
    {
        int64_t id{};
        int64_t customerId{};
        std::string body;
    };

    // Multi-FK scenario
    struct GHub
    {
        int64_t id{};
        std::string code;
    };

    struct GRoute
    {
        int64_t id{};
        int64_t originHubId{};
        std::optional<int64_t> destHubId;
        std::string label;
    };

    // Composite FK scenario
    struct GTenant
    {
        int64_t orgId{};
        std::string key;
        std::string title;
    };

    struct GTenantItem
    {
        int64_t id{};
        int64_t orgId{};
        std::string key;
        int32_t qty{};
    };

    // Many-to-many scenario: Article <-> ArticleTag <-> Tag
    struct GArticle
    {
        int64_t id{};
        std::string title;
    };

    struct GTag
    {
        int64_t id{};
        std::string slug;
    };

    struct GArticleTag
    {
        int64_t articleId{};
        int64_t tagId{};
    };
} // namespace

TESSERA_TABLE(GCustomer, "g_customers",
              TESSERA_FIELD(&GCustomer::id, tessera::PRIMARY_KEY, tessera::AUTOINCREMENT),
              TESSERA_FIELD(&GCustomer::name, tessera::NOT_NULL))

TESSERA_TABLE(GOrder, "g_orders",
              TESSERA_FIELD(&GOrder::id, tessera::PRIMARY_KEY, tessera::AUTOINCREMENT),
              TESSERA_FIELD(&GOrder::customerId, "customer_id", tessera::NOT_NULL),
              TESSERA_FIELD(&GOrder::code, tessera::NOT_NULL, tessera::UNIQUE),
              TESSERA_FIELD(&GOrder::amount, tessera::NOT_NULL))
TESSERA_CONSTRAINTS(GOrder,
                    TESSERA_FOREIGN_KEY(&GOrder::customerId, &GCustomer::id,
                                        tessera::ReferentialAction::Cascade,
                                        tessera::ReferentialAction::NoAction))

TESSERA_TABLE(GInvoice, "g_invoices",
              TESSERA_FIELD(&GInvoice::id, tessera::PRIMARY_KEY, tessera::AUTOINCREMENT),
              TESSERA_FIELD(&GInvoice::orderId, "order_id", tessera::NOT_NULL),
              TESSERA_FIELD(&GInvoice::invoiceNo, "invoice_no", tessera::NOT_NULL))
TESSERA_CONSTRAINTS(GInvoice,
                    TESSERA_FOREIGN_KEY(&GInvoice::orderId, &GOrder::id,
                                        tessera::ReferentialAction::Cascade,
                                        tessera::ReferentialAction::NoAction))

TESSERA_TABLE(GNote, "g_notes",
              TESSERA_FIELD(&GNote::id, tessera::PRIMARY_KEY, tessera::AUTOINCREMENT),
              TESSERA_FIELD(&GNote::customerId, "customer_id", tessera::NOT_NULL),
              TESSERA_FIELD(&GNote::body, tessera::NOT_NULL))
TESSERA_CONSTRAINTS(GNote,
                    TESSERA_FOREIGN_KEY(&GNote::customerId, &GCustomer::id,
                                        tessera::ReferentialAction::Cascade,
                                        tessera::ReferentialAction::NoAction))

TESSERA_TABLE(GHub, "g_hubs",
              TESSERA_FIELD(&GHub::id, tessera::PRIMARY_KEY, tessera::AUTOINCREMENT),
              TESSERA_FIELD(&GHub::code, tessera::NOT_NULL))

TESSERA_TABLE(GRoute, "g_routes",
              TESSERA_FIELD(&GRoute::id, tessera::PRIMARY_KEY, tessera::AUTOINCREMENT),
              TESSERA_FIELD(&GRoute::originHubId, "origin_hub_id", tessera::NOT_NULL),
              TESSERA_FIELD(&GRoute::destHubId, "dest_hub_id"),
              TESSERA_FIELD(&GRoute::label, tessera::NOT_NULL))
TESSERA_CONSTRAINTS(GRoute,
                    TESSERA_FOREIGN_KEY(&GRoute::originHubId, &GHub::id),
                    TESSERA_FOREIGN_KEY(&GRoute::destHubId, &GHub::id))

TESSERA_TABLE(GTenant, "g_tenants",
              TESSERA_FIELD(&GTenant::orgId, "org_id", tessera::PRIMARY_KEY, tessera::NOT_NULL),
              TESSERA_FIELD(&GTenant::key, tessera::PRIMARY_KEY, tessera::NOT_NULL),
              TESSERA_FIELD(&GTenant::title, tessera::NOT_NULL))

TESSERA_TABLE(GTenantItem, "g_tenant_items",
              TESSERA_FIELD(&GTenantItem::id, tessera::PRIMARY_KEY, tessera::AUTOINCREMENT),
              TESSERA_FIELD(&GTenantItem::orgId, "org_id", tessera::NOT_NULL),
              TESSERA_FIELD(&GTenantItem::key, tessera::NOT_NULL),
              TESSERA_FIELD(&GTenantItem::qty, tessera::NOT_NULL))
TESSERA_CONSTRAINTS(GTenantItem,
                    TESSERA_FOREIGN_KEY(tessera::FkColumns(&GTenantItem::orgId, &GTenantItem::key),
                                        tessera::FkColumns(&GTenant::orgId, &GTenant::key),
                                        tessera::ReferentialAction::Cascade,
                                        tessera::ReferentialAction::NoAction))

TESSERA_TABLE(GArticle, "g_articles",
              TESSERA_FIELD(&GArticle::id, tessera::PRIMARY_KEY, tessera::AUTOINCREMENT),
              TESSERA_FIELD(&GArticle::title, tessera::NOT_NULL))

TESSERA_TABLE(GTag, "g_tags",
              TESSERA_FIELD(&GTag::id, tessera::PRIMARY_KEY, tessera::AUTOINCREMENT),
              TESSERA_FIELD(&GTag::slug, tessera::NOT_NULL, tessera::UNIQUE))

TESSERA_TABLE(GArticleTag, "g_article_tags",
              TESSERA_FIELD(&GArticleTag::articleId, "article_id", tessera::PRIMARY_KEY, tessera::NOT_NULL),
              TESSERA_FIELD(&GArticleTag::tagId, "tag_id", tessera::PRIMARY_KEY, tessera::NOT_NULL))
TESSERA_CONSTRAINTS(GArticleTag,
                    TESSERA_FOREIGN_KEY(&GArticleTag::articleId, &GArticle::id,
                                        tessera::ReferentialAction::Cascade,
                                        tessera::ReferentialAction::NoAction),
                    TESSERA_FOREIGN_KEY(&GArticleTag::tagId, &GTag::id,
                                        tessera::ReferentialAction::Cascade,
                                        tessera::ReferentialAction::NoAction))

// =============================================================================
// 4A: Atomic Parent + Child & Recursive Multi-Level Graph Writes
// =============================================================================

TEST(Phase10Tier4GraphsTest, Tier4AAtomicParentChildAndRecursiveGraphWrites)
{
    tessera::Database db(":memory:");
    db.Initialize<GCustomer>();
    db.Initialize<GOrder>();
    db.Initialize<GInvoice>();
    db.Initialize<GNote>();
    db.Initialize<GTenant>();
    db.Initialize<GTenantItem>();
    db.Initialize<GHub>();
    db.Initialize<GRoute>();

    // 1. WriteWithChildren stamps FK and populates PKs in place
    GCustomer alice{0, "Alice"};
    std::vector<GOrder> aliceOrders{
        {0, 0, "ORD-1", 100.0},
        {0, 0, "ORD-2", 250.0},
    };
    db.WriteWithChildren(alice, aliceOrders);

    EXPECT_GT(alice.id, 0);
    ASSERT_EQ(aliceOrders.size(), 2U);
    EXPECT_EQ(aliceOrders[0].customerId, alice.id);
    EXPECT_EQ(aliceOrders[1].customerId, alice.id);
    EXPECT_GT(aliceOrders[0].id, 0);
    EXPECT_GT(aliceOrders[1].id, aliceOrders[0].id);

    // 2. WriteGraph with multiple sibling child vectors in one transaction
    GCustomer bob{0, "Bob"};
    std::vector<GOrder> bobOrders{{0, 0, "ORD-3", 75.0}};
    std::vector<GNote> bobNotes{{0, 0, "VIP"}, {0, 0, "EU"}};
    db.WriteGraph(bob, tessera::WithChildren(bobOrders), tessera::WithChildren(bobNotes));

    EXPECT_EQ(db.FindRelated<GOrder>(bob).size(), 1U);
    EXPECT_EQ(db.FindRelated<GNote>(bob).size(), 2U);

    // 3. Atomicity: UNIQUE violation on second child rolls back parent + first child
    GCustomer failedCust{0, "ShouldRollback"};
    std::vector<GOrder> badOrders{
        {0, 0, "ORD-UNIQUE-OK", 10.0},
        {0, 0, "ORD-1", 20.0}, // duplicates ORD-1
    };
    EXPECT_THROW(db.WriteWithChildren(failedCust, badOrders), tessera::DatabaseError);
    EXPECT_EQ(db.Table<GCustomer>().Count(), 2);
    EXPECT_EQ(db.Table<GOrder>().Count(), 3);

    // 4. Recursive 3-level Loaded<...> graph write (Customer -> Order -> Invoice + Note)
    using InvoiceNode = tessera::Loaded<GInvoice>;
    using OrderNode = tessera::Loaded<GOrder, InvoiceNode>;
    using NoteNode = tessera::Loaded<GNote>;
    using CustomerNode = tessera::Loaded<GCustomer, OrderNode, NoteNode>;

    CustomerNode carolTree;
    carolTree.value = GCustomer{0, "Carol"};
    OrderNode ordNode;
    ordNode.value = GOrder{0, 0, "ORD-CAROL-1", 500.0};
    ordNode.Children<GInvoice>().push_back(InvoiceNode{GInvoice{0, 0, "INV-C1"}, {}});
    ordNode.Children<GInvoice>().push_back(InvoiceNode{GInvoice{0, 0, "INV-C2"}, {}});
    carolTree.Children<GOrder>().push_back(std::move(ordNode));
    carolTree.Children<GNote>().push_back(NoteNode{GNote{0, 0, "Enterprise"}, {}});

    db.WriteGraph(carolTree);

    EXPECT_GT(carolTree.value.id, 0);
    const auto &savedOrd = carolTree.Children<GOrder>()[0];
    EXPECT_EQ(savedOrd.value.customerId, carolTree.value.id);
    EXPECT_GT(savedOrd.value.id, 0);
    ASSERT_EQ(savedOrd.Children<GInvoice>().size(), 2U);
    EXPECT_EQ(savedOrd.Children<GInvoice>()[0].value.orderId, savedOrd.value.id);
    EXPECT_GT(savedOrd.Children<GInvoice>()[1].value.id, savedOrd.Children<GInvoice>()[0].value.id);
    EXPECT_EQ(carolTree.Children<GNote>()[0].value.customerId, carolTree.value.id);

    // 5. Composite FK WriteWithChildren stamps both key columns
    GTenant tenant{42, "ACME", "Acme Corp"};
    std::vector<GTenantItem> items{{0, 0, "", 3}, {0, 0, "", 7}};
    db.WriteWithChildren(tenant, items);
    EXPECT_EQ(items[0].orgId, 42);
    EXPECT_EQ(items[0].key, "ACME");
    EXPECT_EQ(db.FindRelated<GTenantItem>(tenant).size(), 2U);

    // 6. Multi-FK explicit WriteWithChildren
    GHub hub{0, "FRA"};
    std::vector<GRoute> routes{{0, 0, std::nullopt, "FRA-OUT-1"}};
    db.WriteWithChildren(hub, routes, &GRoute::originHubId, &GHub::id);
    EXPECT_EQ(routes[0].originHubId, hub.id);
    EXPECT_EQ(db.FindRelated<GRoute>(hub, &GRoute::originHubId, &GHub::id).size(), 1U);
}

// =============================================================================
// 4B: Eager Multi-Level Tree Hydration (LoadGraph)
// =============================================================================

TEST(Phase10Tier4GraphsTest, Tier4BEagerMultiLevelTreeHydrationAndReadOnly)
{
    const auto tmpPath =
        (std::filesystem::temp_directory_path() / "tessera_phase10_loadgraph.db").string();
    std::error_code ec;
    std::filesystem::remove(tmpPath, ec);
    std::filesystem::remove(tmpPath + "-wal", ec);
    std::filesystem::remove(tmpPath + "-shm", ec);

    {
        tessera::Database db(tmpPath);
        db.Initialize<GCustomer>();
        db.Initialize<GOrder>();
        db.Initialize<GInvoice>();
        db.Initialize<GNote>();
        db.Initialize<GHub>();
        db.Initialize<GRoute>();

        // Seed 3 customers: Alice (2 orders, 2 invoices on ord1, 1 note), Bob (0 orders), Carol (1 order, 1 invoice)
        using InvoiceNode = tessera::Loaded<GInvoice>;
        using OrderNode = tessera::Loaded<GOrder, InvoiceNode>;
        using NoteNode = tessera::Loaded<GNote>;
        using CustomerNode = tessera::Loaded<GCustomer, OrderNode, NoteNode>;

        CustomerNode aliceTree;
        aliceTree.value = GCustomer{0, "Alice"};
        OrderNode aOrd1{GOrder{0, 0, "A-1", 10.0}, {}};
        aOrd1.Children<GInvoice>().push_back(InvoiceNode{GInvoice{0, 0, "INV-A1-1"}, {}});
        aOrd1.Children<GInvoice>().push_back(InvoiceNode{GInvoice{0, 0, "INV-A1-2"}, {}});
        OrderNode aOrd2{GOrder{0, 0, "A-2", 20.0}, {}};
        aliceTree.Children<GOrder>().push_back(std::move(aOrd1));
        aliceTree.Children<GOrder>().push_back(std::move(aOrd2));
        aliceTree.Children<GNote>().push_back(NoteNode{GNote{0, 0, "Gold"}, {}});
        db.WriteGraph(aliceTree);

        GCustomer bob{0, "Bob"};
        db.Table<GCustomer>().Write(bob);

        CustomerNode carolTree;
        carolTree.value = GCustomer{0, "Carol"};
        OrderNode cOrd{GOrder{0, 0, "C-1", 30.0}, {}};
        cOrd.Children<GInvoice>().push_back(InvoiceNode{GInvoice{0, 0, "INV-C1"}, {}});
        carolTree.Children<GOrder>().push_back(std::move(cOrd));
        db.WriteGraph(carolTree);

        // Multi-level eager LoadGraph (3 levels + 2 sibling branches)
        const auto allCustomers = db.Table<GCustomer>().OrderBy(&GCustomer::id).All();
        const auto graph = db.LoadGraph(
            allCustomers,
            tessera::Include<GOrder>(tessera::Include<GInvoice>()),
            tessera::Include<GNote>());

        ASSERT_EQ(graph.size(), 3U);

        // Alice
        EXPECT_EQ(graph[0].value.name, "Alice");
        ASSERT_EQ(graph[0].Children<GOrder>().size(), 2U);
        EXPECT_EQ(graph[0].Children<GOrder>()[0].Children<GInvoice>().size(), 2U);
        EXPECT_EQ(graph[0].Children<GOrder>()[1].Children<GInvoice>().size(), 0U);
        ASSERT_EQ(graph[0].Children<GNote>().size(), 1U);
        EXPECT_EQ(graph[0].Children<GNote>()[0].value.body, "Gold");

        // Bob (no children)
        EXPECT_EQ(graph[1].value.name, "Bob");
        EXPECT_TRUE(graph[1].Children<GOrder>().empty());
        EXPECT_TRUE(graph[1].Children<GNote>().empty());

        // Carol
        EXPECT_EQ(graph[2].value.name, "Carol");
        ASSERT_EQ(graph[2].Children<GOrder>().size(), 1U);
        ASSERT_EQ(graph[2].Children<GOrder>()[0].Children<GInvoice>().size(), 1U);
        EXPECT_EQ(graph[2].Children<GOrder>()[0].Children<GInvoice>()[0].value.invoiceNo, "INV-C1");

        // Single-parent LoadGraph overload
        const auto singleAlice = db.LoadGraph(aliceTree.value, tessera::Include<GOrder>());
        EXPECT_EQ(singleAlice.value.name, "Alice");
        EXPECT_EQ(singleAlice.Children<GOrder>().size(), 2U);

        // Multi-FK IncludeOn loading outbound and inbound routes on same Hub
        GHub fra{0, "FRA"};
        GHub muc{0, "MUC"};
        db.Table<GHub>().Write(fra);
        db.Table<GHub>().Write(muc);
        db.Table<GRoute>().Write(GRoute{0, fra.id, muc.id, "FRA->MUC"});
        db.Table<GRoute>().Write(GRoute{0, muc.id, fra.id, "MUC->FRA"});

        const auto hubGraph = db.LoadGraph(
            fra,
            tessera::IncludeOn(&GRoute::originHubId, &GHub::id),
            tessera::IncludeOn(&GRoute::destHubId, &GHub::id));
        ASSERT_EQ(hubGraph.ChildrenAt<0>().size(), 1U);
        EXPECT_EQ(hubGraph.ChildrenAt<0>()[0].value.label, "FRA->MUC");
        ASSERT_EQ(hubGraph.ChildrenAt<1>().size(), 1U);
        EXPECT_EQ(hubGraph.ChildrenAt<1>()[0].value.label, "MUC->FRA");

        // ReadOnlyDatabase::LoadGraph
        tessera::ReadOnlyDatabase<> roDb(tmpPath);
        const auto roGraph = roDb.LoadGraph(
            roDb.Table<GCustomer>().OrderBy(&GCustomer::id).All(),
            tessera::Include<GOrder>(tessera::Include<GInvoice>()));
        ASSERT_EQ(roGraph.size(), 3U);
        EXPECT_EQ(roGraph[0].Children<GOrder>()[0].Children<GInvoice>().size(), 2U);
    }

    std::filesystem::remove(tmpPath, ec);
    std::filesystem::remove(tmpPath + "-wal", ec);
    std::filesystem::remove(tmpPath + "-shm", ec);
}

TEST(Phase10Tier4GraphsTest, Tier4BZeroNPlusOneQueryCountVerification)
{
    tessera::Database<tessera::MockDriver<tessera::PostgresDialect>> pgDb("mock://pg");

    // Script 1st query (Orders for 3 customers) returning 2 orders
    pgDb.Backend().EnqueueRows({
        {tessera::MockValue::Int(10), tessera::MockValue::Int(1), tessera::MockValue::Text("O1"),
         tessera::MockValue::Real(50.0)},
        {tessera::MockValue::Int(11), tessera::MockValue::Int(3), tessera::MockValue::Text("O2"),
         tessera::MockValue::Real(75.0)},
    });
    // Script 2nd query (Invoices for those 2 orders) returning 1 invoice
    pgDb.Backend().EnqueueRows({
        {tessera::MockValue::Int(100), tessera::MockValue::Int(10), tessera::MockValue::Text("INV-10")},
    });

    const std::vector<GCustomer> customers{{1, "A"}, {2, "B"}, {3, "C"}};
    const auto graph = pgDb.LoadGraph(customers, tessera::Include<GOrder>(tessera::Include<GInvoice>()));

    // Exactly 2 SQL queries total (1 per level), never N+1!
    ASSERT_EQ(pgDb.Backend().History().size(), 2U);
    EXPECT_NE(pgDb.Backend().History()[0].sql.find("WHERE \"customer_id\" IN ($1, $2, $3);"), std::string::npos);
    EXPECT_NE(pgDb.Backend().History()[1].sql.find("WHERE \"order_id\" IN ($1, $2);"), std::string::npos);

    ASSERT_EQ(graph.size(), 3U);
    ASSERT_EQ(graph[0].Children<GOrder>().size(), 1U);
    ASSERT_EQ(graph[0].Children<GOrder>()[0].Children<GInvoice>().size(), 1U);
    EXPECT_EQ(graph[0].Children<GOrder>()[0].Children<GInvoice>()[0].value.invoiceNo, "INV-10");
    EXPECT_TRUE(graph[1].Children<GOrder>().empty());
    ASSERT_EQ(graph[2].Children<GOrder>().size(), 1U);
    EXPECT_TRUE(graph[2].Children<GOrder>()[0].Children<GInvoice>().empty());
}

// =============================================================================
// 4C: Many-to-Many (M:N) Join-Table Helpers
// =============================================================================

TEST(Phase10Tier4GraphsTest, Tier4CManyToManyLinkUnlinkSyncFindAndPreload)
{
    const auto tmpPath =
        (std::filesystem::temp_directory_path() / "tessera_phase10_m2m.db").string();
    std::error_code ec;
    std::filesystem::remove(tmpPath, ec);
    std::filesystem::remove(tmpPath + "-wal", ec);
    std::filesystem::remove(tmpPath + "-shm", ec);

    {
        tessera::Database db(tmpPath);
        db.Initialize<GArticle>();
        db.Initialize<GTag>();
        db.Initialize<GArticleTag>();

        GArticle a1{0, "Zero-Overhead C++20"};
        GArticle a2{0, "SQLite WAL Deep Dive"};
        GArticle a3{0, "Untagged Draft"};
        db.Table<GArticle>().Write(a1);
        db.Table<GArticle>().Write(a2);
        db.Table<GArticle>().Write(a3);

        GTag tCpp{0, "cpp20"};
        GTag tDb{0, "databases"};
        GTag tPerf{0, "performance"};
        db.Table<GTag>().Write(tCpp);
        db.Table<GTag>().Write(tDb);
        db.Table<GTag>().Write(tPerf);

        // Idempotent Link
        db.Link<GArticleTag>(a1, tCpp);
        db.Link<GArticleTag>(a1, tCpp); // duplicate link is idempotent (DO NOTHING)
        db.Link<GArticleTag>(a1, tPerf);
        db.Link<GArticleTag>(a2, tDb);
        db.Link<GArticleTag>(a2, tPerf);
        EXPECT_EQ(db.Table<GArticleTag>().Count(), 4);

        // FindRelatedThrough in both directions
        const auto a1Tags = db.FindRelatedThrough<GTag, GArticleTag>(a1);
        EXPECT_EQ(a1Tags.size(), 2U);
        EXPECT_TRUE((db.FindRelatedThrough<GTag, GArticleTag>(a3).empty()));

        const auto perfArticles = db.FindRelatedThrough<GArticle, GArticleTag>(tPerf);
        EXPECT_EQ(perfArticles.size(), 2U);

        // PreloadThrough (N+1-free batched lookup, including empty & duplicate source)
        const auto tagsByArticle = db.PreloadThrough<GTag, GArticleTag>(std::vector<GArticle>{a1, a3, a2, a1});
        ASSERT_EQ(tagsByArticle.size(), 4U);
        EXPECT_EQ(tagsByArticle[0].size(), 2U);
        EXPECT_TRUE(tagsByArticle[1].empty());
        EXPECT_EQ(tagsByArticle[2].size(), 2U);
        EXPECT_EQ(tagsByArticle[3].size(), 2U);

        // ReadOnlyDatabase supports FindRelatedThrough & PreloadThrough
        tessera::ReadOnlyDatabase<> roDb(tmpPath);
        EXPECT_EQ((roDb.FindRelatedThrough<GTag, GArticleTag>(a1).size()), 2U);
        const auto roPreloaded = roDb.PreloadThrough<GTag, GArticleTag>(std::vector<GArticle>{a1, a2, a3});
        ASSERT_EQ(roPreloaded.size(), 3U);
        EXPECT_EQ(roPreloaded[0].size(), 2U);
        EXPECT_EQ(roPreloaded[1].size(), 2U);
        EXPECT_TRUE(roPreloaded[2].empty());

        // Unlink
        EXPECT_EQ(db.Unlink<GArticleTag>(a1, tPerf), 1);
        EXPECT_EQ(db.Unlink<GArticleTag>(a1, tPerf), 0); // already removed
        EXPECT_EQ((db.FindRelatedThrough<GTag, GArticleTag>(a1).size()), 1U);

        // SyncLinks replaces links atomically (and tolerates duplicate targets in input)
        db.SyncLinks<GArticleTag>(a1, std::vector<GTag>{tDb, tPerf, tDb});
        const auto synced = db.FindRelatedThrough<GTag, GArticleTag>(a1);
        ASSERT_EQ(synced.size(), 2U);
        EXPECT_EQ((db.FindRelatedThrough<GTag, GArticleTag>(a2).size()), 2U); // a2 unaffected
    }

    std::filesystem::remove(tmpPath, ec);
    std::filesystem::remove(tmpPath + "-wal", ec);
    std::filesystem::remove(tmpPath + "-shm", ec);
}

TEST(Phase10Tier4GraphsTest, Tier4CMultiDialectManyToManySqlVerification)
{
    // PostgreSQL dialect: verify 1-query PreloadThrough with $1, $2
    tessera::Database<tessera::MockDriver<tessera::PostgresDialect>> pgDb("mock://pg");
    (void)pgDb.PreloadThrough<GTag, GArticleTag>(std::vector<GArticle>{{1, "A"}, {2, "B"}});
    ASSERT_EQ(pgDb.Backend().History().size(), 1U);
    EXPECT_NE(pgDb.Backend().History()[0].sql.find(
                  "INNER JOIN \"public\".\"g_article_tags\" ON \"g_article_tags\".\"tag_id\" = \"g_tags\".\"id\" "
                  "WHERE \"g_article_tags\".\"article_id\" IN ($1, $2);"),
              std::string::npos);

    // MySQL dialect: verify backtick-quoted Link upsert & FindRelatedThrough
    tessera::Database<tessera::MockDriver<tessera::MysqlDialect>> myDb("mock://mysql");
    myDb.StageLink<GArticleTag>(GArticle{1, "A"}, GTag{2, "cpp"});
    ASSERT_EQ(myDb.Backend().History().size(), 1U);
    EXPECT_NE(myDb.Backend().History()[0].sql.find("ON DUPLICATE KEY UPDATE `article_id` = `article_id`;"),
              std::string::npos);

    myDb.Backend().ClearHistory();
    (void)myDb.FindRelatedThrough<GTag, GArticleTag>(GArticle{1, "A"});
    ASSERT_EQ(myDb.Backend().History().size(), 1U);
    EXPECT_NE(myDb.Backend().History()[0].sql.find(
                  "INNER JOIN `g_article_tags` ON `g_article_tags`.`tag_id` = `g_tags`.`id` "
                  "WHERE `g_article_tags`.`article_id` = ?;"),
              std::string::npos);
}
