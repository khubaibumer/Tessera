// SPDX-License-Identifier: GPL-3.0-only OR LicenseRef-Tessera-Commercial
#pragma once

/// @file type_binding.hpp
/// @brief Engine-independent C++ <-> SQL wire type bindings with compile-time dispatch and overflow safety.

#include "core/text_codec.hpp"
#include "core/wire_concepts.hpp"

#include <chrono>
#include <concepts>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <optional>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <type_traits>
#include <variant>
#include <vector>

/// @cond INTERNAL
namespace tessera::detail
{
    /// @brief Archetype satisfying ParameterBinder for compile-time concept checking of TypeBinding.
    struct ArchetypeBinder
    {
        void BindNull(int) {}
        void BindBool(int, bool) {}
        void BindInt64(int, int64_t) {}
        void BindDouble(int, double) {}
        void BindText(int, std::string_view) {}
        void BindBlob(int, BlobView) {}
    };

    /// @brief Archetype satisfying RowReader for compile-time concept checking of TypeBinding.
    struct ArchetypeReader
    {
        [[nodiscard]] bool IsNull(int) const { return false; }
        [[nodiscard]] WireValueKind ColumnKind(int) const { return WireValueKind::Null; }
        [[nodiscard]] bool GetBool(int) const { return false; }
        [[nodiscard]] int64_t GetInt64(int) const { return 0; }
        [[nodiscard]] double GetDouble(int) const { return 0.0; }
        [[nodiscard]] std::string_view GetText(int) const { return {}; }
        [[nodiscard]] BlobView GetBlob(int) const { return {}; }
    };

    static_assert(ParameterBinder<ArchetypeBinder>);
    static_assert(RowReader<ArchetypeReader>);

    /// @brief Primary trait mapping a C++ type to its logical SqlType and wire bind/extract logic.
    template <typename T, typename Enable = void>
    struct TypeBinding;

    /// @brief Concept satisfied when TypeBinding<T> supports parameter binding.
    template <typename T>
    concept BindableType = requires(ArchetypeBinder &binder, const std::decay_t<T> &val) {
        { TypeBinding<std::decay_t<T>>::sql_type } -> std::convertible_to<SqlType>;
        TypeBinding<std::decay_t<T>>::Bind(binder, 1, val);
    };

    /// @brief Concept satisfied when TypeBinding<T> supports row extraction.
    template <typename T>
    concept ExtractableType = requires(const ArchetypeReader &reader) {
        { TypeBinding<std::decay_t<T>>::sql_type } -> std::convertible_to<SqlType>;
        { TypeBinding<std::decay_t<T>>::Extract(reader, 0) } -> std::same_as<std::decay_t<T>>;
    };

    // -------------------------------------------------------------------------
    // 1. Signed Integral Types
    // -------------------------------------------------------------------------
    template <typename T>
    struct TypeBinding<T, std::enable_if_t<std::is_integral_v<T> && std::is_signed_v<T> && !std::is_same_v<T, bool>>>
    {
        static constexpr SqlType sql_type =
            sizeof(T) == 1   ? SqlType::Int8
            : sizeof(T) == 2 ? SqlType::Int16
            : sizeof(T) == 4 ? SqlType::Int32
                             : SqlType::Int64;

        template <ParameterBinder Binder>
        static void Bind(Binder &binder, int index, T value)
        {
            binder.BindInt64(index, static_cast<int64_t>(value));
        }

        template <RowReader Reader>
        static T Extract(const Reader &reader, int col)
        {
            const int64_t value = reader.GetInt64(col);
            if constexpr (sizeof(T) < sizeof(int64_t))
            {
                if (value < static_cast<int64_t>(std::numeric_limits<T>::lowest()) ||
                    value > static_cast<int64_t>(std::numeric_limits<T>::max()))
                {
                    throw std::overflow_error("SQL integer value is outside the signed target range");
                }
            }
            return static_cast<T>(value);
        }
    };

    // -------------------------------------------------------------------------
    // 2. Unsigned Integral Types
    // -------------------------------------------------------------------------
    template <typename T>
    struct TypeBinding<T, std::enable_if_t<std::is_integral_v<T> && std::is_unsigned_v<T> && !std::is_same_v<T, bool>>>
    {
        static constexpr SqlType sql_type =
            sizeof(T) == 1   ? SqlType::UInt8
            : sizeof(T) == 2 ? SqlType::UInt16
            : sizeof(T) == 4 ? SqlType::UInt32
                             : SqlType::UInt64;

        template <ParameterBinder Binder>
        static void Bind(Binder &binder, int index, T value)
        {
            if constexpr (std::numeric_limits<T>::max() > static_cast<T>(std::numeric_limits<int64_t>::max()))
            {
                if (value > static_cast<T>(std::numeric_limits<int64_t>::max()))
                {
                    throw std::overflow_error("Unsigned integer exceeds signed 64-bit SQL integer range");
                }
            }
            binder.BindInt64(index, static_cast<int64_t>(value));
        }

        template <RowReader Reader>
        static T Extract(const Reader &reader, int col)
        {
            const int64_t value = reader.GetInt64(col);
            if (value < 0)
            {
                throw std::overflow_error("Negative SQL integer cannot be extracted as unsigned");
            }
            if constexpr (sizeof(T) < sizeof(uint64_t))
            {
                if (static_cast<uint64_t>(value) > static_cast<uint64_t>(std::numeric_limits<T>::max()))
                {
                    throw std::overflow_error("SQL integer exceeds the unsigned target range");
                }
            }
            return static_cast<T>(value);
        }
    };

    // -------------------------------------------------------------------------
    // 3. Boolean
    // -------------------------------------------------------------------------
    template <>
    struct TypeBinding<bool>
    {
        static constexpr SqlType sql_type = SqlType::Boolean;

        template <ParameterBinder Binder>
        static void Bind(Binder &binder, int index, bool value)
        {
            binder.BindBool(index, value);
        }

        template <RowReader Reader>
        static bool Extract(const Reader &reader, int col)
        {
            return reader.GetBool(col);
        }
    };

    // -------------------------------------------------------------------------
    // 4. Floating Point
    // -------------------------------------------------------------------------
    template <>
    struct TypeBinding<double>
    {
        static constexpr SqlType sql_type = SqlType::Float64;

        template <ParameterBinder Binder>
        static void Bind(Binder &binder, int index, double value)
        {
            binder.BindDouble(index, value);
        }

        template <RowReader Reader>
        static double Extract(const Reader &reader, int col)
        {
            return reader.GetDouble(col);
        }
    };

    template <>
    struct TypeBinding<float>
    {
        static constexpr SqlType sql_type = SqlType::Float32;

        template <ParameterBinder Binder>
        static void Bind(Binder &binder, int index, float value)
        {
            binder.BindDouble(index, static_cast<double>(value));
        }

        template <RowReader Reader>
        static float Extract(const Reader &reader, int col)
        {
            return static_cast<float>(reader.GetDouble(col));
        }
    };

    // -------------------------------------------------------------------------
    // 5. Text / Strings
    // -------------------------------------------------------------------------
    template <>
    struct TypeBinding<std::string>
    {
        static constexpr SqlType sql_type = SqlType::Text;

        template <ParameterBinder Binder>
        static void Bind(Binder &binder, int index, const std::string &value)
        {
            binder.BindText(index, std::string_view(value.data(), value.size()));
        }

        template <RowReader Reader>
        static std::string Extract(const Reader &reader, int col)
        {
            const std::string_view sv = reader.GetText(col);
            return std::string(sv.data(), sv.size());
        }
    };

    template <>
    struct TypeBinding<std::string_view>
    {
        static constexpr SqlType sql_type = SqlType::Text;

        template <ParameterBinder Binder>
        static void Bind(Binder &binder, int index, std::string_view value)
        {
            binder.BindText(index, value);
        }

        template <RowReader Reader>
        static std::string_view Extract(const Reader &, int) = delete;
    };

    template <>
    struct TypeBinding<const char *>
    {
        static constexpr SqlType sql_type = SqlType::Text;

        template <ParameterBinder Binder>
        static void Bind(Binder &binder, int index, const char *value)
        {
            if (value)
            {
                binder.BindText(index, std::string_view(value));
            }
            else
            {
                binder.BindNull(index);
            }
        }

        template <RowReader Reader>
        static const char *Extract(const Reader &, int) = delete;
    };

    template <size_t N>
    struct TypeBinding<char[N]>
    {
        static constexpr SqlType sql_type = SqlType::Text;

        template <ParameterBinder Binder>
        static void Bind(Binder &binder, int index, const char (&value)[N])
        {
            binder.BindText(index, std::string_view(value));
        }
    };

    template <size_t N>
    struct TypeBinding<const char[N]>
    {
        static constexpr SqlType sql_type = SqlType::Text;

        template <ParameterBinder Binder>
        static void Bind(Binder &binder, int index, const char (&value)[N])
        {
            binder.BindText(index, std::string_view(value));
        }
    };

    // -------------------------------------------------------------------------
    // 6. Binary / BLOB Vectors
    // -------------------------------------------------------------------------
    template <typename ByteT>
    requires(std::is_same_v<ByteT, uint8_t> || std::is_same_v<ByteT, char> || std::is_same_v<ByteT, std::byte>)
    struct TypeBinding<std::vector<ByteT>>
    {
        static constexpr SqlType sql_type = SqlType::Blob;

        template <ParameterBinder Binder>
        static void Bind(Binder &binder, int index, const std::vector<ByteT> &value)
        {
            binder.BindBlob(index, std::as_bytes(std::span<const ByteT>(value.data(), value.size())));
        }

        template <RowReader Reader>
        static std::vector<ByteT> Extract(const Reader &reader, int col)
        {
            const BlobView blob = reader.GetBlob(col);
            if (blob.empty())
            {
                return {};
            }
            const auto *begin = reinterpret_cast<const ByteT *>(blob.data());
            return std::vector<ByteT>(begin, begin + blob.size());
        }
    };

    // -------------------------------------------------------------------------
    // 7. Nullable / std::optional<T>
    // -------------------------------------------------------------------------
    template <typename T>
    struct TypeBinding<std::optional<T>>
    {
        static constexpr SqlType sql_type = TypeBinding<T>::sql_type;

        template <ParameterBinder Binder>
        static void Bind(Binder &binder, int index, const std::optional<T> &value)
        {
            if (value.has_value())
            {
                TypeBinding<T>::Bind(binder, index, *value);
            }
            else
            {
                binder.BindNull(index);
            }
        }

        template <RowReader Reader>
        static std::optional<T> Extract(const Reader &reader, int col)
        {
            if (reader.IsNull(col))
            {
                return std::nullopt;
            }
            return TypeBinding<T>::Extract(reader, col);
        }
    };

    // -------------------------------------------------------------------------
    // 8. Enum Types (underlying integer by default; opt into TEXT with EnumTextCodec)
    // -------------------------------------------------------------------------
    template <typename T>
    struct TypeBinding<T, std::enable_if_t<std::is_enum_v<T>>>
    {
        using Underlying = std::underlying_type_t<T>;
        static constexpr SqlType sql_type = TypeBinding<Underlying>::sql_type;

        template <ParameterBinder Binder>
        static void Bind(Binder &binder, int index, T value)
        {
            TypeBinding<Underlying>::Bind(binder, index, static_cast<Underlying>(value));
        }

        template <RowReader Reader>
        static T Extract(const Reader &reader, int col)
        {
            return static_cast<T>(TypeBinding<Underlying>::Extract(reader, col));
        }
    };

    // -------------------------------------------------------------------------
    // 9. std::chrono::time_point
    // -------------------------------------------------------------------------
    template <typename Clock, typename Duration>
    struct TypeBinding<std::chrono::time_point<Clock, Duration>>
    {
        using TimePoint = std::chrono::time_point<Clock, Duration>;
        static constexpr SqlType sql_type = SqlType::Timestamp;

        template <ParameterBinder Binder>
        static void Bind(Binder &binder, int index, const TimePoint &value)
        {
            binder.BindInt64(index, static_cast<int64_t>(value.time_since_epoch().count()));
        }

        template <RowReader Reader>
        static TimePoint Extract(const Reader &reader, int col)
        {
            return TimePoint(Duration(static_cast<typename Duration::rep>(reader.GetInt64(col))));
        }
    };

    // -------------------------------------------------------------------------
    // 10. std::variant<Types...> (versioned framed TEXT representation)
    // -------------------------------------------------------------------------
    template <typename... Types>
    struct TypeBinding<std::variant<Types...>>
    {
        using Variant = std::variant<Types...>;
        static constexpr SqlType sql_type = SqlType::Text;

        template <ParameterBinder Binder>
        static void Bind(Binder &binder, int index, const Variant &value)
        {
            const std::string encoded = TextCodec<Variant>::Encode(value);
            binder.BindText(index, std::string_view(encoded.data(), encoded.size()));
        }

        template <RowReader Reader>
        static Variant Extract(const Reader &reader, int col)
        {
            if (reader.ColumnKind(col) != WireValueKind::Text)
            {
                throw std::invalid_argument("Expected TEXT column storage for std::variant");
            }
            return TextCodec<Variant>::Decode(reader.GetText(col));
        }
    };
} // namespace tessera::detail
/// @endcond
