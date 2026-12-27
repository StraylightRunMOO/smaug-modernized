# ============================================================================
# smaug-modernized - production-grade SMAUG fork
#
#   native : cmake -B build && cmake --build build
#   wasm   : emcmake cmake -B build-wasm && cmake --build build-wasm
#
# Dependency resolution is FetchContent-based. To build fully offline,
# pre-populate with -DFETCHCONTENT_SOURCE_DIR_<NAME>=<path> (see README).
# ============================================================================
cmake_minimum_required(VERSION 3.14)
if(POLICY CMP0169)
    cmake_policy(SET CMP0169 OLD)   # FetchContent_Populate pattern
endif()

project(smaug_modernized VERSION 2.0.0 LANGUAGES C)

include(FetchContent)
include(GNUInstallDirs)

# ---------------------------------------------------------------------------
# Options
# ---------------------------------------------------------------------------
option(SMAUG_DUAF_LZ4        "LZ4-compress DUAF sections"            ON)
option(SMAUG_LUA             "Embedded Lua scripting (SCRP)"         ON)
option(SMAUG_PIGEON          "Embed Pigeon 0.5 VM (FetchContent)"    ON)
option(SMAUG_PERSIST         "SQLite world checkpoint (native only)" ON)
set(SMAUG_PIGEON_SOURCE "" CACHE PATH "Override Pigeon 0.5 source checkout")
set(SMAUG_SWIZZ_SOURCE "" CACHE PATH "Override swizz.h directory")
if(SMAUG_PIGEON_SOURCE)
    set(SMAUG_PIGEON ON)
endif()
option(SMAUG_BUILD_TESTS     "Build unit + smoke tests"              ON)
option(SMAUG_BUILD_BENCH     "Build benchmarks"                      ON)
option(SMAUG_BUILD_TOOLS     "Build tools (are2duaf, are2persist)"   ON)
option(SMAUG_SUSPENDERS_IOURING "Use io_uring backend when present"  ON)
set(SMAUG_SANITIZE "off" CACHE STRING
    "Sanitizers for smaug targets: off, address, undefined, address,undefined")
set(SMAUG_WASM_PRELOAD "" CACHE PATH
    "World snapshot directory to --preload-file into smaug_wasm")

# ---------------------------------------------------------------------------
# Language / global flags
# ---------------------------------------------------------------------------
set(CMAKE_C_STANDARD 11)          # suspenders.h hard-requires C11
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_C_EXTENSIONS OFF)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE RelWithDebInfo CACHE STRING "" FORCE)
endif()

function(smaug_strict target)
    if(CMAKE_C_COMPILER_ID MATCHES "GNU|Clang")
        target_compile_options(${target} PRIVATE -Wall -Wextra -pedantic -Werror)
    endif()
    if(NOT SMAUG_SANITIZE STREQUAL "off")
        target_compile_options(${target} PRIVATE
            -fsanitize=${SMAUG_SANITIZE} -fno-omit-frame-pointer -g)
        target_link_options(${target} PRIVATE -fsanitize=${SMAUG_SANITIZE})
    endif()
endfunction()

if(EMSCRIPTEN)
    add_compile_options(-pthread)
    add_link_options(-pthread)
endif()

find_package(Threads REQUIRED)

# zlib: MCCP2 deflate. Emscripten provides it as a port.
if(EMSCRIPTEN)
    add_library(zlib_port INTERFACE)
    target_link_options(zlib_port INTERFACE -sUSE_ZLIB=1)
    target_compile_options(zlib_port INTERFACE -sUSE_ZLIB=1)
    add_library(ZLIB::ZLIB ALIAS zlib_port)
else()
    find_package(ZLIB REQUIRED)
endif()

# ---------------------------------------------------------------------------
# Dependencies (populate-only; we define clean targets ourselves because
# upstream CMake files build tools/tests or, in memento's case, mis-resolve
# their include dir when used as a subproject)
# ---------------------------------------------------------------------------
include(cmake/Dependencies.cmake)
smaug_dependencies()

# --- memento (header-only; single IMPLEMENTATION TU in sm_alloc.c) --------
add_library(dep_memento INTERFACE)
target_include_directories(dep_memento SYSTEM INTERFACE ${memento_SOURCE_DIR}/include)

# --- suspenders (header-only M:N scheduler) --------------------------------
add_library(dep_suspenders INTERFACE)
target_include_directories(dep_suspenders SYSTEM INTERFACE ${suspenders_SOURCE_DIR}/include)
target_link_libraries(dep_suspenders INTERFACE Threads::Threads)
if(UNIX AND NOT APPLE AND NOT EMSCRIPTEN AND SMAUG_SUSPENDERS_IOURING)
    find_library(URING_LIBRARY uring)
    find_path(URING_INCLUDE_DIR liburing.h)
    if(URING_LIBRARY AND URING_INCLUDE_DIR)
        target_link_libraries(dep_suspenders INTERFACE ${URING_LIBRARY})
        target_include_directories(dep_suspenders SYSTEM INTERFACE ${URING_INCLUDE_DIR})
        message(STATUS "suspenders: io_uring backend (${URING_LIBRARY})")
    else()
        target_compile_definitions(dep_suspenders INTERFACE SUSPENDERS_FORCE_POLL)
        message(STATUS "suspenders: poll backend (liburing not found)")
    endif()
else()
    target_compile_definitions(dep_suspenders INTERFACE SUSPENDERS_FORCE_POLL)
endif()

# --- telnetty (header-only telnet) ------------------------------------------
add_library(dep_telnetty INTERFACE)
target_include_directories(dep_telnetty SYSTEM INTERFACE ${telnetty_SOURCE_DIR}/include)
target_link_libraries(dep_telnetty INTERFACE ZLIB::ZLIB)
target_compile_definitions(dep_telnetty INTERFACE TELNETTY_HAVE_ZLIB)

# --- libdiku (header-only parser; impl TU is src/modern/sm_diku_impl.c) -----
add_library(dep_diku INTERFACE)
target_include_directories(dep_diku SYSTEM INTERFACE
    ${libdiku_SOURCE_DIR}/include
    ${libspatial_SOURCE_DIR}/include)
target_link_libraries(dep_diku INTERFACE dep_memento m)

# --- Lua 5.4 (static, restricted) -------------------------------------------
if(SMAUG_LUA)
    FetchContent_Declare(lua
        GIT_REPOSITORY https://github.com/lua/lua.git
        GIT_TAG v5.4.7
        GIT_SHALLOW TRUE)
    FetchContent_GetProperties(lua)
    if(NOT lua_POPULATED)
        message(STATUS "Fetching lua (v5.4.7)")
        FetchContent_Populate(lua)
    endif()
    # github lua/lua keeps sources at the root; release tarballs use src/
    if(EXISTS ${lua_SOURCE_DIR}/src/lapi.c)
        set(LUA_SRC_DIR ${lua_SOURCE_DIR}/src)
    else()
        set(LUA_SRC_DIR ${lua_SOURCE_DIR})
    endif()
    file(GLOB LUA_SOURCES ${LUA_SRC_DIR}/*.c)
    list(REMOVE_ITEM LUA_SOURCES ${LUA_SRC_DIR}/lua.c
                                 ${LUA_SRC_DIR}/luac.c
                                 ${LUA_SRC_DIR}/onelua.c)
    add_library(lua STATIC ${LUA_SOURCES})
    target_include_directories(lua SYSTEM PUBLIC ${LUA_SRC_DIR})
    if(UNIX AND NOT EMSCRIPTEN)
        target_compile_definitions(lua PRIVATE LUA_USE_POSIX LUA_USE_DLOPEN)
        target_link_libraries(lua PUBLIC m ${CMAKE_DL_LIBS})
    else()
        target_link_libraries(lua PUBLIC m)
    endif()
    set_target_properties(lua PROPERTIES POSITION_INDEPENDENT_CODE ON)
endif()

# --- LZ4 (static, only the pieces DUAF needs) --------------------------------
if(SMAUG_DUAF_LZ4)
    FetchContent_Declare(lz4
        URL https://github.com/lz4/lz4/releases/download/v1.10.0/lz4-1.10.0.tar.gz)
    FetchContent_GetProperties(lz4)
    if(NOT lz4_POPULATED)
        message(STATUS "Fetching lz4 (v1.10.0)")
        FetchContent_Populate(lz4)
    endif()
    add_library(lz4 STATIC
        ${lz4_SOURCE_DIR}/lib/lz4.c
        ${lz4_SOURCE_DIR}/lib/lz4hc.c
        ${lz4_SOURCE_DIR}/lib/lz4frame.c
        ${lz4_SOURCE_DIR}/lib/xxhash.c)
    target_include_directories(lz4 SYSTEM PUBLIC ${lz4_SOURCE_DIR}/lib)
    set_target_properties(lz4 PROPERTIES POSITION_INDEPENDENT_CODE ON)
endif()

# --- SQLite amalgamation (native checkpoints only; no wasm filesystem/WAL) --
if(SMAUG_PERSIST AND EMSCRIPTEN)
    message(STATUS "SMAUG_PERSIST disabled (wasm has no native SQLite/WAL)")
    set(SMAUG_PERSIST OFF)
endif()
if(SMAUG_PERSIST)
    FetchContent_Declare(sqlite
        URL https://www.sqlite.org/2025/sqlite-amalgamation-3510100.zip
        URL_HASH SHA3_256=856b52ffe7383d779bb86a0ed1ddc19c41b0e5751fa14ce6312f27534e629b64
        DOWNLOAD_EXTRACT_TIMESTAMP TRUE)
    FetchContent_GetProperties(sqlite)
    if(NOT sqlite_POPULATED)
        message(STATUS "Fetching sqlite (amalgamation 3.51.1)")
        FetchContent_Populate(sqlite)
    endif()
    if(EXISTS ${sqlite_SOURCE_DIR}/sqlite3.c)
        set(SQLITE_SRC_DIR ${sqlite_SOURCE_DIR})
    else()
        set(SQLITE_SRC_DIR ${sqlite_SOURCE_DIR}/sqlite-amalgamation-3510100)
    endif()
    add_library(sqlite3 STATIC ${SQLITE_SRC_DIR}/sqlite3.c)
    target_include_directories(sqlite3 SYSTEM PUBLIC ${SQLITE_SRC_DIR})
    target_compile_definitions(sqlite3 PRIVATE
        SQLITE_THREADSAFE=1
        SQLITE_OMIT_LOAD_EXTENSION
        SQLITE_OMIT_DEPRECATED
        SQLITE_OMIT_SHARED_CACHE
        SQLITE_DQS=0
        SQLITE_DEFAULT_MEMSTATUS=0)
    target_link_libraries(sqlite3 PUBLIC Threads::Threads m)
    if(CMAKE_C_COMPILER_ID MATCHES "GNU|Clang")
        target_compile_options(sqlite3 PRIVATE -w)
        if(NOT SMAUG_SANITIZE STREQUAL "off")
            target_compile_options(sqlite3 PRIVATE
                -fsanitize=${SMAUG_SANITIZE} -fno-omit-frame-pointer -g)
            target_link_options(sqlite3 PRIVATE -fsanitize=${SMAUG_SANITIZE})
        endif()
    endif()
    set_target_properties(sqlite3 PROPERTIES POSITION_INDEPENDENT_CODE ON)
endif()

# --- greatest.h (test framework, single header) -------------------------------
if(SMAUG_BUILD_TESTS)
    set(SMAUG_GREATEST_INCLUDE_DIR "${CMAKE_BINARY_DIR}/_deps/greatest" CACHE PATH "Offline directory containing greatest.h")
    set(GREATEST_DIR ${SMAUG_GREATEST_INCLUDE_DIR})
    file(MAKE_DIRECTORY ${GREATEST_DIR})
    if(NOT EXISTS ${GREATEST_DIR}/greatest.h)
        file(DOWNLOAD
            https://raw.githubusercontent.com/silentbicycle/greatest/master/greatest.h
            ${GREATEST_DIR}/greatest.h
            STATUS greatest_dl)
        list(GET greatest_dl 0 greatest_rc)
        if(NOT greatest_rc EQUAL 0)
            message(FATAL_ERROR "greatest.h download failed: ${greatest_dl}")
        endif()
    endif()
endif()

# ---------------------------------------------------------------------------
# Modern core library
# ---------------------------------------------------------------------------
set(SM_CORE_SOURCES
    src/modern/sm_alloc.c
    src/modern/sm_duaf.c
    src/modern/sm_net.c
    src/modern/sm_loop.c
    src/modern/sm_connection.c
    src/modern/sm_game.c
    src/modern/sm_command.c
    src/modern/sm_object.c
    src/modern/sm_object_legacy.c
    src/modern/sm_instance.c
    src/modern/sm_import.c
    src/modern/sm_diku_impl.c)
if(SMAUG_LUA)
    list(APPEND SM_CORE_SOURCES src/modern/sm_lua.c)
endif()
if(SMAUG_PERSIST)
    list(APPEND SM_CORE_SOURCES src/modern/sm_persist.c)
endif()

if(EMSCRIPTEN)
    list(REMOVE_ITEM SM_CORE_SOURCES src/modern/sm_loop.c)
    list(APPEND SM_CORE_SOURCES src/modern/sm_loop_wasm.c)
endif()
# Bundle Pigeon packages without C's long string-literal limit.
set(SM_PIGEON_DIR "${CMAKE_CURRENT_SOURCE_DIR}/examples/pigeon")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS
    "${SM_PIGEON_DIR}/packages.lst")
file(STRINGS "${SM_PIGEON_DIR}/packages.lst" SM_PIGEON_PKG_LINES)
set(SM_GAME_PACKAGE_ARRAYS "")
set(SM_GAME_PACKAGE_ENTRIES "")
set(SM_GAME_CONCAT_BYTES "")
set(SM_GAME_PKG_INDEX 0)
foreach(SM_PIGEON_LINE ${SM_PIGEON_PKG_LINES})
    if(SM_PIGEON_LINE MATCHES "^[A-Za-z][A-Za-z0-9_]*[ \t]+[A-Za-z0-9_.]+[ \t]+[A-Za-z0-9_]+")
        string(REGEX REPLACE
            "^([A-Za-z][A-Za-z0-9_]*)[ \t]+([A-Za-z0-9_.]+)[ \t]+([A-Za-z0-9_]+).*$"
            "\\1;\\2;\\3" SM_PIGEON_FIELDS "${SM_PIGEON_LINE}")
        list(GET SM_PIGEON_FIELDS 0 SM_PIGEON_TARGET)
        list(GET SM_PIGEON_FIELDS 1 SM_PIGEON_FILE)
        list(GET SM_PIGEON_FIELDS 2 SM_PIGEON_CLASS)
        set(SM_PIGEON_PATH "${SM_PIGEON_DIR}/${SM_PIGEON_FILE}")
        if(NOT EXISTS "${SM_PIGEON_PATH}")
            message(FATAL_ERROR "Pigeon package missing: ${SM_PIGEON_PATH}")
        endif()
        set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS
            "${SM_PIGEON_PATH}")
        file(READ "${SM_PIGEON_PATH}" SM_PKG_HEX HEX)
        string(REGEX REPLACE "(..)" "0x\\1," SM_PKG_BYTES "${SM_PKG_HEX}")
        string(APPEND SM_GAME_PACKAGE_ARRAYS
            "static const unsigned char sm_pkg_${SM_GAME_PKG_INDEX}[] = {${SM_PKG_BYTES}0};\n")
        string(REGEX REPLACE "\\.pg$" "" SM_PIGEON_STEM "${SM_PIGEON_FILE}")
        string(APPEND SM_GAME_PACKAGE_ENTRIES
            "    {\"${SM_PIGEON_TARGET}\", \"game/${SM_PIGEON_STEM}\", \"${SM_PIGEON_CLASS}\", (const char *)sm_pkg_${SM_GAME_PKG_INDEX}},\n")
        string(APPEND SM_GAME_CONCAT_BYTES "${SM_PKG_BYTES}")
        math(EXPR SM_GAME_PKG_INDEX "${SM_GAME_PKG_INDEX} + 1")
    endif()
endforeach()
if(SM_GAME_PKG_INDEX EQUAL 0)
    message(FATAL_ERROR "examples/pigeon/packages.lst has no package entries")
endif()
file(MAKE_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/generated")
file(WRITE "${CMAKE_CURRENT_BINARY_DIR}/generated/sm_game_core_source.h"
    "static const unsigned char sm_game_source[] = {${SM_GAME_CONCAT_BYTES}0};\n"
    "${SM_GAME_PACKAGE_ARRAYS}"
    "static const sm_game_package sm_game_package_table[] = {\n${SM_GAME_PACKAGE_ENTRIES}};\n")
add_library(sm_core STATIC ${SM_CORE_SOURCES})
if(EMSCRIPTEN)
    target_compile_options(sm_core PUBLIC -pthread)
    target_link_options(sm_core PUBLIC -pthread -sPTHREAD_POOL_SIZE=2)
endif()
target_include_directories(sm_core PRIVATE ${CMAKE_CURRENT_BINARY_DIR}/generated)
target_include_directories(sm_core PUBLIC
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/src/modern>
    $<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}/smaug>)
target_link_libraries(sm_core
    PUBLIC  dep_memento dep_diku dep_telnetty dep_suspenders ZLIB::ZLIB
    PRIVATE m)
if(SMAUG_LUA)
    target_link_libraries(sm_core PUBLIC lua)
    target_compile_definitions(sm_core PUBLIC SMAUG_LUA=1)
endif()
if(SMAUG_DUAF_LZ4)
    target_link_libraries(sm_core PRIVATE lz4)
    target_compile_definitions(sm_core PRIVATE SMAUG_DUAF_LZ4=1)
endif()
if(SMAUG_PERSIST)
    target_link_libraries(sm_core PRIVATE sqlite3)
    target_compile_definitions(sm_core PUBLIC SMAUG_PERSIST=1)
endif()
include(cmake/Pigeon.cmake)
smaug_strict(sm_core)
set_target_properties(sm_core PROPERTIES POSITION_INDEPENDENT_CODE ON)

# sm_diku_impl.c compiles vendored implementation code: relax -Werror for
# that one TU's *code generation* (headers are already SYSTEM-shielded).
# (The pragma shield in the file handles GCC; keep flags uniform here.)

# ---------------------------------------------------------------------------
# smaug_legacy: the 1990s SMAUG command/game layer as a bridge library.
# Compiled with relaxed flags (no -Werror, gnu99) - do NOT add smaug_strict.
# RUNDIR points at the upstream data tree (commands.dat, socials, skills,
# classes, races, areas) fetched below.
# ---------------------------------------------------------------------------
option(SMAUG_LEGACY_BRIDGE "Build the legacy SMAUG command/game bridge" ON)

if(SMAUG_LEGACY_BRIDGE AND NOT EMSCRIPTEN)
    smaug_fetch(smaug_data https://github.com/smaugmuds/_smaug_.git
        a13b913cec1e7c8c5732f20b799cb609ebad67f6)
    smaug_patch("${smaug_data_SOURCE_DIR}" smaug-data-skills-slot17.patch)
    set(SMAUG_RUNDIR "${smaug_data_SOURCE_DIR}/db/")
    message(STATUS "smaug_legacy: RUNDIR=${SMAUG_RUNDIR}")

    # Everything upstream's src/Makefile.am builds (default features),
    # minus: the modern entry point, the legacy server loop/nanny (replaced
    # by src/modern/sm_bridge.c), and subsystems that conflict with or are
    # obsoleted by the modern core. colorize.c is the pre-ENABLE_COLOR
    # module; dragonflight.c/set_wild.c/mccp.c/protocol.c are not compiled
    # upstream either.
    set(LEGACY_EXCLUDE
        main.c          # modern server entry (built separately)
        smaug.c         # legacy game loop + nanny + sockets (bridge replaces)
        win32srv.c      # Windows service
        mongoose.c      # bundled web server
        httpd.c         # web server glue
        ident.c         # RFC1413 ident daemon client
        resolv.c        # fork-based DNS resolver
        dns.c           # DNS lookup cache (ENABLE_DNS_RESOLV off)
        hotboot.c       # hotboot via exec (incompatible with coroutine loop)
        mccp.c          # legacy MCCP (modern telnetty adapter owns MCCP2)
        protocol.c      # legacy MSDP/GMCP (modern adapter owns negotiation)
        colorize.c      # pre-ENABLE_COLOR module (color.c is used instead)
        dragonflight.c  # not built upstream
        set_wild.c      # not built upstream
        overland.c      # OVERLANDCODE off (upstream default no)
    )
    file(GLOB LEGACY_ALL CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/src/*.c")
    set(SM_LEGACY_SOURCES "")
    foreach(f ${LEGACY_ALL})
        get_filename_component(fname ${f} NAME)
        if(NOT fname IN_LIST LEGACY_EXCLUDE)
            list(APPEND SM_LEGACY_SOURCES ${f})
        endif()
    endforeach()

    add_library(smaug_legacy STATIC ${SM_LEGACY_SOURCES})
    target_include_directories(smaug_legacy PUBLIC
        ${CMAKE_CURRENT_SOURCE_DIR}/src
        ${CMAKE_CURRENT_SOURCE_DIR}/src/legacy_config)
    target_compile_definitions(smaug_legacy PUBLIC
        SMAUG_MODERN_BRIDGE=1
        RUNDIR="${SMAUG_RUNDIR}")
    set_target_properties(smaug_legacy PROPERTIES
        C_STANDARD 99 C_STANDARD_REQUIRED ON C_EXTENSIONS ON)
    if(CMAKE_C_COMPILER_ID MATCHES "GNU|Clang")
        target_compile_options(smaug_legacy PRIVATE -w -fcommon
            -Wno-implicit-function-declaration
            -Wno-implicit-int
            -Wno-int-conversion
            -Wno-incompatible-pointer-types)
    endif()
endif()

if(SMAUG_LEGACY_BRIDGE AND NOT EMSCRIPTEN)
    add_library(sm_game_legacy STATIC src/modern/sm_game_legacy.c)
    target_link_libraries(sm_game_legacy PUBLIC sm_core smaug_legacy)
    target_include_directories(sm_game_legacy PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
    smaug_strict(sm_game_legacy)
endif()

# ---------------------------------------------------------------------------
# smaug server
# ---------------------------------------------------------------------------
add_executable(smaug src/main.c)
target_link_libraries(smaug PRIVATE sm_core)
if(SMAUG_LEGACY_BRIDGE AND NOT EMSCRIPTEN)
    target_link_libraries(smaug PRIVATE sm_game_legacy)
    target_compile_definitions(smaug PRIVATE SMAUG_LEGACY_BRIDGE=1)
    target_include_directories(smaug PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
endif()
smaug_strict(smaug)

# ---------------------------------------------------------------------------
# Emscripten browser build
# ---------------------------------------------------------------------------
if(EMSCRIPTEN)
    add_executable(smaug_wasm src/wasm/sm_wasm.c)
    set_target_properties(smaug_wasm PROPERTIES SUFFIX ".html")
    target_link_libraries(smaug_wasm PRIVATE sm_core)
    smaug_strict(smaug_wasm)
    target_link_options(smaug_wasm PRIVATE
        -sPROXY_TO_PTHREAD
        -sALLOW_MEMORY_GROWTH=1
        -sEXPORTED_RUNTIME_METHODS=ccall,cwrap,FS
        -sEXPORTED_FUNCTIONS=_main,_sm_wasm_input_line,_sm_wasm_poll_output,_sm_wasm_boot,_sm_wasm_shutdown
        --shell-file ${CMAKE_CURRENT_SOURCE_DIR}/examples/web/shell.html)
    if(SMAUG_WASM_PRELOAD)
        target_link_options(smaug_wasm PRIVATE
            --preload-file ${SMAUG_WASM_PRELOAD}@/world)
    endif()
endif()

# ---------------------------------------------------------------------------
# Tools
# ---------------------------------------------------------------------------
if(SMAUG_BUILD_TOOLS AND NOT EMSCRIPTEN)
    add_executable(are2duaf tools/are2duaf.c)
    target_link_libraries(are2duaf PRIVATE sm_core)
    smaug_strict(are2duaf)
    if(SMAUG_PERSIST)
        add_executable(are2persist tools/are2persist.c)
        target_link_libraries(are2persist PRIVATE sm_core)
        smaug_strict(are2persist)
    endif()
endif()

# ---------------------------------------------------------------------------
# Tests
# ---------------------------------------------------------------------------
if(SMAUG_BUILD_TESTS AND NOT EMSCRIPTEN)
    enable_testing()

    function(smaug_test name src)
        add_executable(${name} ${src})
        target_link_libraries(${name} PRIVATE sm_core)
        target_include_directories(${name} PRIVATE ${GREATEST_DIR})
        smaug_strict(${name})
        add_test(NAME ${name} COMMAND ${name})
    endfunction()

    # greatest unit suites
    smaug_test(test_loop tests/test_loop.c)
    if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
        target_compile_definitions(test_loop PRIVATE SMAUG_TEST_WRAP_MALLOC=1)
        target_link_options(test_loop PRIVATE -Wl,--wrap=malloc)
    endif()
    smaug_test(test_game tests/test_game.c)
    smaug_test(test_connection tests/test_connection.c)
    smaug_test(test_command tests/test_command.c)
    if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
        target_compile_definitions(test_command PRIVATE SM_COMMAND_FAULTS=1)
        target_link_options(test_command PRIVATE -Wl,--wrap=malloc -Wl,--wrap=calloc)
    endif()
    smaug_test(test_object tests/test_object.c)
    if(SMAUG_PERSIST)
        smaug_test(test_persist tests/test_persist.c)
    endif()
    if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
        target_compile_definitions(test_object PRIVATE SMAUG_TEST_WRAP_ALLOC=1)
        target_link_options(test_object PRIVATE -Wl,--wrap=malloc -Wl,--wrap=calloc -Wl,--wrap=realloc)
    endif()
    smaug_test(test_alloc    tests/test_alloc.c)
    smaug_test(test_duaf     tests/test_duaf.c)
    smaug_test(test_import   tests/test_import.c)
    target_compile_definitions(test_import PRIVATE
        "SMAUG_TEST_MINI_ARE=\"${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/mini.are\"")
    smaug_test(test_net      tests/test_net.c)
    smaug_test(test_instance tests/test_instance.c)

    # integration smoke for the coroutine loop. Skipped under ASan:
    # suspenders switches coroutine stacks without fiber hooks, which
    # ASan false-positives on - run with SMAUG_SANITIZE=undefined instead.
    if(SMAUG_SANITIZE MATCHES "address")
        message(STATUS "loop_smoke skipped (ASan incompatible with suspenders fibers)")
    else()
        smaug_test(loop_races tests/loop_races.c)
        set_tests_properties(loop_races PROPERTIES TIMEOUT 20)
        add_executable(loop_smoke tests/loop_smoke.c)
        target_link_libraries(loop_smoke PRIVATE sm_core)
        smaug_strict(loop_smoke)
        add_test(NAME loop_smoke COMMAND loop_smoke)
        set_tests_properties(loop_smoke PROPERTIES TIMEOUT 15)
    endif()

    # end-to-end legacy bridge smoke (boots the full legacy world; slow).
    if(SMAUG_LEGACY_BRIDGE AND NOT SMAUG_SANITIZE MATCHES "address")
        add_executable(legacy_smoke tests/legacy_smoke.c)
        target_link_libraries(legacy_smoke PRIVATE sm_core smaug_legacy)
        target_include_directories(legacy_smoke PRIVATE
            ${CMAKE_CURRENT_SOURCE_DIR}/src)
        smaug_strict(legacy_smoke)
        add_test(NAME legacy_smoke COMMAND legacy_smoke)
        set_tests_properties(legacy_smoke PROPERTIES TIMEOUT 300)
        if(SMAUG_PIGEON)
            add_library(legacy_game_fixture OBJECT tests/legacy_game_fixture.c)
            target_link_libraries(legacy_game_fixture PRIVATE smaug_legacy)
            if(CMAKE_C_COMPILER_ID MATCHES "GNU|Clang")
                target_compile_options(legacy_game_fixture PRIVATE -fcommon)
            endif()
            set_target_properties(legacy_game_fixture PROPERTIES C_STANDARD 99 C_EXTENSIONS ON)
            add_executable(legacy_game_smoke tests/legacy_game_smoke.c $<TARGET_OBJECTS:legacy_game_fixture>)
            target_link_libraries(legacy_game_smoke PRIVATE sm_game_legacy)
            smaug_strict(legacy_game_smoke)
            add_test(NAME legacy_game_smoke COMMAND legacy_game_smoke)
            set_tests_properties(legacy_game_smoke PROPERTIES TIMEOUT 300)
            # boot_db writes shared runtime tables; these must not overlap.
            set_tests_properties(legacy_smoke legacy_game_smoke PROPERTIES RESOURCE_LOCK legacy_world)
        endif()
    endif()
endif()

# ---------------------------------------------------------------------------
# Benchmarks
# ---------------------------------------------------------------------------
if(SMAUG_BUILD_BENCH AND NOT EMSCRIPTEN)
    if(SMAUG_SANITIZE MATCHES "address")
        message(STATUS "sm_bench skipped (ASan incompatible with suspenders fibers)")
    else()
        add_executable(sm_bench bench/sm_bench.c)
        target_link_libraries(sm_bench PRIVATE sm_core)
        smaug_strict(sm_bench)
    endif()
endif()

# ---------------------------------------------------------------------------
# Install + pkg-config
# ---------------------------------------------------------------------------
include(CMakePackageConfigHelpers)

install(TARGETS sm_core smaug
    ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}
    RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
if(TARGET are2duaf)
    install(TARGETS are2duaf RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
endif()
if(TARGET are2persist)
    install(TARGETS are2persist RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
endif()
install(FILES
    src/modern/sm_alloc.h
    src/modern/sm_duaf.h
    src/modern/sm_net.h
    src/modern/sm_loop.h
    src/modern/sm_lua.h
    src/modern/sm_pigeon.h
    src/modern/sm_connection.h
    src/modern/sm_game.h
    src/modern/sm_command.h
    src/modern/sm_object.h
    src/modern/sm_object_legacy.h
    src/modern/sm_persist.h
    src/modern/sm_import.h
    src/modern/sm_instance.h
    src/modern/sm_legacy_glue.h
    DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}/smaug)
install(DIRECTORY examples/world/
    DESTINATION ${CMAKE_INSTALL_DATADIR}/smaug/world)

configure_file(cmake/smaug.pc.in ${CMAKE_BINARY_DIR}/smaug.pc @ONLY)
install(FILES ${CMAKE_BINARY_DIR}/smaug.pc
    DESTINATION ${CMAKE_INSTALL_LIBDIR}/pkgconfig)

# Public headers include dependency types; installed consumers need those headers.
install(FILES ${memento_SOURCE_DIR}/include/memento.h DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}/smaug)
install(DIRECTORY ${libdiku_SOURCE_DIR}/include/ ${libspatial_SOURCE_DIR}/include/
    DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}/smaug FILES_MATCHING PATTERN "*.h")
set(SMAUG_PC_PRIVATE "")
set(SMAUG_PC_CFLAGS "")
if(TARGET sm_pigeon_vm)
    string(APPEND SMAUG_PC_PRIVATE " -lsm_pigeon_vm")
    string(APPEND SMAUG_PC_CFLAGS " -DSMAUG_PIGEON=1")
endif()
if(NOT EMSCRIPTEN AND SMAUG_SUSPENDERS_IOURING AND URING_LIBRARY AND URING_INCLUDE_DIR)
    string(APPEND SMAUG_PC_PRIVATE " ${URING_LIBRARY}")
endif()
if(TARGET lua)
    string(APPEND SMAUG_PC_CFLAGS " -DSMAUG_LUA=1")
    install(TARGETS lua ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR})
    string(APPEND SMAUG_PC_PRIVATE " -llua -ldl")
endif()
if(TARGET lz4)
    install(TARGETS lz4 ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR})
    string(APPEND SMAUG_PC_PRIVATE " -llz4")
endif()
if(TARGET sqlite3)
    install(TARGETS sqlite3 ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR})
    string(APPEND SMAUG_PC_PRIVATE " -lsqlite3")
    string(APPEND SMAUG_PC_CFLAGS " -DSMAUG_PERSIST=1")
endif()
configure_file(cmake/smaug.pc.in ${CMAKE_BINARY_DIR}/smaug.pc @ONLY)

install(DIRECTORY examples/pigeon/
        DESTINATION ${CMAKE_INSTALL_DATADIR}/smaug/pigeon
        FILES_MATCHING PATTERN "*.pg" PATTERN "*.lst")
