// SPDX-License-Identifier: GPL-3.0-only OR LicenseRef-Tessera-Commercial
#pragma once

/// @file tessera.hpp
/// @brief Umbrella header for the Tessera C++20 multi-engine SQL ORM.

// 1. Core metadata, errors, options, type bindings, and codecs
#include "core/error.hpp"
#include "core/field_codec.hpp"
#include "core/locking.hpp"
#include "core/metadata.hpp"
#include "core/options.hpp"
#include "core/text_codec.hpp"
#include "core/tmp.hpp"
#include "core/type_binding.hpp"
#include "core/version.hpp"
#include "core/wire_concepts.hpp"

// 2. Dialect layer (SQLite default + PostgreSQL + MySQL/MariaDB dialects)
#include "dialect/dialect_concepts.hpp"
#include "dialect/mysql_dialect.hpp"
#include "dialect/postgres_dialect.hpp"
#include "dialect/sql_builder.hpp"
#include "dialect/sqlite_dialect.hpp"

// 3. Driver layer
#include "driver/driver_concepts.hpp"
#include "driver/statement_pool.hpp"
#if defined(TESSERA_HAS_SQLITE)
#    include "driver/sqlite_driver.hpp"
#endif

// 4. Schema generation, foreign key traits & cross-table sequences
#include "schema/foreign_key_traits.hpp"
#include "schema/schema_generator.hpp"
#include "schema/shared_sequence.hpp"

// 5. Expressions, query builders, foreign-key relations & object graphs
#include "query/expression.hpp"
#include "query/graph.hpp"
#include "query/join_builder.hpp"
#include "query/query_builder.hpp"
#include "query/relations.hpp"
#include "query/union_all_builder.hpp"

// 6. High-level ORM facades
#include "orm/async_writer.hpp"
#include "orm/database.hpp"
#include "orm/read_only_database.hpp"
#include "orm/table.hpp"
