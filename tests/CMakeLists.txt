# SPDX-License-Identifier: GPL-3.0-only OR LicenseRef-Tessera-Commercial

function(tessera_add_test target source label)
    add_executable(${target} ${source})
    target_link_libraries(${target} PRIVATE Tessera::tessera tessera_warnings GTest::gtest_main)
    if(TESSERA_ENABLE_COVERAGE)
        tessera_enable_coverage(${target})
    endif()
    gtest_discover_tests(${target}
        DISCOVERY_MODE PRE_TEST
        PROPERTIES TIMEOUT 60 LABELS ${label}
    )
endfunction()

function(tessera_add_compile_fail_test name source define_name)
    add_library(${name}_obj OBJECT EXCLUDE_FROM_ALL ${source})
    target_link_libraries(${name}_obj PRIVATE Tessera::tessera)
    target_compile_definitions(${name}_obj PRIVATE ${define_name})
    add_test(
        NAME ${name}
        COMMAND ${CMAKE_COMMAND} --build "${CMAKE_BINARY_DIR}" --target ${name}_obj --config $<CONFIG>
    )
    set_tests_properties(${name} PROPERTIES
        WILL_FAIL TRUE
        LABELS compile_fail
        RESOURCE_LOCK compile_fail_build
    )
endfunction()

tessera_add_test(tessera_phase1_core_test test_phase1_core.cpp unit)
tessera_add_test(tessera_phase2_driver_dialect_test test_phase2_driver_dialect.cpp unit)
tessera_add_test(tessera_phase3_database_crud_test test_phase3_database_crud.cpp integration)
tessera_add_test(tessera_phase4_queries_test test_phase4_queries.cpp integration)
tessera_add_test(tessera_phase5_advanced_test test_phase5_advanced.cpp concurrency)
tessera_add_test(tessera_phase9_relations_joins_test test_phase9_relations_joins.cpp integration)
tessera_add_test(tessera_phase10_tier4_graphs_test test_phase10_tier4_graphs.cpp integration)

if(TESSERA_ENABLE_POSTGRES)
    tessera_add_test(tessera_phase6_postgres_test test_phase6_postgres.cpp postgres)
else()
    add_executable(tessera_phase6_postgres_test test_phase6_postgres.cpp)
    target_include_directories(tessera_phase6_postgres_test PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/stub_libpq")
    target_compile_definitions(tessera_phase6_postgres_test PRIVATE TESSERA_HAS_POSTGRES=1 TESSERA_USING_STUB_LIBPQ=1)
    target_link_libraries(tessera_phase6_postgres_test PRIVATE Tessera::tessera tessera_warnings GTest::gtest_main)
    if(TESSERA_ENABLE_COVERAGE)
        tessera_enable_coverage(tessera_phase6_postgres_test)
    endif()
    gtest_discover_tests(tessera_phase6_postgres_test
        DISCOVERY_MODE PRE_TEST
        PROPERTIES TIMEOUT 60 LABELS postgres
    )
    tessera_add_compile_fail_test(compile_fail_postgres_opt_in_guard compile_fail/postgres_opt_in_guard.cpp TESSERA_VERIFY_OPT_IN)
endif()

if(TESSERA_ENABLE_MYSQL)
    tessera_add_test(tessera_phase8_mysql_test test_phase8_mysql.cpp mysql)
else()
    add_executable(tessera_phase8_mysql_test test_phase8_mysql.cpp)
    target_include_directories(tessera_phase8_mysql_test PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/stub_mysql")
    target_compile_definitions(tessera_phase8_mysql_test PRIVATE TESSERA_HAS_MYSQL=1 TESSERA_USING_STUB_MYSQL=1)
    target_link_libraries(tessera_phase8_mysql_test PRIVATE Tessera::tessera tessera_warnings GTest::gtest_main)
    if(TESSERA_ENABLE_COVERAGE)
        tessera_enable_coverage(tessera_phase8_mysql_test)
    endif()
    gtest_discover_tests(tessera_phase8_mysql_test
        DISCOVERY_MODE PRE_TEST
        PROPERTIES TIMEOUT 60 LABELS mysql
    )
    tessera_add_compile_fail_test(compile_fail_mysql_opt_in_guard compile_fail/mysql_opt_in_guard.cpp TESSERA_VERIFY_OPT_IN)
endif()

tessera_add_compile_fail_test(compile_fail_duplicate_codec compile_fail/invalid_codec_cases.cpp CASE_DUPLICATE_CODEC)
tessera_add_compile_fail_test(compile_fail_optional_storage compile_fail/invalid_codec_cases.cpp CASE_OPTIONAL_STORAGE)
tessera_add_compile_fail_test(compile_fail_string_view_storage compile_fail/invalid_codec_cases.cpp CASE_STRING_VIEW_STORAGE)
tessera_add_compile_fail_test(compile_fail_bad_decoder_return compile_fail/invalid_codec_cases.cpp CASE_BAD_DECODER_RETURN)
tessera_add_compile_fail_test(compile_fail_non_enum_text_codec compile_fail/invalid_codec_cases.cpp CASE_NON_ENUM_TEXT_CODEC)
tessera_add_compile_fail_test(compile_fail_cross_table_where compile_fail/invalid_query_ownership.cpp CASE_CROSS_TABLE_WHERE)
tessera_add_compile_fail_test(compile_fail_cross_table_join_where compile_fail/invalid_query_ownership.cpp CASE_CROSS_TABLE_JOIN_WHERE)
tessera_add_compile_fail_test(compile_fail_ro_table_write compile_fail/read_only_write_cases.cpp CASE_RO_TABLE_WRITE)
tessera_add_compile_fail_test(compile_fail_ro_query_delete compile_fail/read_only_write_cases.cpp CASE_RO_QUERY_DELETE)
tessera_add_compile_fail_test(compile_fail_ro_query_update compile_fail/read_only_write_cases.cpp CASE_RO_QUERY_UPDATE)
tessera_add_compile_fail_test(compile_fail_ro_db_exec_raw compile_fail/read_only_write_cases.cpp CASE_RO_DB_EXEC_RAW)
tessera_add_compile_fail_test(compile_fail_ro_write_graph compile_fail/read_only_write_cases.cpp CASE_RO_WRITE_GRAPH)
tessera_add_compile_fail_test(compile_fail_ro_link compile_fail/read_only_write_cases.cpp CASE_RO_LINK)
tessera_add_compile_fail_test(compile_fail_fk_type_mismatch compile_fail/invalid_foreign_key_cases.cpp CASE_FK_TYPE_MISMATCH)
tessera_add_compile_fail_test(compile_fail_composite_fk_arity_mismatch compile_fail/invalid_foreign_key_cases.cpp CASE_COMPOSITE_FK_ARITY_MISMATCH)
tessera_add_compile_fail_test(compile_fail_inferred_join_no_fk compile_fail/invalid_foreign_key_cases.cpp CASE_INFERRED_JOIN_NO_FK)
tessera_add_compile_fail_test(compile_fail_inferred_join_ambiguous_fk compile_fail/invalid_foreign_key_cases.cpp CASE_INFERRED_JOIN_AMBIGUOUS_FK)
tessera_add_compile_fail_test(compile_fail_duplicate_join_table compile_fail/invalid_foreign_key_cases.cpp CASE_DUPLICATE_JOIN_TABLE)
