// SPDX-License-Identifier: GPL-3.0-only OR LicenseRef-Tessera-Commercial
#pragma once

/// @file relations.hpp
/// @brief Zero-overhead foreign-key relationship lookups (FindRelated, FindParent) and batched N+1-free Preload.

#include "../dialect/sql_builder.hpp"
#include "../orm/database.hpp"
#include "../schema/foreign_key_traits.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <map>
#include <optional>
#include <string>
#include <tuple>
#include <type_traits>
#include <utility>
#include <vector>

/// @cond INTERNAL
namespace tessera::detail
{
    template <MappedTable T, SqlDialect Dialect>
    [[nodiscard]] const std::string &SelectAllColumnsPrefix()
    {
        static const std::string prefix = []
        {
            SqlBuilder<Dialect> b(128);
            b.Raw("SELECT ");
            bool first = true;
            ForEach(TableTraits<T>::fields, [&](const auto &field)
            {
                if (!first)
                {
                    b.Raw(", ");
                }
                first = false;
                b.Ident(field.name);
            });
            b.Raw(" FROM ").QualifiedTable(TableTraits<T>::name, false);
            return std::move(b).Finish();
        }();
        return prefix;
    }

    template <MappedTable T, RowReader Reader>
    [[nodiscard]] T ExtractMappedRow(const Reader &reader)
    {
        T item{};
        int col = 0;
        ForEach(TableTraits<T>::fields, [&](const auto &field)
        {
            item.*(field.member_ptr) = ExtractField(field, reader, col++);
        });
        return item;
    }

    template <typename T>
    [[nodiscard]] bool HasKeyValue(const T &val) noexcept
    {
        if constexpr (is_optional_v<std::decay_t<T>>)
        {
            return val.has_value();
        }
        else
        {
            return true;
        }
    }

    template <typename T>
    [[nodiscard]] const auto &UnwrapKeyValue(const T &val) noexcept
    {
        if constexpr (is_optional_v<std::decay_t<T>>)
        {
            return *val;
        }
        else
        {
            return val;
        }
    }

    template <typename TargetType, typename SourceType>
    [[nodiscard]] TargetType ConvertKeyValue(const SourceType &val)
    {
        using CleanTarget = std::decay_t<UnwrapOptionalT<TargetType>>;
        const auto &unwrapped = UnwrapKeyValue(val);
        if constexpr (std::is_same_v<CleanTarget, std::decay_t<decltype(unwrapped)>>)
        {
            return unwrapped;
        }
        else
        {
            return static_cast<CleanTarget>(unwrapped);
        }
    }

    template <typename ChildMember, typename ParentMember>
    using CanonicalKeyElementT = std::common_type_t<
        std::decay_t<UnwrapOptionalT<member_value_t<ChildMember>>>,
        std::decay_t<UnwrapOptionalT<member_value_t<ParentMember>>>>;

    template <typename ChildTuple, typename ParentTuple, size_t... Is>
    auto MakeCanonicalKeyTupleType(std::index_sequence<Is...>)
        -> std::tuple<CanonicalKeyElementT<std::tuple_element_t<Is, ChildTuple>,
                                           std::tuple_element_t<Is, ParentTuple>>...>;

    template <typename ChildTuple, typename ParentTuple>
    using CanonicalKeyTupleT = decltype(MakeCanonicalKeyTupleType<ChildTuple, ParentTuple>(
        std::make_index_sequence<std::tuple_size_v<ChildTuple>>{}));

    template <typename KeyTuple, typename SourceObj, typename MemberTuple>
    [[nodiscard]] std::optional<KeyTuple> ExtractCanonicalKey(const SourceObj &obj, const MemberTuple &members)
    {
        constexpr size_t kArity = std::tuple_size_v<MemberTuple>;
        bool allPresent = true;
        [&]<size_t... Is>(std::index_sequence<Is...>)
        {
            ((allPresent = allPresent && HasKeyValue(obj.*(std::get<Is>(members)))), ...);
        }(std::make_index_sequence<kArity>{});

        if (!allPresent)
        {
            return std::nullopt;
        }

        return [&]<size_t... Is>(std::index_sequence<Is...>)
        {
            return KeyTuple{ConvertKeyValue<std::tuple_element_t<Is, KeyTuple>>(obj.*(std::get<Is>(members)))...};
        }(std::make_index_sequence<kArity>{});
    }

    template <MappedTable TargetTable, typename MemberTuple, typename KeyTuple, ParameterBinder Binder>
    void BindCanonicalKey(const MemberTuple &members, const KeyTuple &key, Binder &binder, int &bindIndex)
    {
        constexpr size_t kArity = std::tuple_size_v<MemberTuple>;
        [&]<size_t... Is>(std::index_sequence<Is...>)
        {
            auto bindOne = [&]<size_t I>()
            {
                const auto member = std::get<I>(members);
                using FieldVal = std::decay_t<UnwrapOptionalT<member_value_t<decltype(member)>>>;
                const auto converted = ConvertKeyValue<FieldVal>(std::get<I>(key));
                BindMember<TargetTable>(member, binder, bindIndex++, converted);
            };
            (bindOne.template operator()<Is>(), ...);
        }(std::make_index_sequence<kArity>{});
    }

    template <MappedTable TargetTable, typename MemberTuple, SqlDialect Dialect>
    [[nodiscard]] std::string BuildBatchKeyLookupSql(const MemberTuple &members, size_t batchSize)
    {
        constexpr size_t kArity = std::tuple_size_v<MemberTuple>;
        std::array<const char *, kArity> colNames{};
        [&]<size_t... Is>(std::index_sequence<Is...>)
        {
            auto resolve = [&]<size_t I>()
            {
                VisitField<TargetTable>(std::get<I>(members), [&](const auto &f) { colNames[I] = f.name; });
            };
            (resolve.template operator()<Is>(), ...);
        }(std::make_index_sequence<kArity>{});

        SqlBuilder<Dialect> b(256);
        b.Raw(SelectAllColumnsPrefix<TargetTable, Dialect>()).Raw(" WHERE ");

        if constexpr (kArity == 1)
        {
            b.Ident(colNames[0]).Raw(" IN (");
            for (size_t i = 0; i < batchSize; ++i)
            {
                if (i != 0)
                {
                    b.Raw(", ");
                }
                b.Param();
            }
            b.Raw(");");
        }
        else
        {
            for (size_t i = 0; i < batchSize; ++i)
            {
                if (i != 0)
                {
                    b.Raw(" OR ");
                }
                b.Raw('(');
                for (size_t c = 0; c < kArity; ++c)
                {
                    if (c != 0)
                    {
                        b.Raw(" AND ");
                    }
                    b.Ident(colNames[c]).Raw(" = ").Param();
                }
                b.Raw(')');
            }
            b.Raw(';');
        }
        return std::move(b).Finish();
    }

    template <MappedTable Child, MappedTable Parent, DatabaseDriverConcept Driver, typename ChildTuple, typename ParentTuple>
    [[nodiscard]] std::vector<Child> FindRelatedImpl(Database<Driver> &db,
                                                     const Parent &parent,
                                                     const ChildTuple &childMembers,
                                                     const ParentTuple &parentMembers)
    {
        using Dialect = typename Driver::dialect_type;
        using KeyTuple = CanonicalKeyTupleT<ChildTuple, ParentTuple>;
        constexpr size_t kArity = std::tuple_size_v<ChildTuple>;

        const auto keyOpt = ExtractCanonicalKey<KeyTuple>(parent, parentMembers);
        if (!keyOpt.has_value())
        {
            return {};
        }

        SqlBuilder<Dialect> b(192);
        b.Raw(SelectAllColumnsPrefix<Child, Dialect>()).Raw(" WHERE ");
        [&]<size_t... Is>(std::index_sequence<Is...>)
        {
            auto appendCond = [&]<size_t I>()
            {
                if constexpr (I != 0)
                {
                    b.Raw(" AND ");
                }
                const char *colName = nullptr;
                VisitField<Child>(std::get<I>(childMembers), [&](const auto &f) { colName = f.name; });
                b.Ident(colName).Raw(" = ").Param();
            };
            (appendCond.template operator()<Is>(), ...);
        }(std::make_index_sequence<kArity>{});
        b.Raw(';');

        auto lock = db.LockRead();
        auto stmt = db.AcquireStatement(b.View());
        int bindIndex = 1;
        BindCanonicalKey<Child>(childMembers, *keyOpt, stmt.Binder(), bindIndex);

        std::vector<Child> rows;
        while (stmt.Step() == StepResult::Row)
        {
            rows.push_back(ExtractMappedRow<Child>(stmt.Reader()));
        }
        return rows;
    }

    template <MappedTable Parent, MappedTable Child, DatabaseDriverConcept Driver, typename ChildTuple, typename ParentTuple>
    [[nodiscard]] std::optional<Parent> FindParentImpl(Database<Driver> &db,
                                                       const Child &child,
                                                       const ChildTuple &childMembers,
                                                       const ParentTuple &parentMembers)
    {
        using Dialect = typename Driver::dialect_type;
        using KeyTuple = CanonicalKeyTupleT<ChildTuple, ParentTuple>;
        constexpr size_t kArity = std::tuple_size_v<ParentTuple>;

        const auto keyOpt = ExtractCanonicalKey<KeyTuple>(child, childMembers);
        if (!keyOpt.has_value())
        {
            return std::nullopt;
        }

        SqlBuilder<Dialect> b(192);
        b.Raw(SelectAllColumnsPrefix<Parent, Dialect>()).Raw(" WHERE ");
        [&]<size_t... Is>(std::index_sequence<Is...>)
        {
            auto appendCond = [&]<size_t I>()
            {
                if constexpr (I != 0)
                {
                    b.Raw(" AND ");
                }
                const char *colName = nullptr;
                VisitField<Parent>(std::get<I>(parentMembers), [&](const auto &f) { colName = f.name; });
                b.Ident(colName).Raw(" = ").Param();
            };
            (appendCond.template operator()<Is>(), ...);
        }(std::make_index_sequence<kArity>{});
        b.Pagination(size_t{1}, std::nullopt).Raw(';');

        auto lock = db.LockRead();
        auto stmt = db.AcquireStatement(b.View());
        int bindIndex = 1;
        BindCanonicalKey<Parent>(parentMembers, *keyOpt, stmt.Binder(), bindIndex);

        if (stmt.Step() != StepResult::Row)
        {
            return std::nullopt;
        }
        return ExtractMappedRow<Parent>(stmt.Reader());
    }

    template <MappedTable Child, MappedTable Parent, DatabaseDriverConcept Driver, typename ChildTuple, typename ParentTuple>
    [[nodiscard]] std::vector<std::vector<Child>> PreloadImpl(Database<Driver> &db,
                                                              const std::vector<Parent> &parents,
                                                              const ChildTuple &childMembers,
                                                              const ParentTuple &parentMembers)
    {
        using Dialect = typename Driver::dialect_type;
        using KeyTuple = CanonicalKeyTupleT<ChildTuple, ParentTuple>;
        constexpr size_t kArity = std::tuple_size_v<ChildTuple>;

        std::vector<std::vector<Child>> grouped(parents.size());
        if (parents.empty())
        {
            return grouped;
        }

        std::map<KeyTuple, std::vector<size_t>> indicesByKey;
        std::vector<KeyTuple> uniqueKeys;
        uniqueKeys.reserve(parents.size());

        for (size_t i = 0; i < parents.size(); ++i)
        {
            if (auto keyOpt = ExtractCanonicalKey<KeyTuple>(parents[i], parentMembers); keyOpt.has_value())
            {
                auto [it, inserted] = indicesByKey.try_emplace(*keyOpt);
                if (inserted)
                {
                    uniqueKeys.push_back(*keyOpt);
                }
                it->second.push_back(i);
            }
        }

        if (uniqueKeys.empty())
        {
            return grouped;
        }

        constexpr size_t kMaxParamsPerBatch = 400;
        const size_t maxKeysPerBatch = std::max<size_t>(1, kMaxParamsPerBatch / kArity);

        auto lock = db.LockRead();
        for (size_t offset = 0; offset < uniqueKeys.size(); offset += maxKeysPerBatch)
        {
            const size_t batchCount = std::min(maxKeysPerBatch, uniqueKeys.size() - offset);
            const std::string sql = BuildBatchKeyLookupSql<Child, ChildTuple, Dialect>(childMembers, batchCount);
            auto stmt = db.AcquireStatement(sql);

            int bindIndex = 1;
            for (size_t k = 0; k < batchCount; ++k)
            {
                BindCanonicalKey<Child>(childMembers, uniqueKeys[offset + k], stmt.Binder(), bindIndex);
            }

            while (stmt.Step() == StepResult::Row)
            {
                Child row = ExtractMappedRow<Child>(stmt.Reader());
                if (auto rowKey = ExtractCanonicalKey<KeyTuple>(row, childMembers); rowKey.has_value())
                {
                    if (const auto it = indicesByKey.find(*rowKey); it != indicesByKey.end())
                    {
                        const auto &targets = it->second;
                        for (size_t t = 0; t + 1 < targets.size(); ++t)
                        {
                            grouped[targets[t]].push_back(row);
                        }
                        grouped[targets.back()].push_back(std::move(row));
                    }
                }
            }
        }

        return grouped;
    }

    template <MappedTable Parent, MappedTable Child, DatabaseDriverConcept Driver, typename ChildTuple, typename ParentTuple>
    [[nodiscard]] std::vector<std::optional<Parent>> PreloadParentsImpl(Database<Driver> &db,
                                                                        const std::vector<Child> &children,
                                                                        const ChildTuple &childMembers,
                                                                        const ParentTuple &parentMembers)
    {
        using Dialect = typename Driver::dialect_type;
        using KeyTuple = CanonicalKeyTupleT<ChildTuple, ParentTuple>;
        constexpr size_t kArity = std::tuple_size_v<ParentTuple>;

        std::vector<std::optional<Parent>> result(children.size());
        if (children.empty())
        {
            return result;
        }

        std::map<KeyTuple, std::vector<size_t>> indicesByKey;
        std::vector<KeyTuple> uniqueKeys;
        uniqueKeys.reserve(children.size());

        for (size_t i = 0; i < children.size(); ++i)
        {
            if (auto keyOpt = ExtractCanonicalKey<KeyTuple>(children[i], childMembers); keyOpt.has_value())
            {
                auto [it, inserted] = indicesByKey.try_emplace(*keyOpt);
                if (inserted)
                {
                    uniqueKeys.push_back(*keyOpt);
                }
                it->second.push_back(i);
            }
        }

        if (uniqueKeys.empty())
        {
            return result;
        }

        constexpr size_t kMaxParamsPerBatch = 400;
        const size_t maxKeysPerBatch = std::max<size_t>(1, kMaxParamsPerBatch / kArity);

        auto lock = db.LockRead();
        for (size_t offset = 0; offset < uniqueKeys.size(); offset += maxKeysPerBatch)
        {
            const size_t batchCount = std::min(maxKeysPerBatch, uniqueKeys.size() - offset);
            const std::string sql = BuildBatchKeyLookupSql<Parent, ParentTuple, Dialect>(parentMembers, batchCount);
            auto stmt = db.AcquireStatement(sql);

            int bindIndex = 1;
            for (size_t k = 0; k < batchCount; ++k)
            {
                BindCanonicalKey<Parent>(parentMembers, uniqueKeys[offset + k], stmt.Binder(), bindIndex);
            }

            while (stmt.Step() == StepResult::Row)
            {
                Parent parentRow = ExtractMappedRow<Parent>(stmt.Reader());
                if (auto rowKey = ExtractCanonicalKey<KeyTuple>(parentRow, parentMembers); rowKey.has_value())
                {
                    if (const auto it = indicesByKey.find(*rowKey); it != indicesByKey.end())
                    {
                        const auto &targets = it->second;
                        for (size_t t = 0; t + 1 < targets.size(); ++t)
                        {
                            result[targets[t]] = parentRow;
                        }
                        result[targets.back()] = std::move(parentRow);
                    }
                }
            }
        }

        return result;
    }
} // namespace tessera::detail
/// @endcond

namespace tessera
{
    template <DatabaseDriverConcept Driver>
    template <MappedTable Child, MappedTable Parent>
    inline std::vector<Child> Database<Driver>::FindRelated(const Parent &parent)
    {
        constexpr auto fk = detail::GetUniqueForeignKey<Child, Parent>();
        return detail::FindRelatedImpl<Child, Parent>(
            *this, parent, detail::ForeignKeyChildMembers(fk), detail::ForeignKeyParentMembers(fk));
    }

    template <DatabaseDriverConcept Driver>
    template <MappedTable Child, MappedTable Parent, typename ChildMember, typename ParentMember>
    inline std::vector<Child> Database<Driver>::FindRelated(const Parent &parent,
                                                            ChildMember Child::*fkMember,
                                                            ParentMember Parent::*refMember)
    {
        static_assert(detail::AreForeignKeyTypesCompatible<ChildMember, ParentMember>(),
                      "Foreign key column type is incompatible with referenced parent column type");
        return detail::FindRelatedImpl<Child, Parent>(
            *this, parent, std::make_tuple(fkMember), std::make_tuple(refMember));
    }

    template <DatabaseDriverConcept Driver>
    template <MappedTable Parent, MappedTable Child>
    inline std::optional<Parent> Database<Driver>::FindParent(const Child &child)
    {
        constexpr auto fk = detail::GetUniqueForeignKey<Child, Parent>();
        return detail::FindParentImpl<Parent, Child>(
            *this, child, detail::ForeignKeyChildMembers(fk), detail::ForeignKeyParentMembers(fk));
    }

    template <DatabaseDriverConcept Driver>
    template <MappedTable Parent, MappedTable Child, typename ChildMember, typename ParentMember>
    inline std::optional<Parent> Database<Driver>::FindParent(const Child &child,
                                                              ChildMember Child::*fkMember,
                                                              ParentMember Parent::*refMember)
    {
        static_assert(detail::AreForeignKeyTypesCompatible<ChildMember, ParentMember>(),
                      "Foreign key column type is incompatible with referenced parent column type");
        return detail::FindParentImpl<Parent, Child>(
            *this, child, std::make_tuple(fkMember), std::make_tuple(refMember));
    }

    template <DatabaseDriverConcept Driver>
    template <MappedTable Child, MappedTable Parent>
    inline std::vector<std::vector<Child>> Database<Driver>::Preload(const std::vector<Parent> &parents)
    {
        constexpr auto fk = detail::GetUniqueForeignKey<Child, Parent>();
        return detail::PreloadImpl<Child, Parent>(
            *this, parents, detail::ForeignKeyChildMembers(fk), detail::ForeignKeyParentMembers(fk));
    }

    template <DatabaseDriverConcept Driver>
    template <MappedTable Child, MappedTable Parent, typename ChildMember, typename ParentMember>
    inline std::vector<std::vector<Child>> Database<Driver>::Preload(const std::vector<Parent> &parents,
                                                                     ChildMember Child::*fkMember,
                                                                     ParentMember Parent::*refMember)
    {
        static_assert(detail::AreForeignKeyTypesCompatible<ChildMember, ParentMember>(),
                      "Foreign key column type is incompatible with referenced parent column type");
        return detail::PreloadImpl<Child, Parent>(
            *this, parents, std::make_tuple(fkMember), std::make_tuple(refMember));
    }

    template <DatabaseDriverConcept Driver>
    template <MappedTable Parent, MappedTable Child>
    inline std::vector<std::optional<Parent>> Database<Driver>::PreloadParents(const std::vector<Child> &children)
    {
        constexpr auto fk = detail::GetUniqueForeignKey<Child, Parent>();
        return detail::PreloadParentsImpl<Parent, Child>(
            *this, children, detail::ForeignKeyChildMembers(fk), detail::ForeignKeyParentMembers(fk));
    }

    template <DatabaseDriverConcept Driver>
    template <MappedTable Parent, MappedTable Child, typename ChildMember, typename ParentMember>
    inline std::vector<std::optional<Parent>> Database<Driver>::PreloadParents(const std::vector<Child> &children,
                                                                               ChildMember Child::*fkMember,
                                                                               ParentMember Parent::*refMember)
    {
        static_assert(detail::AreForeignKeyTypesCompatible<ChildMember, ParentMember>(),
                      "Foreign key column type is incompatible with referenced parent column type");
        return detail::PreloadParentsImpl<Parent, Child>(
            *this, children, std::make_tuple(fkMember), std::make_tuple(refMember));
    }
} // namespace tessera
