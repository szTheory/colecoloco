cmake_minimum_required(VERSION 3.21)

# Throwaway parent project for the embedding checks in tools/check.py. It owns
# its testing, install prefix and install set; ColecoLoco must change none of them.
project(ColecoEmbedParent LANGUAGES C)

include(CTest)

# With a source tree the parent embeds it; without one it consumes an install.
set(COLECOLOCO_SOURCE_DIR "" CACHE PATH "ColecoLoco source tree to embed")
if(COLECOLOCO_SOURCE_DIR)
    set(PARENT_PREFIX_BEFORE "${CMAKE_INSTALL_PREFIX}")
    # No EXCLUDE_FROM_ALL: every target ColecoLoco defines here is built.
    add_subdirectory("${COLECOLOCO_SOURCE_DIR}" colecoloco)
    set(COLECOLOCO_CHIPS_DIR "${COLECOLOCO_SOURCE_DIR}/third_party/chips")
    file(WRITE "${CMAKE_CURRENT_BINARY_DIR}/prefix.txt"
        "${PARENT_PREFIX_BEFORE}\n${CMAKE_INSTALL_PREFIX}\n")
else()
    set(COLECOLOCO_CHIPS_DIR "" CACHE PATH "Directory of the vendored z80.h")
    find_package(ColecoLoco CONFIG REQUIRED)
endif()

# z80_twin.c is a second Z80 implementation in the same link.
add_executable(parent_app main.c z80_twin.c)
target_include_directories(parent_app PRIVATE "${COLECOLOCO_CHIPS_DIR}")
target_link_libraries(parent_app PRIVATE ColecoLoco::core)
set_target_properties(parent_app PROPERTIES
    C_STANDARD 11
    C_STANDARD_REQUIRED YES
    C_EXTENSIONS NO)
add_test(NAME parent.smoke COMMAND parent_app)
install(TARGETS parent_app RUNTIME DESTINATION bin)
