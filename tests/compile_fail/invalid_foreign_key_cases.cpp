// SPDX-License-Identifier: GPL-3.0-only OR LicenseRef-Tessera-Commercial

#include "tessera/tessera.hpp"

#include <cstdint>
#include <string>

struct ParentRow
{
    int64_t id{};
    std::string code;
};

struct UnrelatedRow
{
    int64_t id{};
    std::string label;
};

struct MultiFkChild
{
    int64_t id{};
    int64_t firstParentId{};
    int64_t secondParentId{};
};

TESSERA_TABLE(ParentRow, "parent_rows",
              TESSERA_FIELD(&ParentRow::id, tessera::PRIMARY_KEY),
              TESSERA_FIELD(&ParentRow::code))

TESSERA_TABLE(UnrelatedRow, "unrelated_rows",
              TESSERA_FIELD(&UnrelatedRow::id, tessera::PRIMARY_KEY),
              TESSERA_FIELD(&UnrelatedRow::label))

TESSERA_TABLE(MultiFkChild, "multi_fk_children",
              TESSERA_FIELD(&MultiFkChild::id, tessera::PRIMARY_KEY),
              TESSERA_FIELD(&MultiFkChild::firstParentId),
              TESSERA_FIELD(&MultiFkChild::secondParentId))
TESSERA_CONSTRAINTS(MultiFkChild,
                    TESSERA_FOREIGN_KEY(&MultiFkChild::firstParentId, &ParentRow::id),
                    TESSERA_FOREIGN_KEY(&MultiFkChild::secondParentId, &ParentRow::id))

#if defined(CASE_FK_TYPE_MISMATCH)
struct BadTypeChild
{
    int64_t id{};
    std::string parentIdAsString;
};
TESSERA_TABLE(BadTypeChild, "bad_type_children",
              TESSERA_FIELD(&BadTypeChild::id, tessera::PRIMARY_KEY),
              TESSERA_FIELD(&BadTypeChild::parentIdAsString))
TESSERA_CONSTRAINTS(BadTypeChild, TESSERA_FOREIGN_KEY(&BadTypeChild::parentIdAsString, &ParentRow::id))
#elif defined(CASE_COMPOSITE_FK_ARITY_MISMATCH)
struct BadArityChild
{
    int64_t id{};
    int64_t a{};
    std::string b;
};
TESSERA_TABLE(BadArityChild, "bad_arity_children",
              TESSERA_FIELD(&BadArityChild::id, tessera::PRIMARY_KEY),
              TESSERA_FIELD(&BadArityChild::a),
              TESSERA_FIELD(&BadArityChild::b))
TESSERA_CONSTRAINTS(BadArityChild,
                    TESSERA_FOREIGN_KEY(tessera::FkColumns(&BadArityChild::a, &BadArityChild::b),
                                        tessera::FkColumns(&ParentRow::id)))
#endif

int main()
{
    tessera::Database db(":memory:");
#if defined(CASE_INFERRED_JOIN_NO_FK)
    (void)db.Join<ParentRow, UnrelatedRow>();
#elif defined(CASE_INFERRED_JOIN_AMBIGUOUS_FK)
    (void)db.Join<ParentRow, MultiFkChild>();
#elif defined(CASE_DUPLICATE_JOIN_TABLE)
    (void)db.From<ParentRow>().InnerJoin<ParentRow>(&ParentRow::id, &ParentRow::id);
#endif
    return 0;
}
