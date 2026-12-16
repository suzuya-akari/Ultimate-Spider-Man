# Android (NDK) build: the statically recompiled game code + the Android runtime / D3D9->GLES shims -> libusm.so
# Built by Gradle (android/app/build.gradle.kts), or by hand:
#   cmake -S src/android -B build-android -G Ninja -DCMAKE_TOOLCHAIN_FILE=$ANDROID_NDK/build/cmake/android.toolchain.cmake \
#         -DANDROID_ABI=arm64-v8a -DANDROID_PLATFORM=android-26 -DCMAKE_BUILD_TYPE=Release
cmake_minimum_required(VERSION 3.22)
project(usm_android C)

get_filename_component(ROOT ${CMAKE_CURRENT_SOURCE_DIR}/../.. ABSOLUTE)
set(SRC ${ROOT}/src)

# Statically recompiled USM.exe (tools/recomp/recomp.py; not in git: it is the game's code)
file(GLOB RECOMP_GEN CONFIGURE_DEPENDS ${SRC}/recomp/gen/recomp_*.c)
if(NOT RECOMP_GEN)
    message(FATAL_ERROR "src/recomp/gen is empty: run  USM_EXE=/path/to/USM.exe python3 tools/recomp/recomp.py src/recomp/gen all")
endif()

if(NOT CMAKE_BUILD_TYPE)
    set(CMAKE_BUILD_TYPE Release)
endif()

# FFmpeg's Bink decoders (target ffbink)
include(${ROOT}/vendor/ffmpeg/ffmpeg.cmake)

file(GLOB ANDROID_SRC CONFIGURE_DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/*.c)

add_library(usm SHARED ${RECOMP_GEN} ${SRC}/recomp/fpu_port.c ${ANDROID_SRC})

target_include_directories(usm PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/compat   # <glad/glad.h> stand-in
    ${CMAKE_CURRENT_SOURCE_DIR}
    ${SRC}/recomp
    ${SRC}/recomp/gen
    ${ROOT}/vendor/ffmpeg)

# Same semantics as the Switch build: wrapping arithmetic, unaligned/type-punned pointers, unsigned char, no vectorizer
# (the translated code is ~230 MB of C: -O1 keeps the compile and the binary manageable). -g0: no debug info for it.
target_compile_definitions(usm PRIVATE RC_RELEASE USM_OPENGL)
target_compile_options(usm PRIVATE
    -O1 -g0 -std=gnu11 -w
    -fno-strict-aliasing -fwrapv -funsigned-char
    -fno-vectorize -fno-slp-vectorize
    -fomit-frame-pointer -fno-math-errno   # one more register for the translated code; sqrt/floor without the errno branch
    -fvisibility=hidden -ffunction-sections -fdata-sections)

# The Android-specific layer gets the compat header (libnx names, guest heap, save:/ romfs:/ paths) force-included;
# the generated game code and FFmpeg do not (they use the plain C library).
set_source_files_properties(${ANDROID_SRC} PROPERTIES COMPILE_OPTIONS "-include;${CMAKE_CURRENT_SOURCE_DIR}/android_compat.h")

# The renderer, the D3D9 shim and the shader translator are the code that runs per draw (command recording, state cache,
# uniform diffing, texture conversion) and they are not 230 MB of generated C: they get -O2 and the vectorizer (NEON for the
# texture format conversions) instead of the target's -O1 -fno-vectorize. Source-level options come after the target's.
set_source_files_properties(
    ${CMAKE_CURRENT_SOURCE_DIR}/gl.c ${CMAKE_CURRENT_SOURCE_DIR}/d3d9_null.c ${CMAKE_CURRENT_SOURCE_DIR}/d3d_cg.c
    ${CMAKE_CURRENT_SOURCE_DIR}/native.c
    PROPERTIES COMPILE_OPTIONS "-include;${CMAKE_CURRENT_SOURCE_DIR}/android_compat.h;-O2;-fvectorize;-fslp-vectorize")

# The profiled hot game functions (tools/recomp/hot.txt, written to recomp_hot_*.c by recomp.py) at -O2: the CPU-bound part
# of a frame in the city is mostly in them, and they are a small share of the generated C. Same semantics flags as the rest
# (they come from the target); -DUSM_HOT_O2=OFF puts them back at -O1 if a hot function ever misbehaves at -O2.
option(USM_HOT_O2 "Compile the profiled hot recompiled functions at -O2" ON)
file(GLOB RECOMP_HOT CONFIGURE_DEPENDS ${SRC}/recomp/gen/recomp_hot_*.c)
if(USM_HOT_O2 AND RECOMP_HOT)
    set_source_files_properties(${RECOMP_HOT} PROPERTIES COMPILE_OPTIONS "-O2")
endif()

target_link_libraries(usm PRIVATE ffbink EGL GLESv3 aaudio android log m)
target_link_options(usm PRIVATE -Wl,--gc-sections -Wl,-z,max-page-size=16384 -Wl,--build-id=none)
