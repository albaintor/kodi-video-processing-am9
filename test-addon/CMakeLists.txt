# SPDX-License-Identifier: GPL-2.0-or-later
# Test add-on for the video processor interface: copy, blended interpolation,
# upscaling and tone mapping on the GPU, without the engine. It shows whether
# the pictures of a stream reach an add-on, and with which format.
set(TEST_ID videoprocessor.test)
set(TEST_DIR "${CMAKE_CURRENT_BINARY_DIR}/${TEST_ID}")
add_library(videoprocessor-test SHARED src/addon.cpp src/gles.cpp)
set_target_properties(videoprocessor-test PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON
  CXX_VISIBILITY_PRESET hidden PREFIX "" OUTPUT_NAME ${TEST_ID})
target_include_directories(videoprocessor-test PRIVATE "${VP_KODI_DEVKIT}" ${VP_GLES_INCLUDE})
target_link_libraries(videoprocessor-test PRIVATE ${VP_GLES_LIBRARY})
configure_file(addon.xml.in addon.xml @ONLY)
add_custom_target(videoprocessor-test-zip
  COMMAND ${CMAKE_COMMAND} -E rm -rf "${TEST_DIR}"
  COMMAND ${CMAKE_COMMAND} -E copy_directory "${CMAKE_CURRENT_SOURCE_DIR}/${TEST_ID}" "${TEST_DIR}"
  COMMAND ${CMAKE_COMMAND} -E copy "$<TARGET_FILE:videoprocessor-test>" "${CMAKE_CURRENT_BINARY_DIR}/addon.xml" "${TEST_DIR}/"
  COMMAND ${CMAKE_COMMAND} -E tar cf "${CMAKE_BINARY_DIR}/${TEST_ID}-0.2.0-${VP_ADDON_PLATFORM}.zip" --format=zip ${TEST_ID}
  WORKING_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}"
  DEPENDS videoprocessor-test
  VERBATIM)
