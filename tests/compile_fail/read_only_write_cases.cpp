// SPDX-License-Identifier: GPL-3.0-only OR LicenseRef-Tessera-Commercial

#include "tessera/tessera.hpp"

#include <string>
#include <vector>

struct RoItem
{
    int64_t id{};
    std::string name;
};

struct RoChild
{
    int64_t id{};
    int64_t parentId{};
};

struct RoLink
{
    int64_t itemId{};
    int64_t childId{};
};

TESSERA_TABLE(RoItem, "ro_items",
              TESSERA_FIELD(&RoItem::id, tessera::PRIMARY_KEY),
              TESSERA_FIELD(&RoItem::name))

TESSERA_TABLE(RoChild, "ro_children",
              TESSERA_FIELD(&RoChild::id, tessera::PRIMARY_KEY),
              TESSERA_FIELD(&RoChild::parentId))
TESSERA_CONSTRAINTS(RoChild, TESSERA_FOREIGN_KEY(&RoChild::parentId, &RoItem::id))

TESSERA_TABLE(RoLink, "ro_links",
              TESSERA_FIELD(&RoLink::itemId, tessera::PRIMARY_KEY),
              TESSERA_FIELD(&RoLink::childId, tessera::PRIMARY_KEY))
TESSERA_CONSTRAINTS(RoLink,
                    TESSERA_FOREIGN_KEY(&RoLink::itemId, &RoItem::id),
                    TESSERA_FOREIGN_KEY(&RoLink::childId, &RoChild::id))

int main()
{
    tessera::ReadOnlyDatabase ro("/tmp/nonexistent.db");
    auto tbl = ro.Table<RoItem>();
#if defined(CASE_RO_TABLE_WRITE)
    tbl.Write(RoItem{1, "x"});
#elif defined(CASE_RO_QUERY_DELETE)
    (void)tbl.Where(tessera::Col(&RoItem::id) == int64_t{1}).Delete();
#elif defined(CASE_RO_QUERY_UPDATE)
    (void)tbl.Where(tessera::Col(&RoItem::id) == int64_t{1}).Update(tessera::Set(&RoItem::name, "y"));
#elif defined(CASE_RO_DB_EXEC_RAW)
    ro.ExecRaw("DELETE FROM ro_items;");
#elif defined(CASE_RO_WRITE_GRAPH)
    RoItem parent{1, "x"};
    std::vector<RoChild> children{{1, 1}};
    ro.WriteWithChildren(parent, children);
#elif defined(CASE_RO_LINK)
    ro.Link<RoLink>(RoItem{1, "x"}, RoChild{2, 1});
#endif
    return 0;
}
