cmake_minimum_required(VERSION 3.22.1)
project(narval_android CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

get_filename_component(NARVAL_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/../../../../.." ABSOLUTE)

# Build the Narval core against the Android NDK. Unicorn is fetched by the
# root CMake project; reuse the same dependency setup here.
include(FetchContent)
set(UNICORN_ARCH "arm" CACHE STRING "" FORCE)
set(UNICORN_BUILD_SHARED OFF CACHE BOOL "" FORCE)
set(UNICORN_BUILD_TESTS OFF CACHE BOOL "" FORCE)
FetchContent_Declare(
    unicorn
    GIT_REPOSITORY https://github.com/unicorn-engine/unicorn.git
    GIT_TAG 2.1.3
    GIT_SHALLOW TRUE
)
FetchContent_MakeAvailable(unicorn)

file(GLOB_RECURSE NARVAL_CORE_SOURCES CONFIGURE_DEPENDS
    "${NARVAL_ROOT}/core/src/*.cpp"
)

add_library(narval_core STATIC ${NARVAL_CORE_SOURCES})
target_include_directories(narval_core PUBLIC
    "${NARVAL_ROOT}/core/include"
    "${unicorn_SOURCE_DIR}/include"
)
target_compile_definitions(narval_core PUBLIC NARVAL_WITH_UNICORN=1)
target_link_libraries(narval_core PUBLIC unicorn)
target_compile_options(narval_core PRIVATE -Wall -Wextra)

add_library(narval_jni SHARED narval_jni.cpp)
target_link_libraries(narval_jni PRIVATE narval_core android log jnigraphics)
