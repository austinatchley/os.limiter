# Build:  cmake -B build -DJUCE_DIR=/path/to/JUCE -DCMAKE_BUILD_TYPE=Release && cmake --build build -j
cmake_minimum_required(VERSION 3.22)
project(ZLLimiter VERSION 0.1.0)
set(CMAKE_CXX_STANDARD 17)
set(JUCE_DIR "" CACHE PATH "Path to a JUCE checkout (8.x)")
if(JUCE_DIR)
  add_subdirectory(${JUCE_DIR} ${CMAKE_BINARY_DIR}/JUCE)
else()
  include(FetchContent)
  FetchContent_Declare(JUCE GIT_REPOSITORY https://github.com/juce-framework/JUCE.git GIT_TAG 8.0.4 GIT_SHALLOW ON)
  FetchContent_MakeAvailable(JUCE)
endif()

juce_add_plugin(ZLLimiter
  COMPANY_NAME "ZL"
  PLUGIN_MANUFACTURER_CODE Zlab
  PLUGIN_CODE Zlm1
  FORMATS VST3 AU Standalone
  PRODUCT_NAME "ZL Limiter"
  IS_SYNTH FALSE NEEDS_MIDI_INPUT FALSE
  COPY_PLUGIN_AFTER_BUILD FALSE)

target_sources(ZLLimiter PRIVATE Source/PluginProcessor.cpp Source/PluginEditor.cpp)
target_include_directories(ZLLimiter PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/../cpp/include)
target_compile_definitions(ZLLimiter PUBLIC JUCE_WEB_BROWSER=0 JUCE_USE_CURL=0 JUCE_VST3_CAN_REPLACE_VST2=0)
target_link_libraries(ZLLimiter PRIVATE juce::juce_audio_utils juce::juce_dsp
  PUBLIC juce::juce_recommended_config_flags juce::juce_recommended_lto_flags juce::juce_recommended_warning_flags)

# Offline host for parity tests / batch renders through the real plugin binary
juce_add_console_app(zl_host_render PRODUCT_NAME "zl_host_render")
target_sources(zl_host_render PRIVATE tools/HostRender.cpp)
target_compile_definitions(zl_host_render PRIVATE JUCE_MODAL_LOOPS_PERMITTED=1 JUCE_PLUGINHOST_VST3=1 JUCE_WEB_BROWSER=0 JUCE_USE_CURL=0)
target_link_libraries(zl_host_render PRIVATE juce::juce_audio_processors juce::juce_audio_formats juce::juce_audio_utils
  PUBLIC juce::juce_recommended_config_flags)

# Renders the editor, fed by a real audio file, to PNG (docs + visual regression)
juce_add_console_app(zl_ui_snapshot PRODUCT_NAME "zl_ui_snapshot")
target_sources(zl_ui_snapshot PRIVATE tools/UiSnapshot.cpp Source/PluginProcessor.cpp Source/PluginEditor.cpp)
target_include_directories(zl_ui_snapshot PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/../cpp/include)
target_compile_definitions(zl_ui_snapshot PRIVATE JUCE_WEB_BROWSER=0 JUCE_USE_CURL=0 JucePlugin_VersionString="${PROJECT_VERSION}"
  JucePlugin_Name="ZL Limiter" JUCE_STANDALONE_APPLICATION=1 JUCE_MODAL_LOOPS_PERMITTED=1)
target_link_libraries(zl_ui_snapshot PRIVATE juce::juce_audio_utils juce::juce_audio_formats juce::juce_dsp
  PUBLIC juce::juce_recommended_config_flags)
