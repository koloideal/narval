cmake_minimum_required(VERSION 3.24)
project(narval VERSION 0.1.0 LANGUAGES CXX)

option(NARVAL_BUILD_CLI "Build the narval desktop CLI" ON)
option(NARVAL_WITH_UNICORN "Enable the Unicorn CPU adapter" ON)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)


if(NARVAL_WITH_UNICORN)
    include(FetchContent)
    set(UNICORN_ARCH "arm" CACHE STRING "Narval only needs the ARM backend" FORCE)
    set(BUILD_SHARED_LIBS OFF CACHE BOOL "Build Unicorn statically" FORCE)
    set(UNICORN_BUILD_TESTS OFF CACHE BOOL "Do not build Unicorn tests" FORCE)
    set(UNICORN_INSTALL OFF CACHE BOOL "Do not install Unicorn" FORCE)
    set(UNICORN_FUZZ OFF CACHE BOOL "Do not build Unicorn fuzzers" FORCE)
    FetchContent_Declare(
        unicorn
        GIT_REPOSITORY https://github.com/unicorn-engine/unicorn.git
        GIT_TAG v2.1.4
        GIT_SHALLOW TRUE
    )
    FetchContent_MakeAvailable(unicorn)
endif()

add_library(narval_core
    core/src/api/api_catalog.cpp
    core/src/api/api_dispatcher.cpp
    core/src/api/api_invocation.cpp
    core/src/api/api_import_resolver.cpp
    core/src/api/api_import_layout.cpp
    core/src/domain/compatibility.cpp
    core/src/application/fap_image_loader.cpp
    core/src/application/input_press_model.cpp
    core/src/application/runtime_catalog.cpp
    core/src/application/runtime_host.cpp
    core/src/application/fap_inspector.cpp
    core/src/cpu/cpu_engine.cpp
    core/src/loader/elf_file.cpp
    core/src/loader/fap_package.cpp
    core/src/loader/fap_assets.cpp
    core/src/loader/memory_layout.cpp
    core/src/loader/relocation_applier.cpp
    core/src/loader/relocation_plan.cpp
    core/src/loader/section_loader.cpp
    core/src/memory/guest_heap.cpp
    core/src/memory/guest_string.cpp
    core/src/memory/segmented_guest_memory.cpp
    core/src/runtime/guest_work_queue.cpp
    core/src/runtime/runtime_session.cpp
    core/src/runtime/scheduler.cpp
    core/src/services/system/firmware_assets.cpp
    core/src/services/kernel/furi_service.cpp
    core/src/services/kernel/furi/hal.cpp
    core/src/services/kernel/furi/path.cpp
    core/src/services/kernel/furi/pubsub.cpp
    core/src/services/kernel/furi/string.cpp
    core/src/services/kernel/furi/sync.cpp
    core/src/services/kernel/furi/threads.cpp
    core/src/services/kernel/furi/timers.cpp
    core/src/services/gui/gui_service.cpp
    core/src/services/gui/canvas.cpp
    core/src/services/gui/elements.cpp
    core/src/services/gui/scene_manager.cpp
    core/src/services/gui/view_dispatcher.cpp
    core/src/services/gui/view_port.cpp
    core/src/services/gui/widgets/button_menu.cpp
    core/src/services/gui/widgets/byte_input.cpp
    core/src/services/gui/widgets/dialog.cpp
    core/src/services/gui/widgets/file_browser.cpp
    core/src/services/gui/widgets/misc_widgets.cpp
    core/src/services/gui/widgets/number_input.cpp
    core/src/services/gui/widgets/popup.cpp
    core/src/services/gui/widgets/submenu.cpp
    core/src/services/gui/widgets/text_input.cpp
    core/src/services/gui/widgets/variable_item_list.cpp
    core/src/services/gui/widgets/widget_core.cpp
    core/src/services/hardware/input_hardware_service.cpp
    core/src/services/hardware/peripheral_service.cpp
        core/src/services/system/plugin_service.cpp
    core/src/services/kernel/libc_service.cpp
    core/src/services/kernel/guest_printf.cpp
    core/src/services/system/storage/file_ops.cpp
    core/src/services/system/storage/flipper_format.cpp
    core/src/services/system/storage/storage_core.cpp
    core/src/services/system/storage/streams.cpp
    core/src/services/gui/u8g2_font.cpp
    core/src/storage/virtual_filesystem.cpp
    core/src/services/system/notification_service.cpp
    core/src/services/hardware/infrared_service.cpp
    core/src/services/hardware/bt_service.cpp
    core/src/services/hardware/subghz_service.cpp
    core/src/services/hardware/lfrfid_service.cpp
    core/src/services/hardware/nfc/crypto1.cpp
    core/src/services/hardware/nfc/device_data.cpp
    core/src/services/hardware/nfc/iso3a.cpp
    core/src/services/hardware/nfc/iso4a.cpp
    core/src/services/hardware/nfc/listener.cpp
    core/src/services/hardware/nfc/mifare_classic.cpp
    core/src/services/hardware/nfc/poller_core.cpp
    core/src/services/hardware/nfc/scanner.cpp
    core/src/services/hardware/nfc/ultralight.cpp
    core/src/services/service_registry.cpp
)

add_library(narval::core ALIAS narval_core)

target_include_directories(narval_core
    PUBLIC
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/core/include>
)

target_compile_features(narval_core PUBLIC cxx_std_20)

if(NARVAL_WITH_UNICORN)
    target_sources(narval_core PRIVATE core/src/cpu/unicorn_cpu_engine.cpp)
    target_link_libraries(narval_core PUBLIC unicorn)
    target_compile_definitions(narval_core PUBLIC NARVAL_WITH_UNICORN=1)
endif()

if(MSVC)
    target_compile_options(narval_core PRIVATE /W4 /permissive-)
else()
    target_compile_options(narval_core PRIVATE -Wall -Wextra -Wpedantic)
endif()

if(NARVAL_BUILD_CLI)
    add_executable(narval cli/src/main.cpp)
    target_link_libraries(narval PRIVATE narval::core)
endif()

include(CTest)
if(BUILD_TESTING)
    find_package(GTest REQUIRED)
    include(GoogleTest)

    add_executable(narval_core_tests
        tests/test_api_catalog.cpp
        tests/test_virtual_filesystem.cpp
        tests/test_api_import_layout.cpp
        tests/test_api_invocation.cpp
        tests/test_elf_loader.cpp
        tests/test_fast_relocations.cpp
        tests/test_guest_heap.cpp
        tests/test_guest_memory.cpp
        tests/test_infrared_service.cpp
        tests/test_lfrfid_service.cpp
        tests/test_notification_service.cpp
        tests/test_nfc_txrx.cpp
        tests/test_nfc_mfclassic.cpp
        tests/test_nfc_iso4a.cpp
        tests/test_nfc_crypto1.cpp
        tests/test_nfc_ultralight.cpp
        tests/test_bt_serial.cpp
        tests/test_guest_printf.cpp
        tests/test_gui_widgets.cpp
        tests/test_input_press_model.cpp
        tests/test_queue_satisfaction.cpp
        tests/test_scheduler.cpp
        tests/test_unicorn_cpu_engine.cpp
        tests/test_hook_pc_redirect_probe.cpp
        tests/test_host_sync_invoker.cpp
        tests/test_firmware_api_batch.cpp
        tests/test_plugin_manager.cpp
    )
    target_link_libraries(narval_core_tests PRIVATE narval::core GTest::gtest_main)
    # Test-only seam: application-layer internals (host_sync_invoker.h) live
    # under core/src and are not part of the installed include tree.
    target_include_directories(narval_core_tests PRIVATE ${CMAKE_SOURCE_DIR}/core/src)
    target_compile_options(narval_core_tests PRIVATE -Wall -Wextra -Wpedantic)
    target_compile_definitions(narval_core_tests PRIVATE NARVAL_TEST_DATA_DIR="${CMAKE_SOURCE_DIR}/tests/data")
    gtest_discover_tests(narval_core_tests)

    find_package(Python3 COMPONENTS Interpreter)
    if(Python3_Interpreter_FOUND)
        add_test(
            NAME TetrisIntegration.CleanExitOnBackLong
            COMMAND ${Python3_EXECUTABLE}
                ${CMAKE_SOURCE_DIR}/tests/integration/tetris_run.py
                $<TARGET_FILE:narval>
                ${CMAKE_SOURCE_DIR}/tests/data
        )
    endif()
endif()
