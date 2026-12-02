// SPDX-License-Identifier: GPL-3.0-only OR LicenseRef-Tessera-Commercial
#pragma once

/// @file tmp.hpp
/// @brief Pure C++20 template metaprogramming utilities (zero external dependencies).

#include <cstddef>
#include <optional>
#include <tuple>
#include <type_traits>
#include <utility>

namespace tessera
{
    /// @brief Primary trait specialized by TESSERA_TABLE for mapped row types.
    template <typename T>
    struct TableTraits;

    /// @brief Primary trait specialized by TESSERA_CONSTRAINTS for table-level constraints.
    template <typename T>
    struct TableConstraints;

    /// @brief Primary trait specialized by TESSERA_SHARED_SEQUENCE for cross-table sequences.
    template <typename T>
    struct SharedSequenceTraits;

    /// @brief Concept satisfied by any type registered with TESSERA_TABLE.
    template <typename T>
    concept MappedTable = requires {
        typename TableTraits<T>::type;
        TableTraits<T>::name;
        TableTraits<T>::fields;
    };

    template <typename T>
    inline constexpr bool is_table_v = MappedTable<T>;

    template <typename T>
    inline constexpr bool has_table_constraints_v = requires { TableConstraints<T>::constraints; };

    template <typename T>
    inline constexpr bool has_shared_sequence_v = requires {
        SharedSequenceTraits<T>::name;
        SharedSequenceTraits<T>::member;
    };

    /// @brief Extracts owning class and member value type from a pointer-to-member.
    template <typename T>
    struct MemberPointerTraits;

    template <typename Class, typename Type>
    struct MemberPointerTraits<Type Class::*>
    {
        using class_type = Class;
        using value_type = Type;
    };

    template <typename MemberPtr>
    using member_class_t = typename MemberPointerTraits<std::decay_t<MemberPtr>>::class_type;

    template <typename MemberPtr>
    using member_value_t = typename MemberPointerTraits<std::decay_t<MemberPtr>>::value_type;

    namespace detail
    {
        template <typename T>
        inline constexpr bool always_false_v = false;

        /// @brief Unwraps std::optional<T> to T while recording optionality.
        template <typename T>
        struct UnwrapOptional
        {
            using type = T;
            static constexpr bool is_optional = false;
        };

        template <typename T>
        struct UnwrapOptional<std::optional<T>>
        {
            using type = T;
            static constexpr bool is_optional = true;
        };

        template <typename T>
        using UnwrapOptionalT = typename UnwrapOptional<std::remove_cvref_t<T>>::type;

        template <typename T>
        inline constexpr bool is_optional_v = UnwrapOptional<std::remove_cvref_t<T>>::is_optional;

        /// @brief Invokes fn(elem) for each element of a tuple in declaration order.
        template <typename Tuple, typename Fn>
        constexpr void ForEach(Tuple &&tuple, Fn &&fn)
        {
            std::apply(
                [&](auto &&...elems)
                {
                    (fn(std::forward<decltype(elems)>(elems)), ...);
                },
                std::forward<Tuple>(tuple));
        }

        /// @brief Invokes fn(std::integral_constant<size_t, I>{}, elem) for each element of a tuple.
        template <typename Tuple, typename Fn>
        constexpr void ForEachIndexed(Tuple &&tuple, Fn &&fn)
        {
            constexpr size_t N = std::tuple_size_v<std::remove_cvref_t<Tuple>>;
            [&]<size_t... Is>(std::index_sequence<Is...>)
            {
                (fn(std::integral_constant<size_t, Is>{}, std::get<Is>(std::forward<Tuple>(tuple))), ...);
            }(std::make_index_sequence<N>{});
        }

        /// @brief Compile-time tuple filter retaining elements where Predicate<Element>::value is true.
        template <template <typename> class Predicate, typename Tuple>
        constexpr auto FilterTuple(const Tuple &tuple)
        {
            constexpr size_t N = std::tuple_size_v<Tuple>;
            return [&]<size_t... Is>(std::index_sequence<Is...>)
            {
                return std::tuple_cat(
                    [&]()
                    {
                        using Elem = std::tuple_element_t<Is, Tuple>;
                        if constexpr (Predicate<Elem>::value)
                        {
                            return std::tuple<Elem>{std::get<Is>(tuple)};
                        }
                        else
                        {
                            return std::tuple<>{};
                        }
                    }()...);
            }(std::make_index_sequence<N>{});
        }

        /// @brief Extracts the bare identifier from a stringified member pointer (e.g. "&ns::User::id" -> "id").
        [[nodiscard]] constexpr const char *ExtractMemberName(const char *expression) noexcept
        {
            const char *name = expression;
            for (const char *cursor = expression; *cursor != '\0'; ++cursor)
            {
                if (cursor[0] == ':' && cursor[1] == ':')
                {
                    name = cursor + 2;
                    ++cursor;
                }
            }
            return name;
        }
    } // namespace detail
} // namespace tessera
