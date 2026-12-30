// SPDX-License-Identifier: GPL-3.0-only OR LicenseRef-Tessera-Commercial
#pragma once

/// @file schema_generator.hpp
/// @brief Dialect-aware DDL generation and driver-agnostic schema validation.

#include "../core/error.hpp"
#include "../core/metadata.hpp"
#include "../dialect/dialect_concepts.hpp"
#include "../driver/driver_concepts.hpp"

#include <algorithm>
#include <cctype>
#include <stdexcept>
#include <string>
#include <string_view>
#include <tuple>
#include <type_traits>
#include <vector>

namespace tessera::detail
{
    [[nodiscard]] inline bool CaseInsensitiveEqual(std::string_view a, std::string_view b) noexcept
    {
        if (a.size() != b.size())
        {
            return false;
        }
        for (size_t i = 0; i < a.size(); ++i)
        {
            if (std::toupper(static_cast<unsigned char>(a[i])) !=
                std::toupper(static_cast<unsigned char>(b[i])))
            {
                return false;
            }
        }
        return true;
    }

    /// @brief Generates CREATE TABLE and CREATE INDEX DDL statements for a mapped table and SqlDialect.
    template <MappedTable T, SqlDialect Dialect>
    class SchemaGenerator
    {
    public:
        static std::string CreateTableDdl(bool isTemp = false)
        {
            using Traits = TableTraits<T>;
            ValidateSqlIdentifier(Traits::name, Dialect::kQuoteChar, "table");

            size_t primaryKeyCount = 0;
            bool hasAutoincrement = false;

            ForEach(Traits::fields, [&](const auto &field)
            {
                using FieldType = typename std::decay_t<decltype(field)>::value_type;
                ValidateSqlIdentifier(field.name, Dialect::kQuoteChar, "column");

                if ((field.flags & (PRIMARY_KEY | AUTOINCREMENT)) != 0)
                {
                    ++primaryKeyCount;
                }
                if ((field.flags & AUTOINCREMENT) != 0)
                {
                    hasAutoincrement = true;
                    if constexpr (!std::is_integral_v<FieldType> || !std::is_signed_v<FieldType> ||
                                  std::is_same_v<FieldType, bool>)
                    {
                        throw std::invalid_argument("AUTOINCREMENT requires a signed integral field");
                    }
                }
                if ((field.flags & PRIMARY_KEY) != 0 && is_optional_v<FieldType>)
                {
                    throw std::invalid_argument("PRIMARY_KEY cannot be used with std::optional");
                }
                if ((field.flags & NOT_NULL) != 0 && is_optional_v<FieldType>)
                {
                    throw std::invalid_argument("NOT_NULL cannot be used with std::optional");
                }
            });

            if (primaryKeyCount > 1 && hasAutoincrement)
            {
                throw std::invalid_argument("AUTOINCREMENT cannot be used with a composite primary key");
            }

            std::string sql;
            sql.reserve(256);
            Dialect::AppendCreateTablePrefix(sql, Traits::name, isTemp);
            sql.append(" (");

            // Collect columns that participate in table-level UNIQUE or INDEX constraints so dialects like
            // MySQL can map keyed TEXT columns to VARCHAR(255) instead of unbounded TEXT.
            std::vector<std::string> keyedCols;
            if constexpr (has_table_constraints_v<T>)
            {
                ForEach(TableConstraints<T>::constraints, [&](const auto &constraint)
                {
                    using C = std::decay_t<decltype(constraint)>;
                    if constexpr (IsUniqueConstraint<C>::value || IsIndexConstraint<C>::value)
                    {
                        std::apply(
                            [&](auto... member)
                            {
                                (keyedCols.emplace_back(ColumnName<T>(member)), ...);
                            },
                            constraint.members);
                    }
                    else if constexpr (IsForeignKeyConstraint<C>::value)
                    {
                        keyedCols.emplace_back(ColumnName<T>(constraint.member));
                    }
                    else if constexpr (IsCompositeForeignKeyConstraint<C>::value)
                    {
                        std::apply(
                            [&](auto... member)
                            {
                                (keyedCols.emplace_back(ColumnName<T>(member)), ...);
                            },
                            constraint.members);
                    }
                });
            }

            bool first = true;
            ForEach(Traits::fields, [&](const auto &field)
            {
                using FieldType = typename std::decay_t<decltype(field)>::value_type;
                if (!first)
                {
                    sql.append(", ");
                }
                first = false;

                const SqlType logicalType = FieldSqlType(field);
                const bool isKeyed = ((field.flags & (PRIMARY_KEY | UNIQUE | INDEXED)) != 0) ||
                                     (std::find(keyedCols.begin(), keyedCols.end(), field.name) != keyedCols.end());

                Dialect::AppendQuotedIdentifier(sql, field.name);
                sql.push_back(' ');
                if (logicalType == SqlType::Text && isKeyed)
                {
                    sql.append(Dialect::KeyedTextTypeName());
                }
                else
                {
                    sql.append(Dialect::TypeName(logicalType));
                }

                if ((field.flags & AUTOINCREMENT) != 0)
                {
                    sql.push_back(' ');
                    sql.append(Dialect::AutoIncrementClause());
                }
                else if (primaryKeyCount == 1 && (field.flags & PRIMARY_KEY) != 0)
                {
                    sql.append(" PRIMARY KEY");
                }

                if ((field.flags & NOT_NULL) != 0 && !is_optional_v<FieldType>)
                {
                    sql.append(" NOT NULL");
                }
                if ((field.flags & UNIQUE) != 0)
                {
                    sql.append(" UNIQUE");
                }
            });

            if (primaryKeyCount > 1)
            {
                sql.append(", PRIMARY KEY (");
                AppendFlaggedColumns(sql, PRIMARY_KEY | AUTOINCREMENT);
                sql.push_back(')');
            }

            if constexpr (has_table_constraints_v<T>)
            {
                ForEach(TableConstraints<T>::constraints, [&](const auto &constraint)
                {
                    using C = std::decay_t<decltype(constraint)>;
                    if constexpr (IsUniqueConstraint<C>::value)
                    {
                        sql.append(", UNIQUE (");
                        AppendMembers(sql, constraint.members);
                        sql.push_back(')');
                    }
                    else if constexpr (IsForeignKeyConstraint<C>::value)
                    {
                        using RefClass = member_class_t<decltype(constraint.ref_member)>;
                        static_assert(is_table_v<RefClass>, "Foreign key target must be registered with TESSERA_TABLE");
                        sql.append(", FOREIGN KEY (");
                        Dialect::AppendQuotedIdentifier(sql, ColumnName<T>(constraint.member));
                        sql.append(") REFERENCES ");
                        Dialect::AppendQuotedIdentifier(sql, TableTraits<RefClass>::name);
                        sql.append(" (");
                        Dialect::AppendQuotedIdentifier(sql, ColumnName<RefClass>(constraint.ref_member));
                        sql.push_back(')');
                        if (constraint.on_delete != ReferentialAction::NoAction)
                        {
                            sql.append(" ON DELETE ");
                            sql.append(Dialect::ReferentialActionSql(constraint.on_delete));
                        }
                        if (constraint.on_update != ReferentialAction::NoAction)
                        {
                            sql.append(" ON UPDATE ");
                            sql.append(Dialect::ReferentialActionSql(constraint.on_update));
                        }
                    }
                    else if constexpr (IsCompositeForeignKeyConstraint<C>::value)
                    {
                        using RefClass = typename C::ref_class_type;
                        static_assert(is_table_v<RefClass>, "Foreign key target must be registered with TESSERA_TABLE");
                        sql.append(", FOREIGN KEY (");
                        AppendMembersFor<T>(sql, constraint.members);
                        sql.append(") REFERENCES ");
                        Dialect::AppendQuotedIdentifier(sql, TableTraits<RefClass>::name);
                        sql.append(" (");
                        AppendMembersFor<RefClass>(sql, constraint.ref_members);
                        sql.push_back(')');
                        if (constraint.on_delete != ReferentialAction::NoAction)
                        {
                            sql.append(" ON DELETE ");
                            sql.append(Dialect::ReferentialActionSql(constraint.on_delete));
                        }
                        if (constraint.on_update != ReferentialAction::NoAction)
                        {
                            sql.append(" ON UPDATE ");
                            sql.append(Dialect::ReferentialActionSql(constraint.on_update));
                        }
                    }
                    else if constexpr (Dialect::kInlineTableIndexes && IsIndexConstraint<C>::value)
                    {
                        ValidateSqlIdentifier(constraint.name, Dialect::kQuoteChar, "index");
                        sql.append(IsIndexConstraint<C>::unique ? ", UNIQUE INDEX " : ", INDEX ");
                        Dialect::AppendQuotedIdentifier(sql, constraint.name);
                        sql.append(" (");
                        AppendMembers(sql, constraint.members);
                        sql.push_back(')');
                    }
                });
            }

            if constexpr (Dialect::kInlineTableIndexes)
            {
                ForEach(Traits::fields, [&](const auto &field)
                {
                    if ((field.flags & INDEXED) != 0)
                    {
                        const std::string idxName = std::string("idx_") + Traits::name + "_" + field.name;
                        sql.append(", INDEX ");
                        Dialect::AppendQuotedIdentifier(sql, idxName);
                        sql.append(" (");
                        Dialect::AppendQuotedIdentifier(sql, field.name);
                        sql.push_back(')');
                    }
                });
            }

            sql.append(");");
            return sql;
        }

        static std::vector<std::string> CreateIndexesDdl(bool isTemp = false)
        {
            if constexpr (Dialect::kInlineTableIndexes)
            {
                (void)isTemp;
                return {};
            }
            using Traits = TableTraits<T>;
            std::vector<std::string> indexes;

            ForEach(Traits::fields, [&](const auto &field)
            {
                if ((field.flags & INDEXED) != 0)
                {
                    std::string idxSql;
                    const std::string idxName = std::string("idx_") + Traits::name + "_" + field.name;
                    Dialect::AppendCreateIndex(idxSql, idxName, Traits::name, {field.name}, false, isTemp);
                    indexes.push_back(std::move(idxSql));
                }
            });

            if constexpr (has_table_constraints_v<T>)
            {
                ForEach(TableConstraints<T>::constraints, [&](const auto &constraint)
                {
                    using C = std::decay_t<decltype(constraint)>;
                    if constexpr (IsIndexConstraint<C>::value)
                    {
                        ValidateSqlIdentifier(constraint.name, Dialect::kQuoteChar, "index");
                        std::vector<std::string> cols;
                        std::apply(
                            [&](auto... member)
                            {
                                (cols.emplace_back(ColumnName<T>(member)), ...);
                            },
                            constraint.members);
                        if (cols.empty())
                        {
                            throw std::invalid_argument("Index constraint requires at least one column");
                        }
                        std::string idxSql;
                        Dialect::AppendCreateIndex(idxSql, constraint.name, Traits::name, cols,
                                                   IsIndexConstraint<C>::unique, isTemp);
                        indexes.push_back(std::move(idxSql));
                    }
                });
            }

            return indexes;
        }

        static std::vector<std::vector<std::string>> UniqueColumns()
        {
            std::vector<std::vector<std::string>> result;
            ForEach(TableTraits<T>::fields, [&](const auto &field)
            {
                if ((field.flags & UNIQUE) != 0)
                {
                    result.push_back({field.name});
                }
            });
            if constexpr (has_table_constraints_v<T>)
            {
                ForEach(TableConstraints<T>::constraints, [&](const auto &constraint)
                {
                    using C = std::decay_t<decltype(constraint)>;
                    if constexpr (IsUniqueConstraint<C>::value ||
                                  (IsIndexConstraint<C>::value && IsIndexConstraint<C>::unique))
                    {
                        std::vector<std::string> cols;
                        std::apply(
                            [&](auto... member)
                            {
                                (cols.emplace_back(ColumnName<T>(member)), ...);
                            },
                            constraint.members);
                        result.push_back(std::move(cols));
                    }
                });
            }
            return result;
        }

        static std::vector<ForeignKeyInfo> ExpectedForeignKeys()
        {
            std::vector<ForeignKeyInfo> result;
            if constexpr (has_table_constraints_v<T>)
            {
                ForEach(TableConstraints<T>::constraints, [&](const auto &constraint)
                {
                    using C = std::decay_t<decltype(constraint)>;
                    if constexpr (IsForeignKeyConstraint<C>::value)
                    {
                        using RefClass = typename C::ref_class_type;
                        ForeignKeyInfo info;
                        info.columns.emplace_back(ColumnName<T>(constraint.member));
                        info.referencedTable = TableTraits<RefClass>::name;
                        info.referencedColumns.emplace_back(ColumnName<RefClass>(constraint.ref_member));
                        info.onDelete = constraint.on_delete;
                        info.onUpdate = constraint.on_update;
                        result.push_back(std::move(info));
                    }
                    else if constexpr (IsCompositeForeignKeyConstraint<C>::value)
                    {
                        using RefClass = typename C::ref_class_type;
                        ForeignKeyInfo info;
                        std::apply(
                            [&](auto... member)
                            {
                                (info.columns.emplace_back(ColumnName<T>(member)), ...);
                            },
                            constraint.members);
                        info.referencedTable = TableTraits<RefClass>::name;
                        std::apply(
                            [&](auto... refMember)
                            {
                                (info.referencedColumns.emplace_back(ColumnName<RefClass>(refMember)), ...);
                            },
                            constraint.ref_members);
                        info.onDelete = constraint.on_delete;
                        info.onUpdate = constraint.on_update;
                        result.push_back(std::move(info));
                    }
                });
            }
            return result;
        }

    private:
        template <typename OwnerTable, typename Member>
        static const char *ColumnName(Member member)
        {
            const char *found = nullptr;
            VisitField<OwnerTable>(member, [&](const auto &field) { found = field.name; });
            return found;
        }

        template <typename OwnerTable, typename Tuple>
        static void AppendMembersFor(std::string &sql, const Tuple &members)
        {
            bool first = true;
            std::apply(
                [&](auto... member)
                {
                    auto appendOne = [&](auto m)
                    {
                        if (!first)
                        {
                            sql.append(", ");
                        }
                        first = false;
                        Dialect::AppendQuotedIdentifier(sql, ColumnName<OwnerTable>(m));
                    };
                    (appendOne(member), ...);
                },
                members);
            if (first)
            {
                throw std::invalid_argument("Table constraint requires at least one column");
            }
        }

        template <typename Tuple>
        static void AppendMembers(std::string &sql, const Tuple &members)
        {
            AppendMembersFor<T>(sql, members);
        }

        static void AppendFlaggedColumns(std::string &sql, FieldFlags mask)
        {
            bool first = true;
            ForEach(TableTraits<T>::fields, [&](const auto &field)
            {
                if ((field.flags & static_cast<uint32_t>(mask)) != 0)
                {
                    if (!first)
                    {
                        sql.append(", ");
                    }
                    first = false;
                    Dialect::AppendQuotedIdentifier(sql, field.name);
                }
            });
        }
    };

    /// @brief Engine-neutral schema verifier comparing ORM metadata against Driver::InspectTableColumns.
    template <MappedTable T, DatabaseDriverConcept Driver>
    class SchemaValidator
    {
    public:
        using Dialect = typename Driver::dialect_type;

        static void VerifyTable(const Driver &driver, bool isTemp, bool strictConstraints)
        {
            if constexpr (!Driver::kSupportsSchemaInspection)
            {
                (void)driver;
                (void)isTemp;
                (void)strictConstraints;
                return;
            }
            else
            {
                const auto actual = driver.InspectTableColumns(TableTraits<T>::name, isTemp);
                std::vector<std::tuple<std::string, SqlType, uint32_t>> expected;
                ForEach(TableTraits<T>::fields, [&](const auto &field)
                {
                    expected.emplace_back(field.name, FieldSqlType(field), field.flags);
                });

                if (actual.size() != expected.size())
                {
                    throw DatabaseError(ErrorCategory::SchemaMismatch, 0, 0,
                                        "Existing table '" + std::string(TableTraits<T>::name) +
                                            "' column count does not match ORM mapping");
                }

                int expectedPkOrder = 0;
                for (size_t i = 0; i < expected.size(); ++i)
                {
                    const auto &[expName, logicalType, flags] = expected[i];
                    const std::string_view expType = Dialect::TypeName(logicalType);
                    const std::string_view expKeyedType =
                        (logicalType == SqlType::Text) ? Dialect::KeyedTextTypeName() : expType;
                    const auto &col = actual[i];
                    const bool typeOk = CaseInsensitiveEqual(col.declaredType, expType) ||
                                        CaseInsensitiveEqual(col.declaredType, expKeyedType);
                    if (col.name != expName || !typeOk)
                    {
                        throw DatabaseError(ErrorCategory::SchemaMismatch, 0, 0,
                                            "Existing table '" + std::string(TableTraits<T>::name) +
                                                "' column '" + col.name + "' does not match mapped column '" +
                                                expName + "' (" + std::string(expType) + ")");
                    }
                    if (strictConstraints)
                    {
                        const int pkPos = ((flags & (PRIMARY_KEY | AUTOINCREMENT)) != 0) ? ++expectedPkOrder : 0;
                        const bool expNotNull = (flags & NOT_NULL) != 0;
                        const bool expAutoInc = (flags & AUTOINCREMENT) != 0;
                        const bool badCollation =
                            (pkPos != 0) && !col.collation.empty() && !CaseInsensitiveEqual(col.collation, "BINARY");
                        if (col.notNull != expNotNull || col.primaryKeyOrder != pkPos ||
                            col.autoIncrement != expAutoInc || badCollation)
                        {
                            throw DatabaseError(ErrorCategory::SchemaMismatch, 0, 0,
                                                "Existing column constraints on '" + std::string(TableTraits<T>::name) +
                                                    "." + col.name + "' do not match ORM mapping");
                        }
                    }
                }
            }
        }

        static void VerifyUniqueConstraints(const Driver &driver, bool strictConstraints)
        {
            if constexpr (!Driver::kSupportsSchemaInspection)
            {
                (void)driver;
                (void)strictConstraints;
                return;
            }
            else
            {
                if (!strictConstraints)
                {
                    return;
                }
                for (const auto &cols : SchemaGenerator<T, Dialect>::UniqueColumns())
                {
                    if (!driver.HasUniqueConstraintOn(TableTraits<T>::name, cols, true))
                    {
                        throw DatabaseError(ErrorCategory::SchemaMismatch, 0, 0,
                                            "Existing table '" + std::string(TableTraits<T>::name) +
                                                "' is missing a mapped UNIQUE constraint");
                    }
                }
            }
        }

        static void VerifyForeignKeys(const Driver &driver, bool strictConstraints)
        {
            if constexpr (!Driver::kSupportsSchemaInspection)
            {
                (void)driver;
                (void)strictConstraints;
                return;
            }
            else
            {
                if (!strictConstraints)
                {
                    return;
                }
                const auto expected = SchemaGenerator<T, Dialect>::ExpectedForeignKeys();
                if (expected.empty())
                {
                    return;
                }
                const auto actual = driver.InspectForeignKeys(TableTraits<T>::name);
                for (const auto &exp : expected)
                {
                    const auto it = std::find_if(actual.begin(), actual.end(), [&](const ForeignKeyInfo &fk)
                    {
                        return fk.referencedTable == exp.referencedTable &&
                               fk.columns == exp.columns &&
                               fk.referencedColumns == exp.referencedColumns &&
                               fk.onDelete == exp.onDelete &&
                               fk.onUpdate == exp.onUpdate;
                    });
                    if (it == actual.end())
                    {
                        throw DatabaseError(ErrorCategory::SchemaMismatch, 0, 0,
                                            "Existing table '" + std::string(TableTraits<T>::name) +
                                                "' is missing or has a mismatched FOREIGN KEY constraint referencing '" +
                                                exp.referencedTable + "'");
                    }
                }
            }
        }
    };
} // namespace tessera::detail
