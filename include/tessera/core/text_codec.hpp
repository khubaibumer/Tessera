// SPDX-License-Identifier: GPL-3.0-only OR LicenseRef-Tessera-Commercial
#pragma once

/// @file text_codec.hpp
/// @brief Extensible, length-framed recursive TEXT serializer used for std::variant and nested values.

#include "core/tmp.hpp"

#include <charconv>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <limits>
#include <map>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <system_error>
#include <type_traits>
#include <utility>
#include <variant>
#include <vector>

namespace tessera
{
    /// @brief Extensible TEXT serializer/deserializer for composite values (e.g., std::variant).
    ///
    /// Built-in specializations cover primitives, strings, optionals, vectors, maps, variants,
    /// and structs registered with TESSERA_TABLE. Custom non-table types may specialize this struct
    /// with `static std::string Encode(const T&)` and `static T Decode(std::string_view)`.
    template <typename T, typename Enable = void>
    struct TextCodec;

    namespace detail::text_codec
    {
        inline size_t ParseSize(std::string_view text, size_t &offset, char delimiter)
        {
            const size_t end = text.find(delimiter, offset);
            if (end == std::string_view::npos || end == offset)
            {
                throw std::invalid_argument("Malformed framed TEXT payload: missing size delimiter");
            }
            size_t value{};
            const auto res = std::from_chars(text.data() + offset, text.data() + end, value);
            if (res.ec != std::errc{} || res.ptr != text.data() + end)
            {
                throw std::invalid_argument("Malformed framed TEXT payload: invalid size prefix");
            }
            offset = end + 1;
            return value;
        }

        inline void AppendFrame(std::string &out, std::string_view payload)
        {
            char buf[32]{};
            const auto res = std::to_chars(std::begin(buf), std::end(buf), payload.size());
            out.append(buf, res.ptr);
            out.push_back(':');
            out.append(payload.data(), payload.size());
        }

        inline std::string_view ReadFrame(std::string_view text, size_t &offset)
        {
            const size_t len = ParseSize(text, offset, ':');
            if (len > text.size() - offset)
            {
                throw std::invalid_argument("Truncated framed TEXT payload");
            }
            const std::string_view slice = text.substr(offset, len);
            offset += len;
            return slice;
        }

        template <typename Variant, size_t Index = 0>
        Variant DecodeVariantAt(size_t targetIndex, std::string_view payload)
        {
            if constexpr (Index == std::variant_size_v<Variant>)
            {
                throw std::invalid_argument("Variant alternative index out of range");
            }
            else
            {
                if (targetIndex == Index)
                {
                    using Alt = std::variant_alternative_t<Index, Variant>;
                    return Variant(std::in_place_index<Index>, TextCodec<Alt>::Decode(payload));
                }
                return DecodeVariantAt<Variant, Index + 1>(targetIndex, payload);
            }
        }
    } // namespace detail::text_codec

    /// @brief TextCodec specialization for std::monostate.
    template <>
    struct TextCodec<std::monostate>
    {
        /// @brief Encodes std::monostate as an empty string.
        static std::string Encode(std::monostate) { return {}; }

        /// @brief Decodes an empty string back into std::monostate.
        static std::monostate Decode(std::string_view text)
        {
            if (!text.empty())
            {
                throw std::invalid_argument("Malformed std::monostate TEXT value");
            }
            return {};
        }
    };

    /// @brief TextCodec specialization for bool ("1" / "0").
    template <>
    struct TextCodec<bool>
    {
        /// @brief Encodes a boolean as "1" or "0".
        static std::string Encode(bool value) { return value ? "1" : "0"; }

        /// @brief Decodes "1" or "0" back into a boolean.
        static bool Decode(std::string_view text)
        {
            if (text == "1")
            {
                return true;
            }
            if (text == "0")
            {
                return false;
            }
            throw std::invalid_argument("Malformed bool TEXT value");
        }
    };

    /// @brief TextCodec specialization for integral types other than bool.
    template <typename T>
    struct TextCodec<T, std::enable_if_t<std::is_integral_v<T> && !std::is_same_v<T, bool>>>
    {
        /// @brief Encodes an integral value as base-10 ASCII text.
        static std::string Encode(T value)
        {
            char buffer[std::numeric_limits<T>::digits10 + 4]{};
            const auto res = std::to_chars(std::begin(buffer), std::end(buffer), value);
            if (res.ec != std::errc{})
            {
                throw std::invalid_argument("Failed to encode integral TEXT value");
            }
            return std::string(buffer, res.ptr);
        }

        /// @brief Decodes base-10 ASCII text into an integral value.
        static T Decode(std::string_view text)
        {
            T value{};
            const auto res = std::from_chars(text.data(), text.data() + text.size(), value);
            if (text.empty() || res.ec != std::errc{} || res.ptr != text.data() + text.size())
            {
                throw std::invalid_argument("Malformed integral TEXT value");
            }
            return value;
        }
    };

    /// @brief TextCodec specialization for floating-point types using max_digits10 round-trip precision.
    template <typename T>
    struct TextCodec<T, std::enable_if_t<std::is_floating_point_v<T>>>
    {
        /// @brief Encodes a floating-point value with full round-trip precision.
        static std::string Encode(T value)
        {
            char buffer[128]{};
            const auto res = std::to_chars(std::begin(buffer), std::end(buffer), value,
                                           std::chars_format::general, std::numeric_limits<T>::max_digits10);
            if (res.ec != std::errc{})
            {
                throw std::invalid_argument("Failed to encode floating-point TEXT value");
            }
            return std::string(buffer, res.ptr);
        }

        /// @brief Decodes ASCII text into a floating-point value.
        static T Decode(std::string_view text)
        {
            T value{};
            const auto res = std::from_chars(text.data(), text.data() + text.size(), value,
                                             std::chars_format::general);
            if (text.empty() || res.ec != std::errc{} || res.ptr != text.data() + text.size())
            {
                throw std::invalid_argument("Malformed floating-point TEXT value");
            }
            return value;
        }
    };

    /// @brief TextCodec specialization for std::string (identity; outer frames handle delimiters and NUL bytes).
    template <>
    struct TextCodec<std::string>
    {
        /// @brief Returns the string payload unchanged.
        static std::string Encode(const std::string &value) { return value; }
        /// @brief Constructs an owning std::string from the framed payload view.
        static std::string Decode(std::string_view text) { return std::string(text); }
    };

    /// @brief TextCodec specialization for std::optional<T>.
    template <typename T>
    struct TextCodec<std::optional<T>>
    {
        /// @brief Encodes an empty optional as "0" or a present value as "1:<len>:<payload>".
        static std::string Encode(const std::optional<T> &value)
        {
            if (!value)
            {
                return "0";
            }
            std::string out = "1:";
            detail::text_codec::AppendFrame(out, TextCodec<T>::Encode(*value));
            return out;
        }

        /// @brief Decodes a framed optional value.
        static std::optional<T> Decode(std::string_view text)
        {
            if (text == "0")
            {
                return std::nullopt;
            }
            if (!text.starts_with("1:"))
            {
                throw std::invalid_argument("Malformed std::optional TEXT value");
            }
            size_t offset = 2;
            const auto payload = detail::text_codec::ReadFrame(text, offset);
            if (offset != text.size())
            {
                throw std::invalid_argument("Trailing data in std::optional TEXT value");
            }
            return TextCodec<T>::Decode(payload);
        }
    };

    /// @brief TextCodec specialization for std::vector<T, Alloc>.
    template <typename T, typename Alloc>
    struct TextCodec<std::vector<T, Alloc>>
    {
        /// @brief Encodes a vector as `<count>;<len>:<elem>...`.
        static std::string Encode(const std::vector<T, Alloc> &values)
        {
            std::string out = std::to_string(values.size()) + ';';
            for (const auto &v : values)
            {
                detail::text_codec::AppendFrame(out, TextCodec<T>::Encode(v));
            }
            return out;
        }

        /// @brief Decodes a framed vector payload.
        static std::vector<T, Alloc> Decode(std::string_view text)
        {
            size_t offset{};
            const size_t count = detail::text_codec::ParseSize(text, offset, ';');
            std::vector<T, Alloc> result;
            result.reserve(count);
            for (size_t i = 0; i < count; ++i)
            {
                result.push_back(TextCodec<T>::Decode(detail::text_codec::ReadFrame(text, offset)));
            }
            if (offset != text.size())
            {
                throw std::invalid_argument("Trailing data in std::vector TEXT value");
            }
            return result;
        }
    };

    /// @brief TextCodec specialization for std::map<Key, Value, Compare, Alloc>.
    template <typename Key, typename Value, typename Compare, typename Alloc>
    struct TextCodec<std::map<Key, Value, Compare, Alloc>>
    {
        /// @brief Concrete std::map type serialized by this specialization.
        using Map = std::map<Key, Value, Compare, Alloc>;

        /// @brief Encodes a map as `<count>;<klen>:<key><vlen>:<val>...`.
        static std::string Encode(const Map &values)
        {
            std::string out = std::to_string(values.size()) + ';';
            for (const auto &[k, v] : values)
            {
                detail::text_codec::AppendFrame(out, TextCodec<Key>::Encode(k));
                detail::text_codec::AppendFrame(out, TextCodec<Value>::Encode(v));
            }
            return out;
        }

        /// @brief Decodes a framed map payload, rejecting duplicate keys.
        static Map Decode(std::string_view text)
        {
            size_t offset{};
            const size_t count = detail::text_codec::ParseSize(text, offset, ';');
            Map result;
            for (size_t i = 0; i < count; ++i)
            {
                auto key = TextCodec<Key>::Decode(detail::text_codec::ReadFrame(text, offset));
                auto val = TextCodec<Value>::Decode(detail::text_codec::ReadFrame(text, offset));
                if (!result.emplace(std::move(key), std::move(val)).second)
                {
                    throw std::invalid_argument("Duplicate key in std::map TEXT value");
                }
            }
            if (offset != text.size())
            {
                throw std::invalid_argument("Trailing data in std::map TEXT value");
            }
            return result;
        }
    };

    /// @brief Built-in TextCodec support for any struct registered with TESSERA_TABLE.
    template <typename T>
    struct TextCodec<T, std::enable_if_t<is_table_v<T>>>
    {
        /// @brief Encodes each mapped field in registration order as length-prefixed frames.
        static std::string Encode(const T &value)
        {
            std::string out;
            detail::ForEach(TableTraits<T>::fields, [&](const auto &field)
            {
                using MemberType = typename std::decay_t<decltype(field)>::value_type;
                detail::text_codec::AppendFrame(out, TextCodec<MemberType>::Encode(value.*(field.member_ptr)));
            });
            return out;
        }

        /// @brief Decodes length-prefixed field frames back into a mapped struct.
        static T Decode(std::string_view text)
        {
            T result{};
            size_t offset{};
            detail::ForEach(TableTraits<T>::fields, [&](const auto &field)
            {
                using MemberType = typename std::decay_t<decltype(field)>::value_type;
                result.*(field.member_ptr) = TextCodec<MemberType>::Decode(detail::text_codec::ReadFrame(text, offset));
            });
            if (offset != text.size())
            {
                throw std::invalid_argument("Trailing data in mapped struct TEXT value");
            }
            return result;
        }
    };

    /// @brief Versioned, alternative-indexed TextCodec specialization for std::variant<Types...>.
    template <typename... Types>
    struct TextCodec<std::variant<Types...>>
    {
        /// @brief Concrete std::variant type serialized by this specialization.
        using Variant = std::variant<Types...>;
        /// @brief Wire format version prefix preserving type discrimination across round-trips.
        static constexpr std::string_view kPrefix = "tessera_v1:";

        /// @brief Encodes a variant as `tessera_v1:<index>:<len>:<payload>`.
        static std::string Encode(const Variant &value)
        {
            const std::string payload = std::visit(
                [](const auto &item)
                {
                    return TextCodec<std::decay_t<decltype(item)>>::Encode(item);
                },
                value);
            std::string out;
            out.reserve(kPrefix.size() + payload.size() + 16);
            out.append(kPrefix);
            out += std::to_string(value.index());
            out.push_back(':');
            detail::text_codec::AppendFrame(out, payload);
            return out;
        }

        /// @brief Decodes a versioned framed variant payload back into its original alternative.
        static Variant Decode(std::string_view text)
        {
            if (!text.starts_with(kPrefix))
            {
                throw std::invalid_argument("Unknown or unsupported TEXT variant format");
            }
            size_t offset = kPrefix.size();
            const size_t idx = detail::text_codec::ParseSize(text, offset, ':');
            const std::string_view payload = detail::text_codec::ReadFrame(text, offset);
            if (offset != text.size())
            {
                throw std::invalid_argument("Trailing data in TEXT variant payload");
            }
            return detail::text_codec::DecodeVariantAt<Variant>(idx, payload);
        }
    };
} // namespace tessera
