# SPDX-License-Identifier: GPL-3.0-only OR LicenseRef-Tessera-Commercial

if(TESSERA_ENABLE_SQLITE)
    add_executable(tessera_benchmark orm_vs_raw_sqlite.cpp)
    target_link_libraries(tessera_benchmark PRIVATE Tessera::tessera tessera_warnings)
endif()
