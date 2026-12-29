# ============================================================================
# ruoyi-cpp 插件沙箱 —— 静态库（供主程序 ruoyi-cpp 链接）
# 契约包：架构图ruoyicpp/03实现契约卷v1.2.txt
#
# 设计：单二进制多角色（P01）。本库没有自己的 main ——
#       main 只有主程序那一个（src/main/main.cc），其第一行做 __sandbox 分派。
#
# 产物：
#   libruoyi_sandbox.a       沙箱系统静态库（sandbox/supervisor/isolation/abi）
#   build/plugins/hello.so   demo 插件（W02：只被沙箱子进程 dlopen）
#
# 平台：仅 Linux。父级 CMake 只在 UNIX 下 add_subdirectory 本目录。
# ============================================================================
if(CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR)
    cmake_minimum_required(VERSION 3.15)
    project(ruoyi-sandbox LANGUAGES C CXX)
    set(CMAKE_CXX_STANDARD 20)
    set(CMAKE_CXX_STANDARD_REQUIRED ON)
    enable_testing()
endif()

if(NOT (UNIX AND NOT APPLE))
    message(STATUS "ruoyi_sandbox: SKIPPED (Linux-only)")
    return()
endif()

# 严格 -std=c++20（无 GNU 扩展）下仍需 POSIX 声明（poll/read/posix_spawn 等）
add_compile_definitions(_GNU_SOURCE)

find_package(OpenSSL REQUIRED)   # HMAC-SHA256（K04/K05）
find_package(Threads REQUIRED)
# Z12-Z32：宿主侧从库代理用 libpq；缺失时 db_proxy 退化为 5201 桩
find_package(PostgreSQL QUIET)
if(PostgreSQL_FOUND)
    add_compile_definitions(RUOYI_HAVE_LIBPQ)
    set(RUOYI_PQ_INCLUDE ${PostgreSQL_INCLUDE_DIRS})
    set(RUOYI_PQ_LIBS ${PostgreSQL_LIBRARIES})
else()
    message(STATUS "ruoyi_sandbox: libpq NOT found — db_* will return 5201")
endif()

add_subdirectory(database)

# ---- 沙箱系统静态库（无 main；角色分派在主程序） ----
add_library(ruoyi_sandbox STATIC
    ruoyi_sandbox.cc
    sandbox/sandbox.cc
    sandbox/plugin_loader.cc
    sandbox/token_verifier.cc
    supervisor/sandbox_manager.cc
    supervisor/log_collector.cc
    supervisor/token.cc
    supervisor/install_gate.cc
    supervisor/plugin_catalog.cc
    supervisor/operation_queue.cc
    supervisor/metrics.cc
    supervisor/audit_log.cc
    supervisor/db_proxy.cc
    supervisor/cache_proxy.cc
    supervisor/connect_proxy.cc
    isolation/isolation.cc
    isolation/seccomp.cc
    isolation/landlock.cc
)
target_include_directories(ruoyi_sandbox PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}
)
target_link_libraries(ruoyi_sandbox PUBLIC
    ruoyi_plugin_database_native
    OpenSSL::Crypto
    Threads::Threads
    ${CMAKE_DL_LIBS}   # 沙箱内 dlopen（W02）
    ${RUOYI_PQ_LIBS}   # Z12 从库代理（PostgreSQL_FOUND 时非空）
)
if(RUOYI_PQ_INCLUDE)
    target_include_directories(ruoyi_sandbox PRIVATE ${RUOYI_PQ_INCLUDE})
endif()
target_compile_options(ruoyi_sandbox PRIVATE -Wall -Wextra)

# ---- demo 插件（MODULE → hello.so，无前缀；仅沙箱内 dlopen） ----
add_library(ruoyi_hello_plugin MODULE plugins/hello/hello.cc)
set_target_properties(ruoyi_hello_plugin PROPERTIES
    PREFIX ""
    OUTPUT_NAME "hello"
    LIBRARY_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/plugins"
)
target_compile_options(ruoyi_hello_plugin PRIVATE -Wall -Wextra)

add_library(ruoyi_dbtest_plugin MODULE plugins/dbtest/dbtest.cc)
set_target_properties(ruoyi_dbtest_plugin PROPERTIES
    PREFIX ""
    OUTPUT_NAME "dbtest"
    LIBRARY_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/plugins"
)
target_compile_options(ruoyi_dbtest_plugin PRIVATE -Wall -Wextra)

# ---- 四件套版本一致性检查（契约 A07 / C23） ----
add_custom_target(ruoyi_sandbox_check_versions
    COMMAND bash ${CMAKE_CURRENT_SOURCE_DIR}/scripts/check_versions.sh
            ${CMAKE_CURRENT_SOURCE_DIR}
    COMMENT "A07/C23: checking ABI/SDK/schema version consistency"
    VERBATIM
)

# 测试只在独立构建（cmake -S plugin-sandbox）时启用；
# 作为主程序子目录时只产出 libruoyi_sandbox.a + hello.so，不拖慢主构建。
option(RUOYI_SANDBOX_BUILD_TESTS "Build standalone sandbox tests" ON)
if(CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR AND
   RUOYI_SANDBOX_BUILD_TESTS)
    if(PLUGINDB_ENABLE_SQLITE)
        add_executable(sqlite_driver_test tests/sqlite_driver_test.cc)
        # SQLite::SQLite3 是 database/ 子目录作用域的非全局 imported target，
        # 父目录不可见；libsqlite3 经 ruoyi_plugin_database_native 传递链接即可。
        target_link_libraries(sqlite_driver_test PRIVATE ruoyi_plugin_database_native)
        add_test(NAME sqlite_driver_test COMMAND sqlite_driver_test)
        set_tests_properties(sqlite_driver_test PROPERTIES TIMEOUT 20)
    endif()
    add_executable(sqlite_provisioner_test tests/sqlite_provisioner_test.cc)
    target_link_libraries(sqlite_provisioner_test PRIVATE ruoyi_plugin_database_native)
    add_test(NAME sqlite_provisioner_test COMMAND sqlite_provisioner_test)
    set_tests_properties(sqlite_provisioner_test PROPERTIES TIMEOUT 30)
    add_executable(native_deadline_test tests/native_deadline_test.cc)
    add_test(NAME native_deadline_test COMMAND native_deadline_test)
    set_tests_properties(native_deadline_test PROPERTIES TIMEOUT 20)
    add_executable(transaction_maintenance_test tests/transaction_maintenance_test.cc)
    target_link_libraries(transaction_maintenance_test PRIVATE ruoyi_plugin_database_native)
    add_test(NAME transaction_maintenance_test COMMAND transaction_maintenance_test)
    set_tests_properties(transaction_maintenance_test PROPERTIES TIMEOUT 30)
    add_executable(config_store_test tests/config_store_test.cc)
    target_link_libraries(config_store_test PRIVATE ruoyi_plugin_database_native)
    add_test(NAME config_store_test COMMAND config_store_test)
    add_executable(pg_session_integration_test tests/pg_session_integration_test.cc)
    target_link_libraries(pg_session_integration_test PRIVATE ruoyi_plugin_database_native)
    add_test(NAME pg_session_integration_test COMMAND pg_session_integration_test)
    set_tests_properties(pg_session_integration_test PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 30 LABELS "integration;database;postgresql")
    add_executable(fair_gate_test tests/fair_gate_test.cc)
    target_link_libraries(fair_gate_test PRIVATE ruoyi_plugin_database_native)
    add_test(NAME fair_gate_test COMMAND fair_gate_test)
    set_tests_properties(fair_gate_test PROPERTIES TIMEOUT 30)
    add_executable(install_coordinator_test tests/install_coordinator_test.cc)
    target_link_libraries(install_coordinator_test PRIVATE ruoyi_plugin_database_native)
    add_test(NAME install_coordinator_test COMMAND install_coordinator_test)
    set_tests_properties(install_coordinator_test PROPERTIES TIMEOUT 30)
    add_executable(provisioner_plan_test tests/provisioner_plan_test.cc)
    target_link_libraries(provisioner_plan_test PRIVATE ruoyi_plugin_database_native)
    add_test(NAME provisioner_plan_test COMMAND provisioner_plan_test)
    set_tests_properties(provisioner_plan_test PROPERTIES TIMEOUT 30)
    add_executable(database_config_test tests/database_config_test.cc)
    target_link_libraries(database_config_test PRIVATE ruoyi_plugin_database_native)
    add_test(NAME database_config_test COMMAND database_config_test)
    add_executable(database_backend_test tests/database_backend_test.cc)
    add_test(NAME database_backend_test COMMAND database_backend_test)
    add_executable(schema_plan_test tests/schema_plan_test.cc)
    target_link_libraries(schema_plan_test PRIVATE ruoyi_sandbox)
    add_test(NAME schema_plan_test COMMAND schema_plan_test)
    set_tests_properties(schema_plan_test PROPERTIES TIMEOUT 20)
    add_executable(artifact_guard_test tests/artifact_guard_test.cc)
    add_test(NAME artifact_guard_test COMMAND artifact_guard_test)

    # 纯用户态单元测试：db_guard/db_proto/ryerr/metrics/audit/token，无需 root
    add_executable(common_unit_test tests/common_unit_test.cc)
    target_link_libraries(common_unit_test PRIVATE ruoyi_sandbox)
    add_test(NAME common_unit_test COMMAND common_unit_test)
    add_executable(package_signature_test tests/package_signature_test.cc)
    target_link_libraries(package_signature_test PRIVATE ruoyi_sandbox)
    add_test(NAME package_signature_test COMMAND package_signature_test)
    set_tests_properties(package_signature_test PROPERTIES TIMEOUT 20)
    add_executable(catalog_test tests/catalog_test.cc)
    target_link_libraries(catalog_test PRIVATE ruoyi_sandbox)
    add_test(NAME catalog_test COMMAND catalog_test)
    add_executable(operation_queue_test tests/operation_queue_test.cc)
    target_link_libraries(operation_queue_test PRIVATE ruoyi_sandbox)
    add_test(NAME operation_queue_test COMMAND operation_queue_test)
    set_tests_properties(operation_queue_test PROPERTIES TIMEOUT 20)
    add_executable(reload_receipt_test tests/reload_receipt_test.cc)
    target_link_libraries(reload_receipt_test PRIVATE ruoyi_sandbox)
    add_test(NAME reload_receipt_test COMMAND reload_receipt_test)
    set_tests_properties(reload_receipt_test PROPERTIES TIMEOUT 20)
    add_executable(package_stage_test tests/package_stage_test.cc)
    target_link_libraries(package_stage_test PRIVATE ruoyi_sandbox)
    add_test(NAME package_stage_test COMMAND package_stage_test)
    # 实测 ~35s（多次门禁+指纹 IO），30s 会误判超时
    set_tests_properties(package_stage_test PROPERTIES TIMEOUT 90)

    # 独立沙箱集成测试：只链静态库，不依赖 Drogon 主程序。
    # e2e 段需要 root（unshare namespaces），非 root 以 77 退出自动 SKIP。
    add_executable(sandbox_integration_test tests/sandbox_integration_test.cc)
    target_link_libraries(sandbox_integration_test PRIVATE ruoyi_sandbox)
    add_dependencies(sandbox_integration_test ruoyi_hello_plugin)
    add_test(NAME sandbox_integration_test
        COMMAND sandbox_integration_test $<TARGET_FILE:ruoyi_hello_plugin>)
    set_tests_properties(sandbox_integration_test PROPERTIES
        SKIP_RETURN_CODE 77 TIMEOUT 90 LABELS "integration;linux;privileged")

    add_library(hanging_stop_plugin MODULE tests/hanging_stop_plugin.cc)
    set_target_properties(hanging_stop_plugin PROPERTIES PREFIX "" OUTPUT_NAME "hanging_stop" LIBRARY_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/test-plugins")
    add_executable(sandbox_hanging_stop_test tests/sandbox_integration_test.cc)
    target_compile_definitions(sandbox_hanging_stop_test PRIVATE RUOYI_TEST_HANGING_STOP=1)
    target_link_libraries(sandbox_hanging_stop_test PRIVATE ruoyi_sandbox)
    add_dependencies(sandbox_hanging_stop_test hanging_stop_plugin)
    add_test(NAME sandbox_hanging_stop_test COMMAND sandbox_hanging_stop_test $<TARGET_FILE:hanging_stop_plugin>)
    set_tests_properties(sandbox_hanging_stop_test PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 90 LABELS "integration;linux;privileged")

    # 异常路径回归：重复启停、SIGKILL 崩溃退避重启、跨代 token/receipt 失效。
    add_executable(sandbox_abnormal_test tests/sandbox_abnormal_test.cc)
    target_link_libraries(sandbox_abnormal_test PRIVATE ruoyi_sandbox)
    add_dependencies(sandbox_abnormal_test ruoyi_hello_plugin)
    add_test(NAME sandbox_abnormal_test
        COMMAND sandbox_abnormal_test $<TARGET_FILE:ruoyi_hello_plugin>)
    set_tests_properties(sandbox_abnormal_test PROPERTIES
        SKIP_RETURN_CODE 77 TIMEOUT 120 LABELS "integration;linux;privileged")
endif()


