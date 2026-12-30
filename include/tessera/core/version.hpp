// SPDX-License-Identifier: GPL-3.0-only OR LicenseRef-Tessera-Commercial
#pragma once

/// @file version.hpp
/// @brief Version macros and compile-time constants for the Tessera C++20 ORM library.

/// @brief Major version number of Tessera.
#define TESSERA_VERSION_MAJOR 0
/// @brief Minor version number of Tessera.
#define TESSERA_VERSION_MINOR 1
/// @brief Patch version number of Tessera.
#define TESSERA_VERSION_PATCH 0
/// @brief Human-readable semantic version string of Tessera.
#define TESSERA_VERSION_STRING "0.1.0"

/// @brief Root namespace for the Tessera C++20 multi-engine SQL ORM.
namespace tessera
{
    /// @brief Compile-time major version number.
    inline constexpr int kVersionMajor = TESSERA_VERSION_MAJOR;
    /// @brief Compile-time minor version number.
    inline constexpr int kVersionMinor = TESSERA_VERSION_MINOR;
    /// @brief Compile-time patch version number.
    inline constexpr int kVersionPatch = TESSERA_VERSION_PATCH;
    /// @brief Compile-time semantic version string.
    inline constexpr const char *kVersionString = TESSERA_VERSION_STRING;
} // namespace tessera
