// SPDX-License-Identifier: GPL-3.0-only OR LicenseRef-Tessera-Commercial

#include <gtest/gtest.h>

#include "tessera/core/error.hpp"
#include "tessera/core/field_codec.hpp"
#include "tessera/core/metadata.hpp"
#include "tessera/core/options.hpp"
#include "tessera/core/text_codec.hpp"
#include "tessera/core/tmp.hpp"
#include "tessera/core/type_binding.hpp"
#include "tessera/core/version.hpp"
#include "tessera/core/wire_concepts.hpp"

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <map>
#include <optional>
#include <stdexcept>
#include <string>
#include <variant>
#include <vector>

namespace
{
    // -------------------------------------------------------------------------
    // Lightweight in-memory ParameterBinder + RowReader for Phase 1 unit tests
    // -------------------------------------------------------------------------
    struct MemoryCell
    {
        tessera::WireValueKind kind = tessera::WireValueKind::Null;
        bool boolVal = false;
        int64_t intVal = 0;
        double doubleVal = 0.0;
        std::string textVal;
        std::vector<std::byte> blobVal;
    };

    class MemoryWire
    {
    public:
        // ParameterBinder (1-based index)
        void BindNull(int index) { Slot(index) = MemoryCell{}; }

        void BindBool(int index, bool v)
        {
            auto &c = Slot(index);
            c = MemoryCell{};
            c.kind = tessera::WireValueKind::Boolean;
            c.boolVal = v;
        }

        void BindInt64(int index, int64_t v)
        {
            auto &c = Slot(index);
            c = MemoryCell{};
            c.kind = tessera::WireValueKind::Integer;
            c.intVal = v;
        }

        void BindDouble(int index, double v)
        {
            auto &c = Slot(index);
            c = MemoryCell{};
            c.kind = tessera::WireValueKind::Real;
            c.doubleVal = v;
        }

        void BindText(int index, std::string_view v)
        {
            auto &c = Slot(index);
            c = MemoryCell{};
            c.kind = tessera::WireValueKind::Text;
            c.textVal.assign(v.data(), v.size());
        }

        void BindBlob(int index, tessera::BlobView v)
        {
            auto &c = Slot(index);
            c = MemoryCell{};
            c.kind = tessera::WireValueKind::Blob;
            c.blobVal.assign(v.begin(), v.end());
        }

        // RowReader (0-based column index)
        [[nodiscard]] bool IsNull(int col) const
        {
            return At(col).kind == tessera::WireValueKind::Null;
        }

        [[nodiscard]] tessera::WireValueKind ColumnKind(int col) const
        {
            return At(col).kind;
        }

        [[nodiscard]] bool GetBool(int col) const { return At(col).boolVal; }
        [[nodiscard]] int64_t GetInt64(int col) const { return At(col).intVal; }
        [[nodiscard]] double GetDouble(int col) const { return At(col).doubleVal; }

        [[nodiscard]] std::string_view GetText(int col) const
        {
            const auto &s = At(col).textVal;
            return std::string_view(s.data(), s.size());
        }

        [[nodiscard]] tessera::BlobView GetBlob(int col) const
        {
            return At(col).blobVal;
        }

    private:
        MemoryCell &Slot(int oneBased)
        {
            const auto idx = static_cast<size_t>(oneBased - 1);
            if (cells_.size() <= idx)
            {
                cells_.resize(idx + 1);
            }
            return cells_[idx];
        }

        [[nodiscard]] const MemoryCell &At(int zeroBased) const
        {
            return cells_.at(static_cast<size_t>(zeroBased));
        }

        std::vector<MemoryCell> cells_;
    };

    static_assert(tessera::ParameterBinder<MemoryWire>);
    static_assert(tessera::RowReader<MemoryWire>);

    // -------------------------------------------------------------------------
    // Domain models for tests
    // -------------------------------------------------------------------------
    enum class Health
    {
        Good = 1,
        Degraded = 2,
        Bad = 3
    };

    enum class RawMode : int32_t
    {
        Off = 0,
        On = 1
    };

    struct Point
    {
        int32_t x{};
        int32_t y{};

        bool operator==(const Point &) const = default;
    };

    struct BaseEntity
    {
        int64_t id{};
        std::string tenant;
    };

    inline constexpr auto kStringBlobCodec = tessera::Codec(
        [](const std::string &value)
        {
            return std::vector<uint8_t>(value.begin(), value.end());
        },
        [](const std::vector<uint8_t> &stored)
        {
            return std::string(stored.begin(), stored.end());
        });

    inline constexpr auto kThrowingDbErrorCodec = tessera::Codec(
        [](const int &v) -> int
        {
            if (v < 0)
            {
                throw tessera::DatabaseError(tessera::ErrorCategory::IoError, 10, 0, "simulated io");
            }
            return v * 2;
        },
        [](const int &v) -> int
        {
            return v / 2;
        });

    struct TelemetryRow : BaseEntity
    {
        Health health{Health::Good};
        std::optional<Health> prevHealth;
        std::string payload;
        std::optional<std::string> comment;
        int scaled{0};
    };

    struct CompositeKeyRow
    {
        int64_t a{};
        int64_t b{};
        std::string label;
    };

    struct DirectSeqRow
    {
        int64_t seq{};
        std::string payload;
    };
} // namespace

TESSERA_ENUM_MAP(Health,
                 {Health::Good, "Good"},
                 {Health::Degraded, "Degraded"},
                 {Health::Bad, "Bad"})

TESSERA_TABLE(Point, "points",
              TESSERA_FIELD(&Point::x),
              TESSERA_FIELD(&Point::y))

TESSERA_TABLE(TelemetryRow, "telemetry",
              TESSERA_FIELD(&BaseEntity::id, tessera::PRIMARY_KEY),
              TESSERA_FIELD(&BaseEntity::tenant, "tenant_id", tessera::NOT_NULL),
              TESSERA_FIELD(&TelemetryRow::health, tessera::NOT_NULL, tessera::EnumTextCodec{}),
              TESSERA_FIELD(&TelemetryRow::prevHealth, tessera::EnumTextCodec{}),
              TESSERA_FIELD(&TelemetryRow::payload, "raw_payload", kStringBlobCodec),
              TESSERA_FIELD(&TelemetryRow::comment, kStringBlobCodec),
              TESSERA_FIELD(&TelemetryRow::scaled, kThrowingDbErrorCodec))

TESSERA_SHARED_SEQUENCE_FOR(TelemetryRow, "global_telemetry_seq", &TelemetryRow::id)

TESSERA_TABLE(DirectSeqRow, "direct_seq_rows",
              TESSERA_FIELD(&DirectSeqRow::seq, tessera::PRIMARY_KEY),
              TESSERA_FIELD(&DirectSeqRow::payload))

TESSERA_SHARED_SEQUENCE("direct_seq", &DirectSeqRow::seq)

TESSERA_TABLE(CompositeKeyRow, "composite_rows",
              TESSERA_FIELD(&CompositeKeyRow::a, tessera::PRIMARY_KEY),
              TESSERA_FIELD(&CompositeKeyRow::b, tessera::PRIMARY_KEY),
              TESSERA_FIELD(&CompositeKeyRow::label, tessera::NOT_NULL))

TESSERA_CONSTRAINTS(CompositeKeyRow,
                    TESSERA_UNIQUE(&CompositeKeyRow::a, &CompositeKeyRow::label),
                    TESSERA_INDEX("idx_comp_label", &CompositeKeyRow::label),
                    TESSERA_UNIQUE_INDEX("uidx_comp_ab", &CompositeKeyRow::a, &CompositeKeyRow::b))

// =============================================================================
// Tests
// =============================================================================

TEST(Phase1CoreTest, VersionAndErrorMetadata)
{
    EXPECT_EQ(tessera::kVersionMajor, 0);
    EXPECT_STREQ(tessera::kVersionString, "0.1.0");

    const tessera::DatabaseError err(tessera::ErrorCategory::ConstraintViolation, 19, 2067,
                                     "UNIQUE constraint failed", "INSERT INTO t VALUES (?)", "23505");
    EXPECT_EQ(err.Category(), tessera::ErrorCategory::ConstraintViolation);
    EXPECT_EQ(tessera::ErrorCategoryName(err.Category()), "ConstraintViolation");
    EXPECT_EQ(err.NativeCode(), 19);
    EXPECT_EQ(err.ExtendedCode(), 2067);
    EXPECT_EQ(err.Message(), "UNIQUE constraint failed");
    EXPECT_STREQ(err.what(), "UNIQUE constraint failed");
    EXPECT_EQ(err.Sql(), "INSERT INTO t VALUES (?)");
    EXPECT_EQ(err.SqlState(), "23505");
}

TEST(Phase1CoreTest, MetadataReflectionAndZeroOverheadLayout)
{
    static_assert(tessera::is_table_v<TelemetryRow>);
    static_assert(!tessera::is_table_v<int>);
    static_assert(tessera::has_table_constraints_v<CompositeKeyRow>);
    static_assert(!tessera::has_table_constraints_v<TelemetryRow>);
    static_assert(tessera::has_shared_sequence_v<TelemetryRow>);
    static_assert(tessera::has_shared_sequence_v<DirectSeqRow>);
    static_assert(tessera::detail::PrimaryKeyCount<TelemetryRow>() == 1);
    static_assert(tessera::detail::PrimaryKeyCount<CompositeKeyRow>() == 2);

    // Verify [[no_unique_address]] keeps stateless FieldMeta lean
    using PlainMeta = tessera::FieldMeta<Point, int32_t>;
    using EnumMeta = tessera::FieldMeta<TelemetryRow, Health, tessera::EnumTextCodec>;
    EXPECT_EQ(sizeof(PlainMeta), sizeof(EnumMeta));

    // Verify derived member names and explicit aliases
    std::vector<std::string> names;
    tessera::detail::ForEach(tessera::TableTraits<TelemetryRow>::fields, [&](const auto &field)
    {
        names.emplace_back(field.name);
    });
    ASSERT_EQ(names.size(), 7U);
    EXPECT_EQ(names[0], "id");
    EXPECT_EQ(names[1], "tenant_id");
    EXPECT_EQ(names[2], "health");
    EXPECT_EQ(names[3], "prevHealth");
    EXPECT_EQ(names[4], "raw_payload");
    EXPECT_EQ(names[5], "comment");
    EXPECT_EQ(names[6], "scaled");

    // Verify inherited base-member lookup works
    std::string foundName;
    tessera::detail::VisitField<TelemetryRow>(&BaseEntity::tenant, [&](const auto &field)
    {
        foundName = field.name;
    });
    EXPECT_EQ(foundName, "tenant_id");
}

TEST(Phase1CoreTest, TypeBindingPrimitivesAndOverflowSafety)
{
    using tessera::detail::TypeBinding;
    MemoryWire wire;

    // Signed & unsigned round-trips
    TypeBinding<int8_t>::Bind(wire, 1, int8_t{-42});
    EXPECT_EQ(TypeBinding<int8_t>::Extract(wire, 0), -42);

    TypeBinding<int64_t>::Bind(wire, 1, std::numeric_limits<int64_t>::max());
    EXPECT_EQ(TypeBinding<int64_t>::Extract(wire, 0), std::numeric_limits<int64_t>::max());

    // Overflow on narrowing signed extraction
    wire.BindInt64(1, 500);
    EXPECT_THROW((void)TypeBinding<int8_t>::Extract(wire, 0), std::overflow_error);

    // Unsigned overflow on bind (> INT64_MAX) and negative extraction
    EXPECT_THROW(TypeBinding<uint64_t>::Bind(wire, 1, std::numeric_limits<uint64_t>::max()), std::overflow_error);
    wire.BindInt64(1, -1);
    EXPECT_THROW((void)TypeBinding<uint32_t>::Extract(wire, 0), std::overflow_error);
    wire.BindInt64(1, 70000);
    EXPECT_THROW((void)TypeBinding<uint16_t>::Extract(wire, 0), std::overflow_error);

    // Bool, float, double
    TypeBinding<bool>::Bind(wire, 1, true);
    EXPECT_TRUE(TypeBinding<bool>::Extract(wire, 0));
    TypeBinding<float>::Bind(wire, 1, 3.25F);
    EXPECT_FLOAT_EQ(TypeBinding<float>::Extract(wire, 0), 3.25F);
    TypeBinding<double>::Bind(wire, 1, 2.718281828);
    EXPECT_DOUBLE_EQ(TypeBinding<double>::Extract(wire, 0), 2.718281828);

    // Strings with embedded NUL bytes
    const std::string withNul("abc\0def", 7);
    TypeBinding<std::string>::Bind(wire, 1, withNul);
    EXPECT_EQ(TypeBinding<std::string>::Extract(wire, 0), withNul);

    // Null const char*
    TypeBinding<const char *>::Bind(wire, 1, nullptr);
    EXPECT_TRUE(wire.IsNull(0));

    // BLOB vectors (non-empty and empty distinct from NULL)
    const std::vector<uint8_t> bytes{0x00, 0xAB, 0xFF};
    TypeBinding<std::vector<uint8_t>>::Bind(wire, 1, bytes);
    EXPECT_EQ(TypeBinding<std::vector<uint8_t>>::Extract(wire, 0), bytes);

    const std::vector<uint8_t> emptyBytes{};
    TypeBinding<std::vector<uint8_t>>::Bind(wire, 1, emptyBytes);
    EXPECT_FALSE(wire.IsNull(0));
    EXPECT_TRUE(TypeBinding<std::vector<uint8_t>>::Extract(wire, 0).empty());

    // Optional
    std::optional<int32_t> emptyOpt;
    TypeBinding<std::optional<int32_t>>::Bind(wire, 1, emptyOpt);
    EXPECT_TRUE(wire.IsNull(0));
    EXPECT_FALSE(TypeBinding<std::optional<int32_t>>::Extract(wire, 0).has_value());

    std::optional<int32_t> presentOpt = 99;
    TypeBinding<std::optional<int32_t>>::Bind(wire, 1, presentOpt);
    EXPECT_EQ(TypeBinding<std::optional<int32_t>>::Extract(wire, 0), 99);

    // Default enum as integer
    TypeBinding<RawMode>::Bind(wire, 1, RawMode::On);
    EXPECT_EQ(wire.ColumnKind(0), tessera::WireValueKind::Integer);
    EXPECT_EQ(TypeBinding<RawMode>::Extract(wire, 0), RawMode::On);

    // std::chrono::time_point
    using TimePoint = std::chrono::sys_time<std::chrono::milliseconds>;
    const TimePoint now = std::chrono::time_point_cast<std::chrono::milliseconds>(std::chrono::system_clock::now());
    TypeBinding<TimePoint>::Bind(wire, 1, now);
    EXPECT_EQ(TypeBinding<TimePoint>::Extract(wire, 0), now);
}

TEST(Phase1CoreTest, VariantAndNestedTextCodecRoundTrip)
{
    using tessera::detail::TypeBinding;
    using NestedVar = std::variant<std::monostate, bool, int64_t, double, std::string,
                                   std::vector<int32_t>, std::map<std::string, int32_t>, Point>;

    MemoryWire wire;

    const std::vector<NestedVar> samples = {
        std::monostate{},
        true,
        false,
        int64_t{1},
        int64_t{-9876543210LL},
        1.0,
        std::string("hello\0world\0!", 13),
        std::vector<int32_t>{10, 20, 30},
        std::map<std::string, int32_t>{{"a:1", 1}, {"b;2", 2}},
        Point{7, -13}
    };

    for (const auto &sample : samples)
    {
        TypeBinding<NestedVar>::Bind(wire, 1, sample);
        EXPECT_EQ(wire.ColumnKind(0), tessera::WireValueKind::Text);
        const auto decoded = TypeBinding<NestedVar>::Extract(wire, 0);
        EXPECT_EQ(decoded.index(), sample.index());
        EXPECT_EQ(decoded, sample);
    }

    // Reject non-text wire value or malformed version prefix
    wire.BindInt64(1, 42);
    EXPECT_THROW((void)TypeBinding<NestedVar>::Extract(wire, 0), std::invalid_argument);
    wire.BindText(1, "tessera_v99:0:0:");
    EXPECT_THROW((void)TypeBinding<NestedVar>::Extract(wire, 0), std::invalid_argument);
}

TEST(Phase1CoreTest, FieldCodecsBindExtractAndRestrictions)
{
    MemoryWire wire;

    // EnumTextCodec encodes/decodes as TEXT
    tessera::detail::BindMember<TelemetryRow>(&TelemetryRow::health, wire, 1, Health::Degraded);
    EXPECT_EQ(wire.ColumnKind(0), tessera::WireValueKind::Text);
    EXPECT_EQ(wire.GetText(0), "Degraded");
    EXPECT_EQ((tessera::detail::ExtractMember<Health, TelemetryRow>(&TelemetryRow::health, wire, 0)), Health::Degraded);

    // Unknown enum value and invalid label throw
    EXPECT_THROW(tessera::detail::BindMember<TelemetryRow>(&TelemetryRow::health, wire, 1, static_cast<Health>(99)),
                 std::invalid_argument);
    wire.BindText(1, "NonExistent");
    EXPECT_THROW((void)(tessera::detail::ExtractMember<Health, TelemetryRow>(&TelemetryRow::health, wire, 0)),
                 std::invalid_argument);

    // Optional codec field: NULL bypasses codec
    tessera::detail::BindMember<TelemetryRow>(&TelemetryRow::prevHealth, wire, 1, std::optional<Health>{std::nullopt});
    EXPECT_TRUE(wire.IsNull(0));
    EXPECT_FALSE((tessera::detail::ExtractMember<std::optional<Health>, TelemetryRow>(&TelemetryRow::prevHealth, wire, 0))
                     .has_value());

    // Non-optional codec field rejects SQL NULL
    wire.BindNull(1);
    EXPECT_THROW((void)(tessera::detail::ExtractMember<Health, TelemetryRow>(&TelemetryRow::health, wire, 0)),
                 std::invalid_argument);

    // Custom BLOB codec preserves embedded NULs and empty payload distinct from NULL
    const std::string binPayload("A\0B\0C", 5);
    tessera::detail::BindMember<TelemetryRow>(&TelemetryRow::payload, wire, 1, binPayload);
    EXPECT_EQ(wire.ColumnKind(0), tessera::WireValueKind::Blob);
    EXPECT_EQ((tessera::detail::ExtractMember<std::string, TelemetryRow>(&TelemetryRow::payload, wire, 0)), binPayload);

    tessera::detail::BindMember<TelemetryRow>(&TelemetryRow::comment, wire, 1, std::optional<std::string>{""});
    EXPECT_FALSE(wire.IsNull(0));
    EXPECT_EQ((tessera::detail::ExtractMember<std::optional<std::string>, TelemetryRow>(&TelemetryRow::comment, wire, 0)),
              std::optional<std::string>{""});

    // DatabaseError thrown inside user codec is wrapped as CodecError
    EXPECT_THROW(tessera::detail::BindMember<TelemetryRow>(&TelemetryRow::scaled, wire, 1, -5), tessera::CodecError);

    // Conservative operator guards on codec fields
    EXPECT_NO_THROW(tessera::detail::CheckMemberOperation<TelemetryRow>(&TelemetryRow::health, "="));
    EXPECT_NO_THROW(tessera::detail::CheckMemberOperation<TelemetryRow>(&TelemetryRow::health, "!="));
    EXPECT_NO_THROW(tessera::detail::CheckMemberOperation<TelemetryRow>(&TelemetryRow::health, "COUNT"));
    EXPECT_THROW(tessera::detail::CheckMemberOperation<TelemetryRow>(&TelemetryRow::health, "<"), std::invalid_argument);
    EXPECT_THROW(tessera::detail::CheckMemberOperation<TelemetryRow>(&TelemetryRow::health, "ORDER BY"),
                 std::invalid_argument);
    EXPECT_THROW(tessera::detail::CheckMemberOperation<TelemetryRow>(&TelemetryRow::health, "BETWEEN"),
                 std::invalid_argument);
    EXPECT_THROW(tessera::detail::CheckMemberOperation<TelemetryRow>(&TelemetryRow::health, "LIKE"),
                 std::invalid_argument);
    EXPECT_THROW(tessera::detail::CheckMemberOperation<TelemetryRow>(&TelemetryRow::health, "SUM"),
                 std::invalid_argument);
    EXPECT_THROW(tessera::detail::CheckMemberOperation<TelemetryRow>(&TelemetryRow::health, "JOIN"),
                 std::invalid_argument);

    // Non-codec fields allow all operations
    EXPECT_NO_THROW(tessera::detail::CheckMemberOperation<TelemetryRow>(&BaseEntity::id, "<"));
    EXPECT_NO_THROW(tessera::detail::CheckMemberOperation<TelemetryRow>(&BaseEntity::id, "ORDER BY"));
}

TEST(Phase1CoreTest, AllErrorCategoryNamesAndMalformedTextCodecInputs)
{
    using tessera::ErrorCategory;
    using tessera::ErrorCategoryName;

    EXPECT_EQ(ErrorCategoryName(ErrorCategory::Unknown), "Unknown");
    EXPECT_EQ(ErrorCategoryName(ErrorCategory::ConnectionFailed), "ConnectionFailed");
    EXPECT_EQ(ErrorCategoryName(ErrorCategory::Misuse), "Misuse");
    EXPECT_EQ(ErrorCategoryName(ErrorCategory::ConstraintViolation), "ConstraintViolation");
    EXPECT_EQ(ErrorCategoryName(ErrorCategory::Busy), "Busy");
    EXPECT_EQ(ErrorCategoryName(ErrorCategory::Locked), "Locked");
    EXPECT_EQ(ErrorCategoryName(ErrorCategory::Timeout), "Timeout");
    EXPECT_EQ(ErrorCategoryName(ErrorCategory::Corruption), "Corruption");
    EXPECT_EQ(ErrorCategoryName(ErrorCategory::SyntaxError), "SyntaxError");
    EXPECT_EQ(ErrorCategoryName(ErrorCategory::SchemaMismatch), "SchemaMismatch");
    EXPECT_EQ(ErrorCategoryName(ErrorCategory::TypeMismatch), "TypeMismatch");
    EXPECT_EQ(ErrorCategoryName(ErrorCategory::Overflow), "Overflow");
    EXPECT_EQ(ErrorCategoryName(ErrorCategory::IoError), "IoError");
    EXPECT_EQ(ErrorCategoryName(ErrorCategory::ReadOnly), "ReadOnly");
    EXPECT_EQ(ErrorCategoryName(ErrorCategory::TransactionError), "TransactionError");
    EXPECT_EQ(ErrorCategoryName(static_cast<ErrorCategory>(999)), "Unknown");

    // Malformed framed TextCodec payloads throw std::invalid_argument
    EXPECT_THROW((void)tessera::TextCodec<bool>::Decode("2"), std::invalid_argument);
    EXPECT_THROW((void)tessera::TextCodec<int32_t>::Decode("not-an-int"), std::invalid_argument);
    EXPECT_THROW((void)tessera::TextCodec<double>::Decode("not-a-float"), std::invalid_argument);
    EXPECT_THROW((void)tessera::TextCodec<std::optional<int32_t>>::Decode(""), std::invalid_argument);
    EXPECT_THROW((void)tessera::TextCodec<std::optional<int32_t>>::Decode("X"), std::invalid_argument);
    EXPECT_THROW((void)tessera::TextCodec<std::optional<int32_t>>::Decode("0extra"), std::invalid_argument);
    EXPECT_THROW((void)tessera::TextCodec<std::vector<int32_t>>::Decode("bad"), std::invalid_argument);
    EXPECT_THROW((void)tessera::TextCodec<std::vector<int32_t>>::Decode("1;99:abc"), std::invalid_argument);
    EXPECT_THROW((void)tessera::TextCodec<std::vector<int32_t>>::Decode("1;1:5extra"), std::invalid_argument);
    using StrIntMap = std::map<std::string, int32_t>;
    EXPECT_THROW((void)tessera::TextCodec<StrIntMap>::Decode("bad"), std::invalid_argument);
    EXPECT_THROW((void)tessera::TextCodec<StrIntMap>::Decode("1;1:a;1:1extra"), std::invalid_argument);
    using Var = std::variant<int32_t, std::string>;
    EXPECT_THROW((void)tessera::TextCodec<Var>::Decode("bad"), std::invalid_argument);
    EXPECT_THROW((void)tessera::TextCodec<Var>::Decode("99:x"), std::invalid_argument);
    EXPECT_THROW((void)tessera::TextCodec<Point>::Decode("1:1"), std::invalid_argument);
    EXPECT_THROW((void)tessera::TextCodec<Point>::Decode("1:11:2extra"), std::invalid_argument);
}
