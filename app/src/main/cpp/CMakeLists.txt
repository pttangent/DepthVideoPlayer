cmake_minimum_required(VERSION 3.22.1)
project(depthvideo LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

find_package(OpenXR REQUIRED CONFIG)

add_library(native_app_glue STATIC
    ${ANDROID_NDK}/sources/android/native_app_glue/android_native_app_glue.c)
target_include_directories(native_app_glue PUBLIC
    ${ANDROID_NDK}/sources/android/native_app_glue)

add_library(depthvideo SHARED
    main.cpp
    xr_app.cpp
    renderer.cpp
    depth_stage.cpp)

# Keep ANativeActivity_onCreate from the glue library.
set_target_properties(depthvideo PROPERTIES LINK_FLAGS "-u ANativeActivity_onCreate")

target_compile_definitions(depthvideo PRIVATE XR_USE_PLATFORM_ANDROID XR_USE_GRAPHICS_API_OPENGL_ES)
target_compile_options(depthvideo PRIVATE -Wall -Wno-unused-parameter)

target_link_libraries(depthvideo
    native_app_glue
    OpenXR::openxr_loader
    android
    EGL
    GLESv3
    log)

target_sources(depthvideo PRIVATE video_surface.cpp)
target_link_libraries(depthvideo mediandk)
