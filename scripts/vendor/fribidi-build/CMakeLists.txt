# Entry point for the FriBidi build.
#
# FriBidi ships autotools and Meson, and OHOS has neither on the host, so its library is buildable
# here only through a hand-written project.  That project lives beside this file as
# `CMakeLists.ohos.txt`, and it has to be named `CMakeLists.txt` for CMake to find it.
#
# Rather than renaming the file inside the upstream source tree -- which would make the tree differ
# from the archive it came from, and would be silently lost if the directory were ever re-extracted
# -- the wrapper is placed *outside* the tree and points at it.

cmake_minimum_required(VERSION 3.16)

set(FRIBIDI_SOURCE_DIR "${CMAKE_CURRENT_LIST_DIR}/../fribidi-1.0.17"
    CACHE PATH "The FriBidi source tree to build")

if(NOT EXISTS "${FRIBIDI_SOURCE_DIR}/lib/fribidi-bidi.c")
    message(FATAL_ERROR
        "FriBidi sources not found under ${FRIBIDI_SOURCE_DIR}.\n"
        "Run: powershell -File scripts/build-fribidi.ps1")
endif()

# The project's own CMakeLists reads `${CMAKE_CURRENT_SOURCE_DIR}/lib`, which resolves to the
# upstream tree while this file is the entry point, so the include paths come out right without
# any further arrangement.
include("${FRIBIDI_SOURCE_DIR}/CMakeLists.ohos.txt")
