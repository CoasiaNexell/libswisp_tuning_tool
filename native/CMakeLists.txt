# SPDX-License-Identifier: Apache-2.0
# Copyright (c) 2026 CoAsia Nexell Co., Ltd.
cmake_minimum_required(VERSION 3.18)
project(swisp_live LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
if(NOT CMAKE_BUILD_TYPE)
    set(CMAKE_BUILD_TYPE Release)
endif()

# OpenCV 4.10 in /usr/local, the one nexell_swisp and libcndcam link; the
# system 4.5 must not be mixed in.
find_package(OpenCV 4.10 REQUIRED COMPONENTS core imgproc imgcodecs PATHS /usr/local NO_DEFAULT_PATH)
# 0.10: the filter windows, shading limits and toe are IspConfig fields (ABI break from 0.9).
find_package(nexell_swisp 0.10 REQUIRED)
message(STATUS "Nexell SW ISP: ${nexell_swisp_VERSION} (${nexell_swisp_DIR})")
find_package(cndcam_core REQUIRED)
find_package(cndcam_rectify REQUIRED)
find_package(cndcam_calibstore REQUIRED)
find_package(cndcam_calcdepth REQUIRED)

# Camera / ISP / depth core (the same files as nexell_isp_iqv_validation's swisp_tune).
add_library(swisp_live_core STATIC common.cpp live_pipe.cpp v4l2_stereo.cpp depth_stage.cpp)
target_include_directories(swisp_live_core PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(swisp_live_core PUBLIC
    nexell::swisp
    cndcam::core cndcam::rectify cndcam::calibstore cndcam::calcdepth
    ${OpenCV_LIBS} pthread)

# --- GUI (GLFW + ImGui, the way cndcam_validation_tool builds its window) ---
find_package(glfw3 REQUIRED)       # system package (/usr/lib/aarch64-linux-gnu/cmake/glfw3)
find_package(OpenGL REQUIRED)
# CUDA for the display path (gui/gpu_view.cu): the ISP's device pictures are
# reduced and handed to GL on the GPU, as cndcam_viewer does.
if(NOT CMAKE_CUDA_COMPILER AND EXISTS /usr/local/cuda/bin/nvcc)
    set(CMAKE_CUDA_COMPILER /usr/local/cuda/bin/nvcc)
endif()
if(NOT DEFINED CMAKE_CUDA_ARCHITECTURES)
    set(CMAKE_CUDA_ARCHITECTURES 87)   # Orin
endif()
enable_language(CUDA)
find_package(CUDAToolkit REQUIRED)

# ImGui v1.91.8 (the version validation_tool pins). Its already-fetched copy is
# used when present so the build needs no network.
set(_imgui_local $ENV{HOME}/cndcam_validation_tool/build/_deps/imgui-src)
if(NOT IMGUI_DIR AND EXISTS ${_imgui_local}/imgui.cpp)
    set(IMGUI_DIR ${_imgui_local})
endif()
if(NOT IMGUI_DIR)
    include(FetchContent)
    FetchContent_Declare(imgui GIT_REPOSITORY https://github.com/ocornut/imgui.git GIT_TAG v1.91.8)
    FetchContent_MakeAvailable(imgui)
    set(IMGUI_DIR ${imgui_SOURCE_DIR})
endif()
message(STATUS "ImGui: ${IMGUI_DIR}")

add_executable(swisp_tuning_tool
    gui/app.cpp gui/live_worker.cpp gui/proc.cpp gui/gpu_view.cu
    ${IMGUI_DIR}/imgui.cpp ${IMGUI_DIR}/imgui_draw.cpp ${IMGUI_DIR}/imgui_tables.cpp
    ${IMGUI_DIR}/imgui_widgets.cpp
    ${IMGUI_DIR}/backends/imgui_impl_glfw.cpp ${IMGUI_DIR}/backends/imgui_impl_opengl3.cpp)
target_include_directories(swisp_tuning_tool PRIVATE ${IMGUI_DIR} ${IMGUI_DIR}/backends)
# Where `python3 -m swisp_live` runs from (the package's parent folder).
# The package build sets it to the install folder (packaging/build_deb.sh).
get_filename_component(_root ${CMAKE_CURRENT_SOURCE_DIR}/.. ABSOLUTE)
set(SWISP_LIVE_ROOT "${_root}" CACHE PATH "Folder holding swisp_live/ and config/ at run time")
file(READ ${_root}/VERSION _ver)
string(STRIP "${_ver}" SWISP_LIVE_VERSION)
message(STATUS "libswisp_tuning_tool ${SWISP_LIVE_VERSION}, root ${SWISP_LIVE_ROOT}")
target_compile_definitions(swisp_tuning_tool PRIVATE SWISP_LIVE_ROOT="${SWISP_LIVE_ROOT}"
                                                  SWISP_LIVE_VERSION="${SWISP_LIVE_VERSION}")
target_link_libraries(swisp_tuning_tool PRIVATE swisp_live_core glfw OpenGL::GL CUDA::cudart)
set_target_properties(swisp_tuning_tool PROPERTIES
    CUDA_STANDARD 17
    BUILD_RPATH "/usr/local/lib"
    LINK_FLAGS "-Wl,--disable-new-dtags")

# The shipped ISP defaults as an isp_config file (the Python half reads them for the
# ISP panel: 0.10 installs its profiles sealed, so they cannot be read as YAML).
add_executable(swisp_live_defaults defaults.cpp)
target_link_libraries(swisp_live_defaults PRIVATE nexell::swisp)
set_target_properties(swisp_live_defaults PROPERTIES BUILD_RPATH "/usr/local/lib" LINK_FLAGS "-Wl,--disable-new-dtags")

# Per-stage timing of the live loop, no window (bench.cpp).
add_executable(swisp_live_bench bench.cpp gui/gpu_view.cu)
target_link_libraries(swisp_live_bench PRIVATE swisp_live_core OpenGL::GL CUDA::cudart)
set_target_properties(swisp_live_bench PROPERTIES BUILD_RPATH "/usr/local/lib" LINK_FLAGS "-Wl,--disable-new-dtags")
