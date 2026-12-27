# Pigeon 0.5 embedding, excluding its duplicate allocator/scheduler TU.
# Sources come from FetchContent (pinned in Dependencies.cmake) or
# SMAUG_PIGEON_SOURCE / SMAUG_SWIZZ_SOURCE overrides.
if(SMAUG_PIGEON)
    set(pigeon_root "${pigeon_SOURCE_DIR}")
    set(swizz_root "${swizz_SOURCE_DIR}")
    if(NOT EXISTS "${pigeon_root}/src/vm/pigeon_vm.c")
        message(FATAL_ERROR "Pigeon sources missing at ${pigeon_root}")
    endif()
    if(NOT EXISTS "${swizz_root}/swizz.h")
        message(FATAL_ERROR "swizz.h missing at ${swizz_root}")
    endif()
    set(pigeon_vm_dir "${pigeon_root}/src/vm")
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${pigeon_vm_dir}/pigeon_vm.c")
    file(READ "${pigeon_vm_dir}/pigeon_vm.c" pigeon_vm)
    # Fail on source drift: never silently lose the host fuel limit.
    set(marker "      loop:                                                                    \\\n")
    string(FIND "${pigeon_vm}" "${marker}" marker_at)
    if(marker_at LESS 0)
        message(FATAL_ERROR "Pigeon switch-dispatch marker changed; review host fuel hook")
    endif()
    string(REPLACE "${marker}" "${marker}        if (!sm_pigeon_budget_step(vm)) return PIGEON_RESULT_RUNTIME_ERROR; \\\n" pigeon_vm "${pigeon_vm}")
    file(MAKE_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/pigeon-host")
    set(pigeon_vm "#include <stdbool.h>\n#include <pigeon.h>\nextern bool sm_pigeon_budget_step(PigeonVM *vm);\n${pigeon_vm}")
    file(WRITE "${CMAKE_CURRENT_BINARY_DIR}/pigeon-host/pigeon_vm.c" "${pigeon_vm}")
    add_library(sm_pigeon_vm STATIC
        ${pigeon_vm_dir}/pigeon_compiler.c ${pigeon_vm_dir}/pigeon_core.c
        ${pigeon_vm_dir}/pigeon_debug.c ${pigeon_vm_dir}/pigeon_primitive.c
        ${pigeon_vm_dir}/pigeon_utils.c ${pigeon_vm_dir}/pigeon_value.c
        ${pigeon_vm_dir}/pigeon_iterator.c
        ${CMAKE_CURRENT_BINARY_DIR}/pigeon-host/pigeon_vm.c)
    target_include_directories(sm_pigeon_vm SYSTEM PUBLIC ${pigeon_root}/src/include)
    target_include_directories(sm_pigeon_vm SYSTEM PRIVATE ${pigeon_vm_dir} ${swizz_root})
    target_compile_definitions(sm_pigeon_vm PRIVATE PIGEON_COMPUTED_GOTO=0
        PIGEON_OPT_META=0 PIGEON_OPT_RANDOM=0 PIGEON_OPT_STDLIB=0)
    if(CMAKE_C_COMPILER_ID MATCHES "GNU|Clang")
        target_compile_options(sm_pigeon_vm PRIVATE -w)
        if(NOT SMAUG_SANITIZE STREQUAL "off")
            target_compile_options(sm_pigeon_vm PRIVATE -fsanitize=${SMAUG_SANITIZE} -fno-omit-frame-pointer)
        endif()
    endif()
    set_target_properties(sm_pigeon_vm PROPERTIES POSITION_INDEPENDENT_CODE ON)
    target_sources(sm_core PRIVATE src/modern/sm_pigeon.c)
    target_link_libraries(sm_core PUBLIC sm_pigeon_vm)
    target_compile_definitions(sm_core PUBLIC SMAUG_PIGEON=1)
    install(TARGETS sm_pigeon_vm ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR})
endif()
