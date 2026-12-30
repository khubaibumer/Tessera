// SPDX-License-Identifier: GPL-3.0-only OR LicenseRef-Tessera-Commercial
#pragma once

/// @file graph.hpp
/// @brief Zero-overhead Tier 4 object-graph writes, eager multi-level tree hydration, and M:N join-table helpers.

#include "dialect/sql_builder.hpp"
#include "orm/database.hpp"
#include "orm/table.hpp"
#include "schema/foreign_key_traits.hpp"
#include "query/relations.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <tuple>
#include <type_traits>
#include <utility>
#include <vector>

namespace tessera
{
    // =========================================================================
    // 4A: Child-Group Descriptors for Atomic Parent + Child Graph Writes
    // =========================================================================

    /// @brief Descriptor binding a mutable vector of child rows to an inferred TESSERA_FOREIGN_KEY for WriteGraph.
    template <MappedTable Child>
    struct ChildGroupSpec
    {
        /// @brief Child table type to persist under the parent.
        using child_type = Child;
        /// @brief Indicates that foreign key columns are inferred from TESSERA_FOREIGN_KEY.
        static constexpr bool kExplicitKey = false;
        /// @brief Mutable reference to the child rows (FKs and generated PKs are updated in place).
        std::vector<Child> *children = nullptr;
    };

    /// @brief Descriptor binding a mutable vector of child rows with explicit foreign-key columns for WriteGraph.
    template <MappedTable Child, typename ChildMember, MappedTable Parent, typename ParentMember>
    struct ExplicitChildGroupSpec
    {
        /// @brief Child table type to persist under the parent.
        using child_type = Child;
        /// @brief Parent table type referenced by `refMember`.
        using parent_type = Parent;
        /// @brief Indicates that foreign key columns are explicitly specified.
        static constexpr bool kExplicitKey = true;
        /// @brief Mutable reference to the child rows (FKs and generated PKs are updated in place).
        std::vector<Child> *children = nullptr;
        /// @brief Foreign key member pointer on Child.
        ChildMember Child::*fkMember;
        /// @brief Referenced key member pointer on Parent.
        ParentMember Parent::*refMember;
    };

    /// @brief Wraps a mutable child vector for atomic parent+child writes via Database::WriteGraph / StageGraph.
    template <MappedTable Child>
    [[nodiscard]] constexpr ChildGroupSpec<Child> WithChildren(std::vector<Child> &children) noexcept
    {
        return ChildGroupSpec<Child>{&children};
    }

    /// @brief Wraps a mutable child vector with explicit FK columns (for tables with multiple FKs to the same parent).
    template <MappedTable Child, typename ChildMember, MappedTable Parent, typename ParentMember>
    [[nodiscard]] constexpr ExplicitChildGroupSpec<Child, ChildMember, Parent, ParentMember>
    WithChildren(std::vector<Child> &children,
                 ChildMember Child::*fkMember,
                 ParentMember Parent::*refMember) noexcept
    {
        static_assert(detail::AreForeignKeyTypesCompatible<ChildMember, ParentMember>(),
                      "Foreign key column type is incompatible with referenced parent column type");
        return ExplicitChildGroupSpec<Child, ChildMember, Parent, ParentMember>{&children, fkMember, refMember};
    }

    // =========================================================================
    // 4B: Eager Multi-Level Tree Hydration Descriptors & Value-Type Nodes
    // =========================================================================

    /// @brief Declarative eager-load branch inferring the foreign key from TESSERA_FOREIGN_KEY.
    template <MappedTable Child, typename... SubIncludes>
    struct IncludeSpec
    {
        /// @brief Child table loaded by this branch.
        using child_type = Child;
        /// @brief Indicates that foreign key columns are inferred from TESSERA_FOREIGN_KEY.
        static constexpr bool kExplicitKey = false;
        /// @brief Nested child include specifications loaded beneath each Child row.
        std::tuple<SubIncludes...> subIncludes;
    };

    /// @brief Declarative eager-load branch with explicit FK columns (for multi-FK schemas).
    template <MappedTable Child, typename ChildMember, MappedTable Parent, typename ParentMember, typename... SubIncludes>
    struct ExplicitIncludeSpec
    {
        /// @brief Child table loaded by this branch.
        using child_type = Child;
        /// @brief Parent table referenced by `refMember`.
        using parent_type = Parent;
        /// @brief Indicates that foreign key columns are explicitly specified.
        static constexpr bool kExplicitKey = true;
        /// @brief Foreign key member pointer on Child.
        ChildMember Child::*fkMember;
        /// @brief Referenced key member pointer on Parent.
        ParentMember Parent::*refMember;
        /// @brief Nested child include specifications loaded beneath each Child row.
        std::tuple<SubIncludes...> subIncludes;
    };

    /// @brief Creates an eager-load branch for Database::LoadGraph inferring the FK from TESSERA_FOREIGN_KEY.
    template <MappedTable Child, typename... SubIncludes>
    [[nodiscard]] constexpr IncludeSpec<Child, SubIncludes...> Include(SubIncludes... subIncludes) noexcept
    {
        return IncludeSpec<Child, SubIncludes...>{std::make_tuple(std::move(subIncludes)...)};
    }

    /// @brief Creates an eager-load branch for Database::LoadGraph with explicit foreign key columns.
    template <MappedTable Child, typename ChildMember, MappedTable Parent, typename ParentMember, typename... SubIncludes>
    [[nodiscard]] constexpr ExplicitIncludeSpec<Child, ChildMember, Parent, ParentMember, SubIncludes...>
    IncludeOn(ChildMember Child::*fkMember, ParentMember Parent::*refMember, SubIncludes... subIncludes) noexcept
    {
        static_assert(detail::AreForeignKeyTypesCompatible<ChildMember, ParentMember>(),
                      "Foreign key column type is incompatible with referenced parent column type");
        return ExplicitIncludeSpec<Child, ChildMember, Parent, ParentMember, SubIncludes...>{
            fkMember, refMember, std::make_tuple(std::move(subIncludes)...)};
    }

    /// @brief Self-contained, pure value-type tree node returned by Database::LoadGraph and accepted by WriteGraph.
    ///
    /// Holds no database pointers or lazy proxies—safe to move, copy, return, and pass across threads.
    template <MappedTable T, typename... ChildNodes>
    struct Loaded
    {
        /// @brief Mapped table type stored at this tree node.
        using value_type = T;
        /// @brief Tuple of child node vectors corresponding to each eager-loaded branch.
        using children_tuple_type = std::tuple<std::vector<ChildNodes>...>;

        /// @brief Row data for this node.
        T value{};
        /// @brief Eagerly loaded child subtrees, one vector per requested Include branch.
        children_tuple_type children{};

        /// @brief Returns the child node vector at compile-time branch index `Index`.
        template <size_t Index>
        [[nodiscard]] auto &ChildrenAt() noexcept
        {
            static_assert(Index < sizeof...(ChildNodes), "Loaded::ChildrenAt index out of range");
            return std::get<Index>(children);
        }

        /// @brief Returns the const child node vector at compile-time branch index `Index`.
        template <size_t Index>
        [[nodiscard]] const auto &ChildrenAt() const noexcept
        {
            static_assert(Index < sizeof...(ChildNodes), "Loaded::ChildrenAt index out of range");
            return std::get<Index>(children);
        }

        /// @brief Returns the child node vector whose node `value_type` matches `ChildTable`.
        template <MappedTable ChildTable>
        [[nodiscard]] auto &Children() noexcept
        {
            constexpr size_t kIdx = FindChildIndex<ChildTable>();
            return std::get<kIdx>(children);
        }

        /// @brief Returns the const child node vector whose node `value_type` matches `ChildTable`.
        template <MappedTable ChildTable>
        [[nodiscard]] const auto &Children() const noexcept
        {
            constexpr size_t kIdx = FindChildIndex<ChildTable>();
            return std::get<kIdx>(children);
        }

    private:
        template <MappedTable ChildTable>
        static consteval size_t FindChildIndex() noexcept
        {
            constexpr size_t kMatches = (size_t{std::is_same_v<typename ChildNodes::value_type, ChildTable>} + ... +
                                         size_t{0});
            static_assert(kMatches > 0, "Requested ChildTable was not included in this Loaded node");
            static_assert(kMatches == 1,
                          "Multiple branches share ChildTable; use ChildrenAt<Index>() to disambiguate");
            size_t idx = 0;
            size_t found = 0;
            auto check = [&]<typename Node>()
            {
                if constexpr (std::is_same_v<typename Node::value_type, ChildTable>)
                {
                    found = idx;
                }
                ++idx;
            };
            (check.template operator()<ChildNodes>(), ...);
            return found;
        }
    };

    /// @cond INTERNAL
    namespace detail
    {
        template <typename T>
        struct IsLoadedNode : std::false_type
        {
        };

        template <MappedTable T, typename... ChildNodes>
        struct IsLoadedNode<Loaded<T, ChildNodes...>> : std::true_type
        {
        };

        template <typename T>
        inline constexpr bool is_loaded_node_v = IsLoadedNode<std::decay_t<T>>::value;

        // Assigns a parent key value onto a child FK field (supporting optional child FKs & compatible integer widths).
        template <typename ChildFieldType, typename ParentFieldType>
        void AssignForeignKeyField(ChildFieldType &dst, const ParentFieldType &src)
        {
            if constexpr (is_optional_v<std::decay_t<ParentFieldType>>)
            {
                if (!src.has_value())
                {
                    if constexpr (is_optional_v<std::decay_t<ChildFieldType>>)
                    {
                        dst = std::nullopt;
                        return;
                    }
                    else
                    {
                        throw std::invalid_argument("Cannot stamp NULL parent key onto non-optional foreign key column");
                    }
                }
                AssignForeignKeyField(dst, *src);
            }
            else if constexpr (is_optional_v<std::decay_t<ChildFieldType>>)
            {
                using Inner = typename std::decay_t<ChildFieldType>::value_type;
                if constexpr (std::is_same_v<Inner, std::decay_t<ParentFieldType>>)
                {
                    dst = src;
                }
                else
                {
                    dst = static_cast<Inner>(src);
                }
            }
            else if constexpr (std::is_same_v<std::decay_t<ChildFieldType>, std::decay_t<ParentFieldType>>)
            {
                dst = src;
            }
            else
            {
                dst = static_cast<std::decay_t<ChildFieldType>>(src);
            }
        }

        template <typename Child, typename Parent, typename ChildTuple, typename ParentTuple>
        void StampForeignKeyMembers(Child &child,
                                    const Parent &parent,
                                    const ChildTuple &childMembers,
                                    const ParentTuple &parentMembers)
        {
            constexpr size_t kArity = std::tuple_size_v<ChildTuple>;
            [&]<size_t... Is>(std::index_sequence<Is...>)
            {
                (AssignForeignKeyField(child.*(std::get<Is>(childMembers)), parent.*(std::get<Is>(parentMembers))),
                 ...);
            }(std::make_index_sequence<kArity>{});
        }

        template <MappedTable Parent, DatabaseDriverConcept Driver, typename GroupSpec>
        void StageChildGroup(Database<Driver> &db, const Parent &parent, const GroupSpec &spec)
        {
            using Spec = std::decay_t<GroupSpec>;
            using Child = typename Spec::child_type;
            if (!spec.children)
            {
                return;
            }
            auto childTable = db.template Table<Child>();
            if constexpr (Spec::kExplicitKey)
            {
                static_assert(std::is_same_v<typename Spec::parent_type, Parent> ||
                                  std::is_base_of_v<typename Spec::parent_type, Parent>,
                              "Explicit WithChildren parent column does not belong to the parent table");
                const auto childMembers = std::make_tuple(spec.fkMember);
                const auto parentMembers = std::make_tuple(spec.refMember);
                for (auto &child : *spec.children)
                {
                    StampForeignKeyMembers(child, parent, childMembers, parentMembers);
                    (void)childTable.Stage(child);
                }
            }
            else
            {
                constexpr auto fk = GetUniqueForeignKey<Child, Parent>();
                const auto childMembers = ForeignKeyChildMembers(fk);
                const auto parentMembers = ForeignKeyParentMembers(fk);
                for (auto &child : *spec.children)
                {
                    StampForeignKeyMembers(child, parent, childMembers, parentMembers);
                    (void)childTable.Stage(child);
                }
            }
        }

        template <DatabaseDriverConcept Driver, MappedTable T, typename... ChildNodes>
        void StageLoadedNodeImpl(Database<Driver> &db, Loaded<T, ChildNodes...> &node)
        {
            (void)db.template Table<T>().Stage(node.value);
            if constexpr (sizeof...(ChildNodes) > 0)
            {
                [&]<size_t... Is>(std::index_sequence<Is...>)
                {
                    auto stageBranch = [&]<size_t I>()
                    {
                        auto &childVec = std::get<I>(node.children);
                        using ChildNode = typename std::decay_t<decltype(childVec)>::value_type;
                        using ChildTable = typename ChildNode::value_type;
                        constexpr auto fk = GetUniqueForeignKey<ChildTable, T>();
                        const auto childMembers = ForeignKeyChildMembers(fk);
                        const auto parentMembers = ForeignKeyParentMembers(fk);
                        for (auto &childNode : childVec)
                        {
                            StampForeignKeyMembers(childNode.value, node.value, childMembers, parentMembers);
                            StageLoadedNodeImpl(db, childNode);
                        }
                    };
                    (stageBranch.template operator()<Is>(), ...);
                }(std::index_sequence_for<ChildNodes...>{});
            }
        }

        // Compute the Loaded<...> node type produced by an IncludeSpec or ExplicitIncludeSpec.
        template <typename Spec>
        struct LoadedNodeForSpec;

        template <MappedTable Child, typename... SubIncludes>
        struct LoadedNodeForSpec<IncludeSpec<Child, SubIncludes...>>
        {
            using type = Loaded<Child, typename LoadedNodeForSpec<std::decay_t<SubIncludes>>::type...>;
        };

        template <MappedTable Child, typename ChildMember, MappedTable Parent, typename ParentMember, typename... SubIncludes>
        struct LoadedNodeForSpec<ExplicitIncludeSpec<Child, ChildMember, Parent, ParentMember, SubIncludes...>>
        {
            using type = Loaded<Child, typename LoadedNodeForSpec<std::decay_t<SubIncludes>>::type...>;
        };

        template <typename Spec>
        using loaded_node_for_spec_t = typename LoadedNodeForSpec<std::decay_t<Spec>>::type;

        template <DatabaseDriverConcept Driver, MappedTable Parent, typename... Includes>
        [[nodiscard]] std::vector<Loaded<Parent, loaded_node_for_spec_t<Includes>...>>
        LoadGraphImpl(Database<Driver> &db, const std::vector<Parent> &parents, const std::tuple<Includes...> &includes)
        {
            using ResultNode = Loaded<Parent, loaded_node_for_spec_t<Includes>...>;
            std::vector<ResultNode> nodes;
            nodes.reserve(parents.size());
            for (const auto &p : parents)
            {
                ResultNode node;
                node.value = p;
                nodes.push_back(std::move(node));
            }
            if (parents.empty())
            {
                return nodes;
            }

            if constexpr (sizeof...(Includes) > 0)
            {
                [&]<size_t... Is>(std::index_sequence<Is...>)
                {
                    auto loadBranch = [&]<size_t I>()
                    {
                        const auto &spec = std::get<I>(includes);
                        using Spec = std::decay_t<decltype(spec)>;
                        using Child = typename Spec::child_type;

                        std::vector<std::vector<Child>> grouped;
                        if constexpr (Spec::kExplicitKey)
                        {
                            static_assert(std::is_same_v<typename Spec::parent_type, Parent> ||
                                              std::is_base_of_v<typename Spec::parent_type, Parent>,
                                          "Explicit IncludeOn parent column does not belong to Parent table");
                            grouped = PreloadImpl<Child, Parent>(
                                db, parents, std::make_tuple(spec.fkMember), std::make_tuple(spec.refMember));
                        }
                        else
                        {
                            constexpr auto fk = GetUniqueForeignKey<Child, Parent>();
                            grouped = PreloadImpl<Child, Parent>(
                                db, parents, ForeignKeyChildMembers(fk), ForeignKeyParentMembers(fk));
                        }

                        // Flatten children across all parents so the next recursion level executes in 1 query (no N+1).
                        std::vector<Child> flatChildren;
                        std::vector<size_t> counts;
                        counts.reserve(grouped.size());
                        size_t totalChildren = 0;
                        for (const auto &g : grouped)
                        {
                            counts.push_back(g.size());
                            totalChildren += g.size();
                        }
                        flatChildren.reserve(totalChildren);
                        for (auto &g : grouped)
                        {
                            for (auto &c : g)
                            {
                                flatChildren.push_back(std::move(c));
                            }
                        }

                        auto childNodes = LoadGraphImpl(db, flatChildren, spec.subIncludes);
                        size_t cursor = 0;
                        for (size_t pIdx = 0; pIdx < nodes.size(); ++pIdx)
                        {
                            auto &targetVec = std::get<I>(nodes[pIdx].children);
                            const size_t cnt = counts[pIdx];
                            targetVec.reserve(cnt);
                            for (size_t k = 0; k < cnt; ++k)
                            {
                                targetVec.push_back(std::move(childNodes[cursor++]));
                            }
                        }
                    };
                    (loadBranch.template operator()<Is>(), ...);
                }(std::index_sequence_for<Includes...>{});
            }

            return nodes;
        }

        // ---------------------------------------------------------------------
        // 4C: Many-to-Many (M:N) Join-Table Helpers
        // ---------------------------------------------------------------------

        template <MappedTable T, RowReader Reader>
        [[nodiscard]] T ExtractMappedRowAtOffset(const Reader &reader, int colOffset)
        {
            T item{};
            int col = colOffset;
            ForEach(TableTraits<T>::fields, [&](const auto &field)
            {
                item.*(field.member_ptr) = ExtractField(field, reader, col++);
            });
            return item;
        }

        template <MappedTable Target, MappedTable JoinTable, MappedTable Source, DatabaseDriverConcept Driver>
        [[nodiscard]] std::vector<Target> FindRelatedThroughImpl(Database<Driver> &db, const Source &source)
        {
            using Dialect = typename Driver::dialect_type;
            constexpr auto srcFk = GetUniqueForeignKey<JoinTable, Source>();
            constexpr auto tgtFk = GetUniqueForeignKey<JoinTable, Target>();

            const auto joinSrcMembers = ForeignKeyChildMembers(srcFk);
            const auto srcMembers = ForeignKeyParentMembers(srcFk);
            const auto joinTgtMembers = ForeignKeyChildMembers(tgtFk);
            const auto tgtMembers = ForeignKeyParentMembers(tgtFk);

            using SrcKeyTuple = CanonicalKeyTupleT<decltype(joinSrcMembers), decltype(srcMembers)>;
            constexpr size_t kSrcArity = std::tuple_size_v<decltype(joinSrcMembers)>;
            constexpr size_t kTgtArity = std::tuple_size_v<decltype(joinTgtMembers)>;

            const auto keyOpt = ExtractCanonicalKey<SrcKeyTuple>(source, srcMembers);
            if (!keyOpt.has_value())
            {
                return {};
            }

            SqlBuilder<Dialect> b(256);
            b.Raw("SELECT ");
            bool firstCol = true;
            ForEach(TableTraits<Target>::fields, [&](const auto &field)
            {
                if (!firstCol)
                {
                    b.Raw(", ");
                }
                firstCol = false;
                b.Ident(TableTraits<Target>::name, "table").Raw('.').Ident(field.name);
            });
            b.Raw(" FROM ")
                .QualifiedTable(TableTraits<Target>::name, false)
                .Raw(" INNER JOIN ")
                .QualifiedTable(TableTraits<JoinTable>::name, false)
                .Raw(" ON ");

            [&]<size_t... Is>(std::index_sequence<Is...>)
            {
                auto appendOn = [&]<size_t I>()
                {
                    if constexpr (I != 0)
                    {
                        b.Raw(" AND ");
                    }
                    const char *joinCol = nullptr;
                    const char *tgtCol = nullptr;
                    VisitField<JoinTable>(std::get<I>(joinTgtMembers), [&](const auto &f) { joinCol = f.name; });
                    VisitField<Target>(std::get<I>(tgtMembers), [&](const auto &f) { tgtCol = f.name; });
                    b.Ident(TableTraits<JoinTable>::name, "table")
                        .Raw('.')
                        .Ident(joinCol)
                        .Raw(" = ")
                        .Ident(TableTraits<Target>::name, "table")
                        .Raw('.')
                        .Ident(tgtCol);
                };
                (appendOn.template operator()<Is>(), ...);
            }(std::make_index_sequence<kTgtArity>{});

            b.Raw(" WHERE ");
            [&]<size_t... Is>(std::index_sequence<Is...>)
            {
                auto appendWhere = [&]<size_t I>()
                {
                    if constexpr (I != 0)
                    {
                        b.Raw(" AND ");
                    }
                    const char *joinSrcCol = nullptr;
                    VisitField<JoinTable>(std::get<I>(joinSrcMembers), [&](const auto &f) { joinSrcCol = f.name; });
                    b.Ident(TableTraits<JoinTable>::name, "table").Raw('.').Ident(joinSrcCol).Raw(" = ").Param();
                };
                (appendWhere.template operator()<Is>(), ...);
            }(std::make_index_sequence<kSrcArity>{});
            b.Raw(';');

            auto lock = db.LockRead();
            auto stmt = db.AcquireStatement(b.View());
            int bindIndex = 1;
            BindCanonicalKey<JoinTable>(joinSrcMembers, *keyOpt, stmt.Binder(), bindIndex);

            std::vector<Target> results;
            while (stmt.Step() == StepResult::Row)
            {
                results.push_back(ExtractMappedRow<Target>(stmt.Reader()));
            }
            return results;
        }

        template <MappedTable Target, MappedTable JoinTable, MappedTable Source, DatabaseDriverConcept Driver>
        [[nodiscard]] std::vector<std::vector<Target>> PreloadThroughImpl(Database<Driver> &db,
                                                                          const std::vector<Source> &sources)
        {
            using Dialect = typename Driver::dialect_type;
            constexpr auto srcFk = GetUniqueForeignKey<JoinTable, Source>();
            constexpr auto tgtFk = GetUniqueForeignKey<JoinTable, Target>();

            const auto joinSrcMembers = ForeignKeyChildMembers(srcFk);
            const auto srcMembers = ForeignKeyParentMembers(srcFk);
            const auto joinTgtMembers = ForeignKeyChildMembers(tgtFk);
            const auto tgtMembers = ForeignKeyParentMembers(tgtFk);

            using SrcKeyTuple = CanonicalKeyTupleT<decltype(joinSrcMembers), decltype(srcMembers)>;
            constexpr size_t kSrcArity = std::tuple_size_v<decltype(joinSrcMembers)>;
            constexpr size_t kTgtArity = std::tuple_size_v<decltype(joinTgtMembers)>;

            std::vector<std::vector<Target>> grouped(sources.size());
            if (sources.empty())
            {
                return grouped;
            }

            std::map<SrcKeyTuple, std::vector<size_t>> indicesByKey;
            std::vector<SrcKeyTuple> uniqueKeys;
            uniqueKeys.reserve(sources.size());

            for (size_t i = 0; i < sources.size(); ++i)
            {
                if (auto keyOpt = ExtractCanonicalKey<SrcKeyTuple>(sources[i], srcMembers); keyOpt.has_value())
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

            std::array<const char *, kSrcArity> joinSrcCols{};
            [&]<size_t... Is>(std::index_sequence<Is...>)
            {
                auto resolve = [&]<size_t I>()
                {
                    VisitField<JoinTable>(std::get<I>(joinSrcMembers), [&](const auto &f) { joinSrcCols[I] = f.name; });
                };
                (resolve.template operator()<Is>(), ...);
            }(std::make_index_sequence<kSrcArity>{});

            constexpr size_t kMaxParamsPerBatch = 400;
            const size_t maxKeysPerBatch = std::max<size_t>(1, kMaxParamsPerBatch / kSrcArity);

            auto lock = db.LockRead();
            for (size_t offset = 0; offset < uniqueKeys.size(); offset += maxKeysPerBatch)
            {
                const size_t batchCount = std::min(maxKeysPerBatch, uniqueKeys.size() - offset);

                SqlBuilder<Dialect> b(320);
                b.Raw("SELECT ");
                for (size_t i = 0; i < kSrcArity; ++i)
                {
                    if (i != 0)
                    {
                        b.Raw(", ");
                    }
                    b.Ident(TableTraits<JoinTable>::name, "table").Raw('.').Ident(joinSrcCols[i]);
                }
                ForEach(TableTraits<Target>::fields, [&](const auto &field)
                {
                    b.Raw(", ").Ident(TableTraits<Target>::name, "table").Raw('.').Ident(field.name);
                });

                b.Raw(" FROM ")
                    .QualifiedTable(TableTraits<Target>::name, false)
                    .Raw(" INNER JOIN ")
                    .QualifiedTable(TableTraits<JoinTable>::name, false)
                    .Raw(" ON ");

                [&]<size_t... Is>(std::index_sequence<Is...>)
                {
                    auto appendOn = [&]<size_t I>()
                    {
                        if constexpr (I != 0)
                        {
                            b.Raw(" AND ");
                        }
                        const char *joinCol = nullptr;
                        const char *tgtCol = nullptr;
                        VisitField<JoinTable>(std::get<I>(joinTgtMembers), [&](const auto &f) { joinCol = f.name; });
                        VisitField<Target>(std::get<I>(tgtMembers), [&](const auto &f) { tgtCol = f.name; });
                        b.Ident(TableTraits<JoinTable>::name, "table")
                            .Raw('.')
                            .Ident(joinCol)
                            .Raw(" = ")
                            .Ident(TableTraits<Target>::name, "table")
                            .Raw('.')
                            .Ident(tgtCol);
                    };
                    (appendOn.template operator()<Is>(), ...);
                }(std::make_index_sequence<kTgtArity>{});

                b.Raw(" WHERE ");
                if constexpr (kSrcArity == 1)
                {
                    b.Ident(TableTraits<JoinTable>::name, "table").Raw('.').Ident(joinSrcCols[0]).Raw(" IN (");
                    for (size_t i = 0; i < batchCount; ++i)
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
                    for (size_t i = 0; i < batchCount; ++i)
                    {
                        if (i != 0)
                        {
                            b.Raw(" OR ");
                        }
                        b.Raw('(');
                        for (size_t c = 0; c < kSrcArity; ++c)
                        {
                            if (c != 0)
                            {
                                b.Raw(" AND ");
                            }
                            b.Ident(TableTraits<JoinTable>::name, "table")
                                .Raw('.')
                                .Ident(joinSrcCols[c])
                                .Raw(" = ")
                                .Param();
                        }
                        b.Raw(')');
                    }
                    b.Raw(';');
                }

                auto stmt = db.AcquireStatement(b.View());
                int bindIndex = 1;
                for (size_t k = 0; k < batchCount; ++k)
                {
                    BindCanonicalKey<JoinTable>(joinSrcMembers, uniqueKeys[offset + k], stmt.Binder(), bindIndex);
                }

                while (stmt.Step() == StepResult::Row)
                {
                    const auto &reader = stmt.Reader();
                    SrcKeyTuple rowKey = [&]<size_t... Is>(std::index_sequence<Is...>)
                    {
                        auto extractKeyElem = [&]<size_t I>()
                        {
                            using TargetElem = std::tuple_element_t<I, SrcKeyTuple>;
                            const auto mem = std::get<I>(joinSrcMembers);
                            using FieldVal = std::decay_t<UnwrapOptionalT<member_value_t<decltype(mem)>>>;
                            const auto raw = ExtractMember<FieldVal, JoinTable>(mem, reader, static_cast<int>(I));
                            return ConvertKeyValue<TargetElem>(raw);
                        };
                        return SrcKeyTuple{extractKeyElem.template operator()<Is>()...};
                    }(std::make_index_sequence<kSrcArity>{});

                    Target targetRow = ExtractMappedRowAtOffset<Target>(reader, static_cast<int>(kSrcArity));
                    if (const auto it = indicesByKey.find(rowKey); it != indicesByKey.end())
                    {
                        const auto &targets = it->second;
                        for (size_t t = 0; t + 1 < targets.size(); ++t)
                        {
                            grouped[targets[t]].push_back(targetRow);
                        }
                        grouped[targets.back()].push_back(std::move(targetRow));
                    }
                }
            }

            return grouped;
        }

        template <MappedTable JoinTable, MappedTable Source, MappedTable Target, DatabaseDriverConcept Driver>
        void StageLinkImpl(Database<Driver> &db, const Source &source, const Target &target)
        {
            constexpr auto srcFk = GetUniqueForeignKey<JoinTable, Source>();
            constexpr auto tgtFk = GetUniqueForeignKey<JoinTable, Target>();

            const auto joinSrcMembers = ForeignKeyChildMembers(srcFk);
            const auto srcMembers = ForeignKeyParentMembers(srcFk);
            const auto joinTgtMembers = ForeignKeyChildMembers(tgtFk);
            const auto tgtMembers = ForeignKeyParentMembers(tgtFk);

            JoinTable row{};
            StampForeignKeyMembers(row, source, joinSrcMembers, srcMembers);
            StampForeignKeyMembers(row, target, joinTgtMembers, tgtMembers);

            const auto conflictTarget = std::apply(
                [](auto... members)
                {
                    return OnConflict(members...);
                },
                std::tuple_cat(joinSrcMembers, joinTgtMembers));
            (void)db.template Table<JoinTable>().StageUpsert(row, conflictTarget);
        }

        template <MappedTable JoinTable, MappedTable Source, MappedTable Target, DatabaseDriverConcept Driver>
        int64_t StageUnlinkImpl(Database<Driver> &db, const Source &source, const Target &target)
        {
            using Dialect = typename Driver::dialect_type;
            constexpr auto srcFk = GetUniqueForeignKey<JoinTable, Source>();
            constexpr auto tgtFk = GetUniqueForeignKey<JoinTable, Target>();

            const auto joinSrcMembers = ForeignKeyChildMembers(srcFk);
            const auto srcMembers = ForeignKeyParentMembers(srcFk);
            const auto joinTgtMembers = ForeignKeyChildMembers(tgtFk);
            const auto tgtMembers = ForeignKeyParentMembers(tgtFk);

            using SrcKeyTuple = CanonicalKeyTupleT<decltype(joinSrcMembers), decltype(srcMembers)>;
            using TgtKeyTuple = CanonicalKeyTupleT<decltype(joinTgtMembers), decltype(tgtMembers)>;
            const auto srcKey = ExtractCanonicalKey<SrcKeyTuple>(source, srcMembers);
            const auto tgtKey = ExtractCanonicalKey<TgtKeyTuple>(target, tgtMembers);
            if (!srcKey.has_value() || !tgtKey.has_value())
            {
                return 0;
            }

            constexpr size_t kSrcArity = std::tuple_size_v<decltype(joinSrcMembers)>;
            constexpr size_t kTgtArity = std::tuple_size_v<decltype(joinTgtMembers)>;

            SqlBuilder<Dialect> b(192);
            b.Raw("DELETE FROM ").QualifiedTable(TableTraits<JoinTable>::name, false).Raw(" WHERE ");
            bool first = true;
            [&]<size_t... Is>(std::index_sequence<Is...>)
            {
                auto appendOne = [&]<size_t I>()
                {
                    if (!first)
                    {
                        b.Raw(" AND ");
                    }
                    first = false;
                    const char *colName = nullptr;
                    VisitField<JoinTable>(std::get<I>(joinSrcMembers), [&](const auto &f) { colName = f.name; });
                    b.Ident(colName).Raw(" = ").Param();
                };
                (appendOne.template operator()<Is>(), ...);
            }(std::make_index_sequence<kSrcArity>{});
            [&]<size_t... Is>(std::index_sequence<Is...>)
            {
                auto appendOne = [&]<size_t I>()
                {
                    if (!first)
                    {
                        b.Raw(" AND ");
                    }
                    first = false;
                    const char *colName = nullptr;
                    VisitField<JoinTable>(std::get<I>(joinTgtMembers), [&](const auto &f) { colName = f.name; });
                    b.Ident(colName).Raw(" = ").Param();
                };
                (appendOne.template operator()<Is>(), ...);
            }(std::make_index_sequence<kTgtArity>{});
            b.Raw(';');

            auto lock = db.LockWrite();
            auto stmt = db.AcquireStatement(b.View());
            int bindIndex = 1;
            BindCanonicalKey<JoinTable>(joinSrcMembers, *srcKey, stmt.Binder(), bindIndex);
            BindCanonicalKey<JoinTable>(joinTgtMembers, *tgtKey, stmt.Binder(), bindIndex);
            (void)stmt.Step();
            return db.AffectedRows();
        }

        template <MappedTable JoinTable, MappedTable Source, MappedTable Target, DatabaseDriverConcept Driver>
        void StageSyncLinksImpl(Database<Driver> &db, const Source &source, const std::vector<Target> &targets)
        {
            using Dialect = typename Driver::dialect_type;
            constexpr auto srcFk = GetUniqueForeignKey<JoinTable, Source>();
            const auto joinSrcMembers = ForeignKeyChildMembers(srcFk);
            const auto srcMembers = ForeignKeyParentMembers(srcFk);

            using SrcKeyTuple = CanonicalKeyTupleT<decltype(joinSrcMembers), decltype(srcMembers)>;
            const auto srcKey = ExtractCanonicalKey<SrcKeyTuple>(source, srcMembers);
            if (!srcKey.has_value())
            {
                return;
            }

            constexpr size_t kSrcArity = std::tuple_size_v<decltype(joinSrcMembers)>;
            SqlBuilder<Dialect> b(160);
            b.Raw("DELETE FROM ").QualifiedTable(TableTraits<JoinTable>::name, false).Raw(" WHERE ");
            [&]<size_t... Is>(std::index_sequence<Is...>)
            {
                auto appendOne = [&]<size_t I>()
                {
                    if constexpr (I != 0)
                    {
                        b.Raw(" AND ");
                    }
                    const char *colName = nullptr;
                    VisitField<JoinTable>(std::get<I>(joinSrcMembers), [&](const auto &f) { colName = f.name; });
                    b.Ident(colName).Raw(" = ").Param();
                };
                (appendOne.template operator()<Is>(), ...);
            }(std::make_index_sequence<kSrcArity>{});
            b.Raw(';');

            {
                auto lock = db.LockWrite();
                auto stmt = db.AcquireStatement(b.View());
                int bindIndex = 1;
                BindCanonicalKey<JoinTable>(joinSrcMembers, *srcKey, stmt.Binder(), bindIndex);
                (void)stmt.Step();
            }

            for (const auto &target : targets)
            {
                StageLinkImpl<JoinTable>(db, source, target);
            }
        }
    } // namespace detail
    /// @endcond

    // =========================================================================
    // Database<Driver> Member Definitions for Tier 4A, 4B, and 4C
    // =========================================================================

    template <DatabaseDriverConcept Driver>
    template <MappedTable Parent, MappedTable Child>
    inline void Database<Driver>::StageWithChildren(Parent &parent, std::vector<Child> &children)
    {
        StageGraph(parent, WithChildren(children));
    }

    template <DatabaseDriverConcept Driver>
    template <MappedTable Parent, MappedTable Child, typename ChildMember, typename ParentMember>
    inline void Database<Driver>::StageWithChildren(Parent &parent,
                                                    std::vector<Child> &children,
                                                    ChildMember Child::*fkMember,
                                                    ParentMember Parent::*refMember)
    {
        StageGraph(parent, WithChildren(children, fkMember, refMember));
    }

    template <DatabaseDriverConcept Driver>
    template <MappedTable Parent, MappedTable Child>
    inline void Database<Driver>::WriteWithChildren(Parent &parent, std::vector<Child> &children)
    {
        Transaction<Driver> tx(*this);
        StageWithChildren(parent, children);
        tx.Commit();
    }

    template <DatabaseDriverConcept Driver>
    template <MappedTable Parent, MappedTable Child, typename ChildMember, typename ParentMember>
    inline void Database<Driver>::WriteWithChildren(Parent &parent,
                                                    std::vector<Child> &children,
                                                    ChildMember Child::*fkMember,
                                                    ParentMember Parent::*refMember)
    {
        Transaction<Driver> tx(*this);
        StageWithChildren(parent, children, fkMember, refMember);
        tx.Commit();
    }

    template <DatabaseDriverConcept Driver>
    template <MappedTable Parent, typename... ChildGroups>
    inline void Database<Driver>::StageGraph(Parent &parent, ChildGroups &&...groups)
    {
        (void)Table<Parent>().Stage(parent);
        (detail::StageChildGroup(*this, parent, std::forward<ChildGroups>(groups)), ...);
    }

    template <DatabaseDriverConcept Driver>
    template <MappedTable Parent, typename... ChildGroups>
    inline void Database<Driver>::WriteGraph(Parent &parent, ChildGroups &&...groups)
    {
        Transaction<Driver> tx(*this);
        StageGraph(parent, std::forward<ChildGroups>(groups)...);
        tx.Commit();
    }

    template <DatabaseDriverConcept Driver>
    template <MappedTable T, typename... ChildNodes>
    inline void Database<Driver>::StageGraph(Loaded<T, ChildNodes...> &node)
    {
        detail::StageLoadedNodeImpl(*this, node);
    }

    template <DatabaseDriverConcept Driver>
    template <MappedTable T, typename... ChildNodes>
    inline void Database<Driver>::WriteGraph(Loaded<T, ChildNodes...> &node)
    {
        Transaction<Driver> tx(*this);
        StageGraph(node);
        tx.Commit();
    }

    template <DatabaseDriverConcept Driver>
    template <MappedTable Parent, typename... Includes>
    inline auto Database<Driver>::LoadGraph(const std::vector<Parent> &parents, Includes... includes)
    {
        return detail::LoadGraphImpl(*this, parents, std::make_tuple(std::move(includes)...));
    }

    template <DatabaseDriverConcept Driver>
    template <MappedTable Parent, typename... Includes>
    inline auto Database<Driver>::LoadGraph(const Parent &parent, Includes... includes)
    {
        std::vector<Parent> single{parent};
        auto nodes = LoadGraph(single, std::move(includes)...);
        return std::move(nodes.front());
    }

    template <DatabaseDriverConcept Driver>
    template <MappedTable Target, MappedTable JoinTable, MappedTable Source>
    inline std::vector<Target> Database<Driver>::FindRelatedThrough(const Source &source)
    {
        return detail::FindRelatedThroughImpl<Target, JoinTable, Source>(*this, source);
    }

    template <DatabaseDriverConcept Driver>
    template <MappedTable Target, MappedTable JoinTable, MappedTable Source>
    inline std::vector<std::vector<Target>> Database<Driver>::PreloadThrough(const std::vector<Source> &sources)
    {
        return detail::PreloadThroughImpl<Target, JoinTable, Source>(*this, sources);
    }

    template <DatabaseDriverConcept Driver>
    template <MappedTable JoinTable, MappedTable Source, MappedTable Target>
    inline void Database<Driver>::StageLink(const Source &source, const Target &target)
    {
        detail::StageLinkImpl<JoinTable>(*this, source, target);
    }

    template <DatabaseDriverConcept Driver>
    template <MappedTable JoinTable, MappedTable Source, MappedTable Target>
    inline void Database<Driver>::Link(const Source &source, const Target &target)
    {
        Transaction<Driver> tx(*this);
        StageLink<JoinTable>(source, target);
        tx.Commit();
    }

    template <DatabaseDriverConcept Driver>
    template <MappedTable JoinTable, MappedTable Source, MappedTable Target>
    inline int64_t Database<Driver>::StageUnlink(const Source &source, const Target &target)
    {
        return detail::StageUnlinkImpl<JoinTable>(*this, source, target);
    }

    template <DatabaseDriverConcept Driver>
    template <MappedTable JoinTable, MappedTable Source, MappedTable Target>
    inline int64_t Database<Driver>::Unlink(const Source &source, const Target &target)
    {
        Transaction<Driver> tx(*this);
        const int64_t removed = StageUnlink<JoinTable>(source, target);
        tx.Commit();
        return removed;
    }

    template <DatabaseDriverConcept Driver>
    template <MappedTable JoinTable, MappedTable Source, MappedTable Target>
    inline void Database<Driver>::StageSyncLinks(const Source &source, const std::vector<Target> &targets)
    {
        detail::StageSyncLinksImpl<JoinTable>(*this, source, targets);
    }

    template <DatabaseDriverConcept Driver>
    template <MappedTable JoinTable, MappedTable Source, MappedTable Target>
    inline void Database<Driver>::SyncLinks(const Source &source, const std::vector<Target> &targets)
    {
        Transaction<Driver> tx(*this);
        StageSyncLinks<JoinTable>(source, targets);
        tx.Commit();
    }
} // namespace tessera
