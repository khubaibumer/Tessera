// SPDX-License-Identifier: GPL-3.0-only OR LicenseRef-Tessera-Commercial
#pragma once

/// @file foreign_key_traits.hpp
/// @brief Zero-overhead compile-time foreign key discovery and normalization helpers.

#include "../core/metadata.hpp"

#include <cstddef>
#include <string>
#include <tuple>
#include <type_traits>
#include <vector>

/// @cond INTERNAL
namespace tessera::detail
{
    /// @brief True when Constraint is a single or composite foreign key declared on Child referencing Parent.
    template <typename Constraint, typename Child, typename Parent>
    consteval bool IsForeignKeyBetween() noexcept
    {
        using C = std::decay_t<Constraint>;
        if constexpr (IsForeignKeyConstraint<C>::value || IsCompositeForeignKeyConstraint<C>::value)
        {
            return (std::is_same_v<typename C::class_type, Child> ||
                    std::is_base_of_v<typename C::class_type, Child>) &&
                   std::is_same_v<typename C::ref_class_type, Parent>;
        }
        else
        {
            return false;
        }
    }

    /// @brief Counts foreign key constraints declared on Child referencing Parent.
    template <MappedTable Child, MappedTable Parent>
    consteval size_t CountForeignKeys() noexcept
    {
        if constexpr (!has_table_constraints_v<Child>)
        {
            return 0;
        }
        else
        {
            return []<size_t... Is>(std::index_sequence<Is...>) consteval -> size_t
            {
                using ConstraintsTuple = std::decay_t<decltype(TableConstraints<Child>::constraints)>;
                return (size_t{IsForeignKeyBetween<std::tuple_element_t<Is, ConstraintsTuple>, Child, Parent>()} + ... +
                        size_t{0});
            }(std::make_index_sequence<std::tuple_size_v<std::decay_t<decltype(TableConstraints<Child>::constraints)>>>{});
        }
    }

    /// @brief Returns the tuple index of the unique foreign key on Child referencing Parent.
    template <MappedTable Child, MappedTable Parent>
    consteval size_t FindForeignKeyIndex() noexcept
    {
        static_assert(CountForeignKeys<Child, Parent>() == 1,
                      "Expected exactly one TESSERA_FOREIGN_KEY from Child to Parent");
        using ConstraintsTuple = std::decay_t<decltype(TableConstraints<Child>::constraints)>;
        constexpr size_t kSize = std::tuple_size_v<ConstraintsTuple>;
        size_t found = kSize;
        [&]<size_t... Is>(std::index_sequence<Is...>)
        {
            auto check = [&]<size_t I>()
            {
                if constexpr (IsForeignKeyBetween<std::tuple_element_t<I, ConstraintsTuple>, Child, Parent>())
                {
                    found = I;
                }
            };
            (check.template operator()<Is>(), ...);
        }(std::make_index_sequence<kSize>{});
        return found;
    }

    /// @brief Returns the unique ForeignKeyConstraint or CompositeForeignKeyConstraint from Child to Parent.
    template <MappedTable Child, MappedTable Parent>
    constexpr auto GetUniqueForeignKey() noexcept
    {
        static_assert(CountForeignKeys<Child, Parent>() > 0,
                      "No TESSERA_FOREIGN_KEY found from Child table to Parent table");
        static_assert(CountForeignKeys<Child, Parent>() == 1,
                      "Multiple TESSERA_FOREIGN_KEY constraints exist from Child to Parent; specify key columns explicitly");
        return std::get<FindForeignKeyIndex<Child, Parent>()>(TableConstraints<Child>::constraints);
    }

    /// @brief Normalizes single or composite foreign key child members to a std::tuple of member pointers.
    template <typename Constraint>
    constexpr auto ForeignKeyChildMembers(const Constraint &fk) noexcept
    {
        using C = std::decay_t<Constraint>;
        if constexpr (IsForeignKeyConstraint<C>::value)
        {
            return std::make_tuple(fk.member);
        }
        else
        {
            static_assert(IsCompositeForeignKeyConstraint<C>::value, "Expected a foreign key constraint");
            return fk.members;
        }
    }

    /// @brief Normalizes single or composite foreign key parent members to a std::tuple of member pointers.
    template <typename Constraint>
    constexpr auto ForeignKeyParentMembers(const Constraint &fk) noexcept
    {
        using C = std::decay_t<Constraint>;
        if constexpr (IsForeignKeyConstraint<C>::value)
        {
            return std::make_tuple(fk.ref_member);
        }
        else
        {
            static_assert(IsCompositeForeignKeyConstraint<C>::value, "Expected a foreign key constraint");
            return fk.ref_members;
        }
    }

    /// @brief Extracts SQL join ON column pairs (existingTable, existingCol, nextTable, nextCol) for an FK constraint.
    template <MappedTable ExistingTable, MappedTable NextTable, typename Constraint, bool NextIsChild>
    [[nodiscard]] std::vector<std::tuple<std::string, std::string, std::string, std::string>>
    ExtractJoinOnPairs(const Constraint &fk)
    {
        const auto childMembers = ForeignKeyChildMembers(fk);
        const auto parentMembers = ForeignKeyParentMembers(fk);
        constexpr size_t kArity = std::tuple_size_v<std::decay_t<decltype(childMembers)>>;

        std::vector<std::tuple<std::string, std::string, std::string, std::string>> pairs;
        pairs.reserve(kArity);

        [&]<size_t... Is>(std::index_sequence<Is...>)
        {
            auto addPair = [&]<size_t I>()
            {
                const auto childMem = std::get<I>(childMembers);
                const auto parentMem = std::get<I>(parentMembers);
                if constexpr (NextIsChild)
                {
                    CheckMemberOperation<ExistingTable>(parentMem, "JOIN");
                    CheckMemberOperation<NextTable>(childMem, "JOIN");
                    const char *existingCol = nullptr;
                    const char *nextCol = nullptr;
                    VisitField<ExistingTable>(parentMem, [&](const auto &f) { existingCol = f.name; });
                    VisitField<NextTable>(childMem, [&](const auto &f) { nextCol = f.name; });
                    pairs.emplace_back(TableTraits<ExistingTable>::name, existingCol,
                                       TableTraits<NextTable>::name, nextCol);
                }
                else
                {
                    CheckMemberOperation<ExistingTable>(childMem, "JOIN");
                    CheckMemberOperation<NextTable>(parentMem, "JOIN");
                    const char *existingCol = nullptr;
                    const char *nextCol = nullptr;
                    VisitField<ExistingTable>(childMem, [&](const auto &f) { existingCol = f.name; });
                    VisitField<NextTable>(parentMem, [&](const auto &f) { nextCol = f.name; });
                    pairs.emplace_back(TableTraits<ExistingTable>::name, existingCol,
                                       TableTraits<NextTable>::name, nextCol);
                }
            };
            (addPair.template operator()<Is>(), ...);
        }(std::make_index_sequence<kArity>{});

        return pairs;
    }

    /// @brief Resolves the unique TESSERA_FOREIGN_KEY linking NextTable with one of ExistingTables... at compile time.
    template <MappedTable NextTable, MappedTable... ExistingTables>
    [[nodiscard]] std::vector<std::tuple<std::string, std::string, std::string, std::string>>
    ResolveInferredJoinOnPairs()
    {
        constexpr size_t kTotalLinks =
            ((CountForeignKeys<NextTable, ExistingTables>() + CountForeignKeys<ExistingTables, NextTable>()) + ... +
             size_t{0});
        static_assert(kTotalLinks > 0,
                      "No TESSERA_FOREIGN_KEY found linking the joined tables; specify join columns explicitly");
        static_assert(kTotalLinks == 1,
                      "Multiple TESSERA_FOREIGN_KEY constraints link the joined tables; specify join columns explicitly");

        std::vector<std::tuple<std::string, std::string, std::string, std::string>> result;
        auto tryTable = [&]<MappedTable Existing>()
        {
            if constexpr (CountForeignKeys<NextTable, Existing>() == 1)
            {
                constexpr auto fk = GetUniqueForeignKey<NextTable, Existing>();
                result = ExtractJoinOnPairs<Existing, NextTable, decltype(fk), true>(fk);
            }
            else if constexpr (CountForeignKeys<Existing, NextTable>() == 1)
            {
                constexpr auto fk = GetUniqueForeignKey<Existing, NextTable>();
                result = ExtractJoinOnPairs<Existing, NextTable, decltype(fk), false>(fk);
            }
        };
        (tryTable.template operator()<ExistingTables>(), ...);
        return result;
    }
} // namespace tessera::detail
/// @endcond
