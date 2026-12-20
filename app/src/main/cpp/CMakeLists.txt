cmake_minimum_required(VERSION 3.22.1)
project(ambiplayer LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

# --- Resonance Audio (ambisonic rotation + binaural decoding) ---
set(RESONANCE_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/../../../../third_party/resonance-audio")
set(BUILD_RESONANCE_AUDIO_API ON CACHE BOOL "" FORCE)
add_subdirectory(${RESONANCE_ROOT} resonance-audio EXCLUDE_FROM_ALL)

# --- OpenXR loader (prefab from the Khronos AAR) ---
find_package(OpenXR REQUIRED CONFIG)

# --- NativeActivity glue from the NDK ---
add_library(native_app_glue STATIC
        ${ANDROID_NDK}/sources/android/native_app_glue/android_native_app_glue.c)
target_include_directories(native_app_glue PUBLIC
        ${ANDROID_NDK}/sources/android/native_app_glue)

# --- The player ---
add_library(ambiplayer SHARED
        main.cpp
        XrApp.cpp
        VideoPlayer.cpp
        VideoBlitter.cpp
        AudioEngine.cpp
        WavReader.cpp
        RemoteControl.cpp)

target_include_directories(ambiplayer PRIVATE
        ${RESONANCE_ROOT}
        ${RESONANCE_ROOT}/resonance_audio)

target_compile_definitions(ambiplayer PRIVATE XR_USE_PLATFORM_ANDROID XR_USE_GRAPHICS_API_OPENGL_ES)
target_compile_options(ambiplayer PRIVATE -Wall -Wextra -Wno-unused-parameter -Wno-missing-field-initializers)

# NativeActivity looks up ANativeActivity_onCreate by name; keep it exported.
set_target_properties(ambiplayer PROPERTIES LINK_FLAGS "-u ANativeActivity_onCreate")

target_link_libraries(ambiplayer
        native_app_glue
        ResonanceAudioStatic
        OpenXR::openxr_loader
        android
        log
        EGL
        GLESv3
        mediandk
        aaudio)
