# DirectShow frame interpolation filter and its graph-free tests.
add_library(pf-frc-core STATIC schedule.cpp pipeline.cpp filter.cpp)
target_include_directories(pf-frc-core PUBLIC
  ${CMAKE_CURRENT_SOURCE_DIR}
  ${CMAKE_SOURCE_DIR}/renderer
  ${CMAKE_SOURCE_DIR}/include)
target_compile_features(pf-frc-core PUBLIC cxx_std_20)
target_compile_definitions(pf-frc-core PUBLIC NOMINMAX UNICODE _UNICODE)
target_link_libraries(pf-frc-core PUBLIC polaris ole32 oleaut32 uuid strmiids user32)

add_library(pf-frc MODULE entry.cpp PolarisFlowFRC.def)
set_target_properties(pf-frc PROPERTIES PREFIX "" OUTPUT_NAME PolarisFlowFRC SUFFIX ".ax")
target_link_libraries(pf-frc PRIVATE pf-frc-core)
target_compile_definitions(pf-frc PRIVATE NOMINMAX UNICODE _UNICODE)
# The exports come from the .def file, so MSVC asks for PRIVATE on each one.
target_link_options(pf-frc PRIVATE /IGNORE:4104)

# Video renderer build: same core, but the filter exposes one input pin and
# drives MPC-VR itself, so the player only ever sees a renderer.
add_library(pf-frc-renderer MODULE entry.cpp filter.cpp pipeline.cpp schedule.cpp
            PolarisFlowFRC.def)
set_target_properties(pf-frc-renderer PROPERTIES PREFIX "" OUTPUT_NAME PolarisFlowRenderer
                      SUFFIX ".ax")
target_compile_definitions(pf-frc-renderer PRIVATE PF_RENDERER_MODE NOMINMAX UNICODE _UNICODE)
target_include_directories(pf-frc-renderer PRIVATE
  ${CMAKE_CURRENT_SOURCE_DIR}
  ${CMAKE_SOURCE_DIR}/renderer
  ${CMAKE_SOURCE_DIR}/include)
target_compile_features(pf-frc-renderer PRIVATE cxx_std_20)
target_link_libraries(pf-frc-renderer PRIVATE polaris ole32 oleaut32 uuid strmiids user32)
target_link_options(pf-frc-renderer PRIVATE /IGNORE:4104)

# Standalone preview: real window + LAV + the renderer build, no player needed.
add_executable(pf-preview ${CMAKE_SOURCE_DIR}/tools/preview.cpp)
target_include_directories(pf-preview PRIVATE
  ${CMAKE_CURRENT_SOURCE_DIR}
  ${CMAKE_SOURCE_DIR}/renderer)
target_compile_definitions(pf-preview PRIVATE NOMINMAX UNICODE _UNICODE)
target_compile_features(pf-preview PRIVATE cxx_std_20)
target_link_libraries(pf-preview PRIVATE polaris ole32 oleaut32 uuid strmiids user32 gdi32)

# Standalone CP-03 panel: instance discovery and preset import/export.
add_executable(pf-panel ${CMAKE_SOURCE_DIR}/tools/panel.cpp)
target_include_directories(pf-panel PRIVATE
  ${CMAKE_CURRENT_SOURCE_DIR}
  ${CMAKE_SOURCE_DIR}/renderer)
target_compile_definitions(pf-panel PRIVATE NOMINMAX UNICODE _UNICODE)
target_compile_features(pf-panel PRIVATE cxx_std_20)
target_link_libraries(pf-panel PRIVATE user32 gdi32 comdlg32)
if(BUILD_TESTING)
  add_test(NAME panel-selftest COMMAND pf-panel --selftest)
  add_test(NAME panel-window-selftest COMMAND pf-panel --window-selftest)
endif()

if(BUILD_TESTING)
  add_executable(pf-frc-check ${CMAKE_SOURCE_DIR}/tests/filter_graph.cpp)
  target_link_libraries(pf-frc-check PRIVATE pf-frc-core)
  target_compile_definitions(pf-frc-check PRIVATE NOMINMAX UNICODE _UNICODE)
  add_test(NAME filter-graph COMMAND pf-frc-check)
  add_test(NAME filter-dll COMMAND pf-frc-check $<TARGET_FILE:pf-frc>)

  add_executable(pf-frc-io-check ${CMAKE_SOURCE_DIR}/tests/filter_graph_io.cpp)
  target_link_libraries(pf-frc-io-check PRIVATE pf-frc-core)
  target_compile_definitions(pf-frc-io-check PRIVATE NOMINMAX UNICODE _UNICODE)
  add_test(NAME filter-graph-io COMMAND pf-frc-io-check)

  add_executable(pf-frc-mpcvr-check ${CMAKE_SOURCE_DIR}/tests/filter_mpcvr.cpp)
  target_link_libraries(pf-frc-mpcvr-check PRIVATE pf-frc-core)
  target_compile_definitions(pf-frc-mpcvr-check PRIVATE NOMINMAX UNICODE _UNICODE)
  add_test(NAME filter-mpcvr COMMAND pf-frc-mpcvr-check)

  add_executable(pf-frc-renderer-check ${CMAKE_SOURCE_DIR}/tests/filter_renderer.cpp
                 filter.cpp pipeline.cpp schedule.cpp)
  target_compile_definitions(pf-frc-renderer-check PRIVATE PF_RENDERER_MODE NOMINMAX UNICODE
                             _UNICODE)
  target_include_directories(pf-frc-renderer-check PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}
    ${CMAKE_SOURCE_DIR}/renderer
    ${CMAKE_SOURCE_DIR}/include)
  target_compile_features(pf-frc-renderer-check PRIVATE cxx_std_20)
  target_link_libraries(pf-frc-renderer-check PRIVATE polaris ole32 oleaut32 uuid strmiids
                        user32)
  add_test(NAME filter-renderer COMMAND pf-frc-renderer-check)
endif()
