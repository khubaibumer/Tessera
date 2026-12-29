# SPDX-License-Identifier: GPL-3.0-only OR LicenseRef-Tessera-Commercial

if(TESSERA_ENABLE_SQLITE)
    add_executable(tessera_example_quickstart quickstart.cpp)
    target_link_libraries(tessera_example_quickstart PRIVATE Tessera::tessera tessera_warnings)

    add_executable(tessera_example_telemetry_stream telemetry_stream.cpp)
    target_link_libraries(tessera_example_telemetry_stream PRIVATE Tessera::tessera tessera_warnings)
endif()
