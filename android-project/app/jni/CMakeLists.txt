cmake_minimum_required(VERSION 3.22)

project(WiliwiliAndroid LANGUAGES C CXX ASM)

set(WILIWILI_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../../..")
set(SDL_DIR "${WILIWILI_DIR}/library/borealis/library/lib/extern/SDL")

set(BUILD_SHARED_LIBS ON CACHE BOOL "")

# Align ELF segments to 16KB memory pages so the app also loads on
# Android 15+ devices running 16KB page kernels
add_link_options(-Wl,-z,max-page-size=16384)

# ---------------------------------------------------------------------------
# mbedtls: TLS backend for cpr/curl, built from source with the NDK toolchain
# ---------------------------------------------------------------------------
include(FetchContent)
set(ENABLE_TESTING OFF CACHE BOOL "" FORCE)
set(ENABLE_PROGRAMS OFF CACHE BOOL "" FORCE)
set(USE_SHARED_MBEDTLS_LIBRARY OFF CACHE BOOL "" FORCE)
set(USE_STATIC_MBEDTLS_LIBRARY ON CACHE BOOL "" FORCE)
# mbedtls must stay static even though BUILD_SHARED_LIBS is ON for SDL/wiliwili
set(BUILD_SHARED_LIBS OFF)
# Optional: use already-unpacked dependency sources instead of downloading them
# during configure. Handy on hosts that cannot reach GitHub release assets from
# inside the build (see PORTING-NOTES.md). Point -DWILIWILI_PREFETCH_DIR at a
# folder containing the sources named as in the list below.
set(WILIWILI_PREFETCH_DIR "" CACHE PATH "Directory with pre-fetched dependency sources")
if (NOT WILIWILI_PREFETCH_DIR AND DEFINED ENV{WILIWILI_PREFETCH_DIR})
    set(WILIWILI_PREFETCH_DIR "$ENV{WILIWILI_PREFETCH_DIR}")
endif ()
if (WILIWILI_PREFETCH_DIR)
    foreach(prefetched_pair
            "MBEDTLS|mbedtls-3.5.2"
            "CURL|curl-8.4.0"
            "ZLIB|zlib-ng-2.0.6"
            "MONGOOSE|mongoose-7.14"
            "TINYXML2|tinyxml2-10.0.0")
        string(REPLACE "|" ";" pair_parts "${prefetched_pair}")
        list(GET pair_parts 0 dep_name)
        list(GET pair_parts 1 dep_dir)
        set(dep_path "${WILIWILI_PREFETCH_DIR}/${dep_dir}")
        # mongoose is a single-file library without its own CMakeLists.txt
        if (IS_DIRECTORY "${dep_path}")
            set(FETCHCONTENT_SOURCE_DIR_${dep_name} "${dep_path}" CACHE PATH "" FORCE)
            message(STATUS "Using pre-fetched ${dep_name} source: ${dep_path}")
        endif ()
    endforeach()
endif ()
FetchContent_Declare(mbedtls
        URL https://github.com/Mbed-TLS/mbedtls/archive/refs/tags/mbedtls-3.5.2.tar.gz)
FetchContent_MakeAvailable(mbedtls)
set(BUILD_SHARED_LIBS ON)

# Pre-seed detection for curl's CMake and cpr's FindMbedTLS module
set(MBEDTLS_INCLUDE_DIRS "${mbedtls_SOURCE_DIR}/include" CACHE INTERNAL "")
set(MBEDTLS_LIBRARY "${mbedtls_BINARY_DIR}/library/${CMAKE_STATIC_LIBRARY_PREFIX}mbedtls${CMAKE_STATIC_LIBRARY_SUFFIX}" CACHE INTERNAL "")
set(MBEDX509_LIBRARY "${mbedtls_BINARY_DIR}/library/${CMAKE_STATIC_LIBRARY_PREFIX}mbedx509${CMAKE_STATIC_LIBRARY_SUFFIX}" CACHE INTERNAL "")
set(MBEDCRYPTO_LIBRARY "${mbedtls_BINARY_DIR}/library/${CMAKE_STATIC_LIBRARY_PREFIX}mbedcrypto${CMAKE_STATIC_LIBRARY_SUFFIX}" CACHE INTERNAL "")

# ---------------------------------------------------------------------------
# SDL2 provides windowing, input and the GL(E) context on Android
# ---------------------------------------------------------------------------
add_subdirectory(${SDL_DIR} SDL)

# Generate a pkg-config file pointing at the prebuilt libmpv for this ABI,
# then make wiliwili's CMake find it through PKG_CONFIG_LIBDIR
set(MPV_LIBS_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../libs/${ANDROID_ABI}")
file(MAKE_DIRECTORY "${CMAKE_BINARY_DIR}/pkgconfig")
file(WRITE "${CMAKE_BINARY_DIR}/pkgconfig/mpv.pc"
"prefix=${MPV_LIBS_DIR}
libdir=\${prefix}
includedir=${WILIWILI_DIR}/mpv-deps/include

Name: mpv
Description: prebuilt libmpv for Android (${ANDROID_ABI})
Version: 0.41.0
Libs: -L\${libdir} -lmpv
Cflags: -I\${includedir}
")
set(ENV{PKG_CONFIG_LIBDIR} "${CMAKE_BINARY_DIR}/pkgconfig")

# ---------------------------------------------------------------------------
# wiliwili: PLATFORM_ANDROID switches the shared cmake toolchain to
# USE_SDL2 + USE_GLES + USE_LIBROMFS and builds libwiliwili.so
# ---------------------------------------------------------------------------
set(PLATFORM_ANDROID ON CACHE BOOL "")

# No pkg-config executable on this Windows build host: hand wiliwili's CMake the
# exact values the generated mpv.pc above would have produced.
set(MPV_VERSION "0.41.0" CACHE STRING "" FORCE)
set(MPV_INCLUDE_DIRS "${WILIWILI_DIR}/mpv-deps/include" CACHE STRING "" FORCE)
set(MPV_LIBRARY_DIRS "${MPV_LIBS_DIR}" CACHE STRING "" FORCE)
set(MPV_STATIC_LIBRARIES "mpv" CACHE STRING "" FORCE)

set(LIBROMFS_PREBUILT_GENERATOR "${WILIWILI_DIR}/libromfs-generator.exe" CACHE STRING "")
# curl 8.4.0 does not detect working poll() in its CMake cross-build.
# Android supports poll() on all supported API levels. The select() fallback
# rejects sockets >= FD_SETSIZE, making curl_easy_perform return error 43.
set(HAVE_POLL_FINE 1 CACHE INTERNAL "Android has working poll()")
add_subdirectory(${WILIWILI_DIR} wiliwili)

# cpr's CMake only sets up include dirs and link libs for its OpenSSL backend,
# wire the mbedtls backend here
target_include_directories(cpr PRIVATE "${MBEDTLS_INCLUDE_DIRS}")
target_link_libraries(cpr PRIVATE mbedtls mbedx509 mbedcrypto)
