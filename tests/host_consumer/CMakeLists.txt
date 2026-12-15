cmake_minimum_required(VERSION 3.21)
project(ColecoLocoHostConsumer LANGUAGES C)

# Built only against an installed package; never part of the ColecoLoco build.
find_package(ColecoLoco CONFIG REQUIRED)

add_executable(colecoloco_host host.c)
target_link_libraries(colecoloco_host PRIVATE ColecoLoco::core)
set_target_properties(colecoloco_host PROPERTIES
    C_STANDARD 11
    C_STANDARD_REQUIRED YES
    C_EXTENSIONS NO)
if(CMAKE_C_COMPILER_ID MATCHES "GNU|Clang")
    target_compile_options(colecoloco_host PRIVATE -Wall -Wextra -Werror)
endif()
