// SPDX-License-Identifier: GPL-3.0-only OR LicenseRef-Tessera-Commercial
#pragma once

/// @file shared_sequence.hpp
/// @brief Dialect-portable cross-table monotonic primary key sequence support.

#include "../core/metadata.hpp"
#include "../dialect/sql_builder.hpp"

#include <cctype>
#include <stdexcept>
#include <string>
#include <string_view>
#include <type_traits>

namespace tessera::detail
{
    inline constexpr std::string_view kSharedSequenceTable = "_tessera_sequences";

    template <typename T>
    using shared_sequence_value_t =
        std::remove_cvref_t<decltype(std::declval<T &>().*(SharedSequenceTraits<T>::member))>;

    template <typename T>
    constexpr auto SharedSequenceMember() noexcept
    {
        return static_cast<shared_sequence_value_t<T> T::*>(SharedSequenceTraits<T>::member);
    }

    template <typename T, typename Field>
    [[nodiscard]] bool IsSharedSequenceField([[maybe_unused]] const Field &field) noexcept
    {
        if constexpr (has_shared_sequence_v<T>)
        {
            if constexpr (std::is_same_v<decltype(field.member_ptr), decltype(SharedSequenceMember<T>())>)
            {
                return field.member_ptr == SharedSequenceMember<T>();
            }
        }
        return false;
    }

    inline void ValidateSharedSequenceName(std::string_view name)
    {
        if (name.empty())
        {
            throw std::invalid_argument("TESSERA_SHARED_SEQUENCE name cannot be empty");
        }
        for (const char c : name)
        {
            if (!std::isalnum(static_cast<unsigned char>(c)) && c != '_')
            {
                throw std::invalid_argument(
                    "TESSERA_SHARED_SEQUENCE name may only contain letters, digits, and '_'");
            }
        }
    }

    template <MappedTable T>
    [[nodiscard]] std::string ValidateSharedSequence()
    {
        using Value = shared_sequence_value_t<T>;
        static_assert(std::is_integral_v<Value> && std::is_signed_v<Value> && !std::is_same_v<Value, bool>,
                      "TESSERA_SHARED_SEQUENCE requires a signed integral primary key field");

        ValidateSharedSequenceName(SharedSequenceTraits<T>::name);

        std::string column;
        size_t pkCount = 0;
        ForEach(TableTraits<T>::fields, [&](const auto &field)
        {
            if ((field.flags & (PRIMARY_KEY | AUTOINCREMENT)) != 0)
            {
                ++pkCount;
            }
            if (IsSharedSequenceField<T>(field))
            {
                if constexpr (has_field_codec_v<std::decay_t<decltype(field)>>)
                {
                    throw std::invalid_argument("TESSERA_SHARED_SEQUENCE field cannot use a field codec");
                }
                if ((field.flags & AUTOINCREMENT) != 0)
                {
                    throw std::invalid_argument("TESSERA_SHARED_SEQUENCE field cannot be AUTOINCREMENT");
                }
                if ((field.flags & PRIMARY_KEY) == 0)
                {
                    throw std::invalid_argument("TESSERA_SHARED_SEQUENCE field must be PRIMARY_KEY");
                }
                column = field.name;
            }
        });

        if (column.empty())
        {
            throw std::invalid_argument("TESSERA_SHARED_SEQUENCE member is not mapped in TESSERA_TABLE");
        }
        if (pkCount != 1)
        {
            throw std::invalid_argument("TESSERA_SHARED_SEQUENCE field must be the table's only PRIMARY_KEY");
        }
        return column;
    }

    template <SqlDialect Dialect>
    [[nodiscard]] std::string SharedSequenceTableDdl()
    {
        std::string sql;
        Dialect::AppendCreateTablePrefix(sql, kSharedSequenceTable, false);
        sql.append(" (");
        Dialect::AppendQuotedIdentifier(sql, "name");
        sql.push_back(' ');
        sql.append(Dialect::TypeName(SqlType::Text));
        sql.append(" PRIMARY KEY NOT NULL, ");
        Dialect::AppendQuotedIdentifier(sql, "value");
        sql.push_back(' ');
        sql.append(Dialect::TypeName(SqlType::Int64));
        sql.append(" NOT NULL)");
        if constexpr (Dialect::kSupportsWithoutRowid)
        {
            sql.append(" WITHOUT ROWID");
        }
        sql.push_back(';');
        return sql;
    }

    template <MappedTable T, SqlDialect Dialect>
    [[nodiscard]] std::string SharedSequenceSeedSql(std::string_view column)
    {
        SqlBuilder<Dialect> b;
        b.Raw("INSERT INTO ")
            .QualifiedTable(kSharedSequenceTable, false)
            .Raw(" (")
            .Ident("name")
            .Raw(", ")
            .Ident("value")
            .Raw(") SELECT ")
            .Param()
            .Raw(", ")
            .Raw(Dialect::ScalarMaxFunc())
            .Raw("(0, COALESCE(MAX(")
            .Ident(column)
            .Raw("), 0)) FROM ")
            .QualifiedTable(TableTraits<T>::name, false)
            .Raw(" WHERE ")
            .Raw(Dialect::AlwaysTrueSql())
            .Raw(" ON CONFLICT(")
            .Ident("name")
            .Raw(") DO UPDATE SET ")
            .Ident("value")
            .Raw(" = ")
            .Raw(Dialect::ScalarMaxFunc())
            .Raw("(")
            .Ident(kSharedSequenceTable, "table")
            .Raw('.')
            .Ident("value")
            .Raw(", excluded.")
            .Ident("value")
            .Raw(");");
        return std::move(b).Finish();
    }

    template <SqlDialect Dialect>
    [[nodiscard]] const std::string &SharedSequenceValueSql()
    {
        static const std::string sql = []
        {
            SqlBuilder<Dialect> b;
            b.Raw("SELECT ")
                .Ident("value")
                .Raw(" FROM ")
                .QualifiedTable(kSharedSequenceTable, false)
                .Raw(" WHERE ")
                .Ident("name")
                .Raw(" = ")
                .Param()
                .Raw(';');
            return std::move(b).Finish();
        }();
        return sql;
    }

    template <SqlDialect Dialect>
    [[nodiscard]] const std::string &SharedSequenceAdvanceSql()
    {
        static const std::string sql = []
        {
            SqlBuilder<Dialect> b;
            b.Raw("UPDATE ")
                .QualifiedTable(kSharedSequenceTable, false)
                .Raw(" SET ")
                .Ident("value")
                .Raw(" = ")
                .Raw(Dialect::ScalarMaxFunc())
                .Raw("(")
                .Ident("value")
                .Raw(", ")
                .Param()
                .Raw(") WHERE ")
                .Ident("name")
                .Raw(" = ")
                .Param()
                .Raw(';');
            return std::move(b).Finish();
        }();
        return sql;
    }
} // namespace tessera::detail
