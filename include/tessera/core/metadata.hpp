// SPDX-License-Identifier: GPL-3.0-only OR LicenseRef-Tessera-Commercial
#pragma once

/// @file metadata.hpp
/// @brief Zero-overhead compile-time table, column, constraint, and sequence metadata (pure C++20).

#include "core/field_codec.hpp"
#include "core/tmp.hpp"

#include <cstdint>
#include <optional>
#include <stdexcept>
#include <string_view>
#include <tuple>
#include <type_traits>
#include <utility>

namespace tessera
{
    /// @brief Column-level schema flags specifying constraints and indexing options.
    enum FieldFlags : uint32_t
    {
        NONE          = 0,       ///< No column-level constraints.
        PRIMARY_KEY   = 1U << 0, ///< Column participates in the table's primary key.
        AUTOINCREMENT = 1U << 1, ///< Database-generated monotonic primary key (signed integral only).
        NOT_NULL      = 1U << 2, ///< Column rejects SQL NULL values.
        UNIQUE        = 1U << 3, ///< Column values must be unique across the table.
        INDEXED       = 1U << 4  ///< Creates a secondary index on this column.
    };

    /// @brief Bitwise OR combining two FieldFlags masks.
    constexpr FieldFlags operator|(FieldFlags a, FieldFlags b) noexcept
    {
        return static_cast<FieldFlags>(static_cast<uint32_t>(a) | static_cast<uint32_t>(b));
    }

    /// @brief Bitwise AND testing FieldFlags bits.
    constexpr FieldFlags operator&(FieldFlags a, FieldFlags b) noexcept
    {
        return static_cast<FieldFlags>(static_cast<uint32_t>(a) & static_cast<uint32_t>(b));
    }

    /// @brief Bitwise NOT inverting a FieldFlags mask.
    constexpr FieldFlags operator~(FieldFlags a) noexcept
    {
        return static_cast<FieldFlags>(~static_cast<uint32_t>(a));
    }

    /// @brief Compile-time descriptor for one mapped column.
    template <typename Class, typename Type, typename CodecType = detail::NoCodec>
    struct FieldMeta
    {
        /// @brief Pointer-to-member binding this column to a field on Class.
        Type Class::*member_ptr;
        /// @brief SQL column name.
        const char *name;
        /// @brief Bitmask of FieldFlags applied to this column.
        uint32_t flags;
        /// @brief Optional per-field codec (zero-size when stateless via [[no_unique_address]]).
        [[no_unique_address]] CodecType codec{};

        /// @brief Owning mapped struct type.
        using class_type = Class;
        /// @brief C++ field value type.
        using value_type = Type;
        /// @brief Attached field codec type (detail::NoCodec if none).
        using codec_type = CodecType;
    };

    /// @brief Multi-column UNIQUE constraint descriptor.
    template <typename Class, typename... Types>
    struct UniqueConstraint
    {
        /// @brief Tuple of member pointers participating in the composite UNIQUE constraint.
        std::tuple<Types Class::*...> members;
    };

    /// @brief Single- or multi-column INDEX / UNIQUE INDEX descriptor.
    template <bool Unique, typename Class, typename... Types>
    struct IndexConstraint
    {
        /// @brief SQL index name.
        const char *name;
        /// @brief Tuple of member pointers indexed in declaration order.
        std::tuple<Types Class::*...> members;
    };

    /// @brief Foreign key referential action for ON DELETE / ON UPDATE clauses.
    enum class ReferentialAction
    {
        NoAction,   ///< SQL NO ACTION.
        Restrict,   ///< SQL RESTRICT.
        Cascade,    ///< SQL CASCADE.
        SetNull,    ///< SQL SET NULL.
        SetDefault  ///< SQL SET DEFAULT.
    };

    /// @brief Declarative single-column foreign key constraint descriptor.
    template <typename Class, typename Type, typename RefClass, typename RefType>
    struct ForeignKeyConstraint
    {
        /// @brief Child table type declaring the foreign key.
        using class_type = Class;
        /// @brief Parent table type referenced by the foreign key.
        using ref_class_type = RefClass;
        /// @brief Referencing member pointer on the child table.
        Type Class::*member;
        /// @brief Referenced member pointer on the parent table.
        RefType RefClass::*ref_member;
        /// @brief Referential action executed when a referenced parent row is deleted.
        ReferentialAction on_delete = ReferentialAction::NoAction;
        /// @brief Referential action executed when a referenced parent key is updated.
        ReferentialAction on_update = ReferentialAction::NoAction;
    };

    /// @brief Ordered list of member pointers from one table used to declare composite foreign keys.
    template <typename Class, typename... Types>
    struct FkColumnList
    {
        /// @brief Table type owning all member pointers in this list.
        using class_type = Class;
        /// @brief Tuple of member pointers in key order.
        std::tuple<Types Class::*...> members;
    };

    /// @brief Groups two or more member pointers for a composite TESSERA_FOREIGN_KEY declaration.
    template <typename Class, typename... Types>
    [[nodiscard]] constexpr auto FkColumns(Types Class::*...members) noexcept
    {
        static_assert(sizeof...(Types) > 0, "FkColumns requires at least one member pointer");
        return FkColumnList<Class, Types...>{std::make_tuple(members...)};
    }

    /// @brief Declarative composite (multi-column) foreign key constraint descriptor.
    template <typename Class, typename RefClass, typename ChildTuple, typename ParentTuple>
    struct CompositeForeignKeyConstraint
    {
        /// @brief Child table type declaring the composite foreign key.
        using class_type = Class;
        /// @brief Parent table type referenced by the composite foreign key.
        using ref_class_type = RefClass;
        /// @brief Tuple of referencing member pointers on the child table in key order.
        ChildTuple members;
        /// @brief Tuple of referenced member pointers on the parent table in key order.
        ParentTuple ref_members;
        /// @brief Referential action executed when a referenced parent row is deleted.
        ReferentialAction on_delete = ReferentialAction::NoAction;
        /// @brief Referential action executed when a referenced parent key is updated.
        ReferentialAction on_update = ReferentialAction::NoAction;
    };

    namespace detail
    {
        template <typename T>
        struct IsUniqueConstraint : std::false_type
        {
        };

        template <typename Class, typename... Types>
        struct IsUniqueConstraint<UniqueConstraint<Class, Types...>> : std::true_type
        {
        };

        template <typename T>
        struct IsIndexConstraint : std::false_type
        {
            static constexpr bool unique = false;
        };

        template <bool Unique, typename Class, typename... Types>
        struct IsIndexConstraint<IndexConstraint<Unique, Class, Types...>> : std::true_type
        {
            static constexpr bool unique = Unique;
        };

        template <typename T>
        struct IsForeignKeyConstraint : std::false_type
        {
        };

        template <typename Class, typename Type, typename RefClass, typename RefType>
        struct IsForeignKeyConstraint<ForeignKeyConstraint<Class, Type, RefClass, RefType>> : std::true_type
        {
        };

        template <typename T>
        struct IsCompositeForeignKeyConstraint : std::false_type
        {
        };

        template <typename Class, typename RefClass, typename ChildTuple, typename ParentTuple>
        struct IsCompositeForeignKeyConstraint<CompositeForeignKeyConstraint<Class, RefClass, ChildTuple, ParentTuple>>
            : std::true_type
        {
        };

        template <typename T>
        inline constexpr bool is_any_foreign_key_v =
            IsForeignKeyConstraint<std::decay_t<T>>::value ||
            IsCompositeForeignKeyConstraint<std::decay_t<T>>::value;

        /// @brief Compile-time compatibility check between a foreign key column type and its referenced column type.
        template <typename ChildType, typename ParentType>
        consteval bool AreForeignKeyTypesCompatible() noexcept
        {
            using C = std::decay_t<UnwrapOptionalT<ChildType>>;
            using P = std::decay_t<UnwrapOptionalT<ParentType>>;
            if constexpr (std::is_same_v<C, P>)
            {
                return true;
            }
            else if constexpr (std::is_integral_v<C> && std::is_integral_v<P> &&
                               !std::is_same_v<C, bool> && !std::is_same_v<P, bool> &&
                               std::is_signed_v<C> == std::is_signed_v<P>)
            {
                return true;
            }
            else
            {
                return false;
            }
        }

        template <typename Table, typename Class, typename Type, typename CodecType>
        constexpr auto RebindField(const FieldMeta<Class, Type, CodecType> &field)
        {
            static_assert(std::is_same_v<Table, Class> || std::is_base_of_v<Class, Table>,
                          "Mapped field must belong to the table struct or one of its public base classes");
            return FieldMeta<Table, Type, CodecType>{
                static_cast<Type Table::*>(field.member_ptr), field.name, field.flags, field.codec};
        }

        template <typename Table, typename... Fields>
        constexpr auto RebindFields(const std::tuple<Fields...> &fields)
        {
            return std::apply(
                [](const auto &...field)
                {
                    return std::make_tuple(RebindField<Table>(field)...);
                },
                fields);
        }

        template <typename Class, typename Type, typename... Options>
        constexpr auto MakeConfiguredField(Type Class::*member_ptr, const char *name, Options... options)
        {
            static_assert(((std::is_same_v<std::decay_t<Options>, FieldFlags> || is_field_codec_v<Options>) && ...),
                          "TESSERA_FIELD options must be FieldFlags, EnumTextCodec(), or Codec(encoder, decoder)");
            static_assert((size_t{0} + ... + size_t{is_field_codec_v<Options>}) <= 1,
                          "TESSERA_FIELD permits at most one codec per field");

            uint32_t flags = NONE;
            [[maybe_unused]] auto collectFlag = [&](auto opt)
            {
                if constexpr (std::is_same_v<std::decay_t<decltype(opt)>, FieldFlags>)
                {
                    flags |= static_cast<uint32_t>(opt);
                }
            };
            (collectFlag(options), ...);

            auto codecs = FilterTuple<IsFieldCodec>(std::make_tuple(options...));
            if constexpr (std::tuple_size_v<decltype(codecs)> == 0)
            {
                return FieldMeta<Class, Type, NoCodec>{member_ptr, name, flags, {}};
            }
            else
            {
                const auto codec = std::get<0>(codecs);
                using CodecT = std::decay_t<decltype(codec)>;
                using Storage = typename FieldCodecTraits<UnwrapOptionalT<Type>, CodecT>::storage_type;
                static_assert(CodecStorage<Storage>, "Unsupported field codec storage type");
                if ((flags & static_cast<uint32_t>(AUTOINCREMENT)) != 0)
                {
                    throw std::invalid_argument("AUTOINCREMENT cannot be combined with a field codec");
                }
                return FieldMeta<Class, Type, CodecT>{member_ptr, name, flags, codec};
            }
        }

        /// @brief Auto-named column: derives SQL column name from the member token.
        template <typename Class, typename Type, typename... Options>
        requires((std::is_same_v<std::decay_t<Options>, FieldFlags> || is_field_codec_v<Options>) && ...)
        constexpr auto MakeSqlField(Type Class::*member_ptr, const char *exprStr, Options... options)
        {
            return MakeConfiguredField(member_ptr, ExtractMemberName(exprStr), options...);
        }

        /// @brief Explicitly aliased column: uses the supplied SQL column name.
        template <typename Class, typename Type, typename... Options>
        constexpr auto MakeSqlField(Type Class::*member_ptr, const char *, const char *explicitName, Options... options)
        {
            return MakeConfiguredField(member_ptr, explicitName, options...);
        }

        template <typename Class, typename... Types>
        constexpr auto MakeUniqueConstraint(Types Class::*...members)
        {
            return UniqueConstraint<Class, Types...>{std::make_tuple(members...)};
        }

        template <bool Unique, typename Class, typename... Types>
        constexpr auto MakeIndexConstraint(const char *name, Types Class::*...members)
        {
            return IndexConstraint<Unique, Class, Types...>{name, std::make_tuple(members...)};
        }

        template <typename Class, typename Type, typename RefClass, typename RefType>
        constexpr auto MakeForeignKeyConstraint(Type Class::*member,
                                                RefType RefClass::*ref_member,
                                                ReferentialAction on_delete = ReferentialAction::NoAction,
                                                ReferentialAction on_update = ReferentialAction::NoAction)
        {
            static_assert(AreForeignKeyTypesCompatible<Type, RefType>(),
                          "Foreign key column type is incompatible with referenced parent column type");
            return ForeignKeyConstraint<Class, Type, RefClass, RefType>{member, ref_member, on_delete, on_update};
        }

        template <typename Class, typename... ChildTypes, typename RefClass, typename... ParentTypes>
        constexpr auto MakeForeignKeyConstraint(FkColumnList<Class, ChildTypes...> childCols,
                                                FkColumnList<RefClass, ParentTypes...> parentCols,
                                                ReferentialAction on_delete = ReferentialAction::NoAction,
                                                ReferentialAction on_update = ReferentialAction::NoAction)
        {
            static_assert(sizeof...(ChildTypes) > 0, "Composite foreign key requires at least one column");
            static_assert(sizeof...(ChildTypes) == sizeof...(ParentTypes),
                          "Composite foreign key column count must match referenced column count");
            static_assert((AreForeignKeyTypesCompatible<ChildTypes, ParentTypes>() && ...),
                          "Composite foreign key column types must be compatible with referenced parent column types");
            return CompositeForeignKeyConstraint<Class,
                                                 RefClass,
                                                 std::tuple<ChildTypes Class::*...>,
                                                 std::tuple<ParentTypes RefClass::*...>>{
                childCols.members, parentCols.members, on_delete, on_update};
        }

        /// @brief Finds the mapped FieldMeta for a member pointer on Table and invokes visitor(field).
        template <typename Table, typename Class, typename Type, typename Visitor>
        void VisitField(Type Class::*member, Visitor &&visitor)
        {
            static_assert(is_table_v<Table>, "Table must be registered with TESSERA_TABLE");
            static_assert(std::is_same_v<Table, Class> || std::is_base_of_v<Class, Table>,
                          "Member pointer does not belong to Table or its bases");
            const auto target = static_cast<Type Table::*>(member);
            bool found = false;
            ForEach(TableTraits<Table>::fields, [&](const auto &field)
            {
                if constexpr (std::is_same_v<decltype(field.member_ptr), Type Table::*>)
                {
                    if (field.member_ptr == target)
                    {
                        visitor(field);
                        found = true;
                    }
                }
            });
            if (!found)
            {
                throw std::invalid_argument("Unknown mapped field pointer");
            }
        }

        template <typename Table, typename Member, ParameterBinder Binder, typename Value>
        void BindMember(Member member, Binder &binder, int index, const Value &value)
        {
            VisitField<Table>(member, [&](const auto &field)
            {
                BindField(field, binder, index, value);
            });
        }

        template <typename Result, typename Table, typename Member, RowReader Reader>
        Result ExtractMember(Member member, const Reader &reader, int col)
        {
            std::optional<Result> result;
            VisitField<Table>(member, [&](const auto &field)
            {
                using Field = std::decay_t<decltype(field)>;
                using Source = typename Field::value_type;
                if constexpr (!has_field_codec_v<Field>)
                {
                    if constexpr (ExtractableType<Result>)
                    {
                        result.emplace(TypeBinding<Result>::Extract(reader, col));
                    }
                    else
                    {
                        throw std::invalid_argument("Projection destination requires TypeBinding extraction support");
                    }
                }
                else if constexpr (std::is_constructible_v<Result, Source>)
                {
                    result.emplace(ExtractField(field, reader, col));
                }
                else
                {
                    throw std::invalid_argument("Projection destination must accept the decoded source field type");
                }
            });
            return std::move(*result);
        }

        template <typename Table, typename Member>
        void CheckMemberOperation(Member member, std::string_view operation)
        {
            VisitField<Table>(member, [&](const auto &field)
            {
                CheckFieldOperation(field, operation);
            });
        }

        /// @brief Compile-time count of fields matching a flag mask.
        template <typename Table>
        consteval size_t PrimaryKeyCount()
        {
            size_t count = 0;
            ForEach(TableTraits<Table>::fields, [&](const auto &field)
            {
                if ((field.flags & (PRIMARY_KEY | AUTOINCREMENT)) != 0)
                {
                    ++count;
                }
            });
            return count;
        }
    } // namespace detail
} // namespace tessera

/// @brief Defines a mapped column with optional SQL alias, FieldFlags, and at most one per-field Codec.
#define TESSERA_FIELD(MEM_PTR, ...) \
    ::tessera::detail::MakeSqlField(MEM_PTR, #MEM_PTR __VA_OPT__(, ) __VA_ARGS__)

/// @brief Registers a struct as a mapped ORM table.
#define TESSERA_TABLE(STRUCT_TYPE, TABLE_NAME, ...)                                                                    \
    namespace tessera                                                                                                  \
    {                                                                                                                  \
        template <>                                                                                                    \
        struct TableTraits<STRUCT_TYPE>                                                                                \
        {                                                                                                              \
            using type = STRUCT_TYPE;                                                                                  \
            static constexpr const char *name = TABLE_NAME;                                                            \
            static constexpr auto fields =                                                                             \
                ::tessera::detail::RebindFields<STRUCT_TYPE>(::std::make_tuple(__VA_ARGS__));                          \
        };                                                                                                             \
    }

/// @brief Declares a composite UNIQUE constraint inside TESSERA_CONSTRAINTS.
#define TESSERA_UNIQUE(...) \
    ::tessera::detail::MakeUniqueConstraint(__VA_ARGS__)

/// @brief Declares a non-unique INDEX inside TESSERA_CONSTRAINTS.
#define TESSERA_INDEX(NAME, ...) \
    ::tessera::detail::MakeIndexConstraint<false>(NAME, __VA_ARGS__)

/// @brief Declares a UNIQUE INDEX inside TESSERA_CONSTRAINTS.
#define TESSERA_UNIQUE_INDEX(NAME, ...) \
    ::tessera::detail::MakeIndexConstraint<true>(NAME, __VA_ARGS__)

/// @brief Declares a FOREIGN KEY constraint inside TESSERA_CONSTRAINTS.
#define TESSERA_FOREIGN_KEY(...) \
    ::tessera::detail::MakeForeignKeyConstraint(__VA_ARGS__)

/// @brief Registers table-level constraints (UNIQUE, INDEX, UNIQUE INDEX, FOREIGN KEY) for a mapped table.
#define TESSERA_CONSTRAINTS(STRUCT_TYPE, ...)                                                                          \
    namespace tessera                                                                                                  \
    {                                                                                                                  \
        template <>                                                                                                    \
        struct TableConstraints<STRUCT_TYPE>                                                                           \
        {                                                                                                              \
            static constexpr auto constraints = ::std::make_tuple(__VA_ARGS__);                                        \
        };                                                                                                             \
    }

/// @brief Binds a table's directly-declared integer primary key to a cross-table shared sequence.
#define TESSERA_SHARED_SEQUENCE(SEQUENCE_NAME, MEM_PTR)                                                                \
    TESSERA_SHARED_SEQUENCE_FOR(::tessera::member_class_t<decltype(MEM_PTR)>, SEQUENCE_NAME, MEM_PTR)

/// @brief Binds a table's (possibly inherited) integer primary key to a cross-table shared sequence.
#define TESSERA_SHARED_SEQUENCE_FOR(STRUCT_TYPE, SEQUENCE_NAME, MEM_PTR)                                               \
    namespace tessera                                                                                                  \
    {                                                                                                                  \
        template <>                                                                                                    \
        struct SharedSequenceTraits<STRUCT_TYPE>                                                                       \
        {                                                                                                              \
            static constexpr const char *name = SEQUENCE_NAME;                                                         \
            static constexpr auto member = MEM_PTR;                                                                    \
        };                                                                                                             \
    }
