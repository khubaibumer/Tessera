// SPDX-License-Identifier: GPL-3.0-only OR LicenseRef-Tessera-Commercial
#pragma once

/// @file union_all_builder.hpp
/// @brief Heterogeneous UNION ALL builder materializing into std::variant<...> with global ORDER BY & pagination.

#include "dialect/sql_builder.hpp"
#include "query/query_builder.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <optional>
#include <stdexcept>
#include <string>
#include <tuple>
#include <utility>
#include <variant>
#include <vector>

namespace tessera::detail
{
    /// @brief Combines two or more QueryProjectionBuilder branches into one globally sortable stream.
    ///
    /// Uses a single shared SqlBuilder<Dialect> so indexed parameter placeholders ($1, $2, ...)
    /// are numbered monotonically across all branches on dialects such as PostgreSQL.
    template <DatabaseDriverConcept Driver, typename... Projections>
    class UnionAllBuilder
    {
        static_assert(sizeof...(Projections) >= 2, "UnionAll requires at least two Select projections");
        static_assert(((Projections::kColumnCount > 0) && ...), "UnionAll projections cannot be empty");

        using dialect_type = typename Driver::dialect_type;

        static constexpr size_t kTotalColumns = (Projections::kColumnCount + ...);
        static constexpr std::array<size_t, sizeof...(Projections)> kBranchWidths{Projections::kColumnCount...};

    public:
        explicit UnionAllBuilder(Database<Driver> &db, Projections... branches)
            : db_(db)
            , projections_(std::move(branches)...)
        {
            std::apply(
                [&](const auto &...branch)
                {
                    if (((&branch.db_ != &db) || ...))
                    {
                        throw std::invalid_argument("All UnionAll projections must belong to the same Database");
                    }
                },
                projections_);
        }

        /// @brief Orders the combined result set by zero-based selected-column position in every branch.
        template <size_t ColumnPos>
        UnionAllBuilder &OrderBy(SortOrder direction = SortOrder::Ascending)
        {
            static_assert(((ColumnPos < Projections::kColumnCount) && ...),
                          "UnionAll OrderBy position must exist in every projection");
            std::apply([](const auto &...branch) { (branch.template CheckOrderColumn<ColumnPos>(), ...); },
                       projections_);
            orderColumns_.emplace_back(ColumnPos, direction);
            return *this;
        }

        UnionAllBuilder &Limit(size_t count)
        {
            ValidatePageValue(count);
            limit_ = count;
            return *this;
        }

        UnionAllBuilder &Offset(size_t count)
        {
            ValidatePageValue(count);
            offset_ = count;
            return *this;
        }

        /// @brief Executes the UNION ALL and decodes branch N into std::variant alternative N.
        template <typename Variant>
        [[nodiscard]] std::vector<Variant> As()
        {
            static_assert(std::variant_size_v<Variant> == sizeof...(Projections),
                          "UnionAll variant must have one alternative per projection, in branch order");

            const std::string sql = BuildSql();
            auto lock = db_.LockRead();
            auto stmt = db_.AcquireStatement(sql);

            int bindIndex = 1;
            std::apply([&](const auto &...branch) { (branch.BindParameters(stmt.Binder(), bindIndex), ...); },
                       projections_);

            std::vector<Variant> rows;
            while (stmt.Step() == StepResult::Row)
            {
                const int64_t branchIdx = stmt.Reader().GetInt64(0);
                rows.push_back(ExtractRow<Variant>(stmt.Reader(), branchIdx));
            }
            return rows;
        }

    private:
        static void ValidatePageValue(size_t value)
        {
            if (value > static_cast<size_t>(std::numeric_limits<int64_t>::max()))
            {
                throw std::out_of_range("UnionAll pagination exceeds 64-bit signed integer range");
            }
        }

        static constexpr size_t BranchOffset(size_t branch) noexcept
        {
            size_t offset = 0;
            for (size_t i = 0; i < branch; ++i)
            {
                offset += kBranchWidths[i];
            }
            return offset;
        }

        static std::string AliasName(size_t colIndex)
        {
            return "_tessera_c" + std::to_string(colIndex);
        }

        template <size_t Branch>
        void AppendBranch(SqlBuilder<dialect_type> &b) const
        {
            if constexpr (Branch != 0)
            {
                b.Raw(" UNION ALL ");
            }
            b.Raw("SELECT ").Raw(std::to_string(Branch));
            for (size_t i = 0; i < BranchOffset(Branch); ++i)
            {
                b.Raw(", NULL");
            }
            b.Raw(", ");
            b.Ident("_tessera_in", "table").Raw(".*");
            for (size_t i = BranchOffset(Branch) + kBranchWidths[Branch]; i < kTotalColumns; ++i)
            {
                b.Raw(", NULL");
            }
            b.Raw(" FROM (");
            std::get<Branch>(projections_).AppendSelectSql(b);
            b.Raw(") AS ").Ident("_tessera_in", "table");
        }

        [[nodiscard]] std::string BuildSql() const
        {
            SqlBuilder<dialect_type> b(256);
            b.Raw("WITH ").Ident("_tessera_union", "table").Raw(" (").Ident("_tessera_branch");
            for (size_t i = 0; i < kTotalColumns; ++i)
            {
                b.Raw(", ").Ident(AliasName(i));
            }
            b.Raw(") AS (");

            [&]<size_t... Is>(std::index_sequence<Is...>)
            {
                (AppendBranch<Is>(b), ...);
            }(std::index_sequence_for<Projections...>{});

            b.Raw(") SELECT * FROM ").Ident("_tessera_union", "table");

            if (!orderColumns_.empty())
            {
                b.Raw(" ORDER BY ");
                for (size_t i = 0; i < orderColumns_.size(); ++i)
                {
                    if (i != 0)
                    {
                        b.Raw(", ");
                    }
                    const auto &[colPos, dir] = orderColumns_[i];
                    b.Raw("CASE ").Ident("_tessera_branch");
                    for (size_t branch = 0; branch < kBranchWidths.size(); ++branch)
                    {
                        b.Raw(" WHEN ")
                            .Raw(std::to_string(branch))
                            .Raw(" THEN ")
                            .Ident(AliasName(BranchOffset(branch) + colPos));
                    }
                    b.Raw(dir == SortOrder::Descending ? " END DESC" : " END ASC");
                }
                b.Raw(", ").Ident("_tessera_branch");
            }

            b.Pagination(limit_, offset_).Raw(';');
            return std::move(b).Finish();
        }

        template <typename Variant, RowReader Reader, size_t Branch = 0>
        Variant ExtractRow(const Reader &reader, int64_t branchIdx) const
        {
            if constexpr (Branch == sizeof...(Projections))
            {
                throw std::logic_error("Invalid UnionAll branch discriminator");
            }
            else
            {
                if (branchIdx == static_cast<int64_t>(Branch))
                {
                    using DTO = std::variant_alternative_t<Branch, Variant>;
                    return Variant(std::in_place_index<Branch>,
                                   std::get<Branch>(projections_)
                                       .template ExtractRow<DTO>(reader, static_cast<int>(1 + BranchOffset(Branch))));
                }
                return ExtractRow<Variant, Reader, Branch + 1>(reader, branchIdx);
            }
        }

        Database<Driver> &db_;
        std::tuple<Projections...> projections_;
        std::vector<std::pair<size_t, SortOrder>> orderColumns_;
        std::optional<size_t> limit_;
        std::optional<size_t> offset_;
    };
} // namespace tessera::detail

namespace tessera
{
    template <DatabaseDriverConcept Driver>
    template <typename... Projections>
    inline auto Database<Driver>::UnionAll(Projections... projections)
    {
        return detail::UnionAllBuilder<Driver, Projections...>(*this, std::move(projections)...);
    }
} // namespace tessera
