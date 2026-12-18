cmake_minimum_required(VERSION 3.21)
project(ColecoLocoInstalledConsumer LANGUAGES C)

option(COLECO_BUILD_BENCHMARK
    "Build the optional installed-package correctness benchmark"
    OFF)

find_package(ColecoLoco CONFIG REQUIRED)
if(NOT TARGET ColecoLoco::core)
    message(FATAL_ERROR "ColecoLoco::core was not exported by the installed package")
endif()

add_executable(colecoloco_consumer main.c)
target_link_libraries(colecoloco_consumer PRIVATE ColecoLoco::core)
set_target_properties(colecoloco_consumer PROPERTIES
    C_STANDARD 11
    C_STANDARD_REQUIRED YES
    C_EXTENSIONS NO)

add_executable(colecoloco_video_consumer video.c)
target_link_libraries(colecoloco_video_consumer PRIVATE ColecoLoco::core)
set_target_properties(colecoloco_video_consumer PROPERTIES
    C_STANDARD 11
    C_STANDARD_REQUIRED YES
    C_EXTENSIONS NO)

add_executable(colecoloco_input_consumer input.c)
target_link_libraries(colecoloco_input_consumer PRIVATE ColecoLoco::core)
set_target_properties(colecoloco_input_consumer PROPERTIES
    C_STANDARD 11
    C_STANDARD_REQUIRED YES
    C_EXTENSIONS NO)

add_executable(colecoloco_av_consumer av.c)
target_link_libraries(colecoloco_av_consumer PRIVATE ColecoLoco::core)
set_target_properties(colecoloco_av_consumer PROPERTIES
    C_STANDARD 11
    C_STANDARD_REQUIRED YES
    C_EXTENSIONS NO)

add_executable(colecoloco_boot_consumer boot.c)
target_link_libraries(colecoloco_boot_consumer PRIVATE ColecoLoco::core)
set_target_properties(colecoloco_boot_consumer PROPERTIES
    C_STANDARD 11
    C_STANDARD_REQUIRED YES
    C_EXTENSIONS NO)

add_executable(colecoloco_game_consumer game.c)
target_link_libraries(colecoloco_game_consumer PRIVATE ColecoLoco::core)
set_target_properties(colecoloco_game_consumer PROPERTIES
    C_STANDARD 11
    C_STANDARD_REQUIRED YES
    C_EXTENSIONS NO)

add_executable(colecoloco_relay_consumer relay.c)
target_link_libraries(colecoloco_relay_consumer PRIVATE ColecoLoco::core)
set_target_properties(colecoloco_relay_consumer PROPERTIES
    C_STANDARD 11
    C_STANDARD_REQUIRED YES
    C_EXTENSIONS NO)

add_executable(colecoloco_probe_fixture_consumer probe_fixtures.c)
target_link_libraries(colecoloco_probe_fixture_consumer PRIVATE ColecoLoco::core)
set_target_properties(colecoloco_probe_fixture_consumer PROPERTIES
    C_STANDARD 11
    C_STANDARD_REQUIRED YES
    C_EXTENSIONS NO)

if(COLECO_BUILD_BENCHMARK)
    add_executable(colecoloco_benchmark benchmark.c)
    target_link_libraries(colecoloco_benchmark PRIVATE ColecoLoco::core)
    set_target_properties(colecoloco_benchmark PROPERTIES
        C_STANDARD 11
        C_STANDARD_REQUIRED YES
        C_EXTENSIONS NO)
endif()
