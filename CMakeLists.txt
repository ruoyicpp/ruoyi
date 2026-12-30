cmake_minimum_required(VERSION 3.15)
project(ruoyi-cpp C CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

# ── 编译选项 ──────────────────────────────────────────────────
if(MSVC)
    set(CMAKE_CXX_FLAGS "${CMAKE_CXX_FLAGS} /FS /utf-8")
else()
    set(CMAKE_CXX_FLAGS "${CMAKE_CXX_FLAGS} -finput-charset=UTF-8 -fexec-charset=UTF-8")
    set(CMAKE_CXX_FLAGS_RELEASE "${CMAKE_CXX_FLAGS_RELEASE} -O3")
endif()

# ── 路径定义 ──────────────────────────────────────────────────
# Drogon 已用 CMake 安装到 need/install-static/ 前缀，直接复用其 include/lib
set(DROGON_INSTALL_PREFIX "g:/back/recovered/drogon-master/drogon-master/need/install-static"
    CACHE PATH "Path where drogon was installed (prefix containing include/ and lib/)")

set(DROGON_INCLUDE_DIRS
    "${DROGON_INSTALL_PREFIX}/include"
)

if(WIN32)
    # ── Windows：使用 Drogon install 前缀 + msys64 UCRT64 库 ──
    # 必须使用 UCRT64 工具链，因为预编译的 libdrogon/libtrantor.dll 链接的是
    # UCRT 版 libstdc++-6.dll；mingw64(msvcrt) 版 libstdc++ ABI 不兼容会导致
    # LoadLibrary 报 ENTRYPOINT_NOT_FOUND (0xC0000139)。
    set(MSYS_PREFIX "H:/msys64/msys64/ucrt64" CACHE PATH "MSYS2 ucrt64 root")
    set(VCPKG_INCLUDE_DIR "${MSYS_PREFIX}/include")
    set(VCPKG_LIB_DIR     "${MSYS_PREFIX}/lib")
    
    # ── 唐僧叨叨 IM 系统 DLL 路径 ──
    set(TANGSENGDAODAO_DLL_PATH "${CMAKE_CURRENT_SOURCE_DIR}/src/im/im/TangSengDaoDaoServer-main/cgo-lib/build/tangsengdaodao.dll"
        CACHE PATH "TangSengDaoDaoDLL path")
    set(TANGSENGDAODAO_INCLUDE_DIR "${CMAKE_CURRENT_SOURCE_DIR}/src/im/im/TangSengDaoDaoServer-main/cgo-lib/build"
        CACHE PATH "TangSengDaoDaoDLL header path")

    # PostgreSQL libpq 头文件（从 ucrt64 复制，避免系统头文件冲突）
    file(MAKE_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/libpq_include")
    foreach(_hdr libpq-fe.h libpq-events.h postgres_ext.h)
        if(EXISTS "${MSYS_PREFIX}/include/${_hdr}")
            file(COPY "${MSYS_PREFIX}/include/${_hdr}"
                 DESTINATION "${CMAKE_CURRENT_BINARY_DIR}/libpq_include")
        endif()
    endforeach()
    set(POSTGRESQL_INCLUDE_DIR "${CMAKE_CURRENT_BINARY_DIR}/libpq_include")
    set(POSTGRESQL_LIB_DIR "${MSYS_PREFIX}/lib")

    find_library(DROGON_LIB   NAMES drogon  libdrogon  PATHS "${DROGON_INSTALL_PREFIX}/lib" ${VCPKG_LIB_DIR} NO_DEFAULT_PATH)
    find_library(TRANTOR_LIB  NAMES trantor libtrantor PATHS "${DROGON_INSTALL_PREFIX}/lib" ${VCPKG_LIB_DIR} NO_DEFAULT_PATH)
    find_library(JSONCPP_LIB  NAMES jsoncpp libjsoncpp PATHS "${DROGON_INSTALL_PREFIX}/lib" ${VCPKG_LIB_DIR} NO_DEFAULT_PATH)
    find_library(ZLIB_LIB     NAMES z zlib libz libzlib PATHS "${DROGON_INSTALL_PREFIX}/lib" ${VCPKG_LIB_DIR} NO_DEFAULT_PATH)
    find_library(SSL_LIB      NAMES ssl     libssl     PATHS ${VCPKG_LIB_DIR} NO_DEFAULT_PATH)
    find_library(CRYPTO_LIB   NAMES crypto  libcrypto  PATHS ${VCPKG_LIB_DIR} NO_DEFAULT_PATH)
    find_library(HIREDIS_LIB  NAMES hiredis libhiredis PATHS ${VCPKG_LIB_DIR} NO_DEFAULT_PATH)
    find_library(CURL_LIB     NAMES curl    libcurl    PATHS ${VCPKG_LIB_DIR} NO_DEFAULT_PATH)
    # c-ares：trantor 启用 TLS 重编后引入此依赖（异步 DNS 解析）
    # 优先匹配静态库 .a 避免运行时 DLL 依赖
    unset(CARES_LIB CACHE)
    find_library(CARES_LIB NAMES libcares.a cares libcares PATHS "${MSYS_PREFIX}/lib" ${VCPKG_LIB_DIR} NO_DEFAULT_PATH)
    message(STATUS "[c-ares] ${CARES_LIB}")
    # brotli：优先匹配静态库 .a（避免运行时依赖 libbrotli*.dll）
    # MinGW 下 find_library 默认 prefer .dll.a (import lib)，必须把 .a 放第一位
    # unset 强制重新查找（避免命中 CMakeCache 旧值）
    unset(BROTLIENC_LIB    CACHE)
    unset(BROTLIDEC_LIB    CACHE)
    unset(BROTLICOMMON_LIB CACHE)
    find_library(BROTLIENC_LIB    NAMES libbrotlienc.a    brotlienc    libbrotlienc    PATHS "${MSYS_PREFIX}/lib" "${DROGON_INSTALL_PREFIX}/lib" ${VCPKG_LIB_DIR} NO_DEFAULT_PATH)
    find_library(BROTLIDEC_LIB    NAMES libbrotlidec.a    brotlidec    libbrotlidec    PATHS "${MSYS_PREFIX}/lib" "${DROGON_INSTALL_PREFIX}/lib" ${VCPKG_LIB_DIR} NO_DEFAULT_PATH)
    find_library(BROTLICOMMON_LIB NAMES libbrotlicommon.a brotlicommon libbrotlicommon PATHS "${MSYS_PREFIX}/lib" "${DROGON_INSTALL_PREFIX}/lib" ${VCPKG_LIB_DIR} NO_DEFAULT_PATH)
    message(STATUS "[Brotli] enc=${BROTLIENC_LIB}")
    message(STATUS "[Brotli] dec=${BROTLIDEC_LIB}")
    message(STATUS "[Brotli] common=${BROTLICOMMON_LIB}")
    find_library(PQ_LIB       NAMES pq libpq   PATHS ${POSTGRESQL_LIB_DIR} ${VCPKG_LIB_DIR} NO_DEFAULT_PATH)
    find_library(SQLITE3_LIB  NAMES sqlite3 libsqlite3 PATHS ${VCPKG_LIB_DIR} NO_DEFAULT_PATH)
    find_library(MARIADB_LIB  NAMES mariadbclient libmariadbclient mariadb libmariadb PATHS ${VCPKG_LIB_DIR} NO_DEFAULT_PATH)
else()
    # ── Linux / WSL：使用 pkg-config + 系统库 ────────────────
    find_package(PkgConfig REQUIRED)
    pkg_check_modules(JSONCPP  REQUIRED jsoncpp)
    pkg_check_modules(OPENSSL  REQUIRED openssl)

    find_library(DROGON_LIB  NAMES drogon
        PATHS "${DROGON_ROOT}/build" /usr/local/lib /usr/lib)
    find_library(TRANTOR_LIB NAMES trantor
        PATHS "${DROGON_ROOT}/build/trantor" /usr/local/lib /usr/lib)
    find_library(PQ_LIB      NAMES pq)
    find_library(HIREDIS_LIB NAMES hiredis)
    find_library(SQLITE3_LIB NAMES sqlite3)
    find_library(ZLIB_LIB    NAMES z)
    find_library(UUID_LIB    NAMES uuid)
    find_library(CURL_LIB    NAMES curl)
    find_library(BROTLIENC_LIB    NAMES brotlienc)
    find_library(BROTLIDEC_LIB    NAMES brotlidec)
    find_library(BROTLICOMMON_LIB NAMES brotlicommon)

    set(VCPKG_INCLUDE_DIR "/usr/local/include")
    set(POSTGRESQL_INCLUDE_DIR "")
endif()

if(NOT DROGON_LIB)
    message(FATAL_ERROR "libdrogon not found. Build Drogon first or install it to /usr/local.")
endif()
if(NOT TRANTOR_LIB)
    message(FATAL_ERROR "libtrantor not found.")
endif()

message(STATUS "Platform: ${CMAKE_SYSTEM_NAME}")
message(STATUS "Drogon:   ${DROGON_LIB}")
message(STATUS "Trantor:  ${TRANTOR_LIB}")
message(STATUS "libpq:    ${PQ_LIB}")

# ── SQLite 加密（sqlite3mc，MIT，MinGW 兼容）─────────────────
option(ENABLE_SQLITE_ENCRYPTION "使用 sqlite3mc 编译 SQLite 加密支持" ON)
option(RUOYI_DEV_BYPASS_LICENSE "开发模式：跳过许可证校验（仅供二次开发使用，发布时必须关闭）" ON)
if(RUOYI_DEV_BYPASS_LICENSE)
    add_compile_definitions(RUOYI_DEV_BYPASS_LICENSE=1)
    message(WARNING "RUOYI_DEV_BYPASS_LICENSE=ON：许可证校验已绕过，仅限开发环境")
endif()
set(SQLITE3MC_DIR "${CMAKE_CURRENT_SOURCE_DIR}/src/third_party/sqlite3mc")

if(ENABLE_SQLITE_ENCRYPTION AND EXISTS "${SQLITE3MC_DIR}/sqlite3mc_amalgamation.c")
    set(RUOYI_SQLITE3MC_ENABLED ON)
    add_library(sqlite3mc STATIC "${SQLITE3MC_DIR}/sqlite3mc_amalgamation.c")
    target_compile_options(sqlite3mc PRIVATE
        -DSQLITE_HAS_CODEC
        -DSQLITE3MC_USE_MINIZ=0
        -finput-charset=UTF-8
    )
    # sqlite3mc 自身编译时也需要这个宏，避免 shim 头文件 #include_next <sqlite3.h> 找不到
    target_compile_definitions(sqlite3mc PUBLIC HAVE_SQLCIPHER=1)
    target_include_directories(sqlite3mc PUBLIC "${SQLITE3MC_DIR}")
    if(WIN32)
        target_link_libraries(sqlite3mc PRIVATE bcrypt)
    endif()
    message(STATUS "SQLite3MC:     BUILD FROM SOURCE -> ${SQLITE3MC_DIR}")
else()
    set(RUOYI_SQLITE3MC_ENABLED OFF)
    if(ENABLE_SQLITE_ENCRYPTION)
        message(WARNING "sqlite3mc amalgamation not found at ${SQLITE3MC_DIR}, falling back to system sqlite3")
    endif()
endif()

# ── 唐僧叨叨 IM 集成（可选，需 src/im 源码与 TangSengDaoDao DLL/so）──
option(RUOYI_WITH_IM "唐僧叨叨 IM 集成（需要 src/im 源码与 TangSengDaoDao DLL/so）" OFF)
if(RUOYI_WITH_IM)
    add_compile_definitions(RUOYI_WITH_IM=1)
endif()

# ── drogon_pg_driver 自研驱动（可选）──────────────────────────
# 默认 OFF，使用官方 libpq；ON 时走 src/third_party/drogon_pg_driver
# （连接池 3~24 + 熔断器 + 独占事务 + 异步写队列）
option(RUOYI_USE_PG_DRIVER "使用自研 drogon_pg_driver 替代官方 libpq" OFF)

# ── MySQL/MariaDB 同步后端（可选，与 PG 后端二选一）──────────────
# ON 时 DatabaseService.h 分发到 DatabaseServiceMysql.h，
# 运行时由 config.json database.type=mysql/mariadb 选用；
# 依赖 libmariadb / libmysqlclient（apt: libmariadb-dev / libmysqlclient-dev，
#        msys2: mingw-w64-ucrt-x86_64-mariadb-connector-c）
option(RUOYI_DB_MYSQL "使用 MySQL/MariaDB 同步后端（替代 PostgreSQL）" OFF)
set(MYSQL_INCLUDE_DIR "" CACHE PATH "mysql.h 所在目录")
if(RUOYI_DB_MYSQL)
    if(NOT MYSQL_INCLUDE_DIR)
        find_path(MYSQL_INCLUDE_DIR NAMES mysql.h)
    endif()
    if(NOT MYSQL_INCLUDE_DIR)
        find_path(MYSQL_INCLUDE_DIR NAMES mysql.h PATH_SUFFIXES mysql mariadb)
    endif()
    if(NOT MYSQL_INCLUDE_DIR)
        message(FATAL_ERROR "RUOYI_DB_MYSQL=ON 但找不到 mysql.h（安装 libmariadb-dev / libmysqlclient-dev）")
    endif()
    if(NOT MARIADB_LIB)
        find_library(MARIADB_LIB NAMES mariadb libmariadb mariadbclient libmariadbclient mysqlclient libmysqlclient)
    endif()
    if(NOT MARIADB_LIB)
        message(FATAL_ERROR "RUOYI_DB_MYSQL=ON 但找不到 mysql/mariadb 客户端库")
    endif()
    add_compile_definitions(RUOYI_DB_MYSQL=1)
    message(STATUS "DatabaseService: MySQL backend ENABLED -> ${MYSQL_INCLUDE_DIR} / ${MARIADB_LIB}")
endif()
if(RUOYI_USE_PG_DRIVER)
    set(_drogon_pg_dir "${CMAKE_CURRENT_SOURCE_DIR}/src/third_party/drogon_pg_driver")
    if(NOT EXISTS "${_drogon_pg_dir}/CMakeLists.txt")
        message(FATAL_ERROR "RUOYI_USE_PG_DRIVER=ON 但 ${_drogon_pg_dir} 不存在")
    endif()
    if(WIN32)
        # 透传 PostgreSQL 路径给子项目，避免重复 find_package
        set(PostgreSQL_INCLUDE_DIRS "${POSTGRESQL_INCLUDE_DIR}" CACHE INTERNAL "")
        set(PostgreSQL_LIBRARIES    "${PQ_LIB}"                 CACHE INTERNAL "")
    endif()
    add_subdirectory(${_drogon_pg_dir} ${CMAKE_CURRENT_BINARY_DIR}/drogon_pg_driver EXCLUDE_FROM_ALL)
    message(STATUS "drogon_pg_driver: ENABLED -> ${_drogon_pg_dir}")
endif()

# ── SOCI 数据库抽象层（可选，与 DatabaseService 原有后端并存）──────────
# 编译开关：RUOYI_DB_SOCI（默认 OFF，需 -DRUOYI_DB_SOCI=ON 显式启用）。
# 仅在默认 libpq 构建（非 RUOYI_DB_MYSQL / RUOYI_USE_PG_DRIVER）且非 Windows
# 时启用。后端依赖 AUTO 探测：postgresql/mysql/sqlite3 有开发库才编译对应 backend。
# 代号见 DatabaseServiceSoci.h 的 DbBackend（0=原有 libpq PG 路径）。
option(RUOYI_DB_SOCI "启用 SOCI 后端（DatabaseServiceSoci.h）" OFF)
set(SOCI_TARGETS "")
set(RUOYI_SOCI_ENABLED OFF)
if(RUOYI_DB_SOCI AND NOT RUOYI_DB_MYSQL AND NOT RUOYI_USE_PG_DRIVER AND NOT WIN32
   AND EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/soci-master/CMakeLists.txt")
    set(SOCI_POSTGRESQL AUTO)
    set(SOCI_MYSQL      AUTO)
    set(SOCI_SQLITE3    AUTO)
    set(SOCI_DB2        OFF)
    set(SOCI_EMPTY      OFF)
    set(SOCI_FIREBIRD   OFF)
    set(SOCI_ODBC       OFF)
    set(SOCI_ORACLE     OFF)
    set(SOCI_SHARED     OFF CACHE BOOL "SOCI static library" FORCE)
    set(SOCI_TESTS      OFF CACHE BOOL "" FORCE)
    set(SOCI_INSTALL    OFF CACHE BOOL "" FORCE)
    add_subdirectory(soci-master)
    list(APPEND SOCI_TARGETS soci_core)
    if(TARGET soci_postgresql)
        list(APPEND SOCI_TARGETS soci_postgresql)
        add_compile_definitions(RUOYI_SOCI_PG=1)
    endif()
    if(TARGET soci_mysql)
        list(APPEND SOCI_TARGETS soci_mysql)
        add_compile_definitions(RUOYI_SOCI_MYSQL=1)
    endif()
    if(TARGET soci_sqlite3)
        list(APPEND SOCI_TARGETS soci_sqlite3)
        add_compile_definitions(RUOYI_SOCI_SQLITE=1)
    endif()
    list(LENGTH SOCI_TARGETS _soci_n)
    if(_soci_n GREATER 1)
        set(RUOYI_SOCI_ENABLED ON)
        add_compile_definitions(RUOYI_DB_SOCI=1)
        message(STATUS "SOCI enabled -> ${SOCI_TARGETS}")
    else()
        message(STATUS "SOCI: no backend dependencies found, disabled")
    endif()
endif()

# ── minio-cpp（可选，S3/MinIO 对象存储 SDK）────────────────
# 优先用 vcpkg 安装版 find_package；找不到则回退到项目内源码编译
option(RUOYI_USE_MINIO_CPP "集成 minio-cpp SDK（需要 vcpkg install minio-cpp 或 G:/back/recovered/minio-cpp）" ON)

# ── 进程内 nginx 静态库（可选）──────────────────────────────────
# 默认 OFF，开启后把 nginx-1.29.8 静态库嵌入 ruoyi-cpp.exe 内：
#   - nginx 在独立线程跑（IOCP 事件循环）
#   - 监听 80/443 + reverse_proxy 到 drogon 后端 (127.0.0.1:18080)
#   - HTTPS/HTTP2/gzip/缓存/反代 全套 nginx 能力
# 注意：启用后会用 nginx 自带的 OpenSSL 静态库替代 msys2 的 OpenSSL DLL，
#       drogon 也走相同的 OpenSSL（避免双份冲突）
# 默认关闭；仅在显式 -DRUOYI_USE_NGINX=ON 时启用嵌入式 nginx。
option(RUOYI_USE_NGINX "嵌入 nginx 静态库做反向代理 / HTTPS 终止" OFF)
if(WIN32)
    set(_ruoyi_default_nginx_root "${CMAKE_CURRENT_SOURCE_DIR}/nginx-1.29.8")
else()
    set(_ruoyi_default_nginx_root "${CMAKE_CURRENT_SOURCE_DIR}/nginx-1.29.8-linux")
endif()
set(NGINX_ROOT "${_ruoyi_default_nginx_root}"
    CACHE PATH "nginx 源码根目录（已编译产生 objs/libnginx.a）")
if(RUOYI_USE_NGINX)
    set(NGINX_LIB    "${NGINX_ROOT}/objs/libnginx.a")
    set(NGINX_SSL    "${NGINX_ROOT}/deps/openssl-3.3.2/libssl.a")
    set(NGINX_CRYPTO "${NGINX_ROOT}/deps/openssl-3.3.2/libcrypto.a")
    set(NGINX_PCRE2  "${NGINX_ROOT}/deps/pcre2-10.45/.libs/libpcre2-8.a")
    set(NGINX_ZLIB   "${NGINX_ROOT}/deps/zlib-1.3.1/libz.a")
    set(NGINX_INC    "${NGINX_ROOT}/src/sgs")
    foreach(_lib NGINX_LIB NGINX_SSL NGINX_CRYPTO NGINX_PCRE2 NGINX_ZLIB)
        if(NOT EXISTS "${${_lib}}")
            message(FATAL_ERROR "RUOYI_USE_NGINX=ON 但缺少 ${${_lib}} (请先编译 nginx)")
        endif()
    endforeach()
    if(NOT WIN32)
        execute_process(
            COMMAND nm -A "${NGINX_LIB}"
            OUTPUT_VARIABLE _nginx_archive_symbols
            ERROR_VARIABLE _nginx_archive_err
            RESULT_VARIABLE _nginx_nm_exit
            OUTPUT_STRIP_TRAILING_WHITESPACE
        )
        if(_nginx_nm_exit EQUAL 0)
            set(_nginx_has_main FALSE)
            set(_nginx_has_core_module FALSE)
            if(_nginx_archive_symbols MATCHES "(^|[\r\n]).* [Tt] ngx_main([\r\n]|$)")
                set(_nginx_has_main TRUE)
            endif()
            if(_nginx_archive_symbols MATCHES "(^|[\r\n]).* [DdRrTt] ngx_core_module([\r\n]|$)")
                set(_nginx_has_core_module TRUE)
            endif()
            if(NOT _nginx_has_main OR NOT _nginx_has_core_module)
                message(FATAL_ERROR
                    "RUOYI_USE_NGINX=ON 但 ${NGINX_LIB} 未提供嵌入式 nginx 所需核心符号。"
                    "当前静态库必须至少定义 ngx_main 与 ngx_core_module；请重新编译 libnginx.a，并确保 src/core/nginx.c 已成功打包进归档")
            endif()
        endif()
    endif()
    # 用 nginx 自带 OpenSSL/zlib 替换 msys2 版本，避免双份冲突
    set(SSL_LIB    "${NGINX_SSL}"    CACHE FILEPATH "" FORCE)
    set(CRYPTO_LIB "${NGINX_CRYPTO}" CACHE FILEPATH "" FORCE)
    set(ZLIB_LIB   "${NGINX_ZLIB}"   CACHE FILEPATH "" FORCE)
    add_compile_definitions(RUOYI_USE_NGINX=1)
    message(STATUS "nginx:    ENABLED -> ${NGINX_LIB}")
    message(STATUS "  SSL:    ${NGINX_SSL}")
    message(STATUS "  CRYPTO: ${NGINX_CRYPTO}")
    message(STATUS "  PCRE2:  ${NGINX_PCRE2}")
    message(STATUS "  ZLIB:   ${NGINX_ZLIB}")
else()
    message(STATUS "nginx:    DISABLED (set -DRUOYI_USE_NGINX=ON to enable)")
endif()

# ── 源文件 ────────────────────────────────────────────────────
file(GLOB_RECURSE SOURCES
    # src/main.cc            # 旧单文件入口（保留对照，勿与下行同时启用）
    src/main/main.cc         # 拆分版入口（注意：必须在 main/main/*.cc 之外单独列出，
                             # glob 只匹配子目录内文件，不含 src/main/main.cc 本身）
    src/main/main/*.cc
    src/common/*.cc
    src/services/*.cc
    src/system/services/*.cc
    src/system/controllers/*.cc
    src/ai/controllers/*.cc
    src/filters/*.cc
    src/libs/plugin/*.cc
    src/taskqueue/*.cc
    src/monitor/*.cc
    src/cache/*.cc
    src/log/*.cc
    src/analytics/*.cc
    src/mysql/*.cc
    src/error_pages/*.cc
    src/waf/*.cc
    src/audit/*.cc
    src/sso/*.cc
    src/risk/*.cc
    src/ds/*.cc
    src/flow/*.cc
    src/sms/*.cc
    src/backup/*.cc
    src/iot/*.cc
    src/screen/*.cc
)
# 对照测试：GLOB_RECURSE "src/main.cc" 会递归匹配到 src/main/main.cc（拆分入口），
# 与旧 src/main.cc 同时编译产生双 main + boot::* undefined——显式排除。
# 切回拆分版时：恢复 src/main/main/*.cc glob、注释 src/main.cc、并删除本行。
#list(FILTER SOURCES EXCLUDE REGEX "/main/main\\.cc$")


# 添加 IM 集成文件（排除 src/im/111 中的 protobuf 文件）
# 仅在 -DRUOYI_WITH_IM=ON 且 src/im 存在时编译
if(RUOYI_WITH_IM AND EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/src/im")
    file(GLOB IM_SOURCES src/im/*.cc)
    list(APPEND SOURCES ${IM_SOURCES})
    message(STATUS "[IM] IM sources: ${IM_SOURCES}")
elseif(RUOYI_WITH_IM)
    message(WARNING "RUOYI_WITH_IM=ON 但 src/im 不存在，IM 功能不可用")
else()
    message(STATUS "[IM] DISABLED (set -DRUOYI_WITH_IM=ON to enable)")
endif()

add_executable(${PROJECT_NAME} ${SOURCES})

# 支持大对象文件（main.cc 包含太多头文件）
if(MINGW)
    target_compile_options(${PROJECT_NAME} PRIVATE -Wa,-mbig-obj)
endif()

# ── minio-cpp（接 RUOYI_USE_MINIO_CPP=ON 时启用）────────────
if(RUOYI_USE_MINIO_CPP)
    if(WIN32)
        # ── Windows：直接 find_library（参考 wepay-cpp vcpkg x64-mingw-static 方案）──
        set(VCPKG_INSTALLED "G:/back/recovered/drogon-master/vcpkg-master/installed/x64-mingw-static")
        find_library(MINIOCPP_LIB NAMES miniocpp libminiocpp
            PATHS "${VCPKG_INSTALLED}/lib" NO_DEFAULT_PATH)
        find_library(CURLPP_LIB NAMES curlpp libcurlpp
            PATHS "${VCPKG_INSTALLED}/lib" NO_DEFAULT_PATH)
        find_library(INIH_LIB NAMES inih libinih
            PATHS "${VCPKG_INSTALLED}/lib" NO_DEFAULT_PATH)
        find_library(PUGIXML_LIB NAMES pugixml libpugixml
            PATHS "${VCPKG_INSTALLED}/lib" NO_DEFAULT_PATH)
        find_library(INIREADER_LIB NAMES INIReader libINIReader
            PATHS "${VCPKG_INSTALLED}/lib" NO_DEFAULT_PATH)
        if(MINIOCPP_LIB)
            target_include_directories(${PROJECT_NAME} PRIVATE
                "${VCPKG_INSTALLED}/include"
                "${VCPKG_INSTALLED}/include/miniocpp"
            )
            target_link_libraries(${PROJECT_NAME} PRIVATE ${MINIOCPP_LIB})
            if(PUGIXML_LIB)
                target_link_libraries(${PROJECT_NAME} PRIVATE ${PUGIXML_LIB})
            endif()
            if(INIH_LIB)
                target_link_libraries(${PROJECT_NAME} PRIVATE ${INIH_LIB})
            endif()
            if(CURLPP_LIB)
                target_link_libraries(${PROJECT_NAME} PRIVATE ${CURLPP_LIB})
            endif()
            if(INIREADER_LIB)
                target_link_libraries(${PROJECT_NAME} PRIVATE ${INIREADER_LIB} ${INIH_LIB})
            endif()
            target_compile_definitions(${PROJECT_NAME} PRIVATE RUOYI_USE_MINIO_CPP=1)
            message(STATUS "minio-cpp: ENABLED (Windows) -> ${MINIOCPP_LIB}")
        else()
            message(WARNING "minio-cpp: libminiocpp.a NOT FOUND at ${VCPKG_INSTALLED}/lib")
        endif()
    else()
        # ── Linux / WSL：优先用 vcpkg cmake config（参考 wepay-cpp）─────────────
        find_package(miniocpp CONFIG QUIET)
        if(miniocpp_FOUND)
            target_link_libraries(${PROJECT_NAME} PRIVATE miniocpp::miniocpp)
            find_library(INIREADER_LIB NAMES INIReader)
            if(INIREADER_LIB)
                target_link_libraries(${PROJECT_NAME} PRIVATE ${INIREADER_LIB})
            endif()
            target_compile_definitions(${PROJECT_NAME} PRIVATE RUOYI_USE_MINIO_CPP=1)
            message(STATUS "minio-cpp: ENABLED (Linux) via find_package")
        else()
            # 回退：在常见系统路径搜索静态库
            find_library(MINIOCPP_LIB NAMES miniocpp libminiocpp
                PATHS /usr/local/lib /usr/lib /opt/vcpkg/installed/x64-linux/lib
                     ${CMAKE_PREFIX_PATH}/lib)
            if(MINIOCPP_LIB)
                target_link_libraries(${PROJECT_NAME} PRIVATE ${MINIOCPP_LIB})
                find_library(INIH_LIB NAMES inih)
                if(INIH_LIB)
                    target_link_libraries(${PROJECT_NAME} PRIVATE ${INIH_LIB})
                endif()
                target_include_directories(${PROJECT_NAME} PRIVATE
                    /usr/local/include /usr/include /opt/vcpkg/installed/x64-linux/include)
                target_compile_definitions(${PROJECT_NAME} PRIVATE RUOYI_USE_MINIO_CPP=1)
                message(STATUS "minio-cpp: ENABLED (Linux fallback) -> ${MINIOCPP_LIB}")
            else()
                message(WARNING "minio-cpp: NOT FOUND on Linux, falling back to SigV4 for type=minio")
            endif()
        endif()
    endif()
endif()

if(RUOYI_USE_PG_DRIVER)
    target_link_libraries(${PROJECT_NAME} PRIVATE drogon_pg_driver)
    target_compile_definitions(${PROJECT_NAME} PRIVATE RUOYI_USE_PG_DRIVER=1)
endif()

# ── WAF 安全版（可选，生产环境 Linux 全量 / Windows 仅编译跳过）──────────
# 开启后启用 src/waf/ 模块：规则引擎 + 风控存储 + nftables 内核封禁
# Linux 可选增强依赖（缺失自动降级，不阻断编译）：
#   - libre2-dev        → RUOYI_WAF_RE2     （防 ReDoS 正则引擎）
#   - librocksdb-dev    → RUOYI_WAF_ROCKSDB （风控 KV 存储，默认 SQLite）
# Windows：不查找任何依赖，WAF 走应用层 + SQLite 路径
option(RUOYI_SECURITY_EDITION "安全版：WAF/风控/nftables封禁（仅 Linux 生效）" ON)
if(RUOYI_SECURITY_EDITION)
    if(UNIX AND NOT APPLE)
        target_compile_definitions(${PROJECT_NAME} PRIVATE RUOYI_WAF=1)
        # RE2（可选）：防 ReDoS 正则
        find_library(RE2_LIB NAMES re2)
        find_path(RE2_INCLUDE_DIR NAMES re2/re2.h)
        if(RE2_LIB AND RE2_INCLUDE_DIR)
            target_link_libraries(${PROJECT_NAME} PRIVATE ${RE2_LIB})
            target_include_directories(${PROJECT_NAME} PRIVATE ${RE2_INCLUDE_DIR})
            target_compile_definitions(${PROJECT_NAME} PRIVATE RUOYI_WAF_RE2=1)
            message(STATUS "waf/re2:    ENABLED -> ${RE2_LIB}")
        else()
            message(STATUS "waf/re2:    not found, using std::regex (apt install libre2-dev to enable)")
        endif()
        # RocksDB（可选）：风控热数据 KV
        find_library(ROCKSDB_LIB NAMES rocksdb)
        find_path(ROCKSDB_INCLUDE_DIR NAMES rocksdb/db.h)
        if(ROCKSDB_LIB AND ROCKSDB_INCLUDE_DIR)
            target_link_libraries(${PROJECT_NAME} PRIVATE ${ROCKSDB_LIB})
            target_include_directories(${PROJECT_NAME} PRIVATE ${ROCKSDB_INCLUDE_DIR})
            target_compile_definitions(${PROJECT_NAME} PRIVATE RUOYI_WAF_ROCKSDB=1)
            message(STATUS "waf/rocksdb: ENABLED -> ${ROCKSDB_LIB}")
        else()
            message(STATUS "waf/rocksdb: not found, using SQLite backend (apt install librocksdb-dev to enable)")
        endif()
        # nftables 封禁走 nft CLI（system 调用），无需链接 libmnl/libnftnl
        message(STATUS "waf:        ENABLED (Linux full: app-layer + nftables CLI)")
    else()
        # Windows：WAF 功能完全跳过（仅编译通过，API 返回 501）
        message(STATUS "waf:        SKIPPED (Linux-only feature, Windows compiles stubs)")
    endif()
else()
    message(STATUS "waf:        DISABLED (set -DRUOYI_SECURITY_EDITION=ON to enable)")
endif()

# ── 行为验证码 gRPC 客户端（可选，Linux only）─────────────────────
# go-captcha captcha-server 侧车：滑块/旋转验证码
# 依赖：apt install libgrpc++-dev protobuf-compiler-grpc
# 未安装 grpc 时自动降级：CaptchaClient 编译为 stub（isEnabled 恒 false）
option(RUOYI_USE_GRPC_CAPTCHA "go-captcha gRPC 行为验证码客户端（仅 Linux）" ON)
set(RUOYI_GRPC_CAPTCHA_ENABLED OFF)
if(RUOYI_USE_GRPC_CAPTCHA AND UNIX AND NOT APPLE)
    pkg_check_modules(GRPCPP QUIET grpc++ protobuf)
    if(GRPCPP_FOUND)
        file(GLOB CAPTCHA_PROTO_SOURCES "${CMAKE_CURRENT_SOURCE_DIR}/src/captcha/proto/*.cc")
        # add_executable 已执行，必须用 target_sources 追加
        target_sources(${PROJECT_NAME} PRIVATE ${CAPTCHA_PROTO_SOURCES})
        set(RUOYI_GRPC_CAPTCHA_ENABLED ON)
        message(STATUS "captcha/grpc: ENABLED -> ${GRPCPP_LIBRARIES}")
    else()
        message(WARNING "captcha/grpc: libgrpc++ not found, behavioral captcha disabled "
                        "(apt install libgrpc++-dev protobuf-compiler-grpc)")
    endif()
else()
    message(STATUS "captcha/grpc: SKIPPED (Linux-only feature)")
endif()

# ── 行为验证码 gRPC 链接（必须在探测块之后，变量才有值）──────────
if(RUOYI_GRPC_CAPTCHA_ENABLED)
    target_include_directories(${PROJECT_NAME} PRIVATE ${GRPCPP_INCLUDE_DIRS})
    target_link_directories(${PROJECT_NAME} PRIVATE ${GRPCPP_LIBRARY_DIRS})
    target_link_libraries(${PROJECT_NAME} PRIVATE ${GRPCPP_LIBRARIES})
    target_compile_definitions(${PROJECT_NAME} PRIVATE RUOYI_USE_GRPC_CAPTCHA=1)
endif()

# ── 前端嵌入模式（可选，参考 wepay-cpp 设计）──────────────────
# 默认 OFF，使用 config.json 的 frontend.enabled 外部目录托管
# ON 时把前端 dist 编译进 exe，运行时从内存提供服务（单文件分发）
# 用法：cmake -DRUOYI_EMBED_FRONTEND=ON -DRUOYI_EMBED_FRONTEND_DIR=./web ..
option(RUOYI_EMBED_FRONTEND "把前端 dist 编译进 exe（单文件分发）" OFF)
set(RUOYI_EMBED_FRONTEND_DIR "${CMAKE_CURRENT_SOURCE_DIR}/web"
    CACHE PATH "需嵌入的前端 dist 目录")
if(RUOYI_EMBED_FRONTEND)
    if(NOT EXISTS "${RUOYI_EMBED_FRONTEND_DIR}")
        message(FATAL_ERROR "RUOYI_EMBED_FRONTEND=ON 但 ${RUOYI_EMBED_FRONTEND_DIR} 不存在")
    endif()
    include(${CMAKE_CURRENT_SOURCE_DIR}/cmake/EmbedResources.cmake)
    embed_web_resources("${RUOYI_EMBED_FRONTEND_DIR}"
                        "${CMAKE_BINARY_DIR}/embed_generated")
    target_sources(${PROJECT_NAME} PRIVATE ${EMBED_GENERATED_FILES})
    target_compile_definitions(${PROJECT_NAME} PRIVATE RUOYI_USE_EMBEDDED_FRONTEND=1)
    message(STATUS "[Frontend] 嵌入模式: ON  src=${RUOYI_EMBED_FRONTEND_DIR}"
                   "  files=${EMBED_FILE_COUNT}  bytes=${EMBED_TOTAL_BYTES}")
else()
    message(STATUS "[Frontend] 嵌入模式: OFF（外部 ./web 目录或 nginx 反代）")
endif()

# ── 包含目录 ──────────────────────────────────────────────────
if(WIN32)
    # jwt-cpp 头文件（header-only，从 void-engine 工程复用）
    set(JWT_CPP_INCLUDE "g:/back/recovered/drogon-master/void-engine/third_party/jwt-cpp/include"
        CACHE PATH "jwt-cpp header-only include directory")
    target_include_directories(${PROJECT_NAME} PRIVATE
        $<$<BOOL:${RUOYI_SQLITE3MC_ENABLED}>:${SQLITE3MC_DIR}>
        ${CMAKE_CURRENT_SOURCE_DIR}/src
        ${DROGON_INCLUDE_DIRS}
        ${JWT_CPP_INCLUDE}
        ${VCPKG_INCLUDE_DIR}
        ${POSTGRESQL_INCLUDE_DIR}
        $<$<BOOL:${RUOYI_WITH_IM}>:${TANGSENGDAODAO_INCLUDE_DIR}>
        $<$<BOOL:${RUOYI_DB_MYSQL}>:${MYSQL_INCLUDE_DIR}>
    )
    target_compile_definitions(${PROJECT_NAME} PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX DROGON_STATIC_DEFINE TRANTOR_STATIC_DEFINE JSONCPP_STATIC_DEFINE)
    if(RUOYI_SQLITE3MC_ENABLED)
        target_compile_definitions(${PROJECT_NAME} PRIVATE HAVE_SQLCIPHER=1)
    endif()
else()
    target_include_directories(${PROJECT_NAME} PRIVATE
        ${SQLITE3MC_DIR}                          # 同上，优先级最高
        ${CMAKE_CURRENT_SOURCE_DIR}/src
        ${DROGON_INCLUDE_DIRS}
        ${JSONCPP_INCLUDE_DIRS}
        /usr/local/include
        /usr/include
        /usr/include/postgresql
        $<$<BOOL:${RUOYI_DB_MYSQL}>:${MYSQL_INCLUDE_DIR}>
        $<$<BOOL:${RUOYI_SOCI_ENABLED}>:${CMAKE_CURRENT_SOURCE_DIR}/soci-master/include>
    )
    if(RUOYI_SQLITE3MC_ENABLED)
        target_compile_definitions(${PROJECT_NAME} PRIVATE HAVE_SQLCIPHER=1)
    endif()
endif()

# ── 链接库 ────────────────────────────────────────────────────
if(WIN32)
    # 检查唐僧叨叨 DLL 是否存在
    if(EXISTS "${TANGSENGDAODAO_DLL_PATH}")
        message(STATUS "TangSengDaoDao DLL found: ${TANGSENGDAODAO_DLL_PATH}")
    else()
        message(WARNING "TangSengDaoDao DLL not found at ${TANGSENGDAODAO_DLL_PATH}")
    endif()
    
    target_link_libraries(${PROJECT_NAME} PRIVATE
        ${DROGON_LIB}
        ${TRANTOR_LIB}
        ${CARES_LIB}
        ${PQ_LIB}
        ${HIREDIS_LIB}
        $<$<BOOL:${RUOYI_DB_MYSQL}>:${MARIADB_LIB}>
        $<IF:$<BOOL:${RUOYI_SQLITE3MC_ENABLED}>,sqlite3mc,${SQLITE3_LIB}>
        ${JSONCPP_LIB}
        ${SSL_LIB}
        ${CRYPTO_LIB}
        ${CURL_LIB}
        ${BROTLIENC_LIB}
        ${BROTLIDEC_LIB}
        ${BROTLICOMMON_LIB}
        ${ZLIB_LIB}
        ws2_32 wsock32 crypt32 secur32 bcrypt winhttp
        iphlpapi userenv rpcrt4 shlwapi winpthread psapi dbghelp
    )
    # nginx 静态库（启用时追加；放在 SSL_LIB 之后让 nginx 自带 OpenSSL 优先）
    if(RUOYI_USE_NGINX)
        target_link_libraries(${PROJECT_NAME} PRIVATE
            ${NGINX_LIB}
            ${NGINX_PCRE2}
            # nginx 引用的 Windows API：socket / IOCP / EventLog / 加密
            # 必须出现在 nginx 库之后（GNU ld 单遍解析）
            ws2_32 wsock32 mswsock crypt32 secur32
            ole32 advapi32 user32 gdi32 iphlpapi userenv psapi
        )
        target_include_directories(${PROJECT_NAME} PRIVATE ${NGINX_INC})
        # main.cc 加 nginx 头后模板展开节数过多，PE/COFF 默认上限 32K
        # -Wa,-mbig-obj 启用 bigobj 格式（节数上限 4G+）
        # -Wl,--allow-multiple-definition 兜底防 OpenSSL 双份符号冲突
        target_compile_options(${PROJECT_NAME} PRIVATE -Wa,-mbig-obj)
        target_link_options(${PROJECT_NAME} PRIVATE -Wl,--allow-multiple-definition)
    endif()

    # ── 自动复制运行时 DLL 到 build 目录（让双击直接能跑）──
    # Drogon/Trantor 使用静态库，不再复制 libdrogon.dll/libtrantor.dll。
    # 1) Drogon install 前缀中的第三方 DLL（如存在：jsoncpp/brotli/z）
    set(_drogon_bin "${DROGON_INSTALL_PREFIX}/bin")
    # brotli 已通过 .a 静态链接进 exe，不再复制 DLL；libz.dll 保留兼容旧 nginx OFF 路径
    set(_drogon_dlls
        libjsoncpp.dll libz.dll
    )
    # 2) C++ 运行时（winlibs：与 Drogon ABI 匹配）
    get_filename_component(_cxx_bin "${CMAKE_CXX_COMPILER}" DIRECTORY)
    set(_cxx_dlls libgcc_s_seh-1.dll libstdc++-6.dll libwinpthread-1.dll)
    # 3) C 库（来自 ucrt64 / MSYS_PREFIX）
    set(_msys_bin "${MSYS_PREFIX}/bin")
    # jsoncpp 在 ucrt64/bin（drogon install/bin 没有这个 DLL）
    # brotli 已静态链入，不再复制 DLL
    set(_msys_jsoncpp libjsoncpp.dll)
    if(RUOYI_USE_NGINX)
        # 启用 nginx 时 OpenSSL/zlib 已静态链接进 exe，不复制 DLL
        set(_msys_dlls
            libpq.dll libhiredis.dll libsqlite3-0.dll
            libiconv-2.dll libintl-8.dll
            ${_msys_jsoncpp}
        )
        # 同时把 drogon_dlls 中的 libz.dll 移除（nginx 内嵌 zlib 已统一）
        list(REMOVE_ITEM _drogon_dlls libz.dll)
    else()
        set(_msys_dlls
            libpq.dll libhiredis.dll libsqlite3-0.dll
            libssl-3-x64.dll libcrypto-3-x64.dll libz.dll
            libiconv-2.dll libintl-8.dll
            ${_msys_jsoncpp}
        )
    endif()
    # libcurl 和 brotli DLL（即使 .a 静态链入了 exe，某些间接依赖项仍可能需要运行时 DLL）
    set(_msys_curl_dlls  libcurl-4.dll)
    set(_msys_brotli_dlls libbrotlicommon.dll libbrotlidec.dll libbrotlienc.dll)
    foreach(_dll IN LISTS _drogon_dlls)
        if(EXISTS "${_drogon_bin}/${_dll}")
            list(APPEND _runtime_dlls "${_drogon_bin}/${_dll}")
        endif()
    endforeach()
    foreach(_dll IN LISTS _cxx_dlls)
        if(EXISTS "${_cxx_bin}/${_dll}")
            list(APPEND _runtime_dlls "${_cxx_bin}/${_dll}")
        endif()
    endforeach()
    foreach(_dll IN LISTS _msys_dlls)
        if(EXISTS "${_msys_bin}/${_dll}")
            list(APPEND _runtime_dlls "${_msys_bin}/${_dll}")
        endif()
    endforeach()
    foreach(_dll IN LISTS _msys_curl_dlls)
        if(EXISTS "${_msys_bin}/${_dll}")
            list(APPEND _runtime_dlls "${_msys_bin}/${_dll}")
        endif()
    endforeach()
    foreach(_dll IN LISTS _msys_brotli_dlls)
        if(EXISTS "${_msys_bin}/${_dll}")
            list(APPEND _runtime_dlls "${_msys_bin}/${_dll}")
        endif()
    endforeach()

    # libpq 还会拖几个 GSSAPI/Kerberos/SASL 间接依赖，扫整个 ucrt64\bin 把
    # libpq.dll 自身导入的 DLL 都拷过来（仅常见命名前缀）。
    file(GLOB _msys_extra
        "${_msys_bin}/libgssapi*.dll"
        "${_msys_bin}/libkrb5*.dll"
        "${_msys_bin}/libk5crypto*.dll"
        "${_msys_bin}/libcom_err*.dll"
        "${_msys_bin}/liblber*.dll"
        "${_msys_bin}/libldap*.dll"
        "${_msys_bin}/libsasl2*.dll"
        "${_msys_bin}/libidn2*.dll"
        "${_msys_bin}/libunistring*.dll"
        "${_msys_bin}/libffi*.dll"
        "${_msys_bin}/libtasn1*.dll"
        "${_msys_bin}/libnettle*.dll"
        "${_msys_bin}/libhogweed*.dll"
        "${_msys_bin}/libgmp*.dll"
        "${_msys_bin}/libp11-kit*.dll"
        "${_msys_bin}/libzstd*.dll"
        "${_msys_bin}/libgnutls*.dll"
    )
    list(APPEND _runtime_dlls ${_msys_extra})
    
    # 4) certmanager.dll（ACME 证书管理，可选）
    if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/certmanager.dll")
        list(APPEND _runtime_dlls "${CMAKE_CURRENT_SOURCE_DIR}/certmanager.dll")
    endif()
    # 5) minio-cpp 运行时 DLL（vcpkg 安装 curlpp/inih/nlohmann-json/pugixml 时需要）
    foreach(_minio_dll libcurlpp.dll libinih.dll)
        if(EXISTS "${_msys_bin}/${_minio_dll}")
            list(APPEND _runtime_dlls "${_msys_bin}/${_minio_dll}")
        endif()
    endforeach()
    # 6)  IM 系统 DLL
    if(EXISTS "${TANGSENGDAODAO_DLL_PATH}")
        list(APPEND _runtime_dlls "${TANGSENGDAODAO_DLL_PATH}")
    endif()
    
    list(REMOVE_DUPLICATES _runtime_dlls)

    add_custom_command(TARGET ${PROJECT_NAME} POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
            ${_runtime_dlls}
            "$<TARGET_FILE_DIR:${PROJECT_NAME}>"
        COMMAND_EXPAND_LISTS
        VERBATIM
        COMMENT "复制运行时 DLL 到 $<TARGET_FILE_DIR:${PROJECT_NAME}>"
    )

    # ── nginx 嵌入式配置同步（RUOYI_USE_NGINX=ON 时）────────────────────────
    # 把 nginx/ 目录（conf/ logs/ html/）复制到 exe 同级目录，
    # 避免运行时报 "nginx.conf not found"
    if(RUOYI_USE_NGINX)
        # 复制 nginx/ 目录结构到 build 目录（只复制 conf + logs + html，保持干净）
        add_custom_command(TARGET ${PROJECT_NAME} POST_BUILD
            COMMAND ${CMAKE_COMMAND} -E make_directory "$<TARGET_FILE_DIR:${PROJECT_NAME}>/nginx/conf"
            COMMAND ${CMAKE_COMMAND} -E make_directory "$<TARGET_FILE_DIR:${PROJECT_NAME}>/nginx/logs"
            COMMAND ${CMAKE_COMMAND} -E make_directory "$<TARGET_FILE_DIR:${PROJECT_NAME}>/nginx/temp"
            COMMAND ${CMAKE_COMMAND} -E copy_if_different
                "${CMAKE_CURRENT_SOURCE_DIR}/nginx/conf/nginx.conf"
                "$<TARGET_FILE_DIR:${PROJECT_NAME}>/nginx/conf/nginx.conf"
            COMMAND ${CMAKE_COMMAND} -E copy_if_different
                "${CMAKE_CURRENT_SOURCE_DIR}/nginx/conf/mime.types"
                "$<TARGET_FILE_DIR:${PROJECT_NAME}>/nginx/conf/mime.types"
            COMMENT "同步 nginx/conf 到 build 目录（nginx_embedded 运行时读取）"
        )
    endif()
else()
    target_link_libraries(${PROJECT_NAME} PRIVATE
        ${DROGON_LIB}
        ${TRANTOR_LIB}
        ${PQ_LIB}
        ${HIREDIS_LIB}
        $<$<BOOL:${RUOYI_DB_MYSQL}>:${MARIADB_LIB}>
        $<IF:$<BOOL:${RUOYI_SQLITE3MC_ENABLED}>,sqlite3mc,${SQLITE3_LIB}>
        ${JSONCPP_LIBRARIES}
        ${OPENSSL_LIBRARIES}
        ${CURL_LIB}
        ${ZLIB_LIB}
        ${UUID_LIB}
        ${SOCI_TARGETS}
        cares pthread dl
    )
    foreach(_brotli BROTLIENC_LIB BROTLIDEC_LIB BROTLICOMMON_LIB)
        if(${_brotli})
            target_link_libraries(${PROJECT_NAME} PRIVATE ${${_brotli}})
        endif()
    endforeach()
    if(RUOYI_USE_NGINX)
        target_link_libraries(${PROJECT_NAME} PRIVATE
            ${NGINX_LIB}
            ${NGINX_SSL}
            ${NGINX_CRYPTO}
            ${NGINX_PCRE2}
            pthread dl crypt
        )
        target_include_directories(${PROJECT_NAME} PRIVATE ${NGINX_INC})
        target_link_options(${PROJECT_NAME} PRIVATE -Wl,--allow-multiple-definition)
    endif()
endif()

# ── 守护进程（watchdog）──────────────────────────────────────────
# 零依赖跨平台守护进程，用于监控和自动重启 ruoyi-cpp.exe
add_executable(watchdog watchdog/watchdog.cc)
target_compile_options(watchdog PRIVATE -std=c++17 -O2)
if(MINGW)
    target_compile_options(watchdog PRIVATE -static-libgcc -static-libstdc++)
else()
    target_link_libraries(watchdog PRIVATE pthread)
endif()

# ── SQLite 加密工具（独立可执行文件）────────────────────────────
# encrypt/decrypt/rekey/check/selftest，仅在启用 sqlite3mc 时编译
if(RUOYI_SQLITE3MC_ENABLED)
    add_executable(sqlite_cipher_tool tools/sqlite_cipher_tool.cc)
    target_compile_options(sqlite_cipher_tool PRIVATE -finput-charset=UTF-8 -fexec-charset=UTF-8)
    target_include_directories(sqlite_cipher_tool PRIVATE
        ${SQLITE3MC_DIR}
    )
    target_link_libraries(sqlite_cipher_tool PRIVATE sqlite3mc)
    if(WIN32)
        target_link_libraries(sqlite_cipher_tool PRIVATE bcrypt)
    endif()
endif()

# ── 复制配置文件 ──────────────────────────────────────────────
if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/config.json")
    configure_file(config.json           ${CMAKE_BINARY_DIR}/config.json           COPYONLY)
endif()
if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/drogon_ctl_model.json")
    configure_file(drogon_ctl_model.json ${CMAKE_BINARY_DIR}/drogon_ctl_model.json COPYONLY)
endif()

# ── 安装目标（`cmake --install build-nginx --prefix /usr/local`）────────────────
install(TARGETS ${PROJECT_NAME} watchdog
    RUNTIME DESTINATION "${CMAKE_INSTALL_BINDIR}"
)
if(TARGET sqlite_cipher_tool)
    install(TARGETS sqlite_cipher_tool
        RUNTIME DESTINATION "${CMAKE_INSTALL_BINDIR}"
    )
endif()
# 配置文件：仅安装模板，不安装含密码的 config.json
install(FILES
    "${CMAKE_CURRENT_SOURCE_DIR}/build-nginx/config.template.json"
    DESTINATION "${CMAKE_INSTALL_SYSCONFDIR}/ruoyi-cpp"
    RENAME config.json.example
)
# 示例 Nginx 反代配置
install(FILES "${CMAKE_CURRENT_SOURCE_DIR}/docs/NGINX_PROXY_EXAMPLE.conf"
    DESTINATION "${CMAKE_INSTALL_SYSCONFDIR}/ruoyi-cpp"
    OPTIONAL
)

# ── 单元测试（默认关闭，CI 中 -DRUOYI_BUILD_TESTS=ON 开启）─────────────────
option(RUOYI_BUILD_TESTS "Build unit tests under tests/" OFF)
if (RUOYI_BUILD_TESTS AND EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/tests/CMakeLists.txt")
    enable_testing()
    add_subdirectory(tests)
    message(STATUS "[ruoyi-cpp] Unit tests enabled (run: ctest --output-on-failure)")
endif()
