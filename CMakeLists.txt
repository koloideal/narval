cmake_minimum_required(VERSION 3.24)
project(narval VERSION 0.1.0 LANGUAGES CXX)

option(NARVAL_BUILD_CLI "Build the narval desktop CLI" ON)
option(NARVAL_WITH_UNICORN "Enable the Unicorn CPU adapter when available" OFF)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

add_library(narval_core
    core/src/api/api_catalog.cpp
    core/src/api/api_import_resolver.cpp
    core/src/api/api_import_layout.cpp
    core/src/domain/compatibility.cpp
    core/src/application/fap_image_loader.cpp
    core/src/application/fap_inspector.cpp
    core/src/cpu/cpu_engine.cpp
    core/src/loader/elf_file.cpp
    core/src/loader/fap_package.cpp
    core/src/loader/memory_layout.cpp
    core/src/loader/relocation_applier.cpp
    core/src/loader/relocation_plan.cpp
    core/src/loader/section_loader.cpp
    core/src/memory/segmented_guest_memory.cpp
    core/src/runtime/scheduler.cpp
    core/src/services/service_registry.cpp
)

add_library(narval::core ALIAS narval_core)

target_include_directories(narval_core
    PUBLIC
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/core/include>
)

target_compile_features(narval_core PUBLIC cxx_std_20)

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
        tests/test_api_import_layout.cpp
        tests/test_elf_loader.cpp
        tests/test_guest_memory.cpp
        tests/test_scheduler.cpp
    )
    target_link_libraries(narval_core_tests PRIVATE narval::core GTest::gtest_main)
    target_compile_options(narval_core_tests PRIVATE -Wall -Wextra -Wpedantic)
    gtest_discover_tests(narval_core_tests)
endif()
