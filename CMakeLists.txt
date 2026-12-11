cmake_minimum_required(VERSION 3.21)

project(ColecoLoco VERSION 0.2.0 LANGUAGES C)

include(CTest)
include(GNUInstallDirs)
include(CMakePackageConfigHelpers)
find_package(Python3 3.10 REQUIRED COMPONENTS Interpreter)

option(COLECO_ENABLE_ASAN "Instrument core and native contract tests with AddressSanitizer" OFF)
option(COLECO_ENABLE_UBSAN "Instrument core and native contract tests with UndefinedBehaviorSanitizer" OFF)

set(COLECO_SANITIZER_COMPILE_OPTIONS)
set(COLECO_SANITIZER_LINK_OPTIONS)
if(COLECO_ENABLE_ASAN OR COLECO_ENABLE_UBSAN)
    if(NOT CMAKE_C_COMPILER_ID MATCHES "^(GNU|Clang|AppleClang)$")
        message(FATAL_ERROR "ColecoLoco sanitizers require a GCC- or Clang-compatible C compiler")
    endif()
    if(COLECO_ENABLE_ASAN)
        list(APPEND COLECO_SANITIZER_COMPILE_OPTIONS -fsanitize=address)
        list(APPEND COLECO_SANITIZER_LINK_OPTIONS -fsanitize=address)
    endif()
    if(COLECO_ENABLE_UBSAN)
        list(APPEND COLECO_SANITIZER_COMPILE_OPTIONS -fsanitize=undefined -fno-sanitize-recover=undefined)
        list(APPEND COLECO_SANITIZER_LINK_OPTIONS -fsanitize=undefined -fno-sanitize-recover=undefined)
    endif()
    list(APPEND COLECO_SANITIZER_COMPILE_OPTIONS -fno-omit-frame-pointer)
endif()

if(CMAKE_INSTALL_PREFIX_INITIALIZED_TO_DEFAULT)
    set(CMAKE_INSTALL_PREFIX "${CMAKE_BINARY_DIR}/install" CACHE PATH "Install path" FORCE)
endif()

set(COLECO_GENERATED_DIR "${CMAKE_CURRENT_BINARY_DIR}/generated")
set(COLECO_FIXTURE_DIR "${COLECO_GENERATED_DIR}/fixtures")
set(COLECO_SHIM_INCLUDE "${COLECO_GENERATED_DIR}/shim.inc")
set(COLECO_SHIM_BIN "${COLECO_FIXTURE_DIR}/shim.bin")
set(COLECO_CARTRIDGE_BIN "${COLECO_FIXTURE_DIR}/cartridge.bin")
set(COLECO_CARTRIDGE_8K_BIN "${COLECO_FIXTURE_DIR}/cartridge-8k.bin")
set(COLECO_CARTRIDGE_16K_BIN "${COLECO_FIXTURE_DIR}/cartridge-16k.bin")
set(COLECO_CARTRIDGE_24K_BIN "${COLECO_FIXTURE_DIR}/cartridge-24k.bin")
set(COLECO_VIDEO_BIN "${COLECO_FIXTURE_DIR}/video.bin")
set(COLECO_VIDEO_SPRITES_BIN "${COLECO_FIXTURE_DIR}/video-sprites.bin")
set(COLECO_VIDEO_GRAPHICS_II_BIN "${COLECO_FIXTURE_DIR}/video-graphics-ii.bin")
set(COLECO_INPUT_BIN "${COLECO_FIXTURE_DIR}/input.bin")
set(COLECO_ADAPTER_INPUT_BIN "${COLECO_FIXTURE_DIR}/adapter-input.bin")
set(COLECO_ADAPTER_TEXT_BIN "${COLECO_FIXTURE_DIR}/adapter-text.bin")
set(COLECO_AV_BIN "${COLECO_FIXTURE_DIR}/av.bin")
set(COLECO_GAME_BIN "${COLECO_FIXTURE_DIR}/gem-grid.bin")
set(COLECO_GAME_COUNTER_WRAP_BIN "${COLECO_FIXTURE_DIR}/gem-grid-counter-wrap.bin")
set(COLECO_FIRMWARE_BIN "${COLECO_FIXTURE_DIR}/firmware.bin")
set(COLECO_FIRMWARE_ALT_BIN "${COLECO_FIXTURE_DIR}/firmware-alt.bin")
set(COLECO_BOOT_A_BIN "${COLECO_FIXTURE_DIR}/boot-a.bin")
set(COLECO_BOOT_B_BIN "${COLECO_FIXTURE_DIR}/boot-b.bin")
set(COLECO_FIRMWARE_LOOP_BIN "${COLECO_FIXTURE_DIR}/firmware-loop.bin")
set(COLECO_BOOT_BAD_SIGNATURE_BIN "${COLECO_FIXTURE_DIR}/boot-bad-signature.bin")
set(COLECO_BOOT_BAD_POINTER_BIN "${COLECO_FIXTURE_DIR}/boot-bad-pointer.bin")
set(COLECO_BOOT_LOOP_ENTRY_BIN "${COLECO_FIXTURE_DIR}/boot-loop-entry.bin")
set(COLECO_BIOS_LIKE_FIRMWARE_BIN "${COLECO_FIXTURE_DIR}/bios-like-firmware.bin")
set(COLECO_BIOS_LIKE_CART_BIN "${COLECO_FIXTURE_DIR}/bios-like-cart.bin")
set(COLECO_BIOS_LIKE_TEXT_FIRMWARE_BIN "${COLECO_FIXTURE_DIR}/bios-like-text-firmware.bin")
set(COLECO_BIOS_LIKE_BAD_HEADER_CART_BIN "${COLECO_FIXTURE_DIR}/bios-like-bad-header-cart.bin")
set(COLECO_BIOS_LIKE_NO_NMI_FIRMWARE_BIN "${COLECO_FIXTURE_DIR}/bios-like-no-nmi-firmware.bin")
set(COLECO_BIOS_LIKE_NO_NMI_CART_BIN "${COLECO_FIXTURE_DIR}/bios-like-no-nmi-cart.bin")
set(COLECO_GENERATED_MANIFEST "${COLECO_FIXTURE_DIR}/manifest.generated.json")
set(COLECO_DIAGNOSTIC_INSTALL_DIR "${CMAKE_INSTALL_DATADIR}/colecoloco/diagnostic")
set(COLECO_DIAGNOSTIC_DOCDIR "${COLECO_DIAGNOSTIC_INSTALL_DIR}/docs")
file(MAKE_DIRECTORY "${COLECO_GENERATED_DIR}")

if(CMAKE_SYSTEM_PROCESSOR)
    set(COLECO_TARGET_ARCHITECTURE "${CMAKE_SYSTEM_PROCESSOR}")
else()
    set(COLECO_TARGET_ARCHITECTURE "unknown")
endif()

configure_file(
    cmake/build-identity.json.in
    "${COLECO_GENERATED_DIR}/build-identity.json.in"
    @ONLY)
file(GENERATE
    OUTPUT "${COLECO_GENERATED_DIR}/$<CONFIG>/build-identity.json"
    INPUT "${COLECO_GENERATED_DIR}/build-identity.json.in")

add_custom_command(
    OUTPUT "${COLECO_SHIM_INCLUDE}" "${COLECO_SHIM_BIN}" "${COLECO_CARTRIDGE_BIN}"
           "${COLECO_CARTRIDGE_8K_BIN}" "${COLECO_CARTRIDGE_16K_BIN}"
           "${COLECO_CARTRIDGE_24K_BIN}"
           "${COLECO_VIDEO_BIN}" "${COLECO_VIDEO_SPRITES_BIN}"
           "${COLECO_VIDEO_GRAPHICS_II_BIN}"
           "${COLECO_INPUT_BIN}" "${COLECO_ADAPTER_INPUT_BIN}"
           "${COLECO_ADAPTER_TEXT_BIN}"
           "${COLECO_AV_BIN}" "${COLECO_GAME_BIN}"
           "${COLECO_GAME_COUNTER_WRAP_BIN}"
           "${COLECO_FIRMWARE_BIN}" "${COLECO_FIRMWARE_ALT_BIN}"
           "${COLECO_BOOT_A_BIN}" "${COLECO_BOOT_B_BIN}"
           "${COLECO_FIRMWARE_LOOP_BIN}" "${COLECO_BOOT_BAD_SIGNATURE_BIN}"
           "${COLECO_BOOT_BAD_POINTER_BIN}" "${COLECO_BOOT_LOOP_ENTRY_BIN}"
           "${COLECO_BIOS_LIKE_FIRMWARE_BIN}" "${COLECO_BIOS_LIKE_CART_BIN}"
           "${COLECO_BIOS_LIKE_TEXT_FIRMWARE_BIN}"
           "${COLECO_BIOS_LIKE_BAD_HEADER_CART_BIN}"
           "${COLECO_BIOS_LIKE_NO_NMI_FIRMWARE_BIN}"
           "${COLECO_BIOS_LIKE_NO_NMI_CART_BIN}"
           "${COLECO_GENERATED_MANIFEST}"
    COMMAND "${CMAKE_COMMAND}" -E make_directory "${COLECO_FIXTURE_DIR}"
    COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/fixtures/emit.py"
            --out-dir "${COLECO_FIXTURE_DIR}" --include "${COLECO_SHIM_INCLUDE}"
    DEPENDS
        "${CMAKE_CURRENT_SOURCE_DIR}/docs/gem-grid.md"
        "${CMAKE_CURRENT_SOURCE_DIR}/fixtures/emit.py"
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/consumer/av.c"
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/consumer/game.c"
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/consumer/boot.c"
    VERBATIM
    COMMENT "Generating original diagnostic and firmware boot fixtures"
)
add_custom_target(colecoloco_fixtures DEPENDS
    "${COLECO_SHIM_INCLUDE}" "${COLECO_SHIM_BIN}" "${COLECO_CARTRIDGE_BIN}"
    "${COLECO_CARTRIDGE_8K_BIN}" "${COLECO_CARTRIDGE_16K_BIN}"
    "${COLECO_CARTRIDGE_24K_BIN}"
    "${COLECO_VIDEO_BIN}" "${COLECO_VIDEO_SPRITES_BIN}"
    "${COLECO_VIDEO_GRAPHICS_II_BIN}"
    "${COLECO_INPUT_BIN}" "${COLECO_ADAPTER_INPUT_BIN}"
    "${COLECO_ADAPTER_TEXT_BIN}"
    "${COLECO_AV_BIN}"
    "${COLECO_GAME_BIN}"
    "${COLECO_GAME_COUNTER_WRAP_BIN}"
    "${COLECO_FIRMWARE_BIN}" "${COLECO_FIRMWARE_ALT_BIN}"
    "${COLECO_BOOT_A_BIN}" "${COLECO_BOOT_B_BIN}"
    "${COLECO_FIRMWARE_LOOP_BIN}" "${COLECO_BOOT_BAD_SIGNATURE_BIN}"
    "${COLECO_BOOT_BAD_POINTER_BIN}" "${COLECO_BOOT_LOOP_ENTRY_BIN}"
    "${COLECO_BIOS_LIKE_FIRMWARE_BIN}" "${COLECO_BIOS_LIKE_CART_BIN}"
    "${COLECO_BIOS_LIKE_TEXT_FIRMWARE_BIN}"
    "${COLECO_BIOS_LIKE_BAD_HEADER_CART_BIN}"
    "${COLECO_BIOS_LIKE_NO_NMI_FIRMWARE_BIN}"
    "${COLECO_BIOS_LIKE_NO_NMI_CART_BIN}"
    "${COLECO_GENERATED_MANIFEST}")

add_library(core STATIC src/core.c src/cpu_bus.c src/vdp.c src/input.c src/psg.c src/state.c)
add_dependencies(core colecoloco_fixtures)
add_library(ColecoLoco::core ALIAS core)
set_target_properties(core PROPERTIES
    EXPORT_NAME core
    C_STANDARD 11
    C_STANDARD_REQUIRED YES
    C_EXTENSIONS NO
    POSITION_INDEPENDENT_CODE YES
)
target_include_directories(core
    PUBLIC
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
        $<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>
    PRIVATE
        "${CMAKE_CURRENT_SOURCE_DIR}/src"
        "${CMAKE_CURRENT_SOURCE_DIR}/third_party/chips"
        "${COLECO_GENERATED_DIR}"
)
if(COLECO_SANITIZER_COMPILE_OPTIONS)
    target_compile_options(core PRIVATE ${COLECO_SANITIZER_COMPILE_OPTIONS})
    target_link_options(core INTERFACE ${COLECO_SANITIZER_LINK_OPTIONS})
endif()

install(TARGETS core EXPORT ColecoLocoTargets
    ARCHIVE DESTINATION "${CMAKE_INSTALL_LIBDIR}"
    INCLUDES DESTINATION "${CMAKE_INSTALL_INCLUDEDIR}")
install(FILES include/colecoloco.h DESTINATION "${CMAKE_INSTALL_INCLUDEDIR}")
install(EXPORT ColecoLocoTargets
    FILE ColecoLocoTargets.cmake
    NAMESPACE ColecoLoco::
    DESTINATION "${CMAKE_INSTALL_LIBDIR}/cmake/ColecoLoco")

configure_package_config_file(
    cmake/ColecoLocoConfig.cmake.in
    "${CMAKE_CURRENT_BINARY_DIR}/ColecoLocoConfig.cmake"
    INSTALL_DESTINATION "${CMAKE_INSTALL_LIBDIR}/cmake/ColecoLoco"
    PATH_VARS COLECO_DIAGNOSTIC_INSTALL_DIR)
write_basic_package_version_file(
    "${CMAKE_CURRENT_BINARY_DIR}/ColecoLocoConfigVersion.cmake"
    VERSION "${PROJECT_VERSION}"
    COMPATIBILITY ExactVersion)
install(FILES
    "${CMAKE_CURRENT_BINARY_DIR}/ColecoLocoConfig.cmake"
    "${CMAKE_CURRENT_BINARY_DIR}/ColecoLocoConfigVersion.cmake"
    DESTINATION "${CMAKE_INSTALL_LIBDIR}/cmake/ColecoLoco")

install(FILES
    "${COLECO_SHIM_BIN}"
    "${COLECO_CARTRIDGE_BIN}"
    "${COLECO_CARTRIDGE_8K_BIN}"
    "${COLECO_CARTRIDGE_16K_BIN}"
    "${COLECO_CARTRIDGE_24K_BIN}"
    "${COLECO_VIDEO_BIN}"
    "${COLECO_VIDEO_SPRITES_BIN}"
    "${COLECO_VIDEO_GRAPHICS_II_BIN}"
    "${COLECO_INPUT_BIN}"
    "${COLECO_ADAPTER_INPUT_BIN}"
    "${COLECO_ADAPTER_TEXT_BIN}"
    "${COLECO_AV_BIN}"
    "${COLECO_GAME_BIN}"
    "${COLECO_GAME_COUNTER_WRAP_BIN}"
    "${COLECO_FIRMWARE_BIN}"
    "${COLECO_FIRMWARE_ALT_BIN}"
    "${COLECO_BOOT_A_BIN}"
    "${COLECO_BOOT_B_BIN}"
    "${COLECO_FIRMWARE_LOOP_BIN}"
    "${COLECO_BOOT_BAD_SIGNATURE_BIN}"
    "${COLECO_BOOT_BAD_POINTER_BIN}"
    "${COLECO_BOOT_LOOP_ENTRY_BIN}"
    "${COLECO_BIOS_LIKE_FIRMWARE_BIN}"
    "${COLECO_BIOS_LIKE_CART_BIN}"
    "${COLECO_BIOS_LIKE_TEXT_FIRMWARE_BIN}"
    "${COLECO_BIOS_LIKE_BAD_HEADER_CART_BIN}"
    "${COLECO_BIOS_LIKE_NO_NMI_FIRMWARE_BIN}"
    "${COLECO_BIOS_LIKE_NO_NMI_CART_BIN}"
    "${CMAKE_CURRENT_SOURCE_DIR}/fixtures/manifest.json"
    "${COLECO_GENERATED_MANIFEST}"
    DESTINATION "${COLECO_DIAGNOSTIC_INSTALL_DIR}")
install(FILES
    "${COLECO_GENERATED_DIR}/$<CONFIG>/build-identity.json"
    "${CMAKE_CURRENT_SOURCE_DIR}/third_party/NOTICE.z80"
    "${CMAKE_CURRENT_SOURCE_DIR}/fixtures/LOCAL-USE.md"
    DESTINATION "${COLECO_DIAGNOSTIC_INSTALL_DIR}")
install(FILES
    "${CMAKE_CURRENT_SOURCE_DIR}/third_party/manifest.json"
    DESTINATION "${COLECO_DIAGNOSTIC_INSTALL_DIR}/third_party")
install(FILES
    "${CMAKE_CURRENT_SOURCE_DIR}/fixtures/emit.py"
    DESTINATION "${COLECO_DIAGNOSTIC_INSTALL_DIR}/sources/fixtures")
install(FILES
    "${CMAKE_CURRENT_SOURCE_DIR}/tests/consumer/CMakeLists.txt"
    "${CMAKE_CURRENT_SOURCE_DIR}/tests/consumer/main.c"
    "${CMAKE_CURRENT_SOURCE_DIR}/tests/consumer/video.c"
    "${CMAKE_CURRENT_SOURCE_DIR}/tests/consumer/input.c"
    "${CMAKE_CURRENT_SOURCE_DIR}/tests/consumer/av.c"
    "${CMAKE_CURRENT_SOURCE_DIR}/tests/consumer/game.c"
    "${CMAKE_CURRENT_SOURCE_DIR}/tests/consumer/boot.c"
    DESTINATION "${COLECO_DIAGNOSTIC_INSTALL_DIR}/sources/tests/consumer")
install(FILES
    "${CMAKE_CURRENT_SOURCE_DIR}/docs/native-api.md"
    "${CMAKE_CURRENT_SOURCE_DIR}/docs/verification.md"
    "${CMAKE_CURRENT_SOURCE_DIR}/docs/gem-grid.md"
    "${CMAKE_CURRENT_SOURCE_DIR}/docs/supported-behavior.md"
    DESTINATION "${COLECO_DIAGNOSTIC_DOCDIR}")

if(BUILD_TESTING)
    target_compile_definitions(core PRIVATE COLECO_ENABLE_TEST_SEAMS=1)

    add_test(NAME installed.tracer
        COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tools/check.py"
            --installed-tracer
            --build-dir "${CMAKE_CURRENT_BINARY_DIR}"
            --fixture "${COLECO_CARTRIDGE_BIN}"
            --video-fixture "${COLECO_VIDEO_BIN}"
            --input-fixture "${COLECO_INPUT_BIN}"
            --av-fixture "${COLECO_AV_BIN}"
            --consumer-source "${CMAKE_CURRENT_SOURCE_DIR}/tests/consumer"
            --evidence "${CMAKE_CURRENT_BINARY_DIR}/installed-tracer.json")

    add_executable(test_api tests/test_api.c)
    target_link_libraries(test_api PRIVATE ColecoLoco::core)
    target_include_directories(test_api PRIVATE
        "${CMAKE_CURRENT_SOURCE_DIR}/src"
        "${CMAKE_CURRENT_SOURCE_DIR}/third_party/chips")
    target_compile_definitions(test_api PRIVATE COLECO_ENABLE_TEST_SEAMS=1)
    if(COLECO_SANITIZER_COMPILE_OPTIONS)
        target_compile_options(test_api PRIVATE ${COLECO_SANITIZER_COMPILE_OPTIONS})
    endif()
    set_target_properties(test_api PROPERTIES
        C_STANDARD 11
        C_STANDARD_REQUIRED YES
        C_EXTENSIONS NO)
    add_test(NAME api.contract COMMAND test_api "${COLECO_CARTRIDGE_BIN}")

    add_executable(test_boot tests/consumer/boot.c)
    target_link_libraries(test_boot PRIVATE ColecoLoco::core)
    if(COLECO_SANITIZER_COMPILE_OPTIONS)
        target_compile_options(test_boot PRIVATE ${COLECO_SANITIZER_COMPILE_OPTIONS})
        target_link_options(test_boot PRIVATE ${COLECO_SANITIZER_LINK_OPTIONS})
    endif()
    set_target_properties(test_boot PROPERTIES
        C_STANDARD 11
        C_STANDARD_REQUIRED YES
        C_EXTENSIONS NO)
    add_test(NAME boot.contract COMMAND test_boot "${COLECO_FIXTURE_DIR}")

    add_executable(test_game tests/consumer/game.c)
    target_link_libraries(test_game PRIVATE ColecoLoco::core)
    if(COLECO_SANITIZER_COMPILE_OPTIONS)
        target_compile_options(test_game PRIVATE ${COLECO_SANITIZER_COMPILE_OPTIONS})
        target_link_options(test_game PRIVATE ${COLECO_SANITIZER_LINK_OPTIONS})
    endif()
    set_target_properties(test_game PROPERTIES
        C_STANDARD 11
        C_STANDARD_REQUIRED YES
        C_EXTENSIONS NO)
    add_test(NAME game.contract COMMAND test_game "${COLECO_FIXTURE_DIR}")

    add_executable(test_bus tests/test_bus.c)
    target_link_libraries(test_bus PRIVATE ColecoLoco::core)
    target_include_directories(test_bus PRIVATE
        "${CMAKE_CURRENT_SOURCE_DIR}/src"
        "${CMAKE_CURRENT_SOURCE_DIR}/third_party/chips")
    target_compile_definitions(test_bus PRIVATE COLECO_ENABLE_TEST_SEAMS=1)
    if(COLECO_SANITIZER_COMPILE_OPTIONS)
        target_compile_options(test_bus PRIVATE ${COLECO_SANITIZER_COMPILE_OPTIONS})
    endif()
    set_target_properties(test_bus PROPERTIES
        C_STANDARD 11
        C_STANDARD_REQUIRED YES
        C_EXTENSIONS NO)
    add_test(NAME bus.contract COMMAND test_bus)

    add_test(NAME harness.contract
        COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_runner.py" --unit)

    add_executable(test_vdp tests/test_vdp.c tests/state_support.c)
    target_link_libraries(test_vdp PRIVATE ColecoLoco::core)
    target_include_directories(test_vdp PRIVATE
        "${CMAKE_CURRENT_SOURCE_DIR}/src"
        "${CMAKE_CURRENT_SOURCE_DIR}/tests"
        "${CMAKE_CURRENT_SOURCE_DIR}/third_party/chips")
    target_compile_definitions(test_vdp PRIVATE COLECO_ENABLE_TEST_SEAMS=1)
    if(COLECO_SANITIZER_COMPILE_OPTIONS)
        target_compile_options(test_vdp PRIVATE ${COLECO_SANITIZER_COMPILE_OPTIONS})
    endif()
    set_target_properties(test_vdp PROPERTIES
        C_STANDARD 11
        C_STANDARD_REQUIRED YES
        C_EXTENSIONS NO)
    add_test(NAME vdp.contract COMMAND test_vdp "${COLECO_VIDEO_BIN}")

    add_executable(test_input tests/test_input.c)
    target_link_libraries(test_input PRIVATE ColecoLoco::core)
    target_include_directories(test_input PRIVATE
        "${CMAKE_CURRENT_SOURCE_DIR}/src"
        "${CMAKE_CURRENT_SOURCE_DIR}/third_party/chips")
    target_compile_definitions(test_input PRIVATE COLECO_ENABLE_TEST_SEAMS=1)
    if(COLECO_SANITIZER_COMPILE_OPTIONS)
        target_compile_options(test_input PRIVATE ${COLECO_SANITIZER_COMPILE_OPTIONS})
    endif()
    set_target_properties(test_input PROPERTIES
        C_STANDARD 11
        C_STANDARD_REQUIRED YES
        C_EXTENSIONS NO)
    add_test(NAME input.contract COMMAND test_input "${COLECO_INPUT_BIN}")

    add_executable(test_psg tests/test_psg.c)
    target_link_libraries(test_psg PRIVATE ColecoLoco::core)
    target_include_directories(test_psg PRIVATE
        "${CMAKE_CURRENT_SOURCE_DIR}/src"
        "${CMAKE_CURRENT_SOURCE_DIR}/third_party/chips")
    target_compile_definitions(test_psg PRIVATE COLECO_ENABLE_TEST_SEAMS=1)
    if(COLECO_SANITIZER_COMPILE_OPTIONS)
        target_compile_options(test_psg PRIVATE ${COLECO_SANITIZER_COMPILE_OPTIONS})
    endif()
    set_target_properties(test_psg PROPERTIES
        C_STANDARD 11
        C_STANDARD_REQUIRED YES
        C_EXTENSIONS NO)
    add_test(NAME psg.contract COMMAND test_psg)

    add_executable(test_replay tests/test_replay.c)
    target_link_libraries(test_replay PRIVATE ColecoLoco::core)
    target_include_directories(test_replay PRIVATE
        "${CMAKE_CURRENT_SOURCE_DIR}/src"
        "${CMAKE_CURRENT_SOURCE_DIR}/third_party/chips")
    target_compile_definitions(test_replay PRIVATE COLECO_ENABLE_TEST_SEAMS=1)
    if(COLECO_SANITIZER_COMPILE_OPTIONS)
        target_compile_options(test_replay PRIVATE ${COLECO_SANITIZER_COMPILE_OPTIONS})
    endif()
    set_target_properties(test_replay PROPERTIES
        C_STANDARD 11
        C_STANDARD_REQUIRED YES
        C_EXTENSIONS NO)
    add_test(NAME replay.contract COMMAND test_replay "${COLECO_AV_BIN}")

    add_executable(test_state tests/test_state.c tests/state_support.c)
    target_link_libraries(test_state PRIVATE ColecoLoco::core)
    target_include_directories(test_state PRIVATE
        "${CMAKE_CURRENT_SOURCE_DIR}/src"
        "${CMAKE_CURRENT_SOURCE_DIR}/tests"
        "${CMAKE_CURRENT_SOURCE_DIR}/third_party/chips")
    target_compile_definitions(test_state PRIVATE COLECO_ENABLE_TEST_SEAMS=1)
    if(COLECO_SANITIZER_COMPILE_OPTIONS)
        target_compile_options(test_state PRIVATE ${COLECO_SANITIZER_COMPILE_OPTIONS})
        target_link_options(test_state PRIVATE ${COLECO_SANITIZER_LINK_OPTIONS})
    endif()
    set_target_properties(test_state PROPERTIES
        C_STANDARD 11
        C_STANDARD_REQUIRED YES
        C_EXTENSIONS NO)
    add_test(NAME state.contract COMMAND test_state)

    add_executable(test_vdp_work tests/test_vdp_work.c)
    target_link_libraries(test_vdp_work PRIVATE ColecoLoco::core)
    target_include_directories(test_vdp_work PRIVATE
        "${CMAKE_CURRENT_SOURCE_DIR}/src"
        "${CMAKE_CURRENT_SOURCE_DIR}/third_party/chips")
    target_compile_definitions(test_vdp_work PRIVATE COLECO_ENABLE_TEST_SEAMS=1)
    if(COLECO_SANITIZER_COMPILE_OPTIONS)
        target_compile_options(test_vdp_work PRIVATE ${COLECO_SANITIZER_COMPILE_OPTIONS})
        target_link_options(test_vdp_work PRIVATE ${COLECO_SANITIZER_LINK_OPTIONS})
    endif()
    set_target_properties(test_vdp_work PROPERTIES
        C_STANDARD 11
        C_STANDARD_REQUIRED YES
        C_EXTENSIONS NO)
    add_test(NAME vdp.work COMMAND test_vdp_work normal
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/sprite-stress-v1.json")
    add_test(NAME vdp.work_naive COMMAND test_vdp_work naive
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/sprite-stress-v1.json")

    add_executable(test_cartridge tests/test_cartridge.c)
    target_link_libraries(test_cartridge PRIVATE ColecoLoco::core)
    target_include_directories(test_cartridge PRIVATE
        "${CMAKE_CURRENT_SOURCE_DIR}/src"
        "${CMAKE_CURRENT_SOURCE_DIR}/third_party/chips")
    target_compile_definitions(test_cartridge PRIVATE COLECO_ENABLE_TEST_SEAMS=1)
    if(COLECO_SANITIZER_COMPILE_OPTIONS)
        target_compile_options(test_cartridge PRIVATE ${COLECO_SANITIZER_COMPILE_OPTIONS})
    endif()
    set_target_properties(test_cartridge PROPERTIES
        C_STANDARD 11
        C_STANDARD_REQUIRED YES
        C_EXTENSIONS NO)
    add_test(NAME cartridge.contract COMMAND test_cartridge "${COLECO_CARTRIDGE_BIN}")

    add_executable(test_bios tests/test_bios.c)
    target_link_libraries(test_bios PRIVATE ColecoLoco::core)
    target_compile_definitions(test_bios PRIVATE COLECO_ENABLE_TEST_SEAMS=1)
    if(COLECO_SANITIZER_COMPILE_OPTIONS)
        target_compile_options(test_bios PRIVATE ${COLECO_SANITIZER_COMPILE_OPTIONS})
        target_link_options(test_bios PRIVATE ${COLECO_SANITIZER_LINK_OPTIONS})
    endif()
    set_target_properties(test_bios PROPERTIES
        C_STANDARD 11
        C_STANDARD_REQUIRED YES
        C_EXTENSIONS NO)
    add_test(NAME bios.contract COMMAND test_bios "${COLECO_FIXTURE_DIR}")

    if(COLECO_ENABLE_UBSAN)
        add_executable(test_ubsan_fault_control tests/test_ubsan_fault_control.c)
        target_compile_options(test_ubsan_fault_control PRIVATE ${COLECO_SANITIZER_COMPILE_OPTIONS})
        target_link_options(test_ubsan_fault_control PRIVATE ${COLECO_SANITIZER_LINK_OPTIONS})
        set_target_properties(test_ubsan_fault_control PROPERTIES
            C_STANDARD 11
            C_STANDARD_REQUIRED YES
            C_EXTENSIONS NO)
    endif()
endif()
