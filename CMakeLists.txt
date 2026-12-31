# SPDX-License-Identifier: GPL-3.0-only OR LicenseRef-Tessera-Commercial

cmake_minimum_required(VERSION 3.22 FATAL_ERROR)

project(Tessera
    VERSION 0.1.0
    DESCRIPTION "Zero-overhead C++20 multi-engine SQL ORM (SQLite by default)"
    LANGUAGES CXX
)

include(GNUInstallDirs)
include(CMakePackageConfigHelpers)

set(TESSERA_IS_TOP_LEVEL OFF)
if(CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR)
    set(TESSERA_IS_TOP_LEVEL ON)
endif()

option(TESSERA_ENABLE_SQLITE "Enable built-in SQLite3 driver (default backend)" ON)
option(TESSERA_ENABLE_POSTGRES "Enable opt-in PostgreSQL (libpq) driver" OFF)
option(TESSERA_ENABLE_MYSQL "Enable opt-in MySQL/MariaDB (libmysqlclient) driver" OFF)
option(TESSERA_BUILD_TESTS "Build Tessera test suite" ${TESSERA_IS_TOP_LEVEL})
option(TESSERA_BUILD_BENCHMARKS "Build Tessera benchmarks" OFF)
option(TESSERA_BUILD_EXAMPLES "Build Tessera examples" OFF)
option(TESSERA_BUILD_DOCS "Build Tessera Doxygen API documentation" OFF)
option(TESSERA_ENABLE_COVERAGE "Instrument tests for gcovr code coverage" OFF)

if(TESSERA_ENABLE_COVERAGE)
    include("${CMAKE_CURRENT_SOURCE_DIR}/cmake/TesseraCoverage.cmake")
endif()

if(TESSERA_BUILD_DOCS)
    include("${CMAKE_CURRENT_SOURCE_DIR}/cmake/TesseraDocs.cmake")
endif()

add_library(Tessera INTERFACE)
set_target_properties(Tessera PROPERTIES EXPORT_NAME tessera)
add_library(Tessera::tessera ALIAS Tessera)

target_compile_features(Tessera INTERFACE cxx_std_20)
target_compile_options(Tessera INTERFACE $<$<CXX_COMPILER_ID:MSVC>:/Zc:preprocessor>)

target_include_directories(Tessera
    INTERFACE
        "$<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>"
        "$<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include/tessera>"
        "$<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>"
        "$<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}/tessera>"
)

if(TESSERA_ENABLE_SQLITE)
    find_package(SQLite3 QUIET)
    if(SQLite3_FOUND)
        target_link_libraries(Tessera INTERFACE SQLite::SQLite3)
    else()
        find_package(unofficial-sqlite3 CONFIG REQUIRED)
        target_link_libraries(Tessera INTERFACE unofficial::sqlite3::sqlite3)
    endif()
    target_compile_definitions(Tessera INTERFACE TESSERA_HAS_SQLITE=1)
endif()

if(TESSERA_ENABLE_POSTGRES)
    find_package(PostgreSQL REQUIRED)
    target_link_libraries(Tessera INTERFACE PostgreSQL::PostgreSQL)
    target_compile_definitions(Tessera INTERFACE TESSERA_HAS_POSTGRES=1)
endif()

if(TESSERA_ENABLE_MYSQL)
    find_package(PkgConfig QUIET)
    if(PkgConfig_FOUND)
        pkg_check_modules(TESSERA_MYSQL QUIET IMPORTED_TARGET mysqlclient)
        if(NOT TESSERA_MYSQL_FOUND)
            pkg_check_modules(TESSERA_MYSQL QUIET IMPORTED_TARGET libmariadb)
        endif()
    endif()
    if(TARGET PkgConfig::TESSERA_MYSQL)
        target_link_libraries(Tessera INTERFACE PkgConfig::TESSERA_MYSQL)
    else()
        find_path(TESSERA_MYSQL_INCLUDE_DIR NAMES mysql/mysql.h mysql.h REQUIRED)
        find_library(TESSERA_MYSQL_LIBRARY NAMES mysqlclient mariadb libmysql REQUIRED)
        target_include_directories(Tessera INTERFACE "${TESSERA_MYSQL_INCLUDE_DIR}")
        target_link_libraries(Tessera INTERFACE "${TESSERA_MYSQL_LIBRARY}")
    endif()
    target_compile_definitions(Tessera INTERFACE TESSERA_HAS_MYSQL=1)
endif()

# Strict warnings interface target used for internal tests, examples, and benchmarks
add_library(tessera_warnings INTERFACE)
if(MSVC)
    target_compile_options(tessera_warnings INTERFACE /W4 /permissive-)
else()
    target_compile_options(tessera_warnings INTERFACE
        -Wall -Wextra -Wpedantic -Wshadow -Wnon-virtual-dtor -Wcast-align
    )
endif()

if(TESSERA_BUILD_TESTS)
    enable_testing()
    include(CTest)
    find_package(GTest REQUIRED)
    include(GoogleTest)
    add_subdirectory(tests)
endif()

if(TESSERA_BUILD_BENCHMARKS AND EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/benchmarks/CMakeLists.txt")
    add_subdirectory(benchmarks)
endif()

if(TESSERA_BUILD_EXAMPLES AND EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/examples/CMakeLists.txt")
    add_subdirectory(examples)
endif()

# Installation & package export
install(
    TARGETS Tessera
    EXPORT TesseraTargets
    INCLUDES DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}
)

install(DIRECTORY include/ DESTINATION ${CMAKE_INSTALL_INCLUDEDIR})

install(
    EXPORT TesseraTargets
    FILE TesseraTargets.cmake
    NAMESPACE Tessera::
    DESTINATION "${CMAKE_INSTALL_LIBDIR}/cmake/Tessera"
)

configure_package_config_file(
    "${CMAKE_CURRENT_SOURCE_DIR}/cmake/TesseraConfig.cmake.in"
    "${CMAKE_CURRENT_BINARY_DIR}/TesseraConfig.cmake"
    INSTALL_DESTINATION "${CMAKE_INSTALL_LIBDIR}/cmake/Tessera"
)

write_basic_package_version_file(
    "${CMAKE_CURRENT_BINARY_DIR}/TesseraConfigVersion.cmake"
    VERSION ${PROJECT_VERSION}
    COMPATIBILITY SameMajorVersion
)

install(
    FILES
        "${CMAKE_CURRENT_BINARY_DIR}/TesseraConfig.cmake"
        "${CMAKE_CURRENT_BINARY_DIR}/TesseraConfigVersion.cmake"
    DESTINATION "${CMAKE_INSTALL_LIBDIR}/cmake/Tessera"
)
