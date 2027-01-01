cmake_minimum_required(VERSION 3.24)

# Enforce macOS on Apple Silicon (arm64) before project() initializes compilers
if(NOT APPLE)
    message(FATAL_ERROR "IrminsulDB requires macOS (Apple Silicon).")
endif()
set(CMAKE_OSX_ARCHITECTURES "arm64" CACHE STRING "Build architecture" FORCE)

project(IrminsulDB VERSION 0.1.0 LANGUAGES CXX)

if(NOT CMAKE_HOST_SYSTEM_PROCESSOR STREQUAL "arm64")
    message(FATAL_ERROR "IrminsulDB requires an Apple Silicon (arm64) host, found ${CMAKE_HOST_SYSTEM_PROCESSOR}.")
endif()

# Default to Release builds on single-config generators
if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE "Release" CACHE STRING "Choose the type of build." FORCE)
endif()

# Enforce C++20
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# Export compile_commands.json for clangd / IDE support
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

# Locate Apple's Accelerate framework (BLAS, LAPACK, vDSP, BNNS)
find_library(ACCELERATE_FRAMEWORK Accelerate REQUIRED)

# Shared core target (promote to STATIC when implementation .cpp files are added in Phase 1)
add_library(irminsul_core INTERFACE)
target_include_directories(irminsul_core INTERFACE
    ${CMAKE_CURRENT_SOURCE_DIR}/include
)
target_compile_features(irminsul_core INTERFACE cxx_std_20)
target_compile_definitions(irminsul_core INTERFACE
    ACCELERATE_NEW_LAPACK
)
target_compile_options(irminsul_core INTERFACE
    -mcpu=native
    -Wall
    -Wextra
)
target_link_libraries(irminsul_core INTERFACE
    ${ACCELERATE_FRAMEWORK}
)

# CLI entrypoint
add_executable(irminsul_cli
    src/main.cpp
)
target_link_libraries(irminsul_cli PRIVATE
    irminsul_core
)

# Testing
include(CTest)
if(BUILD_TESTING)
    add_subdirectory(tests)
endif()
