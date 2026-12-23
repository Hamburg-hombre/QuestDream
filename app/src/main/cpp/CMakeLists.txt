cmake_minimum_required(VERSION 3.22.1)
project("qvr" C CXX)

find_package(OpenXR REQUIRED CONFIG)

# GVR -> OpenXR bridge (replaces libgvr.so for the game)
add_library(qvr SHARED qvr_tramp.c qvr_xr.cpp qcam.cpp)
# GL tracer (replaces libGLESv2.so for the game). The file name must be exactly 12 characters: libqlesv2.so
add_library(qlesv2 SHARED qgl_tramp.c qgl.cpp)

if(ANDROID_ABI STREQUAL "armeabi-v7a")
    target_compile_options(qvr PRIVATE -marm -O2)
    target_compile_options(qlesv2 PRIVATE -marm -O2)
endif()
target_compile_options(qvr PRIVATE -fno-exceptions -fno-rtti)
target_compile_options(qlesv2 PRIVATE -fno-exceptions -fno-rtti)
target_link_options(qvr PRIVATE -Wl,--version-script=${CMAKE_CURRENT_SOURCE_DIR}/qvr.map)
target_link_options(qlesv2 PRIVATE -Wl,--version-script=${CMAKE_CURRENT_SOURCE_DIR}/qgl.map)
target_link_libraries(qvr OpenXR::openxr_loader EGL GLESv2 log dl camera2ndk mediandk)
target_link_libraries(qlesv2 log dl)

# --- paste at the END of app/src/main/cpp/CMakeLists.txt (replaces the earlier gvrprobe lines) ---
# General bridge: a drop-in libgvr.so for other Daydream apps. Same source as the Mekorama bridge, built with QVR_GENERIC.
add_library(gvrxr SHARED gvr_fwd.c qvr_xr.cpp qcam.cpp)
target_compile_definitions(gvrxr PRIVATE QVR_GENERIC=1)
if(ANDROID_ABI STREQUAL "armeabi-v7a")
    target_compile_options(gvrxr PRIVATE -marm -O2)
endif()
target_compile_options(gvrxr PRIVATE -fno-exceptions -fno-rtti)
target_link_options(gvrxr PRIVATE -Wl,--version-script=${CMAKE_CURRENT_SOURCE_DIR}/gvrxr.map)
target_link_libraries(gvrxr OpenXR::openxr_loader EGL GLESv2 log dl camera2ndk mediandk)
