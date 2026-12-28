# Entry point for the libass build.
#
# libass ships autotools and Meson, and OHOS has neither on the host, so its library is buildable
# here only through a hand-written project.  That project lives beside this file as
# `CMakeLists.ohos.txt`, and it has to be named `CMakeLists.txt` for CMake to find it.
#
# Rather than renaming a file inside the upstream source tree -- which would make the tree differ
# from the archive it came from, and would be silently lost if the directory were ever re-extracted
# -- the wrapper is placed *outside* the tree and points at it.  Same arrangement as the FriBidi
# build, deliberately, so the two are recognisable as the same solution to the same problem.

cmake_minimum_required(VERSION 3.16)

set(LIBASS_SOURCE_DIR "${CMAKE_CURRENT_LIST_DIR}/../libass-0.17.5"
    CACHE PATH "The libass source tree to build")

if(NOT EXISTS "${LIBASS_SOURCE_DIR}/libass/ass_render.c")
    message(FATAL_ERROR
        "libass sources not found under ${LIBASS_SOURCE_DIR}.\n"
        "Run: powershell -File scripts/build-libass.ps1")
endif()

# The three dependencies are passed in by the caller rather than searched for: there is no
# pkg-config on this host, and the caller already knows where its own builds of them live.
if(NOT LIBASS_DEP_LIBRARIES)
    message(FATAL_ERROR
        "LIBASS_DEP_LIBRARIES is empty.  libass needs FreeType, HarfBuzz and FriBidi; the caller "
        "must supply the three archives and their include directories.")
endif()

include("${LIBASS_SOURCE_DIR}/CMakeLists.ohos.txt")
