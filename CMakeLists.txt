# SPDX-License-Identifier: GPL-2.0-or-later
cmake_minimum_required(VERSION 3.16)
project(video_processing_am9 VERSION 0.1.0 LANGUAGES CXX)
include(GNUInstallDirs)
find_package(fmt CONFIG REQUIRED)
find_package(Threads REQUIRED)
find_path(VP_GLES_INCLUDE GLES3/gl3.h)
find_path(VP_EGL_INCLUDE EGL/egl.h)
find_library(VP_GLES_LIBRARY NAMES GLESv2 libGLESv2.so.2)
find_library(VP_EGL_LIBRARY NAMES EGL libEGL.so.1)
if(NOT VP_GLES_INCLUDE OR NOT VP_EGL_INCLUDE OR NOT VP_GLES_LIBRARY OR NOT VP_EGL_LIBRARY)
  message(FATAL_ERROR "AM9 module requires GLES 3 and EGL development files")
endif()

set(VP_ADDON_PLATFORM "linux-${CMAKE_SYSTEM_PROCESSOR}" CACHE STRING "Kodi Linux platform tag")
set(VP_GPU_MODEL "" CACHE FILEPATH "Optional MIT-licensed RIFE 4.6 flownet.bin")
set(VP_GPU_MODEL_LICENSE "" CACHE FILEPATH "License accompanying the model")
if(VP_GPU_MODEL AND (NOT EXISTS "${VP_GPU_MODEL}" OR NOT EXISTS "${VP_GPU_MODEL_LICENSE}"))
  message(FATAL_ERROR "A supplied GPU model must include its license")
endif()
configure_file(addon.xml.in addon.xml @ONLY)

add_library(video-processing-am9 SHARED src/AM9Module.cpp)
set_target_properties(video-processing-am9 PROPERTIES
  CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON CXX_VISIBILITY_PRESET hidden
  VISIBILITY_INLINES_HIDDEN ON)
target_include_directories(video-processing-am9 PRIVATE include ${VP_GLES_INCLUDE} ${VP_EGL_INCLUDE})
target_link_libraries(video-processing-am9 PRIVATE
  ${VP_GLES_LIBRARY} ${VP_EGL_LIBRARY} fmt::fmt-header-only
  Threads::Threads ${CMAKE_DL_LIBS})

# Kodi's zip installer expects a root directory named by the add-on id.
set(VP_ZIP_DIR "${CMAKE_CURRENT_BINARY_DIR}/video.processing.am9")
set(VP_MODEL_COMMANDS)
if(VP_GPU_MODEL)
  list(APPEND VP_MODEL_COMMANDS
    COMMAND ${CMAKE_COMMAND} -E copy "${VP_GPU_MODEL}" "${VP_ZIP_DIR}/flownet.bin"
    COMMAND ${CMAKE_COMMAND} -E copy "${VP_GPU_MODEL_LICENSE}" "${VP_ZIP_DIR}/LICENSE.model")
endif()
add_custom_target(video-processing-am9-zip
  COMMAND ${CMAKE_COMMAND} -E rm -rf "${VP_ZIP_DIR}"
  COMMAND ${CMAKE_COMMAND} -E make_directory "${VP_ZIP_DIR}"
  COMMAND ${CMAKE_COMMAND} -E copy "$<TARGET_FILE:video-processing-am9>" "${VP_ZIP_DIR}/libvideo-processing-am9.so"
  COMMAND ${CMAKE_COMMAND} -E copy "${CMAKE_CURRENT_BINARY_DIR}/addon.xml" "${VP_ZIP_DIR}/addon.xml"
  COMMAND ${CMAKE_COMMAND} -E copy "${CMAKE_CURRENT_SOURCE_DIR}/LICENSE" "${VP_ZIP_DIR}/LICENSE"
  ${VP_MODEL_COMMANDS}
  COMMAND ${CMAKE_COMMAND} -E tar cf "${CMAKE_CURRENT_BINARY_DIR}/video.processing.am9-${PROJECT_VERSION}-${VP_ADDON_PLATFORM}.zip" --format=zip video.processing.am9
  WORKING_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}"
  DEPENDS video-processing-am9
  VERBATIM)
