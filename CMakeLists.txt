cmake_minimum_required(VERSION 3.21)

project(ColecoLoco VERSION 0.8.0 LANGUAGES C)

# Tests, tools, install rules and packaging belong to a top-level build only. A
# parent that adds this directory gets the library and nothing else.
set(COLECOLOCO_TOP_LEVEL ${PROJECT_IS_TOP_LEVEL})
if(COLECOLOCO_TOP_LEVEL)
    include(CTest)
    include(GNUInstallDirs)
    include(CMakePackageConfigHelpers)
endif()

# Diagnostics (fixtures, probe, build identity and their install rules) need
# Python. A library-only build needs only CMake and a C compiler.
option(COLECOLOCO_BUILD_DIAGNOSTICS "Build and install diagnostics without BUILD_TESTING" OFF)
set(COLECOLOCO_DIAGNOSTICS OFF)
if(COLECOLOCO_TOP_LEVEL AND (BUILD_TESTING OR COLECOLOCO_BUILD_DIAGNOSTICS))
    set(COLECOLOCO_DIAGNOSTICS ON)
endif()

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
    # -O1 keeps the instrumented game workload short; a later -O wins over the
    # build type's flags. Both planted-fault controls must still fail.
    list(APPEND COLECO_SANITIZER_COMPILE_OPTIONS -fno-omit-frame-pointer -O1)
endif()

if(COLECOLOCO_TOP_LEVEL AND CMAKE_INSTALL_PREFIX_INITIALIZED_TO_DEFAULT)
    set(CMAKE_INSTALL_PREFIX "${CMAKE_BINARY_DIR}/install" CACHE PATH "Install path" FORCE)
endif()

set(COLECO_DIAGNOSTIC_INSTALL_DIR "${CMAKE_INSTALL_DATADIR}/colecoloco/diagnostic")
set(COLECO_DIAGNOSTIC_DOCDIR "${COLECO_DIAGNOSTIC_INSTALL_DIR}/docs")

if(COLECOLOCO_DIAGNOSTICS)
    find_package(Python3 3.10 REQUIRED COMPONENTS Interpreter)
    set(COLECO_GENERATED_DIR "${CMAKE_CURRENT_BINARY_DIR}/generated")
    set(COLECO_FIXTURE_DIR "${COLECO_GENERATED_DIR}/fixtures")
    # The library compiles the checked-in src/shim.inc; tools/check.py requires this
    # regenerated copy to match it byte for byte.
    set(COLECO_SHIM_INCLUDE "${COLECO_GENERATED_DIR}/shim.inc")
    set(COLECO_SHIM_BIN "${COLECO_FIXTURE_DIR}/shim.bin")
    set(COLECO_CARTRIDGE_BIN "${COLECO_FIXTURE_DIR}/cartridge.bin")
    set(COLECO_CARTRIDGE_8K_BIN "${COLECO_FIXTURE_DIR}/cartridge-8k.bin")
    set(COLECO_CARTRIDGE_16K_BIN "${COLECO_FIXTURE_DIR}/cartridge-16k.bin")
    set(COLECO_CARTRIDGE_24K_BIN "${COLECO_FIXTURE_DIR}/cartridge-24k.bin")
    set(COLECO_CARTRIDGE_MEGACART_BIN "${COLECO_FIXTURE_DIR}/cartridge-megacart-64k.bin")
    set(COLECO_VIDEO_BIN "${COLECO_FIXTURE_DIR}/video.bin")
    set(COLECO_VIDEO_SPRITES_BIN "${COLECO_FIXTURE_DIR}/video-sprites.bin")
    set(COLECO_VIDEO_GRAPHICS_II_BIN "${COLECO_FIXTURE_DIR}/video-graphics-ii.bin")
    set(COLECO_INPUT_BIN "${COLECO_FIXTURE_DIR}/input.bin")
    set(COLECO_ADAPTER_INPUT_BIN "${COLECO_FIXTURE_DIR}/adapter-input.bin")
    set(COLECO_ADAPTER_REFUSED_BIN "${COLECO_FIXTURE_DIR}/adapter-refused.bin")
    set(COLECO_AV_BIN "${COLECO_FIXTURE_DIR}/av.bin")
    set(COLECO_RELAY_BIN "${COLECO_FIXTURE_DIR}/signal-relay.bin")
    set(COLECO_GAME_BIN "${COLECO_FIXTURE_DIR}/gem-grid.bin")
    set(COLECO_GAME_COUNTER_WRAP_BIN "${COLECO_FIXTURE_DIR}/gem-grid-counter-wrap.bin")
    set(COLECO_PROBE_STATIC_BIN "${COLECO_FIXTURE_DIR}/probe-static.bin")
    set(COLECO_PROBE_RESPONSIVE_BIN "${COLECO_FIXTURE_DIR}/probe-responsive.bin")
    set(COLECO_PROBE_ANIMATED_BIN "${COLECO_FIXTURE_DIR}/probe-animated.bin")
    set(COLECO_PROBE_SCAN_DIR "${COLECO_FIXTURE_DIR}/probe-scan")
    set(COLECO_PROBE_SCAN_STATIC_BIN "${COLECO_PROBE_SCAN_DIR}/probe-static.bin")
    set(COLECO_PROBE_SCAN_RESPONSIVE_BIN "${COLECO_PROBE_SCAN_DIR}/probe-responsive.bin")
    set(COLECO_PROBE_SCAN_ANIMATED_BIN "${COLECO_PROBE_SCAN_DIR}/probe-animated.bin")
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
    set(COLECO_BIOS_LIKE_REFUSED_FIRMWARE_BIN "${COLECO_FIXTURE_DIR}/bios-like-refused-firmware.bin")
    set(COLECO_BIOS_LIKE_BAD_HEADER_CART_BIN "${COLECO_FIXTURE_DIR}/bios-like-bad-header-cart.bin")
    set(COLECO_BIOS_LIKE_NO_NMI_FIRMWARE_BIN "${COLECO_FIXTURE_DIR}/bios-like-no-nmi-firmware.bin")
    set(COLECO_BIOS_LIKE_NO_NMI_CART_BIN "${COLECO_FIXTURE_DIR}/bios-like-no-nmi-cart.bin")
    set(COLECO_GENERATED_MANIFEST "${COLECO_FIXTURE_DIR}/manifest.generated.json")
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
               "${COLECO_CARTRIDGE_MEGACART_BIN}"
               "${COLECO_VIDEO_BIN}" "${COLECO_VIDEO_SPRITES_BIN}"
               "${COLECO_VIDEO_GRAPHICS_II_BIN}"
               "${COLECO_INPUT_BIN}" "${COLECO_ADAPTER_INPUT_BIN}"
               "${COLECO_ADAPTER_REFUSED_BIN}"
               "${COLECO_AV_BIN}" "${COLECO_GAME_BIN}" "${COLECO_RELAY_BIN}"
               "${COLECO_GAME_COUNTER_WRAP_BIN}"
               "${COLECO_PROBE_STATIC_BIN}"
               "${COLECO_PROBE_RESPONSIVE_BIN}"
               "${COLECO_PROBE_ANIMATED_BIN}"
               "${COLECO_FIRMWARE_BIN}" "${COLECO_FIRMWARE_ALT_BIN}"
               "${COLECO_BOOT_A_BIN}" "${COLECO_BOOT_B_BIN}"
               "${COLECO_FIRMWARE_LOOP_BIN}" "${COLECO_BOOT_BAD_SIGNATURE_BIN}"
               "${COLECO_BOOT_BAD_POINTER_BIN}" "${COLECO_BOOT_LOOP_ENTRY_BIN}"
               "${COLECO_BIOS_LIKE_FIRMWARE_BIN}" "${COLECO_BIOS_LIKE_CART_BIN}"
               "${COLECO_BIOS_LIKE_REFUSED_FIRMWARE_BIN}"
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
    # Staging the probe scan fixture subdirectory: the probe contract's captured
    # in-process scan reads it. Build-tree only; never installed or tracked.
    add_custom_command(
        OUTPUT "${COLECO_PROBE_SCAN_STATIC_BIN}" "${COLECO_PROBE_SCAN_RESPONSIVE_BIN}"
               "${COLECO_PROBE_SCAN_ANIMATED_BIN}"
        COMMAND "${CMAKE_COMMAND}" -E make_directory "${COLECO_PROBE_SCAN_DIR}"
        COMMAND "${CMAKE_COMMAND}" -E copy_if_different
                "${COLECO_PROBE_STATIC_BIN}" "${COLECO_PROBE_RESPONSIVE_BIN}"
                "${COLECO_PROBE_ANIMATED_BIN}" "${COLECO_PROBE_SCAN_DIR}"
        DEPENDS "${COLECO_PROBE_STATIC_BIN}" "${COLECO_PROBE_RESPONSIVE_BIN}"
                "${COLECO_PROBE_ANIMATED_BIN}"
        VERBATIM
        COMMENT "Staging the probe scan fixture subdirectory"
    )
    add_custom_target(colecoloco_fixtures ALL DEPENDS
        "${COLECO_SHIM_INCLUDE}" "${COLECO_SHIM_BIN}" "${COLECO_CARTRIDGE_BIN}"
        "${COLECO_CARTRIDGE_8K_BIN}" "${COLECO_CARTRIDGE_16K_BIN}"
        "${COLECO_CARTRIDGE_24K_BIN}"
        "${COLECO_CARTRIDGE_MEGACART_BIN}"
        "${COLECO_VIDEO_BIN}" "${COLECO_VIDEO_SPRITES_BIN}"
        "${COLECO_VIDEO_GRAPHICS_II_BIN}"
        "${COLECO_INPUT_BIN}" "${COLECO_ADAPTER_INPUT_BIN}"
        "${COLECO_ADAPTER_REFUSED_BIN}"
        "${COLECO_AV_BIN}"
        "${COLECO_GAME_BIN}"
        "${COLECO_RELAY_BIN}"
        "${COLECO_GAME_COUNTER_WRAP_BIN}"
        "${COLECO_PROBE_STATIC_BIN}"
        "${COLECO_PROBE_RESPONSIVE_BIN}"
        "${COLECO_PROBE_ANIMATED_BIN}"
        "${COLECO_FIRMWARE_BIN}" "${COLECO_FIRMWARE_ALT_BIN}"
        "${COLECO_BOOT_A_BIN}" "${COLECO_BOOT_B_BIN}"
        "${COLECO_FIRMWARE_LOOP_BIN}" "${COLECO_BOOT_BAD_SIGNATURE_BIN}"
        "${COLECO_BOOT_BAD_POINTER_BIN}" "${COLECO_BOOT_LOOP_ENTRY_BIN}"
        "${COLECO_BIOS_LIKE_FIRMWARE_BIN}" "${COLECO_BIOS_LIKE_CART_BIN}"
        "${COLECO_BIOS_LIKE_REFUSED_FIRMWARE_BIN}"
        "${COLECO_BIOS_LIKE_BAD_HEADER_CART_BIN}"
        "${COLECO_BIOS_LIKE_NO_NMI_FIRMWARE_BIN}"
        "${COLECO_BIOS_LIKE_NO_NMI_CART_BIN}"
        "${COLECO_GENERATED_MANIFEST}"
        "${COLECO_PROBE_SCAN_STATIC_BIN}" "${COLECO_PROBE_SCAN_RESPONSIVE_BIN}"
        "${COLECO_PROBE_SCAN_ANIMATED_BIN}")
endif()

set(COLECO_CORE_SOURCES
    src/core.c src/cpu_bus.c src/vdp.c src/input.c src/psg.c src/state.c)

# One definition for the shipped library and the test library, so they cannot drift.
function(coleco_configure_core target)
    set_target_properties(${target} PROPERTIES
        C_STANDARD 11
        C_STANDARD_REQUIRED YES
        C_EXTENSIONS NO
        POSITION_INDEPENDENT_CODE YES
    )
    target_include_directories(${target}
        PUBLIC
            $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
        PRIVATE
            "${CMAKE_CURRENT_SOURCE_DIR}/src"
            "${CMAKE_CURRENT_SOURCE_DIR}/third_party/chips"
    )
    if(COLECO_SANITIZER_COMPILE_OPTIONS)
        target_compile_options(${target} PRIVATE ${COLECO_SANITIZER_COMPILE_OPTIONS})
        target_link_options(${target} INTERFACE ${COLECO_SANITIZER_LINK_OPTIONS})
    endif()
endfunction()

# A host may link several cores, so the target and file names are project-specific.
add_library(colecoloco_core STATIC ${COLECO_CORE_SOURCES})
add_library(ColecoLoco::core ALIAS colecoloco_core)
set_target_properties(colecoloco_core PROPERTIES
    EXPORT_NAME core
    OUTPUT_NAME colecoloco)
coleco_configure_core(colecoloco_core)

if(COLECOLOCO_TOP_LEVEL)
    target_include_directories(colecoloco_core PUBLIC
        $<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>)

    if(COLECOLOCO_DIAGNOSTICS)
        # Headless cold-boot probe: a developer tool that links the core directly and
        # prints only sizes, modes, frames and ticks. Built outside BUILD_TESTING so it
        # is available on any configured tree; the probe.contract test below uses its
        # self-test mode against the generated synthetic fixtures.
        add_executable(colecoloco_probe tools/colecoloco_probe.c)
        target_link_libraries(colecoloco_probe PRIVATE ColecoLoco::core)
        if(COLECO_SANITIZER_COMPILE_OPTIONS)
            target_compile_options(colecoloco_probe PRIVATE ${COLECO_SANITIZER_COMPILE_OPTIONS})
            target_link_options(colecoloco_probe PRIVATE ${COLECO_SANITIZER_LINK_OPTIONS})
        endif()
        set_target_properties(colecoloco_probe PROPERTIES
            C_STANDARD 11
            C_STANDARD_REQUIRED YES
            C_EXTENSIONS NO)
    endif()

    install(TARGETS colecoloco_core EXPORT ColecoLocoTargets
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

    # Every install carries the terms, with or without diagnostics. The Z80 notice
    # keeps its relative place so the links in THIRD-PARTY-NOTICES.md resolve.
    set(COLECO_LICENSE_INSTALL_DIR "${CMAKE_INSTALL_DATADIR}/licenses/colecoloco")
    install(FILES
        "${CMAKE_CURRENT_SOURCE_DIR}/LICENSE"
        "${CMAKE_CURRENT_SOURCE_DIR}/NOTICE"
        "${CMAKE_CURRENT_SOURCE_DIR}/THIRD-PARTY-NOTICES.md"
        DESTINATION "${COLECO_LICENSE_INSTALL_DIR}")
    install(FILES "${CMAKE_CURRENT_SOURCE_DIR}/third_party/NOTICE.z80"
        DESTINATION "${COLECO_LICENSE_INSTALL_DIR}/third_party")

    if(COLECOLOCO_DIAGNOSTICS)
        install(FILES
            "${COLECO_SHIM_BIN}"
            "${COLECO_CARTRIDGE_BIN}"
            "${COLECO_CARTRIDGE_8K_BIN}"
            "${COLECO_CARTRIDGE_16K_BIN}"
            "${COLECO_CARTRIDGE_24K_BIN}"
            "${COLECO_CARTRIDGE_MEGACART_BIN}"
            "${COLECO_VIDEO_BIN}"
            "${COLECO_VIDEO_SPRITES_BIN}"
            "${COLECO_VIDEO_GRAPHICS_II_BIN}"
            "${COLECO_INPUT_BIN}"
            "${COLECO_ADAPTER_INPUT_BIN}"
            "${COLECO_ADAPTER_REFUSED_BIN}"
            "${COLECO_AV_BIN}"
            "${COLECO_GAME_BIN}"
            "${COLECO_RELAY_BIN}"
            "${COLECO_GAME_COUNTER_WRAP_BIN}"
            "${COLECO_PROBE_STATIC_BIN}"
            "${COLECO_PROBE_RESPONSIVE_BIN}"
            "${COLECO_PROBE_ANIMATED_BIN}"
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
            "${COLECO_BIOS_LIKE_REFUSED_FIRMWARE_BIN}"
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
            "${CMAKE_CURRENT_SOURCE_DIR}/tests/consumer/relay.c"
            "${CMAKE_CURRENT_SOURCE_DIR}/tests/consumer/boot.c"
            "${CMAKE_CURRENT_SOURCE_DIR}/tests/consumer/probe_fixtures.c"
            DESTINATION "${COLECO_DIAGNOSTIC_INSTALL_DIR}/sources/tests/consumer")
        install(FILES
            "${CMAKE_CURRENT_SOURCE_DIR}/docs/native-api.md"
            "${CMAKE_CURRENT_SOURCE_DIR}/docs/verification.md"
            "${CMAKE_CURRENT_SOURCE_DIR}/docs/gem-grid.md"
            "${CMAKE_CURRENT_SOURCE_DIR}/docs/supported-behavior.md"
            "${CMAKE_CURRENT_SOURCE_DIR}/docs/signal-relay.md"
            DESTINATION "${COLECO_DIAGNOSTIC_DOCDIR}")
    endif()
endif()

if(COLECOLOCO_DIAGNOSTICS AND BUILD_TESTING)
    # Internal contracts need the test seams. They live in a second library that
    # is never installed or exported; public-API tests stay on the shipped one.
    add_library(colecoloco_core_testing STATIC ${COLECO_CORE_SOURCES})
    coleco_configure_core(colecoloco_core_testing)
    set_target_properties(colecoloco_core_testing PROPERTIES OUTPUT_NAME colecoloco_testing)
    target_compile_definitions(colecoloco_core_testing PUBLIC COLECO_ENABLE_TEST_SEAMS=1)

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
    target_link_libraries(test_api PRIVATE colecoloco_core_testing)
    target_include_directories(test_api PRIVATE
        "${CMAKE_CURRENT_SOURCE_DIR}/src"
        "${CMAKE_CURRENT_SOURCE_DIR}/third_party/chips")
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

    add_executable(test_relay tests/consumer/relay.c)
    target_link_libraries(test_relay PRIVATE ColecoLoco::core)
    if(COLECO_SANITIZER_COMPILE_OPTIONS)
        target_compile_options(test_relay PRIVATE ${COLECO_SANITIZER_COMPILE_OPTIONS})
        target_link_options(test_relay PRIVATE ${COLECO_SANITIZER_LINK_OPTIONS})
    endif()
    set_target_properties(test_relay PROPERTIES
        C_STANDARD 11
        C_STANDARD_REQUIRED YES
        C_EXTENSIONS NO)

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
    target_link_libraries(test_bus PRIVATE colecoloco_core_testing)
    target_include_directories(test_bus PRIVATE
        "${CMAKE_CURRENT_SOURCE_DIR}/src"
        "${CMAKE_CURRENT_SOURCE_DIR}/third_party/chips")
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
    target_link_libraries(test_vdp PRIVATE colecoloco_core_testing)
    target_include_directories(test_vdp PRIVATE
        "${CMAKE_CURRENT_SOURCE_DIR}/src"
        "${CMAKE_CURRENT_SOURCE_DIR}/tests"
        "${CMAKE_CURRENT_SOURCE_DIR}/third_party/chips")
    if(COLECO_SANITIZER_COMPILE_OPTIONS)
        target_compile_options(test_vdp PRIVATE ${COLECO_SANITIZER_COMPILE_OPTIONS})
    endif()
    set_target_properties(test_vdp PROPERTIES
        C_STANDARD 11
        C_STANDARD_REQUIRED YES
        C_EXTENSIONS NO)
    add_test(NAME vdp.contract COMMAND test_vdp "${COLECO_VIDEO_BIN}")
    # The public Linux workflow builds only this target and then reads video.bin.
    add_dependencies(test_vdp colecoloco_fixtures)

    add_executable(test_input tests/test_input.c)
    target_link_libraries(test_input PRIVATE colecoloco_core_testing)
    target_include_directories(test_input PRIVATE
        "${CMAKE_CURRENT_SOURCE_DIR}/src"
        "${CMAKE_CURRENT_SOURCE_DIR}/third_party/chips")
    if(COLECO_SANITIZER_COMPILE_OPTIONS)
        target_compile_options(test_input PRIVATE ${COLECO_SANITIZER_COMPILE_OPTIONS})
    endif()
    set_target_properties(test_input PROPERTIES
        C_STANDARD 11
        C_STANDARD_REQUIRED YES
        C_EXTENSIONS NO)
    add_test(NAME input.contract COMMAND test_input "${COLECO_INPUT_BIN}")

    add_executable(test_psg tests/test_psg.c)
    target_link_libraries(test_psg PRIVATE colecoloco_core_testing)
    target_include_directories(test_psg PRIVATE
        "${CMAKE_CURRENT_SOURCE_DIR}/src"
        "${CMAKE_CURRENT_SOURCE_DIR}/third_party/chips")
    if(COLECO_SANITIZER_COMPILE_OPTIONS)
        target_compile_options(test_psg PRIVATE ${COLECO_SANITIZER_COMPILE_OPTIONS})
    endif()
    set_target_properties(test_psg PROPERTIES
        C_STANDARD 11
        C_STANDARD_REQUIRED YES
        C_EXTENSIONS NO)
    add_test(NAME psg.contract COMMAND test_psg)

    add_executable(test_replay tests/test_replay.c)
    target_link_libraries(test_replay PRIVATE colecoloco_core_testing)
    target_include_directories(test_replay PRIVATE
        "${CMAKE_CURRENT_SOURCE_DIR}/src"
        "${CMAKE_CURRENT_SOURCE_DIR}/third_party/chips")
    if(COLECO_SANITIZER_COMPILE_OPTIONS)
        target_compile_options(test_replay PRIVATE ${COLECO_SANITIZER_COMPILE_OPTIONS})
    endif()
    set_target_properties(test_replay PROPERTIES
        C_STANDARD 11
        C_STANDARD_REQUIRED YES
        C_EXTENSIONS NO)
    add_test(NAME replay.contract COMMAND test_replay "${COLECO_AV_BIN}")

    add_executable(test_state tests/test_state.c tests/state_support.c)
    target_link_libraries(test_state PRIVATE colecoloco_core_testing)
    target_include_directories(test_state PRIVATE
        "${CMAKE_CURRENT_SOURCE_DIR}/src"
        "${CMAKE_CURRENT_SOURCE_DIR}/tests"
        "${CMAKE_CURRENT_SOURCE_DIR}/third_party/chips")
    if(COLECO_SANITIZER_COMPILE_OPTIONS)
        target_compile_options(test_state PRIVATE ${COLECO_SANITIZER_COMPILE_OPTIONS})
        target_link_options(test_state PRIVATE ${COLECO_SANITIZER_LINK_OPTIONS})
    endif()
    set_target_properties(test_state PROPERTIES
        C_STANDARD 11
        C_STANDARD_REQUIRED YES
        C_EXTENSIONS NO)
    add_test(NAME state.contract COMMAND test_state "${COLECO_AV_BIN}")

    add_executable(fuzz_state tests/fuzz_state.c)
    target_link_libraries(fuzz_state PRIVATE ColecoLoco::core)
    target_include_directories(fuzz_state PRIVATE
        "${CMAKE_CURRENT_SOURCE_DIR}/src"
        "${CMAKE_CURRENT_SOURCE_DIR}/third_party/chips")
    if(COLECO_SANITIZER_COMPILE_OPTIONS)
        target_compile_options(fuzz_state PRIVATE ${COLECO_SANITIZER_COMPILE_OPTIONS})
        target_link_options(fuzz_state PRIVATE ${COLECO_SANITIZER_LINK_OPTIONS})
    endif()
    set_target_properties(fuzz_state PROPERTIES
        C_STANDARD 11
        C_STANDARD_REQUIRED YES
        C_EXTENSIONS NO)
    add_test(NAME state.fuzz COMMAND fuzz_state)
    # A state that is wrongly accepted can hang the CPU decoder.
    set_tests_properties(state.fuzz PROPERTIES TIMEOUT 120)

    add_executable(test_vdp_work tests/test_vdp_work.c)
    target_link_libraries(test_vdp_work PRIVATE colecoloco_core_testing)
    target_include_directories(test_vdp_work PRIVATE
        "${CMAKE_CURRENT_SOURCE_DIR}/src"
        "${CMAKE_CURRENT_SOURCE_DIR}/third_party/chips")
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
    target_link_libraries(test_cartridge PRIVATE colecoloco_core_testing)
    target_include_directories(test_cartridge PRIVATE
        "${CMAKE_CURRENT_SOURCE_DIR}/src"
        "${CMAKE_CURRENT_SOURCE_DIR}/third_party/chips")
    if(COLECO_SANITIZER_COMPILE_OPTIONS)
        target_compile_options(test_cartridge PRIVATE ${COLECO_SANITIZER_COMPILE_OPTIONS})
    endif()
    set_target_properties(test_cartridge PROPERTIES
        C_STANDARD 11
        C_STANDARD_REQUIRED YES
        C_EXTENSIONS NO)
    add_test(NAME cartridge.contract COMMAND test_cartridge "${COLECO_CARTRIDGE_BIN}")

    # For the 64 KiB thread load; only this test depends on threads.
    find_package(Threads REQUIRED)
    add_executable(test_bios tests/test_bios.c)
    target_link_libraries(test_bios PRIVATE ColecoLoco::core Threads::Threads)
    if(COLECO_SANITIZER_COMPILE_OPTIONS)
        target_compile_options(test_bios PRIVATE ${COLECO_SANITIZER_COMPILE_OPTIONS})
        target_link_options(test_bios PRIVATE ${COLECO_SANITIZER_LINK_OPTIONS})
    endif()
    set_target_properties(test_bios PROPERTIES
        C_STANDARD 11
        C_STANDARD_REQUIRED YES
        C_EXTENSIONS NO)
    add_test(NAME bios.contract COMMAND test_bios "${COLECO_FIXTURE_DIR}")
    add_test(NAME bios.small_stack
        COMMAND test_bios "${COLECO_FIXTURE_DIR}" --small-stack)
    set_tests_properties(bios.small_stack PROPERTIES SKIP_RETURN_CODE 77)

    add_test(NAME probe.contract
        COMMAND colecoloco_probe --contract "${COLECO_FIXTURE_DIR}")
    set_tests_properties(probe.contract PROPERTIES
        PASS_REGULAR_EXPRESSION "contract=passed")

    # The canonical check runs CTest with -j. installed.tracer moves
    # generated/fixtures aside while it runs, so it shares a lock with every test
    # that reads them. COST starts the long harness first and the tracer last, so
    # the quick contracts report early.
    set_tests_properties(
        installed.tracer api.contract boot.contract game.contract vdp.contract
        input.contract replay.contract state.contract cartridge.contract
        bios.contract bios.small_stack probe.contract
        PROPERTIES RESOURCE_LOCK generated_fixtures)
    set_tests_properties(harness.contract PROPERTIES COST 100)
    set_tests_properties(game.contract PROPERTIES COST 20)
    set_tests_properties(
        api.contract boot.contract bus.contract vdp.contract input.contract
        psg.contract replay.contract state.contract state.fuzz vdp.work
        vdp.work_naive cartridge.contract bios.contract bios.small_stack
        probe.contract
        PROPERTIES COST 10)
    set_tests_properties(installed.tracer PROPERTIES COST 1)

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
