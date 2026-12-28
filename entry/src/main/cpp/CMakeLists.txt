# =============================================================================
#  Aegisub on OHOS -- hvigor bridge to the native subtitle core.
# =============================================================================
#  DevEco Studio's native build step invokes this file with the OHOS NDK
#  toolchain already selected (OHOS_ARCH, CMAKE_TOOLCHAIN_FILE, sysroot).
#
#  The real build lives in native/CMakeLists.txt one level up, so that the same
#  core can also be built straight from the command line (see
#  scripts/build-native.ps1) without hvigor.
#
#  hvigor expects the native libraries to end up in:
#     entry/build/default/intermediates/cmake/<abi>/obj/<abi>/lib*.so
#  which CMake's default LIBRARY_OUTPUT_DIRECTORY already satisfies.
# =============================================================================

cmake_minimum_required(VERSION 3.20)
project(MukeEntry LANGUAGES C CXX)

# hvigor passes the source path of this file; derive the project root from it so
# that the build works regardless of where the project is checked out.
get_filename_component(_entry_cpp_dir "${CMAKE_CURRENT_LIST_DIR}" ABSOLUTE)
get_filename_component(_project_root "${_entry_cpp_dir}/../../../.." ABSOLUTE)

set(AGI_NATIVE_DIR "${_project_root}/native")

if(NOT EXISTS "${AGI_NATIVE_DIR}/CMakeLists.txt")
    message(FATAL_ERROR
        "Cannot find the Aegisub native build at ${AGI_NATIVE_DIR}.\n"
        "entry/src/main/cpp/CMakeLists.txt expects the repository layout:\n"
        "  <root>/native/CMakeLists.txt\n"
        "  <root>/entry/src/main/cpp/CMakeLists.txt")
endif()

# Boost headers must exist before the native build can configure.
if(NOT EXISTS "${_project_root}/third_party/boost/boost/version.hpp")
    message(FATAL_ERROR
        "Boost headers are missing.\n"
        "Run:  powershell -ExecutionPolicy Bypass -File scripts/fetch-boost.ps1\n"
        "or pass -DBOOST_ROOT=<path containing boost/version.hpp>.")
endif()

# Hand control to the real build.  add_subdirectory (rather than a nested
# project()) keeps both the core and the NAPI module in one CMake run, which is
# what hvigor's build step expects.
add_subdirectory("${AGI_NATIVE_DIR}" "${CMAKE_CURRENT_BINARY_DIR}/aegisub_native")
