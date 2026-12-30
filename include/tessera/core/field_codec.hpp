// SPDX-License-Identifier: GPL-3.0-only OR LicenseRef-Tessera-Commercial
#pragma once

/// @file field_codec.hpp
/// @brief Zero-overhead, opt-in per-field codecs (custom callables and enum-to-TEXT).

#include "core/error.hpp"
#include "core/tmp.hpp"
#include "core/type_binding.hpp"

#include <array>
#include <concepts>
#include <functional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>

#if defined(__has_include)
#    if __has_include(<magic_enum/magic_enum.hpp>)
#        include <magic_enum/magic_enum.hpp>
#        define TESSERA_HAS_MAGIC_ENUM 1
#    elif __has_include(<magic_enum.hpp>)
#        include <magic_enum.hpp>
#        define TESSERA_HAS_MAGIC_ENUM 1
#    endif
#endif

namespace tessera
{
    /// @brief Zero-dependency enum label entry for EnumTraits<E>.
    template <typename E>
    struct EnumEntry
    {
        /// @brief Enumerator value.
        E value;
        /// @brief Stable TEXT representation persisted to the database.
        std::string_view name;
    };

    /// @brief Optional compile-time trait mapping enum values to stable TEXT labels.
    ///
    /// Specialize directly or via TESSERA_ENUM_MAP(EnumType, {EnumType::A, "A"}, ...).
    /// When magic_enum is available on the include path, EnumTextCodec also supports
    /// unspecialized enums automatically.
    template <typename E>
    struct EnumTraits;

    /// @brief Concept satisfied by enum types with an explicit EnumTraits<E> specialization.
    template <typename E>
    concept HasEnumTraits = std::is_enum_v<E> && requires {
        EnumTraits<E>::entries;
    };

    /// @brief Opt-in field codec that stores an enum's symbolic label as SQL TEXT.
    ///
    /// For std::optional<Enum>, SQL NULL remains outside the codec.
    struct EnumTextCodec
    {
    };

    namespace detail
    {
        /// @brief Marker type indicating no per-field codec is attached.
        struct NoCodec
        {
        };

        template <typename Callable, typename Value>
        auto InvokeCodec(const Callable &callable, const Value &value)
        {
            try
            {
                return std::invoke(callable, value);
            }
            catch (const DatabaseError &err)
            {
                std::throw_with_nested(CodecError(err.Message()));
            }
        }

        template <typename Encoder, typename Decoder>
        struct CustomFieldCodec
        {
            [[no_unique_address]] Encoder encoder;
            [[no_unique_address]] Decoder decoder;
        };

        template <typename T>
        struct IsFieldCodec : std::false_type
        {
        };

        template <>
        struct IsFieldCodec<EnumTextCodec> : std::true_type
        {
        };

        template <typename E, typename D>
        struct IsFieldCodec<CustomFieldCodec<E, D>> : std::true_type
        {
        };

        template <typename T>
        inline constexpr bool is_field_codec_v = IsFieldCodec<std::decay_t<T>>::value;

        /// @brief Constraints required on the storage type returned by a field codec's encoder.
        template <typename T>
        concept CodecStorage =
            !std::is_reference_v<T> &&
            !std::is_pointer_v<T> &&
            !std::is_same_v<std::remove_cv_t<T>, std::string_view> &&
            !is_optional_v<T> &&
            BindableType<T> &&
            ExtractableType<T>;

        template <typename Value, typename CodecType>
        struct FieldCodecTraits;

        template <typename Value>
        struct FieldCodecTraits<Value, NoCodec>
        {
            using storage_type = Value;
        };

        template <typename Value>
        struct FieldCodecTraits<Value, EnumTextCodec>
        {
            static_assert(std::is_enum_v<Value>, "EnumTextCodec() requires an enum (or std::optional<enum>) field");
#if !defined(TESSERA_HAS_MAGIC_ENUM)
            static_assert(HasEnumTraits<Value>,
                          "EnumTextCodec() requires either TESSERA_ENUM_MAP(Enum, ...) or magic_enum");
#endif
            using storage_type = std::string;

            static std::string Encode(EnumTextCodec, Value value)
            {
                if constexpr (HasEnumTraits<Value>)
                {
                    for (const auto &entry : EnumTraits<Value>::entries)
                    {
                        if (entry.value == value)
                        {
                            return std::string(entry.name);
                        }
                    }
                    throw std::invalid_argument("Unknown enum value in EnumTextCodec()");
                }
                else
                {
#if defined(TESSERA_HAS_MAGIC_ENUM)
                    const auto name = magic_enum::enum_name(value);
                    if (name.empty())
                    {
                        throw std::invalid_argument("Unknown enum value in EnumTextCodec()");
                    }
                    return std::string(name);
#endif
                }
            }

            static Value Decode(EnumTextCodec, const std::string &stored)
            {
                if constexpr (HasEnumTraits<Value>)
                {
                    for (const auto &entry : EnumTraits<Value>::entries)
                    {
                        if (entry.name == stored)
                        {
                            return entry.value;
                        }
                    }
                    throw std::invalid_argument("Invalid enum label in EnumTextCodec(): " + stored);
                }
                else
                {
#if defined(TESSERA_HAS_MAGIC_ENUM)
                    const auto decoded = magic_enum::enum_cast<Value>(stored);
                    if (!decoded)
                    {
                        throw std::invalid_argument("Invalid enum label in EnumTextCodec(): " + stored);
                    }
                    return *decoded;
#endif
                }
            }
        };

        template <typename Value, typename Encoder, typename Decoder>
        struct FieldCodecTraits<Value, CustomFieldCodec<Encoder, Decoder>>
        {
            static_assert(std::is_invocable_v<const Encoder &, const Value &>,
                          "Field codec encoder must be const-invocable with const FieldType&");
            using storage_type = std::invoke_result_t<const Encoder &, const Value &>;
            static_assert(CodecStorage<storage_type>,
                          "Field codec encoder must return an owned, non-optional, bindable/extractable storage type");
            static_assert(std::is_invocable_v<const Decoder &, const storage_type &>,
                          "Field codec decoder must be const-invocable with const StorageType&");
            static_assert(std::is_same_v<std::invoke_result_t<const Decoder &, const storage_type &>, Value>,
                          "Field codec decoder must return FieldType by value");

            static storage_type Encode(const CustomFieldCodec<Encoder, Decoder> &codec, const Value &value)
            {
                return InvokeCodec(codec.encoder, value);
            }

            static Value Decode(const CustomFieldCodec<Encoder, Decoder> &codec, const storage_type &stored)
            {
                return InvokeCodec(codec.decoder, stored);
            }
        };

        template <typename Field>
        inline constexpr bool has_field_codec_v = !std::is_same_v<typename Field::codec_type, NoCodec>;

        template <typename Field>
        using FieldStorageT = typename FieldCodecTraits<UnwrapOptionalT<typename Field::value_type>,
                                                        typename Field::codec_type>::storage_type;

        template <typename Field>
        constexpr SqlType FieldSqlType(const Field &) noexcept
        {
            return TypeBinding<FieldStorageT<Field>>::sql_type;
        }

        template <typename Field, ParameterBinder Binder, typename Value>
        void BindField(const Field &field, Binder &binder, int index, const Value &value)
        {
            if constexpr (!has_field_codec_v<Field>)
            {
                if constexpr (BindableType<Value>)
                {
                    TypeBinding<std::decay_t<Value>>::Bind(binder, index, value);
                }
                else
                {
                    throw std::invalid_argument("Field argument type does not have a valid TypeBinding");
                }
            }
            else
            {
                using FieldType = typename Field::value_type;
                using Inner = UnwrapOptionalT<FieldType>;
                using Traits = FieldCodecTraits<Inner, typename Field::codec_type>;
                using Storage = FieldStorageT<Field>;

                const auto bindConverted = [&](const FieldType &converted)
                {
                    if constexpr (is_optional_v<FieldType>)
                    {
                        if (!converted.has_value())
                        {
                            binder.BindNull(index);
                            return;
                        }
                        TypeBinding<Storage>::Bind(binder, index, Traits::Encode(field.codec, *converted));
                    }
                    else
                    {
                        TypeBinding<Storage>::Bind(binder, index, Traits::Encode(field.codec, converted));
                    }
                };

                if constexpr (std::is_same_v<FieldType, std::decay_t<Value>>)
                {
                    bindConverted(value);
                }
                else if constexpr (std::is_constructible_v<FieldType, const Value &>)
                {
                    bindConverted(FieldType(value));
                }
                else
                {
                    throw std::invalid_argument("Codec field argument must be convertible to its C++ field type");
                }
            }
        }

        template <typename Field, RowReader Reader>
        auto ExtractField(const Field &field, const Reader &reader, int col) -> typename Field::value_type
        {
            using FieldType = typename Field::value_type;
            if constexpr (!has_field_codec_v<Field>)
            {
                return TypeBinding<FieldType>::Extract(reader, col);
            }
            else
            {
                if (reader.IsNull(col))
                {
                    if constexpr (is_optional_v<FieldType>)
                    {
                        return std::nullopt;
                    }
                    else
                    {
                        throw std::invalid_argument("Unexpected SQL NULL in non-optional codec field");
                    }
                }
                using Inner = UnwrapOptionalT<FieldType>;
                using Traits = FieldCodecTraits<Inner, typename Field::codec_type>;
                using Storage = FieldStorageT<Field>;
                return Traits::Decode(field.codec, TypeBinding<Storage>::Extract(reader, col));
            }
        }

        /// @brief Conservative operator guard: blocks ordering, ranges, LIKE, JOINs, and arithmetic aggregates
        /// on codec-bearing fields because encoded storage order does not guarantee C++ semantic order.
        template <typename Field>
        void CheckFieldOperation(const Field &, std::string_view operation)
        {
            if constexpr (has_field_codec_v<Field>)
            {
                if (operation != "COUNT" && operation != "=" && operation != "!=")
                {
                    throw std::invalid_argument("Operation '" + std::string(operation) +
                                                "' is not supported on codec-mapped fields");
                }
            }
        }
    } // namespace detail

    /// @brief Creates a zero-overhead per-field codec from an encoder/decoder callable pair.
    template <typename Encoder, typename Decoder>
    constexpr auto Codec(Encoder encoder, Decoder decoder)
    {
        return detail::CustomFieldCodec<Encoder, Decoder>{std::move(encoder), std::move(decoder)};
    }
} // namespace tessera

/// @brief Registers compile-time enum-to-TEXT mappings without requiring magic_enum.
///
/// Example:
/// @code
///   enum class Status { Active, Paused };
///   TESSERA_ENUM_MAP(Status, {Status::Active, "Active"}, {Status::Paused, "Paused"});
/// @endcode
#define TESSERA_ENUM_MAP(ENUM_TYPE, ...)                                                                               \
    namespace tessera                                                                                                  \
    {                                                                                                                  \
        template <>                                                                                                    \
        struct EnumTraits<ENUM_TYPE>                                                                                   \
        {                                                                                                              \
            static constexpr auto entries = std::to_array<::tessera::EnumEntry<ENUM_TYPE>>({__VA_ARGS__});             \
        };                                                                                                             \
    }
