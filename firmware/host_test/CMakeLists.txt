cmake_minimum_required(VERSION 3.22)
project(deckbridge_host_test C)

set(CMAKE_C_STANDARD 17)
set(CMAKE_C_STANDARD_REQUIRED ON)
add_compile_options(-Wall -Wextra -Werror -Wconversion -Wno-sign-conversion -fsanitize=address,undefined
                    -fno-sanitize-recover=undefined -fno-omit-frame-pointer)
add_link_options(-fsanitize=address,undefined)

include(FetchContent)
FetchContent_Declare(unity GIT_REPOSITORY https://github.com/ThrowTheSwitch/Unity.git GIT_TAG v2.6.1)
# the version of firmware/dependencies.lock; only its one source file, not its CMake project
FetchContent_Declare(cjson GIT_REPOSITORY https://github.com/DaveGamble/cJSON.git GIT_TAG v1.7.19 SOURCE_SUBDIR none)
FetchContent_MakeAvailable(unity cjson)

add_subdirectory(../components/db_core db_core)

enable_testing()
foreach(t test_regions test_proto test_elgato test_image test_cora test_screen test_dns test_ptable test_evring test_improv test_version test_slots test_stuck test_wake test_wlan test_cert test_passkey test_client test_matter test_stream test_arena test_steps)
    add_executable(${t} ${t}.c)
    target_link_libraries(${t} db_core unity)
    add_test(NAME ${t} COMMAND ${t})
endforeach()

add_executable(test_vectors test_vectors.c)
target_compile_definitions(test_vectors PRIVATE VECTORS="${CMAKE_CURRENT_SOURCE_DIR}/vectors")
target_link_libraries(test_vectors db_core unity)
add_test(NAME test_vectors COMMAND test_vectors)

add_executable(test_tones test_tones.c)
target_link_libraries(test_tones db_core unity m)
add_test(NAME test_tones COMMAND test_tones)

add_executable(test_sat test_sat.c)
target_link_libraries(test_sat db_core unity z)
add_test(NAME test_sat COMMAND test_sat)

add_executable(test_input test_input.c ../components/db_web/input.c ${cjson_SOURCE_DIR}/cJSON.c)
set_source_files_properties(${cjson_SOURCE_DIR}/cJSON.c PROPERTIES COMPILE_OPTIONS -w)
target_include_directories(test_input PRIVATE ../components/db_web ${cjson_SOURCE_DIR})
target_link_libraries(test_input db_core unity)
add_test(NAME test_input COMMAND test_input)

set(ui ../components/db_ui)
add_executable(test_mirabox test_mirabox.c)
target_link_libraries(test_mirabox db_core unity)
add_test(NAME test_mirabox COMMAND test_mirabox)

add_executable(test_ui test_ui.c ${ui}/screens.c ${ui}/render.c ${ui}/canvas.c ${ui}/font_data.c)
target_include_directories(test_ui PRIVATE ${ui})
target_compile_definitions(test_ui PRIVATE UI_OUT="${CMAKE_BINARY_DIR}/ui")
target_link_libraries(test_ui db_core unity m)
add_test(NAME test_ui COMMAND test_ui)

add_executable(test_decks test_decks.c deck_emu.c)
target_link_libraries(test_decks db_core)
add_test(NAME test_decks COMMAND test_decks)

add_executable(test_fuzz test_fuzz.c deck_emu.c)
target_link_libraries(test_fuzz db_core z)
add_test(NAME test_fuzz COMMAND test_fuzz)

add_executable(test_trace test_trace.c ../components/db_log/trace.c)
target_include_directories(test_trace PRIVATE ../components/db_log/include stub)
target_link_libraries(test_trace unity pthread)
add_test(NAME test_trace COMMAND test_trace)
