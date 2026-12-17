cmake_minimum_required(VERSION 3.21)
project(ColecoLocoCompatibility LANGUAGES C)

find_package(ColecoLoco CONFIG REQUIRED PATHS "${COLECO_INSTALL}" NO_DEFAULT_PATH)
add_executable(colecoloco_replay replay.c)
target_link_libraries(colecoloco_replay PRIVATE ColecoLoco::core)
set_target_properties(colecoloco_replay PROPERTIES
    C_STANDARD 11
    C_STANDARD_REQUIRED YES
    C_EXTENSIONS NO
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin/$<CONFIG>")
