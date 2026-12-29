# SPDX-License-Identifier: GPL-3.0-only OR LicenseRef-Tessera-Commercial
#
# Code coverage for Tessera's headers, measured through the test suite and examples.
#
#   cmake -B build-cov -DCMAKE_BUILD_TYPE=Debug -DTESSERA_ENABLE_COVERAGE=ON
#   cmake --build build-cov --target tessera_coverage
#
# Requires GCC or Clang plus gcovr >= 8.3 (`pipx install gcovr`).
# Reports are written to <build>/coverage/: index.html, coverage.xml, summary.json, summary.md.

set(TESSERA_COVERAGE_FAIL_UNDER_LINE "0" CACHE STRING
    "Fail tessera_coverage when line coverage is below this percentage")

if(NOT CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    message(FATAL_ERROR "TESSERA_ENABLE_COVERAGE requires GCC or Clang (found ${CMAKE_CXX_COMPILER_ID})")
endif()

add_library(tessera_coverage_flags INTERFACE)
target_compile_options(tessera_coverage_flags INTERFACE --coverage -O0 -g -fno-inline)
target_link_options(tessera_coverage_flags INTERFACE --coverage)

function(tessera_enable_coverage target)
    if(TARGET ${target})
        target_link_libraries(${target} PRIVATE tessera_coverage_flags)
    endif()
endfunction()

find_program(TESSERA_GCOVR_EXECUTABLE gcovr)

set(_tessera_gcov_args "")
if(CMAKE_CXX_COMPILER_ID MATCHES "Clang")
    get_filename_component(_tessera_cxx_dir "${CMAKE_CXX_COMPILER}" DIRECTORY)
    find_program(TESSERA_LLVM_COV_EXECUTABLE NAMES llvm-cov HINTS "${_tessera_cxx_dir}")
    if(TESSERA_LLVM_COV_EXECUTABLE)
        set(_tessera_gcov_args --gcov-executable "${TESSERA_LLVM_COV_EXECUTABLE} gcov")
    endif()
else()
    get_filename_component(_tessera_cxx_dir "${CMAKE_CXX_COMPILER}" DIRECTORY)
    string(REGEX MATCH "-[0-9]+$" _tessera_gcc_suffix "${CMAKE_CXX_COMPILER}")
    find_program(TESSERA_GCOV_EXECUTABLE NAMES gcov${_tessera_gcc_suffix} gcov HINTS "${_tessera_cxx_dir}")
    if(TESSERA_GCOV_EXECUTABLE)
        set(_tessera_gcov_args --gcov-executable "${TESSERA_GCOV_EXECUTABLE}")
    endif()
endif()

if(NOT TESSERA_GCOVR_EXECUTABLE)
    message(WARNING "TESSERA_ENABLE_COVERAGE: gcovr not found; tessera_coverage target will be unavailable")
    return()
endif()

set(_tessera_cov_dir "${CMAKE_BINARY_DIR}/coverage")
set(_tessera_gcovr_common
    "${TESSERA_GCOVR_EXECUTABLE}"
    --root "${PROJECT_SOURCE_DIR}"
    --object-directory "${CMAKE_BINARY_DIR}"
    --filter "${PROJECT_SOURCE_DIR}/include/"
    --exclude-unreachable-branches
    --exclude-throw-branches
    --merge-lines
    --gcov-ignore-parse-errors=negative_hits.warn_once_per_file
    ${_tessera_gcov_args}
)

add_custom_target(tessera_coverage
    COMMAND ${CMAKE_COMMAND} -E rm -rf "${_tessera_cov_dir}"
    COMMAND ${CMAKE_COMMAND} -E make_directory "${_tessera_cov_dir}"
    COMMAND ${_tessera_gcovr_common} --delete --txt "${_tessera_cov_dir}/.reset.txt"
    COMMAND ${CMAKE_CTEST_COMMAND} --test-dir "${CMAKE_BINARY_DIR}" -C $<CONFIG> --exclude-label compile_fail --output-on-failure
    COMMAND ${_tessera_gcovr_common}
        --txt --txt-summary --sort uncovered-percent
        --html-details "${_tessera_cov_dir}/index.html"
        --html-title "Tessera coverage"
        --cobertura "${_tessera_cov_dir}/coverage.xml"
        --json-summary-pretty --json-summary "${_tessera_cov_dir}/summary.json"
        --markdown-summary "${_tessera_cov_dir}/summary.md"
        --fail-under-line ${TESSERA_COVERAGE_FAIL_UNDER_LINE}
    COMMAND ${CMAKE_COMMAND} -E echo "Coverage report: ${_tessera_cov_dir}/index.html"
    WORKING_DIRECTORY "${CMAKE_BINARY_DIR}"
    USES_TERMINAL
    COMMENT "Running tests and collecting Tessera header coverage"
)
