// SPDX-License-Identifier: GPL-3.0-only OR LicenseRef-Tessera-Commercial
#pragma once

/// @file version.hpp
/// @brief Version metadata for the Tessera C++20 ORM library.

#define TESSERA_VERSION_MAJOR 0
#define TESSERA_VERSION_MINOR 1
#define TESSERA_VERSION_PATCH 0
#define TESSERA_VERSION_STRING "0.1.0"

namespace tessera
{
    inline constexpr int kVersionMajor = TESSERA_VERSION_MAJOR;
    inline constexpr int kVersionMinor = TESSERA_VERSION_MINOR;
    inline constexpr int kVersionPatch = TESSERA_VERSION_PATCH;
    inline constexpr const char *kVersionString = TESSERA_VERSION_STRING;
} // namespace tessera
