# SPDX-License-Identifier: GPL-2.0-or-later
cmake_minimum_required(VERSION 3.16)
project(video_processing_am9 VERSION 0.4.4 LANGUAGES C CXX)
include(GNUInstallDirs)
include(CheckCXXCompilerFlag)
# A GNU unique symbol pins the library in the process: dlclose() keeps it and
# Kodi would run the previous version after an add-on update.
check_cxx_compiler_flag(-fno-gnu-unique VP_NO_GNU_UNIQUE)
if(VP_NO_GNU_UNIQUE)
  add_compile_options($<$<COMPILE_LANGUAGE:CXX>:-fno-gnu-unique>)
endif()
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

# With the headers of a Kodi that has the video processor interface, the add-on
# is built for it. Otherwise for the ABI 3 of the first AM9 images.
set(VP_KODI_DEVKIT "" CACHE PATH "Directory of kodi/addon-instance/VideoProcessor.h")
add_library(video-processing-am9 SHARED src/AM9Module.cpp)
if(VP_KODI_DEVKIT)
  if(NOT EXISTS "${VP_KODI_DEVKIT}/kodi/addon-instance/VideoProcessor.h")
    message(FATAL_ERROR "No kodi/addon-instance/VideoProcessor.h in ${VP_KODI_DEVKIT}")
  endif()
  target_sources(video-processing-am9 PRIVATE src/AM9Kodi.cpp)
  target_include_directories(video-processing-am9 PRIVATE "${VP_KODI_DEVKIT}")
  foreach(interface GLOBAL_VERSION_MAIN GLOBAL_VERSION_GENERAL INSTANCE_VERSION_VIDEOCODEC INSTANCE_VERSION_VIDEOPROCESSOR)
    file(STRINGS "${VP_KODI_DEVKIT}/kodi/versions.h" line REGEX "#define ADDON_${interface} ")
    string(REGEX REPLACE ".*\"([0-9.]+)\".*" "\\1" version "${line}")
    string(REGEX REPLACE "(GLOBAL|INSTANCE)_VERSION_(.*)" "\\1.\\2" name "${interface}")
    string(TOLOWER "${name}" name)
    string(APPEND VP_IMPORTS "    <import addon=\"kodi.binary.${name}\" version=\"${version}\"/>\n")
  endforeach()
  add_subdirectory(test-addon)
else()
  set(VP_IMPORTS "    <import addon=\"kodi.binary.instance.videoprocessor\" version=\"3.0.0\"/>\n")
endif()
configure_file(addon.xml.in addon.xml @ONLY)
set_target_properties(video-processing-am9 PROPERTIES
  CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON CXX_VISIBILITY_PRESET hidden
  VISIBILITY_INLINES_HIDDEN ON)
target_include_directories(video-processing-am9 PRIVATE include ${VP_GLES_INCLUDE} ${VP_EGL_INCLUDE})
# Optional pinned edge264 MVC decoder, built only into the extension.
set(VP_MVC_ROOT "" CACHE PATH "Optional edge264-mvc source directory")
if(VP_MVC_ROOT)
  target_sources(video-processing-am9 PRIVATE "${VP_MVC_ROOT}/src/edge264mvc.c")
  target_include_directories(video-processing-am9 PRIVATE "${VP_MVC_ROOT}")
  set_source_files_properties("${VP_MVC_ROOT}/src/edge264mvc.c" PROPERTIES
    COMPILE_OPTIONS "-std=gnu11;-fwrapv;-flax-vector-conversions;-Wno-override-init;-Wno-error=sign-compare")
endif()
target_link_libraries(video-processing-am9 PRIVATE
  ${VP_GLES_LIBRARY} ${VP_EGL_LIBRARY} fmt::fmt-header-only
  Threads::Threads ${CMAKE_DL_LIBS})

# Opt-in local AM9 test image: same pinned runtime and model inputs as the
# system libadla-aml package, provided by the caller's build environment.
set(VP_ADLA_ROOT "" CACHE PATH "Optional extracted Amlogic SDK and model build directory")
if(VP_ADLA_ROOT)
  if(NOT VP_ADDON_PLATFORM STREQUAL "linux-aarch64" OR
     NOT CMAKE_SYSTEM_PROCESSOR MATCHES "^(aarch64|arm64|ARM64)$")
    message(FATAL_ERROR "The supplied ADLA runtime is for Linux ARM64 only")
  endif()
  set(VP_ADLA_LIBDIR "${VP_ADLA_ROOT}/usr/lib/aarch64-linux-gnu")
  foreach(file usr/include/nn_sdk.h usr/lib/aarch64-linux-gnu/libadla.so
      usr/lib/aarch64-linux-gnu/libnnsdk.so LICENSE.rife)
    if(NOT EXISTS "${VP_ADLA_ROOT}/${file}")
      message(FATAL_ERROR "ADLA runtime input missing: ${file}")
    endif()
  endforeach()
  add_library(video-processing-am9-adla SHARED src/adla/rife.cpp)
  set_target_properties(video-processing-am9-adla PROPERTIES
    OUTPUT_NAME rife-adla CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON)
  target_include_directories(video-processing-am9-adla PRIVATE "${VP_ADLA_ROOT}/usr/include")
  target_link_libraries(video-processing-am9-adla PRIVATE ${CMAKE_DL_LIBS})
endif()

# Kodi's zip installer expects a root directory named by the add-on id.
set(VP_ZIP_DIR "${CMAKE_CURRENT_BINARY_DIR}/video.processing.am9")
set(VP_MODEL_COMMANDS)
set(VP_ADLA_COMMANDS)
set(VP_MVC_COMMANDS)
if(VP_MVC_ROOT)
  list(APPEND VP_MVC_COMMANDS COMMAND ${CMAKE_COMMAND} -E copy "${VP_MVC_ROOT}/LICENSE_BSD.txt" "${VP_ZIP_DIR}/LICENSE.mvc")
endif()
set(VP_ZIP_DEPENDS video-processing-am9)
if(VP_GPU_MODEL)
  list(APPEND VP_MODEL_COMMANDS
    COMMAND ${CMAKE_COMMAND} -E copy "${VP_GPU_MODEL}" "${VP_ZIP_DIR}/flownet.bin"
    COMMAND ${CMAKE_COMMAND} -E copy "${VP_GPU_MODEL_LICENSE}" "${VP_ZIP_DIR}/LICENSE.model")
endif()
if(VP_ADLA_ROOT)
  list(APPEND VP_ZIP_DEPENDS video-processing-am9-adla)
  list(APPEND VP_ADLA_COMMANDS
    COMMAND ${CMAKE_COMMAND} -E make_directory "${VP_ZIP_DIR}/adla/models"
    COMMAND ${CMAKE_COMMAND} -E copy "$<TARGET_FILE:video-processing-am9-adla>" "${VP_ZIP_DIR}/adla/librife-adla.so"
    COMMAND ${CMAKE_COMMAND} -E copy "${VP_ADLA_LIBDIR}/libadla.so" "${VP_ADLA_LIBDIR}/libnnsdk.so" "${VP_ZIP_DIR}/adla/"
    COMMAND ${CMAKE_COMMAND} -E copy "${VP_ADLA_ROOT}/LICENSE.rife" "${VP_ZIP_DIR}/adla/models/LICENSE")
  foreach(stage RANGE 0 3)
    foreach(profile "" "hd/" "ultimate/")
      if(NOT EXISTS "${VP_ADLA_ROOT}/${profile}if${stage}.adla")
        message(FATAL_ERROR "ADLA model missing: ${profile}if${stage}.adla")
      endif()
      list(APPEND VP_ADLA_COMMANDS
        COMMAND ${CMAKE_COMMAND} -E make_directory "${VP_ZIP_DIR}/adla/models/${profile}"
        COMMAND ${CMAKE_COMMAND} -E copy "${VP_ADLA_ROOT}/${profile}if${stage}.adla"
          "${VP_ZIP_DIR}/adla/models/${profile}if${stage}.adla")
    endforeach()
  endforeach()
endif()
add_custom_target(video-processing-am9-zip
  COMMAND ${CMAKE_COMMAND} -E rm -rf "${VP_ZIP_DIR}"
  COMMAND ${CMAKE_COMMAND} -E make_directory "${VP_ZIP_DIR}"
  COMMAND ${CMAKE_COMMAND} -E copy "$<TARGET_FILE:video-processing-am9>" "${VP_ZIP_DIR}/libvideo-processing-am9.so"
  COMMAND ${CMAKE_COMMAND} -E copy "${CMAKE_CURRENT_BINARY_DIR}/addon.xml" "${VP_ZIP_DIR}/addon.xml"
  COMMAND ${CMAKE_COMMAND} -E copy "${CMAKE_CURRENT_SOURCE_DIR}/LICENSE" "${VP_ZIP_DIR}/LICENSE"
  ${VP_MODEL_COMMANDS}
  COMMAND ${CMAKE_COMMAND} -E copy_directory "${CMAKE_CURRENT_SOURCE_DIR}/resources" "${VP_ZIP_DIR}/resources"
  ${VP_MVC_COMMANDS}
  ${VP_ADLA_COMMANDS}
  COMMAND ${CMAKE_COMMAND} -E tar cf "${CMAKE_CURRENT_BINARY_DIR}/video.processing.am9-${PROJECT_VERSION}-${VP_ADDON_PLATFORM}.zip" --format=zip video.processing.am9
  WORKING_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}"
  DEPENDS ${VP_ZIP_DEPENDS}
  VERBATIM)
