// SPDX-License-Identifier: GPL-3.0-only OR LicenseRef-Tessera-Commercial

#include "tessera/core/metadata.hpp"

#include <optional>
#include <string>
#include <string_view>

enum class Color
{
    Red,
    Blue
};

TESSERA_ENUM_MAP(Color, {Color::Red, "Red"}, {Color::Blue, "Blue"})

struct BadModel
{
    int id{};
    Color color{};
    std::string text;
};

#if defined(CASE_DUPLICATE_CODEC)
inline constexpr auto kIdCodec = tessera::Codec([](const Color &c) { return static_cast<int>(c); },
                                                [](const int &v) { return static_cast<Color>(v); });
TESSERA_TABLE(BadModel, "bad",
              TESSERA_FIELD(&BadModel::color, tessera::EnumTextCodec{}, kIdCodec))
#elif defined(CASE_OPTIONAL_STORAGE)
inline constexpr auto kOptCodec = tessera::Codec([](const int &v) { return std::optional<int>(v); },
                                                 [](const std::optional<int> &v) { return v.value_or(0); });
TESSERA_TABLE(BadModel, "bad",
              TESSERA_FIELD(&BadModel::id, kOptCodec))
#elif defined(CASE_STRING_VIEW_STORAGE)
inline constexpr auto kSvCodec = tessera::Codec([](const std::string &v) { return std::string_view(v); },
                                                [](std::string_view v) { return std::string(v); });
TESSERA_TABLE(BadModel, "bad",
              TESSERA_FIELD(&BadModel::text, kSvCodec))
#elif defined(CASE_BAD_DECODER_RETURN)
inline constexpr auto kWrongRet = tessera::Codec([](const int &v) { return v; },
                                                 [](const int &v) { return static_cast<double>(v); });
TESSERA_TABLE(BadModel, "bad",
              TESSERA_FIELD(&BadModel::id, kWrongRet))
#elif defined(CASE_NON_ENUM_TEXT_CODEC)
TESSERA_TABLE(BadModel, "bad",
              TESSERA_FIELD(&BadModel::id, tessera::EnumTextCodec{}))
#endif

int main() { return 0; }
