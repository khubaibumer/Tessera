// SPDX-License-Identifier: GPL-3.0-only OR LicenseRef-Tessera-Commercial

#include "tessera/tessera.hpp"

#include <string>

struct RoItem
{
    int64_t id{};
    std::string name;
};

TESSERA_TABLE(RoItem, "ro_items",
              TESSERA_FIELD(&RoItem::id, tessera::PRIMARY_KEY),
              TESSERA_FIELD(&RoItem::name))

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
#endif
    return 0;
}
