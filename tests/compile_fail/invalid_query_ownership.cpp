// SPDX-License-Identifier: GPL-3.0-only OR LicenseRef-Tessera-Commercial

#include "tessera/orm/database.hpp"
#include "tessera/orm/table.hpp"

#include <string>

struct TableA
{
    int64_t id{};
    std::string name;
};

struct TableB
{
    int64_t id{};
    std::string name;
};

struct TableC
{
    int64_t id{};
    std::string label;
};

TESSERA_TABLE(TableA, "table_a", TESSERA_FIELD(&TableA::id, tessera::PRIMARY_KEY), TESSERA_FIELD(&TableA::name))
TESSERA_TABLE(TableB, "table_b", TESSERA_FIELD(&TableB::id, tessera::PRIMARY_KEY), TESSERA_FIELD(&TableB::name))
TESSERA_TABLE(TableC, "table_c", TESSERA_FIELD(&TableC::id, tessera::PRIMARY_KEY), TESSERA_FIELD(&TableC::label))

int main()
{
    tessera::Database db(":memory:");
#if defined(CASE_CROSS_TABLE_WHERE)
    (void)db.Table<TableA>().Where(tessera::Col(&TableB::name) == "oops").All();
#elif defined(CASE_CROSS_TABLE_JOIN_WHERE)
    (void)db.Join(&TableA::id, &TableB::id).Where(tessera::Col(&TableC::label) == "oops");
#endif
    return 0;
}
