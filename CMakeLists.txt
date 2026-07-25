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
option(SMAUG_BUILD_TESTS     "Build unit + smoke tests"              ON)
option(SMAUG_BUILD_BENCH     "Build benchmarks"                      ON)
option(SMAUG_BUILD_TOOLS     "Build tools (are2duaf)"                ON)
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
function(smaug_fetch name repo tag)
    FetchContent_Declare(${name} GIT_REPOSITORY ${repo} GIT_TAG ${tag}
                         GIT_SHALLOW TRUE)
    FetchContent_GetProperties(${name})
    if(NOT ${name}_POPULATED)
        message(STATUS "Fetching ${name} (${tag})")
        FetchContent_Populate(${name})
    endif()
    # Populate/GetProperties results are function-scoped; publish them
    set(${name}_SOURCE_DIR "${${name}_SOURCE_DIR}" PARENT_SCOPE)
endfunction()

# Fetch + optionally patch (upstream fixes tracked in docs/INTEGRATION.md)
find_program(PATCH_EXECUTABLE patch)
function(smaug_fetch_patched name repo tag patchfile)
    FetchContent_Declare(${name} GIT_REPOSITORY ${repo} GIT_TAG ${tag}
                         GIT_SHALLOW TRUE)
    FetchContent_GetProperties(${name})
    if(NOT ${name}_POPULATED)
        message(STATUS "Fetching ${name} (${tag})")
        FetchContent_Populate(${name})
        if(patchfile AND PATCH_EXECUTABLE)
            execute_process(
                COMMAND ${PATCH_EXECUTABLE} -p1 --forward -i ${patchfile}
                WORKING_DIRECTORY ${${name}_SOURCE_DIR}
                RESULT_VARIABLE patch_rc
                OUTPUT_QUIET ERROR_QUIET)
            if(patch_rc EQUAL 0)
                message(STATUS "Applied ${patchfile}")
            else()
                message(STATUS "${patchfile} skipped (applied or drifted)")
            endif()
        endif()
    endif()
    # Populate/GetProperties results are function-scoped; publish them
    set(${name}_SOURCE_DIR "${${name}_SOURCE_DIR}" PARENT_SCOPE)
endfunction()

smaug_fetch_patched(telnetty
    https://github.com/StraylightRunMOO/telnetty.h.git master
    ${CMAKE_CURRENT_SOURCE_DIR}/cmake/patches/telnetty-sb-option.patch)
smaug_fetch_patched(libdiku
    https://github.com/StraylightRunMOO/libdiku.git master
    ${CMAKE_CURRENT_SOURCE_DIR}/cmake/patches/libdiku-rawline-leak.patch)
smaug_fetch(memento    https://github.com/StraylightRunMOO/memento.git      master)
smaug_fetch(suspenders https://github.com/StraylightRunMOO/suspenders.h.git master)
smaug_fetch(libspatial https://github.com/kevinfling/libspatial.git         master)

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

# --- greatest.h (test framework, single header) -------------------------------
if(SMAUG_BUILD_TESTS)
    set(GREATEST_DIR ${CMAKE_BINARY_DIR}/_deps/greatest)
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
    src/modern/sm_instance.c
    src/modern/sm_diku_impl.c)
if(SMAUG_LUA)
    list(APPEND SM_CORE_SOURCES src/modern/sm_lua.c)
endif()

add_library(sm_core STATIC ${SM_CORE_SOURCES})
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
smaug_strict(sm_core)
set_target_properties(sm_core PROPERTIES POSITION_INDEPENDENT_CODE ON)

# sm_diku_impl.c compiles vendored implementation code: relax -Werror for
# that one TU's *code generation* (headers are already SYSTEM-shielded).
# (The pragma shield in the file handles GCC; keep flags uniform here.)

# ---------------------------------------------------------------------------
# smaug server
# ---------------------------------------------------------------------------
add_executable(smaug src/main.c)
target_link_libraries(smaug PRIVATE sm_core)
smaug_strict(smaug)

# ---------------------------------------------------------------------------
# Emscripten browser build
# ---------------------------------------------------------------------------
if(EMSCRIPTEN)
    add_executable(smaug_wasm src/wasm/sm_wasm.c)
    target_link_libraries(smaug_wasm PRIVATE sm_core)
    smaug_strict(smaug_wasm)
    target_link_options(smaug_wasm PRIVATE
        -sPROXY_TO_PTHREAD
        -sALLOW_MEMORY_GROWTH=1
        -sEXPORTED_RUNTIME_METHODS=ccall,cwrap,FS
        -sEXPORTED_FUNCTIONS=_main,_sm_wasm_input_line,_sm_wasm_poll_output,_sm_wasm_boot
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
    smaug_test(test_alloc    tests/test_alloc.c)
    smaug_test(test_duaf     tests/test_duaf.c)
    smaug_test(test_net      tests/test_net.c)
    smaug_test(test_instance tests/test_instance.c)

    # integration smoke for the coroutine loop. Skipped under ASan:
    # suspenders switches coroutine stacks without fiber hooks, which
    # ASan false-positives on - run with SMAUG_SANITIZE=undefined instead.
    if(SMAUG_SANITIZE MATCHES "address")
        message(STATUS "loop_smoke skipped (ASan incompatible with suspenders fibers)")
    else()
        add_executable(loop_smoke tests/loop_smoke.c)
        target_link_libraries(loop_smoke PRIVATE sm_core)
        smaug_strict(loop_smoke)
        add_test(NAME loop_smoke COMMAND loop_smoke)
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
install(FILES
    src/modern/sm_alloc.h
    src/modern/sm_duaf.h
    src/modern/sm_net.h
    src/modern/sm_loop.h
    src/modern/sm_lua.h
    src/modern/sm_instance.h
    src/modern/sm_legacy_glue.h
    DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}/smaug)
install(DIRECTORY examples/world/
    DESTINATION ${CMAKE_INSTALL_DATADIR}/smaug/world)

configure_file(cmake/smaug.pc.in ${CMAKE_BINARY_DIR}/smaug.pc @ONLY)
install(FILES ${CMAKE_BINARY_DIR}/smaug.pc
    DESTINATION ${CMAKE_INSTALL_LIBDIR}/pkgconfig)
