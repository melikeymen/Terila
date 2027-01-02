cmake_minimum_required(VERSION 3.20)
project(terila LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)


# Minecraft protocol this build speaks. The buildable targets are listed in
# src/version/mc_version.hpp; this picks one of them and refuses anything older than 26.3
# there, at compile time.
set(TERILA_MC_TARGET "26.4.1" CACHE STRING "Minecraft protocol target, for example 26.4 or 26.4.1")

# "26.4.1" -> 260401, the same value TERILA_MC_CODE produces in src/version/mc_version.hpp.
string(REPLACE "." ";" TERILA_MC_TARGET_PARTS "${TERILA_MC_TARGET}")
list(LENGTH TERILA_MC_TARGET_PARTS TERILA_MC_TARGET_PART_COUNT)
if(NOT TERILA_MC_TARGET_PART_COUNT EQUAL 2 AND NOT TERILA_MC_TARGET_PART_COUNT EQUAL 3)
    message(FATAL_ERROR "TERILA_MC_TARGET must look like 26.4 or 26.4.1, got '${TERILA_MC_TARGET}'")
endif()
list(GET TERILA_MC_TARGET_PARTS 0 TERILA_MC_TARGET_MAJOR)
list(GET TERILA_MC_TARGET_PARTS 1 TERILA_MC_TARGET_MINOR)
if(TERILA_MC_TARGET_PART_COUNT EQUAL 3)
    list(GET TERILA_MC_TARGET_PARTS 2 TERILA_MC_TARGET_PATCH)
else()
    set(TERILA_MC_TARGET_PATCH 0)
endif()
math(EXPR TERILA_MC_TARGET_CODE
    "${TERILA_MC_TARGET_MAJOR} * 10000 + ${TERILA_MC_TARGET_MINOR} * 100 + ${TERILA_MC_TARGET_PATCH}")

# Directory scope, so the server, the tests and the fuzzers all see the same target.
add_compile_definitions(TERILA_MC_TARGET=${TERILA_MC_TARGET_CODE})

if(WIN32)
    # Pinned so every unit that pulls in the Windows headers uses the same target version
    # and MSVC does not fall back to its default.
    add_compile_definitions(_WIN32_WINNT=0x0601)
endif()

if(MSVC)
    # A debug build keeps a section per function, and the heaviest units -- the terrain
    # generator tests, the chunk pipeline, the worldgen dump -- write more of them than an
    # object file holds by default. Room a unit does not fill costs nothing, so the flag is
    # set for every target here instead of one by one, and a plain `cmake -B build` on a
    # runner gets it as well as the presets do.
    add_compile_options(/bigobj)
endif()

# The integer vector layer. The scalar reference lives in the header, every x86 build carries
# an SSE2 set, and the AVX2 and AVX-512 sets are translation units of their own with the
# flags they need, so a caller is never built for more than the machine can run. The wide
# units stay out of whole program optimisation: inlining their code into a caller selected
# for a narrower set would undo the run time choice.
set(TERILA_SIMD_HAVE_SSE2 0)
set(TERILA_SIMD_HAVE_AVX2 0)
set(TERILA_SIMD_HAVE_AVX512 0)
set(TERILA_SIMD_SOURCES "src/world/simd.cpp")

if(MSVC)
    set(TERILA_SIMD_NO_LTO "/GL-")
else()
    set(TERILA_SIMD_NO_LTO "-fno-lto")
endif()

if(CMAKE_SYSTEM_PROCESSOR MATCHES "^(AMD64|amd64|x86_64|X86|x86|i.86)$")
    set(TERILA_SIMD_HAVE_SSE2 1)
    list(APPEND TERILA_SIMD_SOURCES "src/world/simd_kernels_sse2.cpp")
    if(MSVC)
        set_source_files_properties("src/world/simd_kernels_sse2.cpp" PROPERTIES
            COMPILE_OPTIONS "/arch:SSE2")
    else()
        set_source_files_properties("src/world/simd_kernels_sse2.cpp" PROPERTIES
            COMPILE_OPTIONS "-msse2")
    endif()

    set(TERILA_SIMD_HAVE_AVX2 1)
    list(APPEND TERILA_SIMD_SOURCES "src/world/simd_kernels_avx2.cpp")
    if(MSVC)
        set_source_files_properties("src/world/simd_kernels_avx2.cpp" PROPERTIES
            COMPILE_OPTIONS "/arch:AVX2")
    else()
        set_source_files_properties("src/world/simd_kernels_avx2.cpp" PROPERTIES
            COMPILE_OPTIONS "-mavx2")
    endif()

    if(NOT MSVC OR MSVC_VERSION GREATER_EQUAL 1920)
        set(TERILA_SIMD_HAVE_AVX512 1)
        list(APPEND TERILA_SIMD_SOURCES "src/world/simd_kernels_avx512.cpp")
        if(MSVC)
            set_source_files_properties("src/world/simd_kernels_avx512.cpp" PROPERTIES
                COMPILE_OPTIONS "/arch:AVX512")
        else()
            set_source_files_properties("src/world/simd_kernels_avx512.cpp" PROPERTIES
                COMPILE_OPTIONS "-mavx512f;-mavx512bw")
        endif()
    endif()
endif()

add_library(terila_simd STATIC ${TERILA_SIMD_SOURCES})
target_include_directories(terila_simd PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
target_compile_definitions(terila_simd PRIVATE
    TERILA_SIMD_HAVE_SSE2=${TERILA_SIMD_HAVE_SSE2}
    TERILA_SIMD_HAVE_AVX2=${TERILA_SIMD_HAVE_AVX2}
    TERILA_SIMD_HAVE_AVX512=${TERILA_SIMD_HAVE_AVX512})
if(MSVC)
    target_compile_options(terila_simd PRIVATE /utf-8 ${TERILA_SIMD_NO_LTO})
else()
    target_compile_options(terila_simd PRIVATE ${TERILA_SIMD_NO_LTO})
endif()

add_executable(terila "src/main.cpp")

if(WIN32)
    target_compile_definitions(terila PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)
endif()

if(MSVC)
    target_compile_options(terila PRIVATE /utf-8)
endif()

if(CMAKE_CXX_COMPILER_ID MATCHES "Clang")
    target_compile_options(terila PRIVATE -Wno-character-conversion)
endif()

target_include_directories(terila PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")

target_sources(terila PRIVATE
    "src/version/mc_version.hpp"
    "src/version/features.hpp"
    "src/protocol/varint.hpp"
    "src/protocol/string.hpp"
    "src/protocol/packet.hpp"
    "src/protocol/handshake.hpp"
    "src/protocol/primitives.hpp"
    "src/protocol/status.hpp"
    "src/entity/item_drop.hpp"
    "src/protocol/item.hpp"
    "src/network/connection.hpp"
    "src/network/connection.cpp"
    "src/network/connection_handshake.cpp"
    "src/network/connection_login.cpp"
    "src/network/connection_play.cpp"
    "src/network/connection_health.cpp"
    "src/network/connection_chunks.cpp"
    "src/network/connection_world.cpp"
    "src/network/connection_boats.cpp"
    "src/network/connection_inventory.cpp"
    "src/network/connection_menu.cpp"
    "src/network/connection_merchant.cpp"
    "src/network/connection_gui.cpp"
    "src/network/connection_player.cpp"
    "src/network/connection_advancements.cpp"
    "src/network/connection_suggestions.cpp"
    "src/commands/suggestions.hpp"
    "src/protocol/suggestions.hpp"
    "src/world/advancements.cpp"
    "src/protocol/advancements.hpp"
    "src/protocol/menu.hpp"
    "src/protocol/chat.hpp"
    "src/async/task.hpp"
    "src/nbt/nbt.hpp"
    "src/nbt/nbt_value.hpp"
    "src/world/block_cache.hpp"
    "src/world/simd.hpp"
    "src/world/simd_kernels.hpp"
    "src/world/chunk_cache.hpp"
    "src/world/column_build.cpp"
    "src/world/column_build.hpp"
    "src/world/chunk_jobs.cpp"
    "src/world/chunk_jobs.hpp"
    "src/world/villages.cpp"
    "src/world/villages.hpp"
    "src/world/worldgen/gpu/density_device.cpp"
    "src/world/world_context.hpp"
    "src/config/runtime_config.cpp"
    "src/nbt/nbt_budget.hpp"
    "src/nbt/nbt_codec.hpp"
    "src/item/components.hpp"
    "src/item/components.cpp"
    "src/item/item_parser.hpp"
    "src/item/item_parser.cpp"
    "src/item/enchanting.cpp"
    "src/nbt/nbt_text.hpp"
    "src/commands/arguments/text.hpp"
    "src/commands/arguments/selector.hpp"
    "src/commands/diagnostic.hpp"
    "src/commands/cursor.hpp"
    "src/commands/arguments/value.hpp"
    "src/commands/arguments/parser.hpp"
    "src/commands/origin.hpp"
    "src/commands/node.hpp"
    "src/commands/registry.hpp"
    "src/commands/registry.cpp"
    "src/permissions/op_store.hpp"
    "src/permissions/op_store.cpp"
    "src/commands/commands/time.cpp"
    "src/commands/commands/give.cpp"
    "src/commands/commands/enchant.cpp"
    "src/commands/commands/effect.cpp"
    "src/commands/commands/execute.cpp"
    "src/commands/commands/gamemode.cpp"
    "src/commands/commands/teleport.cpp"
    "src/commands/commands/summon.cpp"
    "src/commands/commands/msg.cpp"
    "src/commands/commands/kill.cpp"
    "src/commands/commands/say.cpp"
    "src/commands/commands/server_query.cpp"
    "src/commands/commands/edit.cpp"
    "src/commands/commands/world_state.cpp"
    "src/commands/commands/damage.cpp"
    "src/commands/commands/clone.cpp"
    "src/commands/commands/spawn_commands.cpp"
    "src/commands/commands/clear.cpp"
    "src/commands/commands/advancement.cpp"
    "src/commands/commands/server_control.cpp"
    "src/commands/commands/plugin_admin.cpp"
    "src/commands/commands/op_admin.cpp"
    "src/commands/commands/weather.cpp"
    "src/commands/commands/experience.cpp"
    "src/network/connection_commands.cpp"
    "src/data/recipe_book.hpp"
    "src/data/recipe_book.cpp"
    "src/network/connection_entities.cpp"
    "src/network/player_hub.hpp"
    "src/network/mojang_profile.hpp"
    "src/network/mojang_profile.cpp"
    "src/network/session_crypto.hpp"
    "src/network/session_crypto.cpp"
    "src/protocol/login.hpp"
    "src/data/registry_data.hpp"
    "src/data/registry_loader.hpp"
    "src/log/level.hpp"
    "src/log/logger.cpp"
    "src/log/logger.hpp"
    "src/protocol/play.hpp"
    "src/protocol/entity.hpp"
    "src/protocol/player_info.hpp"
    "src/protocol/block.hpp"
    "src/entity/mob.hpp"
    "src/entity/villager.hpp"
    "src/entity/mob_data.cpp"
    "src/entity/villager.cpp"
    "src/entity/villager_data.hpp"
    "src/world/block_world.hpp"
    "src/world/falling_blocks.hpp"
    "src/world/fluid_flow.hpp"
    "src/world/redstone.hpp"
    "src/world/redstone/types.hpp"
    "src/world/redstone/tables.hpp"
    "src/world/redstone/state_index.hpp"
    "src/world/redstone/scheduler.hpp"
    "src/world/redstone/piston.hpp"
    "src/world/redstone/engine.hpp"
    "src/world/block_break.hpp"
    "src/world/light_engine.hpp"
    "src/world/trf/trf_error.hpp"
    "src/world/trf/trf_format.hpp"
    "src/world/trf/trf_crc32c.hpp"
    "src/world/trf/trf_crc32c.cpp"
    "src/world/trf/trf_sha256.hpp"
    "src/world/trf/trf_sha256.cpp"
    "src/world/trf/trf_file.hpp"
    "src/world/trf/trf_file.cpp"
    "src/world/trf/trf_header.hpp"
    "src/world/trf/trf_header.cpp"
    "src/world/trf/trf_slot.hpp"
    "src/world/trf/trf_slot.cpp"
    "src/world/trf/trf_lz4.hpp"
    "src/world/trf/trf_lz4.cpp"
    "src/world/trf/trf_region.hpp"
    "src/world/trf/trf_region.cpp"
    "src/world/trf/trf_store.hpp"
    "src/world/trf/trf_store.cpp"
    "src/world/trf/persist_writer.cpp"
    "src/protocol/packet_ids.hpp"
    "src/protocol/packet_ids_loader.hpp"
    "src/data/input_store.hpp"
    "src/data/input_store.cpp"
    "src/protocol/uuid.hpp"
    "src/config/server_config.hpp"
    "src/world/chunk.hpp"
    "src/world/chunk_decoder.hpp"
    "src/world/chunk_encoder.hpp"
    "src/world/flat_generator.hpp"
    "src/world/terrain_biomes.hpp"
    "src/world/terrain_generator.hpp"
    "src/world/terrain_noise.hpp"
    "src/world/worldgen/chunk_sections.hpp"
    "src/world/worldgen/column.hpp"
    "src/world/worldgen/density/climate.hpp"
    "src/world/worldgen/density/density.hpp"
    "src/world/worldgen/density/noise.hpp"
    "src/world/worldgen/density_grid.hpp"
    "src/world/worldgen/generator.hpp"
    "src/world/worldgen/settings.hpp"
    "src/world/worldgen/surface/material.hpp"
    "src/world/worldgen/surface/ores.hpp"
    "src/world/worldgen/surface/vegetation.hpp"
    "src/world/world_generator.hpp"
)

# Compiling the data into the binary. The server reads its files through
# src/data/input_store.cpp, so with this on it starts without an input/ directory at all;
# with it off (the default) the same code reads the directory at run time.
option(TERILA_EMBED_INPUT "Compile the data files the server reads into the binary" OFF)
    # A checkout may hold one directory per release, input/26.4.1 next to input/26.3. The compiled
# target picks its own, and a flat input/ stays the fallback for a single release checkout.
set(TERILA_INPUT_DEFAULT "${CMAKE_CURRENT_SOURCE_DIR}/input")
if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/input/${TERILA_MC_TARGET}/_meta.json")
    set(TERILA_INPUT_DEFAULT "${CMAKE_CURRENT_SOURCE_DIR}/input/${TERILA_MC_TARGET}")
endif()
set(TERILA_INPUT_DIR "${TERILA_INPUT_DEFAULT}" CACHE PATH
    "Data directory read at run time, or embedded when TERILA_EMBED_INPUT is on")

if(TERILA_EMBED_INPUT)
    # The whole data directory goes in. A file the server reads but this build skipped used
    # to show up only on a running server, as "not compiled in", so the set follows the
    # directory instead of a list that has to be kept in step with the code.
    file(GLOB_RECURSE TERILA_EMBED_FILES CONFIGURE_DEPENDS LIST_DIRECTORIES false
        RELATIVE "${TERILA_INPUT_DIR}" "${TERILA_INPUT_DIR}/*")
    list(SORT TERILA_EMBED_FILES)
    list(LENGTH TERILA_EMBED_FILES terila_embed_file_count)
    if(terila_embed_file_count EQUAL 0)
        message(FATAL_ERROR "TERILA_EMBED_INPUT found no file under ${TERILA_INPUT_DIR}")
    endif()

    set(TERILA_EMBED_DIR "${CMAKE_CURRENT_BINARY_DIR}/embedded")
    file(MAKE_DIRECTORY "${TERILA_EMBED_DIR}")

    # A chunk is 512 KiB of raw data, which becomes a few megabytes of C++ at most: no single
    # array should carry a whole multi-megabyte data file.
    set(TERILA_EMBED_CHUNK_BYTES 524288)
    # Chunks share a translation unit up to this much data, so a data set of ten thousand
    # small files is a hundred-odd compiles instead of ten thousand.
    set(TERILA_EMBED_GROUP_BYTES 2097152)
    set(terila_embed_group 0)
    set(terila_embed_group_bytes 0)
    set(terila_embed_manifest "")
    string(APPEND terila_embed_manifest "input_dir ${TERILA_INPUT_DIR}\n")
    string(APPEND terila_embed_manifest "chunk_bytes ${TERILA_EMBED_CHUNK_BYTES}\n")
    set(terila_embed_deps "")
    set(terila_embed_chunks 0)
    set(terila_embed_index 0)

    foreach(relative IN LISTS TERILA_EMBED_FILES)
        set(full "${TERILA_INPUT_DIR}/${relative}")
        if(NOT EXISTS "${full}")
            message(FATAL_ERROR
                "TERILA_EMBED_INPUT needs ${relative}, which is missing from ${TERILA_INPUT_DIR}")
        endif()

        file(SIZE "${full}" size)
        if(size EQUAL 0)
            # An empty file reads back as nothing, so it stays out of the table; a read of
            # it then says "not compiled in" rather than failing the build.
            message(WARNING "TERILA_EMBED_INPUT skips the empty file ${relative}")
            continue()
        endif()

        math(EXPR chunk_count "((${size} - 1) / ${TERILA_EMBED_CHUNK_BYTES}) + 1")
        string(APPEND terila_embed_manifest
            "entry ${terila_embed_index} ${size} ${terila_embed_chunks} ${chunk_count} ${relative}\n")

        set(offset 0)
        foreach(unused RANGE 1 ${chunk_count})
            math(EXPR remaining "${size} - ${offset}")
            set(length ${TERILA_EMBED_CHUNK_BYTES})
            if(remaining LESS length)
                set(length ${remaining})
            endif()
            math(EXPR group_full "${terila_embed_group_bytes} + ${length}")
            if(terila_embed_group_bytes GREATER 0 AND group_full GREATER ${TERILA_EMBED_GROUP_BYTES})
                math(EXPR terila_embed_group "${terila_embed_group} + 1")
                set(terila_embed_group_bytes 0)
                math(EXPR group_full "${length}")
            endif()
            math(EXPR terila_embed_group_bytes "${group_full}")
            string(APPEND terila_embed_manifest
                "chunk ${terila_embed_chunks} ${offset} ${length} ${terila_embed_group} ${relative}\n")
            math(EXPR offset "${offset} + ${length}")
            math(EXPR terila_embed_chunks "${terila_embed_chunks} + 1")
        endforeach()

        math(EXPR terila_embed_index "${terila_embed_index} + 1")
        list(APPEND terila_embed_deps "${full}")
    endforeach()

    set(TERILA_EMBED_MANIFEST "${TERILA_EMBED_DIR}/manifest.txt")
    file(WRITE "${TERILA_EMBED_MANIFEST}" "${terila_embed_manifest}")

    set(TERILA_EMBED_SOURCES
        "${TERILA_EMBED_DIR}/embedded_input.hpp"
        "${TERILA_EMBED_DIR}/embedded_input_table.cpp")
    foreach(index RANGE 0 ${terila_embed_group})
        list(APPEND TERILA_EMBED_SOURCES "${TERILA_EMBED_DIR}/embedded_group_${index}.cpp")
    endforeach()

    add_executable(terila_embed_input "${CMAKE_CURRENT_SOURCE_DIR}/tools/embed_input.cpp")
    if(MSVC)
        target_compile_options(terila_embed_input PRIVATE /utf-8)
    endif()

    add_custom_command(
        OUTPUT ${TERILA_EMBED_SOURCES}
        COMMAND terila_embed_input "${TERILA_EMBED_MANIFEST}" "${TERILA_EMBED_DIR}"
        DEPENDS terila_embed_input "${TERILA_EMBED_MANIFEST}" ${terila_embed_deps}
        COMMENT "Embedding ${terila_embed_index} data files into the binary"
        VERBATIM)

    target_sources(terila PRIVATE ${TERILA_EMBED_SOURCES})
    target_include_directories(terila PRIVATE "${TERILA_EMBED_DIR}")
    target_compile_definitions(terila PRIVATE TERILA_EMBEDDED_INPUT=1)
    math(EXPR terila_embed_groups "${terila_embed_group} + 1")
    message(STATUS
        "TERILA_EMBED_INPUT: ${terila_embed_index} files, ${terila_embed_chunks} chunks, "
        "${terila_embed_groups} compile units")
else()
    message(STATUS "TERILA_EMBED_INPUT: off, the server reads ${TERILA_INPUT_DIR} at run time")
endif()

# Dependencies
include(FetchContent)

# Google Test
FetchContent_Declare(
  googletest
  GIT_REPOSITORY https://github.com/google/googletest.git
  GIT_TAG        v1.17.0
  GIT_SHALLOW    TRUE
)
set(gtest_force_shared_crt ON CACHE BOOL "" FORCE)
FetchContent_MakeAvailable(googletest)

# simdjson parses the block registry dump
FetchContent_Declare(
  simdjson
  GIT_REPOSITORY https://github.com/simdjson/simdjson.git
  GIT_TAG        v3.12.0
  GIT_SHALLOW    TRUE
)
set(SIMDJSON_DEVELOPER_MODE OFF CACHE BOOL "" FORCE)
set(SIMDJSON_JUST_LIBRARY ON CACHE BOOL "" FORCE)
set(SIMDJSON_BUILD_STATIC ON CACHE BOOL "" FORCE)
FetchContent_MakeAvailable(simdjson)

# Server-side headers such as src/data/json_dom.hpp read the data files with simdjson, and a
# target that compiles one of them needs the include path even when its link line was written
# before the dependency existed. One directory-level path keeps every target able to include
# the header, so a missed link entry shows up as a link error instead of a missing header.
include_directories(SYSTEM "${simdjson_SOURCE_DIR}/include")

# Standalone Asio
FetchContent_Declare(
  asio
  GIT_REPOSITORY https://github.com/chriskohlhoff/asio.git
  GIT_TAG        asio-1-30-2
  GIT_SHALLOW    TRUE
)
FetchContent_MakeAvailable(asio)

add_library(terila_asio INTERFACE)
target_include_directories(terila_asio INTERFACE ${asio_SOURCE_DIR}/asio/include)
target_compile_definitions(terila_asio INTERFACE ASIO_STANDALONE)
find_package(Threads REQUIRED)
target_link_libraries(terila_asio INTERFACE Threads::Threads)

# OpenSSL provides MD5 for offline-mode UUIDs. On Windows the vcpkg tree is the
# usual location, so point FindOpenSSL at it when no root was given explicitly.
if(WIN32 AND NOT DEFINED OPENSSL_ROOT_DIR)
    find_program(VCPKG_EXECUTABLE NAMES vcpkg)
    if(VCPKG_EXECUTABLE)
        get_filename_component(vcpkg_root "${VCPKG_EXECUTABLE}" DIRECTORY)
        if(EXISTS "${vcpkg_root}/installed/x64-windows/include/openssl/evp.h")
            set(OPENSSL_ROOT_DIR "${vcpkg_root}/installed/x64-windows")
            message(STATUS "OpenSSL root from vcpkg: ${OPENSSL_ROOT_DIR}")
        endif()
    endif()
endif()

find_package(OpenSSL REQUIRED)

# A Windows executable only starts next to its runtime DLLs: OpenSSL comes from vcpkg and
# the AddressSanitizer runtime from the MSVC toolset, and neither is on PATH when the
# binary is started by hand or by a debugger outside Visual Studio.
set(TERILA_OPENSSL_DLLS "")
if(WIN32)
    file(GLOB TERILA_OPENSSL_DLLS "${OPENSSL_ROOT_DIR}/bin/libcrypto-*.dll")
endif()

function(terila_copy_runtime target)
    if(NOT WIN32)
        return()
    endif()

    if(TERILA_OPENSSL_DLLS)
        add_custom_command(TARGET ${target} POST_BUILD
            COMMAND ${CMAKE_COMMAND} -E copy_if_different
                ${TERILA_OPENSSL_DLLS} $<TARGET_FILE_DIR:${target}>)
    endif()

    # /fsanitize=address and /fsanitize=fuzzer link the ASan runtime dynamically.
    if(MSVC)
        get_filename_component(terila_msvc_bin "${CMAKE_CXX_COMPILER}" DIRECTORY)
        file(GLOB TERILA_ASAN_DLLS "${terila_msvc_bin}/clang_rt.asan_dynamic-*.dll")
        if(TERILA_ASAN_DLLS)
            add_custom_command(TARGET ${target} POST_BUILD
                COMMAND ${CMAKE_COMMAND} -E copy_if_different
                    ${TERILA_ASAN_DLLS} $<TARGET_FILE_DIR:${target}>)
        endif()
    endif()
endfunction()

target_link_libraries(terila PRIVATE simdjson::simdjson terila_asio OpenSSL::Crypto OpenSSL::SSL terila_simd)
if (WIN32)
    # The account lookup opens plain TLS sockets of its own.
    target_link_libraries(terila PRIVATE ws2_32)
endif()



add_executable(protocol_tests
    "tests/protocol/inbound_play_test.cpp"
    "tests/protocol/release_test.cpp"
    "tests/protocol/version_test.cpp"
    "tests/protocol/varint_test.cpp"
    "tests/protocol/string_test.cpp"
    "tests/protocol/packet_test.cpp"
    "tests/protocol/handshake_test.cpp"
    "tests/protocol/primitives_test.cpp"
    "tests/protocol/status_test.cpp"
    "tests/protocol/login_test.cpp"
    "tests/protocol/session_crypto_test.cpp"
    "src/network/session_crypto.cpp"
    "tests/protocol/uuid_test.cpp"
    "tests/protocol/components_test.cpp"
    "tests/protocol/chat_test.cpp"
    "src/item/components.cpp"
    "tests/protocol/entity_test.cpp"
    "tests/protocol/player_state_test.cpp"
    "tests/protocol/experience_test.cpp"
    "tests/protocol/block_test.cpp"
    "tests/protocol/player_info_test.cpp"
    "tests/protocol/client_info_test.cpp"
    "tests/async/task_test.cpp"
    "tests/protocol/nbt_reader_test.cpp"
    "tests/protocol/player_hub_test.cpp"
    "tests/protocol/command_tree_test.cpp"
    "tests/commands/selector_test.cpp"
    "tests/commands/dispatch_test.cpp"
    "tests/commands/capability_test.cpp"
    "tests/commands/audit_verified_levels_test.cpp"
    "tests/commands/op_admin_test.cpp"
    "tests/protocol/snbt_test.cpp"
    "tests/protocol/item_parser_test.cpp"
    "tests/protocol/input_store_test.cpp"
    "tests/protocol/weather_sync_test.cpp"
    "src/item/item_parser.cpp"
    "src/item/enchanting.cpp"
    "src/commands/registry.cpp"
    "src/commands/commands/time.cpp"
    "src/commands/commands/give.cpp"
    "src/commands/commands/enchant.cpp"
    "src/commands/commands/effect.cpp"
    "src/commands/commands/execute.cpp"
    "src/commands/commands/gamemode.cpp"
    "src/commands/commands/teleport.cpp"
    "src/commands/commands/summon.cpp"
    "src/commands/commands/msg.cpp"
    "src/commands/commands/kill.cpp"
    "src/commands/commands/say.cpp"
    "src/commands/commands/server_query.cpp"
    "src/commands/commands/edit.cpp"
    "src/commands/commands/world_state.cpp"
    "src/commands/commands/damage.cpp"
    "src/commands/commands/clone.cpp"
    "src/commands/commands/spawn_commands.cpp"
    "src/commands/commands/clear.cpp"
    "src/commands/commands/advancement.cpp"
    "src/commands/commands/server_control.cpp"
    "src/commands/commands/plugin_admin.cpp"
    "src/commands/commands/op_admin.cpp"
    "src/commands/commands/weather.cpp"
    "src/commands/commands/experience.cpp"
    "src/permissions/op_store.cpp"
    "src/world/advancements.cpp"
    "src/data/input_store.cpp"
    "src/log/logger.cpp"
)

add_executable(nbt_tests "tests/nbt/nbt_tests.cpp"
    "src/log/logger.cpp")
if(MSVC)
    target_compile_options(nbt_tests PRIVATE /utf-8)
endif()
target_include_directories(nbt_tests PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/src"
    "${googletest_SOURCE_DIR}/googletest/include"
)
target_link_libraries(nbt_tests PRIVATE GTest::gtest_main)

add_executable(permissions_tests
    "tests/permissions/op_store_test.cpp"
    "src/permissions/op_store.cpp"
    "src/log/logger.cpp")
if(MSVC)
    target_compile_options(permissions_tests PRIVATE /utf-8)
endif()
if(WIN32)
    target_compile_definitions(permissions_tests PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)
endif()
target_include_directories(permissions_tests PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/src"
    "${googletest_SOURCE_DIR}/googletest/include"
)
target_link_libraries(permissions_tests PRIVATE GTest::gtest_main simdjson::simdjson)
terila_copy_runtime(permissions_tests)
add_test(NAME permissions_tests COMMAND permissions_tests)

if(MSVC)
    target_compile_options(protocol_tests PRIVATE /utf-8)
endif()

if(CMAKE_CXX_COMPILER_ID MATCHES "Clang")
    target_compile_options(protocol_tests PRIVATE -Wno-character-conversion)
endif()

target_include_directories(protocol_tests PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/src"
    "${googletest_SOURCE_DIR}/googletest/include"
)
target_link_libraries(protocol_tests PRIVATE GTest::gtest_main simdjson::simdjson terila_asio OpenSSL::Crypto)

terila_copy_runtime(terila)
terila_copy_runtime(protocol_tests)
terila_copy_runtime(nbt_tests)

add_executable(chunk_tests
    "src/config/runtime_config.cpp"
    "src/world/column_build.cpp"
    "src/world/chunk_jobs.cpp"
    "src/world/villages.cpp"
    "src/world/worldgen/gpu/density_device.cpp"
    "src/world/trf/persist_writer.cpp"
    "src/world/trf/trf_crc32c.cpp"
    "src/world/trf/trf_sha256.cpp"
    "src/world/trf/trf_file.cpp"
    "src/world/trf/trf_header.cpp"
    "src/world/trf/trf_slot.cpp"
    "src/world/trf/trf_lz4.cpp"
    "src/world/trf/trf_region.cpp"
    "src/world/trf/trf_store.cpp"
    "src/data/input_store.cpp"
    "tests/world/block_break_test.cpp"
    "tests/world/falling_blocks_test.cpp"
    "tests/world/fluid_flow_test.cpp"
    "tests/world/redstone_test.cpp"
    "tests/world/chunk_cache_test.cpp"
    "tests/world/chunk_decoder_test.cpp"
    "tests/world/terrain_generator_test.cpp"
    "tests/world/player_data_test.cpp"
    "tests/world/status_effect_test.cpp"
    "tests/world/day_cycle_test.cpp"
    "tests/world/java_random_test.cpp"
    "tests/world/advancements_test.cpp"
    "src/world/advancements.cpp"
    "tests/world/chunk_encoder_test.cpp"
    "tests/world/light_engine_test.cpp"
    "tests/world/mob_test.cpp"
    "tests/world/villager_test.cpp"
    "tests/world/village_book_test.cpp"
    "src/entity/mob_data.cpp"
    "src/entity/villager.cpp"
    "tests/world/enchanting_test.cpp"
    "src/item/enchanting.cpp"
    "tests/world/experience_bottle_test.cpp"
    "tests/world/boat_test.cpp"
    "tests/world/relight_test.cpp"
    "tests/world/simd_test.cpp"
    "tests/world/structure_template_test.cpp"
    "tests/world/dimension_generator_test.cpp"
    "tests/world/nether_portal_test.cpp"
    "tests/config/runtime_config_test.cpp"
    "src/log/logger.cpp"
)

if(MSVC)
    target_compile_options(chunk_tests PRIVATE /utf-8)
endif()

if(WIN32)
    # Tools and tests share headers with the server, which relies on these.
    target_compile_definitions(chunk_tests PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)
    target_compile_definitions(protocol_tests PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)
endif()

if(CMAKE_CXX_COMPILER_ID MATCHES "Clang")
    target_compile_options(chunk_tests PRIVATE -Wno-character-conversion)
endif()

target_include_directories(chunk_tests PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/src"
    "${googletest_SOURCE_DIR}/googletest/include"
)
target_link_libraries(chunk_tests PRIVATE GTest::gtest_main simdjson::simdjson
    terila_asio OpenSSL::Crypto)

# The worldgen feature suite decorates a synthetic chunk with the real target feature data:
# patch vegetation, ceiling columns, pale moss walls and waterlogged clay pools.
add_executable(worldgen_tests
    "tests/world/worldgen_feature_test.cpp"
    "src/data/input_store.cpp"
    "src/log/logger.cpp"
)
if(MSVC)
    target_compile_options(worldgen_tests PRIVATE /utf-8)
endif()
if(WIN32)
    target_compile_definitions(worldgen_tests PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)
endif()
if(CMAKE_CXX_COMPILER_ID MATCHES "Clang")
    target_compile_options(worldgen_tests PRIVATE -Wno-character-conversion)
endif()
target_include_directories(worldgen_tests PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}"
    "${CMAKE_CURRENT_SOURCE_DIR}/src"
    "${googletest_SOURCE_DIR}/googletest/include"
)
target_link_libraries(worldgen_tests PRIVATE GTest::gtest_main simdjson::simdjson)
terila_copy_runtime(worldgen_tests)

# The hot loop baseline (issue #25): times the loops the vector layer is aimed at — column
# generation, section and light packing, the settle scan, the noise sampler and the chunk
# encode/decode path — so a kernel change can be compared with the numbers it started from.
add_executable(terila_bench
    "tools/bench_hot_loops.cpp"
    "src/data/input_store.cpp"
    "src/world/worldgen/gpu/density_device.cpp"
    "src/log/logger.cpp"
)
if(MSVC)
    target_compile_options(terila_bench PRIVATE /utf-8)
endif()
if(WIN32)
    target_compile_definitions(terila_bench PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)
endif()
target_include_directories(terila_bench PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
# The baseline table has to say which configuration it came from, so the tool is told at
# build time instead of guessing from NDEBUG.
target_compile_definitions(terila_bench PRIVATE TERILA_BENCH_BUILD="$<CONFIG>")
target_link_libraries(terila_bench PRIVATE simdjson::simdjson
    terila_asio OpenSSL::Crypto terila_simd)

# The worldgen baseline (docs/worldgen.md section 5.3): generation speed on a fixed chunk
# set, so a change to the pass can be compared with the numbers it started from.
add_executable(worldgen_bench
    "tools/worldgen_bench.cpp"
    "src/data/input_store.cpp"
    "src/world/worldgen/gpu/density_device.cpp"
    "src/log/logger.cpp"
)
if(MSVC)
    target_compile_options(worldgen_bench PRIVATE /utf-8)
endif()
if(WIN32)
    target_compile_definitions(worldgen_bench PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)
endif()
target_include_directories(worldgen_bench PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
target_link_libraries(worldgen_bench PRIVATE simdjson::simdjson
    terila_asio OpenSSL::Crypto terila_simd)

# Spike for the plugin API design (design/plugin-api.md, section 10): what the host
# dispatch table costs, and what a call into a wasm module would cost. The runtime is found
# at run time, so this target has no dependencies.
add_executable(plugin_spike "tools/plugin_spike.cpp")
if(MSVC)
    target_compile_options(plugin_spike PRIVATE /utf-8)
endif()
if(WIN32)
    target_compile_definitions(plugin_spike PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)
endif()

# The plugin host: the gate (manifests, permission requests, grants) is always built and
# has no dependencies. The wasm side is compiled in only when a developer points this
# variable at the Wasmtime C API, so the server builds and runs without any runtime.
set(TERILA_WASMTIME_DIR "" CACHE PATH
    "Wasmtime C API directory (contains include/ and lib/): enables the plugin host's wasm side")

# The guest-side SDK: header-only, no host dependency, so a plugin compiles against this
# directory alone.
add_library(terila_sdk INTERFACE)
target_include_directories(terila_sdk INTERFACE "${CMAKE_CURRENT_SOURCE_DIR}/sdk")
target_compile_features(terila_sdk INTERFACE cxx_std_17)

# The server writes the bytes a plugin reads, so it compiles against the ABI header the SDK
# owns rather than a second copy of the layout.
target_sources(terila PRIVATE
    "src/plugin/plugin_host.cpp"
    "src/plugin/host_state.cpp"
    "src/plugin/guest_abi.cpp"
    "src/plugin/plugin_imports.cpp"
    "src/plugin/plugin_runtime.cpp"
    "src/plugin/plugin_report.cpp"
    "src/plugin/plugin_state.cpp"
)
target_include_directories(terila PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/sdk")

# The server's half of the plugin boundary: where the packs live, who is online, and
# how a line of text reaches the players.
target_sources(terila PRIVATE "src/server/plugin_runtime.cpp")

add_executable(plugin_tests
    "src/plugin/plugin_host.cpp"
    "src/plugin/host_state.cpp"
    "src/plugin/guest_abi.cpp"
    "src/plugin/plugin_imports.cpp"
    "src/plugin/plugin_runtime.cpp"
    "src/plugin/plugin_report.cpp"
    "src/plugin/plugin_state.cpp"
    "src/permissions/op_store.cpp"
    "tests/plugin/sdk_test.cpp"
    "src/log/logger.cpp"
    "tests/plugin/plugin_host_test.cpp"
)

if(MSVC)
    target_compile_options(plugin_tests PRIVATE /utf-8)
endif()
if(WIN32)
    target_compile_definitions(plugin_tests PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)
endif()
target_include_directories(plugin_tests PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/src"
    "${googletest_SOURCE_DIR}/googletest/include"
)
target_link_libraries(plugin_tests PRIVATE GTest::gtest_main simdjson::simdjson terila_sdk)

if(TERILA_WASMTIME_DIR)
    foreach(plugin_target terila plugin_tests)
        target_include_directories(${plugin_target} PRIVATE "${TERILA_WASMTIME_DIR}/include")
        target_compile_definitions(${plugin_target} PRIVATE TERILA_HAVE_WASMTIME=1)
    endforeach()

    # The host finds its wasm engine at run time by name, so the library has to sit next to
    # the executable; copying it here keeps a cleaned Temp or a moved checkout from
    # silently disabling every plugin.
    if(WIN32 AND EXISTS "${TERILA_WASMTIME_DIR}/lib/wasmtime.dll")
        add_custom_command(TARGET terila POST_BUILD
            COMMAND ${CMAKE_COMMAND} -E copy_if_different
                "${TERILA_WASMTIME_DIR}/lib/wasmtime.dll" "$<TARGET_FILE_DIR:terila>"
            COMMENT "Copying wasmtime.dll next to terila.exe")
    endif()
endif()

add_test(NAME plugin_tests COMMAND plugin_tests)

include(cmake/parity_dump.cmake)

add_executable(trf_tests
    "tests/world/trf_tests.cpp"
    "tests/world/fuzz_smoke_test.cpp"
    "tests/fuzz/regression_tests.cpp"
    # fuzz_smoke_test replays the protocol and NBT probes, which now reach the
    # SNBT and /give item parsers through probe_text.
    "src/item/components.cpp"
    "src/item/item_parser.cpp"
    "src/world/trf/trf_crc32c.cpp"
    "src/world/trf/trf_sha256.cpp"
    "src/world/trf/trf_file.cpp"
    "src/world/trf/trf_header.cpp"
    "src/world/trf/trf_slot.cpp"
    "src/world/trf/trf_lz4.cpp"
    "src/world/trf/trf_region.cpp"
    "src/world/trf/trf_store.cpp"
    "src/log/logger.cpp"
)

if(MSVC)
    target_compile_options(trf_tests PRIVATE /utf-8)
endif()

if(WIN32)
    target_compile_definitions(trf_tests PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)
endif()

if(CMAKE_CXX_COMPILER_ID MATCHES "Clang")
    target_compile_options(trf_tests PRIVATE -Wno-character-conversion)
endif()

target_include_directories(trf_tests PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}"
    "${CMAKE_CURRENT_SOURCE_DIR}/src"
    "${googletest_SOURCE_DIR}/googletest/include"
)
# The saved fuzz inputs are replayed from tests/fuzz/regressions.
target_compile_definitions(trf_tests PRIVATE
    TERILA_TEST_DATA_DIR="${CMAKE_CURRENT_SOURCE_DIR}/tests")
# The portable smoke test also probes the protocol readers, which read their files
# with simdjson.
target_link_libraries(trf_tests PRIVATE GTest::gtest_main simdjson::simdjson OpenSSL::Crypto)
terila_copy_runtime(trf_tests)

# libFuzzer targets, one executable per byte-facing parser so their corpora stay
# separate. MSVC 2022 17.4+ and Clang both support this, and the sanitizer comes from
# TERILA_FUZZ_SANITIZER so the preset name can advertise ASan, TSan or UBSan.
option(TERILA_BUILD_FUZZERS "Build libFuzzer targets" OFF)
set(TERILA_FUZZ_SANITIZER "address" CACHE STRING
    "Sanitizer for the fuzz targets: address, thread, undefined or none")

function(terila_add_fuzzer name)
    add_executable(${name} ${ARGN} "src/log/logger.cpp")
    target_include_directories(${name} PRIVATE
        "${CMAKE_CURRENT_SOURCE_DIR}"
        "${CMAKE_CURRENT_SOURCE_DIR}/src"
    )
    if(WIN32)
        target_compile_definitions(${name} PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)
    endif()

    if(MSVC)
        if(TERILA_FUZZ_SANITIZER STREQUAL "thread" OR
            TERILA_FUZZ_SANITIZER STREQUAL "undefined")
            message(FATAL_ERROR
                "cl.exe cannot combine /fsanitize=fuzzer with ${TERILA_FUZZ_SANITIZER}. "
                "Configure this preset with -DCMAKE_CXX_COMPILER=clang-cl.exe instead.")
        endif()
        target_compile_options(${name} PRIVATE /utf-8 /Od /Z7 /fsanitize=fuzzer)
        target_link_options(${name} PRIVATE /fsanitize=fuzzer)
        if(TERILA_FUZZ_SANITIZER STREQUAL "address")
            target_compile_options(${name} PRIVATE /fsanitize=address)
            target_link_options(${name} PRIVATE /fsanitize=address)
        endif()
    elseif(CMAKE_CXX_COMPILER_ID MATCHES "Clang")
        if(TERILA_FUZZ_SANITIZER STREQUAL "none")
            target_compile_options(${name} PRIVATE -fsanitize=fuzzer -g -O1)
            target_link_options(${name} PRIVATE -fsanitize=fuzzer)
        else()
            target_compile_options(${name} PRIVATE
                -fsanitize=fuzzer,${TERILA_FUZZ_SANITIZER} -g -O1)
            target_link_options(${name} PRIVATE
                -fsanitize=fuzzer,${TERILA_FUZZ_SANITIZER})
        endif()
    endif()

    terila_copy_runtime(${name})
endfunction()

if(TERILA_BUILD_FUZZERS)
    # The text parsers (SNBT and the item argument of /give) are part of the NBT and the
    # protocol surface, so the targets that probe them carry the two item units.
    set(TERILA_FUZZ_TEXT_SOURCES
        "src/item/item_parser.cpp"
        "src/item/components.cpp"
    )

    terila_add_fuzzer(fuzz_nbt "tests/fuzz/fuzz_nbt.cpp" ${TERILA_FUZZ_TEXT_SOURCES})
    terila_add_fuzzer(fuzz_trf_decode
        "tests/fuzz/fuzz_trf_decode.cpp"
        "src/world/trf/trf_crc32c.cpp"
        "src/world/trf/trf_sha256.cpp"
        "src/world/trf/trf_file.cpp"
        "src/world/trf/trf_header.cpp"
        "src/world/trf/trf_slot.cpp"
        "src/world/trf/trf_lz4.cpp"
    )
    target_link_libraries(fuzz_trf_decode PRIVATE OpenSSL::Crypto)

    terila_add_fuzzer(fuzz_protocol "tests/fuzz/fuzz_protocol.cpp"
        ${TERILA_FUZZ_TEXT_SOURCES})
    target_link_libraries(fuzz_protocol PRIVATE simdjson::simdjson OpenSSL::Crypto)
    terila_add_fuzzer(fuzz_chunk "tests/fuzz/fuzz_chunk.cpp")

    terila_add_fuzzer(fuzz_plugin "tests/fuzz/fuzz_plugin.cpp")
    target_link_libraries(fuzz_plugin PRIVATE simdjson::simdjson)

    # The thread surface: run this one under TSan. It links the chunk pool, the world
    # generator, the region store with its writer thread and the logger, because those are
    # the pieces the server runs on more than one thread.
    terila_add_fuzzer(fuzz_threads
        "tests/fuzz/fuzz_threads.cpp"
        "src/data/input_store.cpp"
        "src/world/chunk_jobs.cpp"
    "src/world/villages.cpp"
        "src/world/column_build.cpp"
        "src/world/worldgen/gpu/density_device.cpp"
        "src/world/trf/trf_crc32c.cpp"
        "src/world/trf/trf_sha256.cpp"
        "src/world/trf/trf_file.cpp"
        "src/world/trf/trf_header.cpp"
        "src/world/trf/trf_slot.cpp"
        "src/world/trf/trf_lz4.cpp"
        "src/world/trf/trf_region.cpp"
        "src/world/trf/trf_store.cpp"
        "src/world/trf/persist_writer.cpp"
    )
    target_link_libraries(fuzz_threads PRIVATE OpenSSL::Crypto simdjson::simdjson
        terila_simd terila_asio)

    # Every parser in one binary: the per-parser targets keep their corpora apart, and this
    # one runs all of them over the same input for a single watch over the whole surface.
    # The thread target stays on its own: it is the TSan run, and its scenarios are a few
    # chunk generations per input, which would hold this binary's exec rate down.
    terila_add_fuzzer(all_fuzz
        "tests/fuzz/fuzz_all.cpp"
        ${TERILA_FUZZ_TEXT_SOURCES}
        "src/world/trf/trf_crc32c.cpp"
        "src/world/trf/trf_sha256.cpp"
        "src/world/trf/trf_file.cpp"
        "src/world/trf/trf_header.cpp"
        "src/world/trf/trf_slot.cpp"
        "src/world/trf/trf_lz4.cpp"
    )
    target_link_libraries(all_fuzz PRIVATE OpenSSL::Crypto simdjson::simdjson)

    # Build every fuzzer at once when the compile is the only thing being checked.
    add_custom_target(all_fuzz_targets
        COMMENT "Building every libFuzzer target"
        DEPENDS fuzz_nbt fuzz_trf_decode fuzz_protocol fuzz_chunk fuzz_plugin fuzz_threads
            all_fuzz)
endif()

# One binary over every suite: a single run covers the protocol, the world, NBT, the plugin
# gate and the storage format, so a change that spans them cannot pass five separate programs
# by accident. The per-suite targets stay, because a focused run still rebuilds far less.
add_executable(all_tests
    "tests/protocol/inbound_play_test.cpp"
    "tests/protocol/release_test.cpp"
    "tests/protocol/version_test.cpp"
    "tests/protocol/varint_test.cpp"
    "tests/protocol/string_test.cpp"
    "tests/protocol/packet_test.cpp"
    "tests/protocol/handshake_test.cpp"
    "tests/protocol/primitives_test.cpp"
    "tests/protocol/status_test.cpp"
    "tests/protocol/login_test.cpp"
    "tests/protocol/session_crypto_test.cpp"
    "src/network/session_crypto.cpp"
    "tests/protocol/uuid_test.cpp"
    "tests/protocol/components_test.cpp"
    "tests/protocol/chat_test.cpp"
    "tests/protocol/entity_test.cpp"
    "tests/protocol/player_state_test.cpp"
    "tests/protocol/experience_test.cpp"
    "tests/protocol/block_test.cpp"
    "tests/protocol/player_info_test.cpp"
    "tests/protocol/client_info_test.cpp"
    "tests/protocol/nbt_reader_test.cpp"
    "tests/protocol/player_hub_test.cpp"
    "tests/protocol/command_tree_test.cpp"
    "tests/protocol/snbt_test.cpp"
    "tests/protocol/item_parser_test.cpp"
    "tests/protocol/input_store_test.cpp"
    "tests/protocol/weather_sync_test.cpp"
    "tests/async/task_test.cpp"
    "tests/log/logger_test.cpp"
    "tests/commands/selector_test.cpp"
    "tests/commands/dispatch_test.cpp"
    "tests/commands/capability_test.cpp"
    "tests/commands/audit_verified_levels_test.cpp"
    "tests/commands/op_admin_test.cpp"
    "tests/nbt/nbt_tests.cpp"
    "tests/permissions/op_store_test.cpp"
    "src/permissions/op_store.cpp"
    "tests/plugin/plugin_host_test.cpp"
    "tests/plugin/sdk_test.cpp"
    "tests/world/block_break_test.cpp"
    "tests/world/boat_test.cpp"
    "tests/world/chunk_cache_test.cpp"
    "tests/world/chunk_jobs_test.cpp"
    "tests/world/chunk_timings_test.cpp"
    "tests/world/column_build_test.cpp"
    "tests/world/persist_writer_test.cpp"
    "tests/world/chunk_decoder_test.cpp"
    "tests/world/chunk_encoder_test.cpp"
    "tests/world/day_cycle_test.cpp"
    "tests/world/dimension_generator_test.cpp"
    "tests/world/experience_bottle_test.cpp"
    "tests/world/falling_blocks_test.cpp"
    "tests/world/fluid_flow_test.cpp"
    "tests/world/fuzz_smoke_test.cpp"
    "tests/world/advancements_test.cpp"
    "src/world/advancements.cpp"
    "tests/world/java_random_test.cpp"
    "tests/world/light_engine_test.cpp"
    "tests/world/mob_test.cpp"
    "tests/world/villager_test.cpp"
    "src/entity/mob_data.cpp"
    "src/entity/villager.cpp"
    "tests/world/enchanting_test.cpp"
    "tests/world/nether_portal_test.cpp"
    "tests/world/player_data_test.cpp"
    "tests/world/status_effect_test.cpp"
    "tests/world/redstone_test.cpp"
    "tests/world/relight_test.cpp"
    "tests/world/simd_test.cpp"
    "tests/world/structure_template_test.cpp"
    "tests/world/worldgen_feature_test.cpp"
    "tests/world/terrain_generator_test.cpp"
    "tests/world/trf_tests.cpp"
    "tests/config/runtime_config_test.cpp"
    "tests/fuzz/regression_tests.cpp"
    "src/item/components.cpp"
    "src/item/item_parser.cpp"
    "src/item/enchanting.cpp"
    "src/commands/registry.cpp"
    "src/commands/commands/time.cpp"
    "src/commands/commands/give.cpp"
    "src/commands/commands/enchant.cpp"
    "src/commands/commands/effect.cpp"
    "src/commands/commands/execute.cpp"
    "src/commands/commands/gamemode.cpp"
    "src/commands/commands/teleport.cpp"
    "src/commands/commands/summon.cpp"
    "src/commands/commands/msg.cpp"
    "src/commands/commands/kill.cpp"
    "src/commands/commands/say.cpp"
    "src/commands/commands/server_query.cpp"
    "src/commands/commands/edit.cpp"
    "src/commands/commands/world_state.cpp"
    "src/commands/commands/damage.cpp"
    "src/commands/commands/clone.cpp"
    "src/commands/commands/spawn_commands.cpp"
    "src/commands/commands/clear.cpp"
    "src/commands/commands/advancement.cpp"
    "src/commands/commands/server_control.cpp"
    "src/commands/commands/plugin_admin.cpp"
    "src/commands/commands/op_admin.cpp"
    "src/commands/commands/weather.cpp"
    "src/commands/commands/experience.cpp"
    "src/data/input_store.cpp"
    "src/config/runtime_config.cpp"
    "src/world/column_build.cpp"
    "src/world/chunk_jobs.cpp"
    "src/world/villages.cpp"
    "src/world/worldgen/gpu/density_device.cpp"
    "src/world/trf/persist_writer.cpp"
    "src/world/trf/trf_crc32c.cpp"
    "src/world/trf/trf_sha256.cpp"
    "src/world/trf/trf_file.cpp"
    "src/world/trf/trf_header.cpp"
    "src/world/trf/trf_slot.cpp"
    "src/world/trf/trf_lz4.cpp"
    "src/world/trf/trf_region.cpp"
    "src/world/trf/trf_store.cpp"
    "src/plugin/plugin_host.cpp"
    "src/plugin/host_state.cpp"
    "src/plugin/guest_abi.cpp"
    "src/plugin/plugin_imports.cpp"
    "src/plugin/plugin_runtime.cpp"
    "src/plugin/plugin_report.cpp"
    "src/plugin/plugin_state.cpp"
    "src/log/logger.cpp"
)

if(MSVC)
    target_compile_options(all_tests PRIVATE /utf-8)
endif()
if(WIN32)
    target_compile_definitions(all_tests PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)
endif()
if(CMAKE_CXX_COMPILER_ID MATCHES "Clang")
    target_compile_options(all_tests PRIVATE -Wno-character-conversion)
endif()
target_include_directories(all_tests PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}"
    "${CMAKE_CURRENT_SOURCE_DIR}/src"
    "${googletest_SOURCE_DIR}/googletest/include"
)
# The saved fuzz inputs are replayed from tests/fuzz/regressions, as in trf_tests.
target_compile_definitions(all_tests PRIVATE
    TERILA_TEST_DATA_DIR="${CMAKE_CURRENT_SOURCE_DIR}/tests")
target_link_libraries(all_tests PRIVATE GTest::gtest_main simdjson::simdjson
    terila_asio OpenSSL::Crypto terila_sdk)
terila_copy_runtime(all_tests)

# The suites check behaviour, not the console: one harness turns the log filter off before
# the first case runs, so a warning a case provokes on purpose cannot bury its result.
foreach(test_target protocol_tests nbt_tests permissions_tests chunk_tests plugin_tests trf_tests all_tests
        worldgen_tests)
    target_sources(${test_target} PRIVATE "tests/support/quiet_logging.cpp")
    target_link_libraries(${test_target} PRIVATE terila_simd)
endforeach()

enable_testing()
add_test(NAME protocol_tests COMMAND protocol_tests)
add_test(NAME nbt_tests COMMAND nbt_tests)
add_test(NAME chunk_tests    COMMAND chunk_tests)
add_test(NAME worldgen_tests COMMAND worldgen_tests)
add_test(NAME trf_tests      COMMAND trf_tests)
