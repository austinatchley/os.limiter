# Build:  cmake -B build -DJUCE_DIR=/path/to/JUCE -DCMAKE_BUILD_TYPE=Release && cmake --build build -j
cmake_minimum_required(VERSION 3.22)
project(OsLimiter VERSION 0.2.0)
set(CMAKE_CXX_STANDARD 17)
set(JUCE_DIR "" CACHE PATH "Path to a JUCE checkout (8.x)")
# OSL_SANITIZE: AddressSanitizer + UndefinedBehaviorSanitizer on everything, JUCE included (#12), for the
# plugin self-test and a render through the real binary in CI.
option(OSL_SANITIZE "Build with AddressSanitizer and UndefinedBehaviorSanitizer" OFF)
if(OSL_SANITIZE AND NOT MSVC)
  add_compile_options(-fsanitize=address,undefined -fno-sanitize-recover=all -fno-omit-frame-pointer)
  add_link_options(-fsanitize=address,undefined)
endif()
if(JUCE_DIR)
  add_subdirectory(${JUCE_DIR} ${CMAKE_BINARY_DIR}/JUCE)
else()
  include(FetchContent)
  FetchContent_Declare(JUCE GIT_REPOSITORY https://github.com/juce-framework/JUCE.git GIT_TAG 8.0.4 GIT_SHALLOW ON)
  FetchContent_MakeAvailable(JUCE)
endif()

# Embedded UI fonts (SIL OFL, licences next to them): the same typography on every OS
juce_add_binary_data(OslFonts SOURCES
  Resources/fonts/Inter-Regular.ttf Resources/fonts/Inter-SemiBold.ttf
  Resources/fonts/JetBrainsMono-Regular.ttf Resources/fonts/JetBrainsMono-Bold.ttf)
set_target_properties(OslFonts PROPERTIES POSITION_INDEPENDENT_CODE ON)
# Knobs, keys and surfaces, rendered by art/
file(GLOB PANEL_ART CONFIGURE_DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/Resources/panel/*.png ${CMAKE_CURRENT_SOURCE_DIR}/Resources/panel/*.jpg)
juce_add_binary_data(PanelArt HEADER_NAME PanelArt.h NAMESPACE PanelArt SOURCES ${PANEL_ART})
set_target_properties(PanelArt PROPERTIES POSITION_INDEPENDENT_CODE ON)

juce_add_plugin(OsLimiter
  COMPANY_NAME "os.10"
  BUNDLE_ID com.os10.oslimiter
  PLUGIN_MANUFACTURER_CODE Os10
  PLUGIN_CODE Oslm
  FORMATS VST3 AU Standalone
  PRODUCT_NAME "os-limiter"
  PLUGIN_NAME "os.limiter"
  DESCRIPTION "Zero-lookahead mastering limiter"
  IS_SYNTH FALSE NEEDS_MIDI_INPUT FALSE
  COPY_PLUGIN_AFTER_BUILD FALSE)

target_sources(OsLimiter PRIVATE Source/PluginProcessor.cpp Source/PluginEditor.cpp)
target_include_directories(OsLimiter PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/../cpp/include)
target_compile_definitions(OsLimiter PUBLIC JUCE_WEB_BROWSER=0 JUCE_USE_CURL=0 JUCE_VST3_CAN_REPLACE_VST2=0)
target_link_libraries(OsLimiter PRIVATE OslFonts PanelArt juce::juce_audio_utils juce::juce_dsp
  PUBLIC juce::juce_recommended_config_flags juce::juce_recommended_lto_flags juce::juce_recommended_warning_flags)

# Offline host for parity tests / batch renders through the real plugin binary
juce_add_console_app(osl_host_render PRODUCT_NAME "osl_host_render")
target_sources(osl_host_render PRIVATE tools/HostRender.cpp)
target_include_directories(osl_host_render PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/../cpp/include)
target_compile_definitions(osl_host_render PRIVATE JUCE_MODAL_LOOPS_PERMITTED=1 JUCE_PLUGINHOST_VST3=1 JUCE_WEB_BROWSER=0 JUCE_USE_CURL=0)
if(APPLE)
  target_compile_definitions(osl_host_render PRIVATE JUCE_PLUGINHOST_AU=1)
endif()
target_link_libraries(osl_host_render PRIVATE juce::juce_audio_processors juce::juce_audio_formats juce::juce_audio_utils
  PUBLIC juce::juce_recommended_config_flags)

# Loudness-matched shootout against other limiter plugins, hosted in-process
juce_add_console_app(osl_shootout PRODUCT_NAME "osl_shootout")
target_sources(osl_shootout PRIVATE tools/Shootout.cpp)
target_include_directories(osl_shootout PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/../cpp/include)
target_compile_definitions(osl_shootout PRIVATE JUCE_MODAL_LOOPS_PERMITTED=1 JUCE_PLUGINHOST_VST3=1 JUCE_WEB_BROWSER=0 JUCE_USE_CURL=0)
if(APPLE)
  target_compile_definitions(osl_shootout PRIVATE JUCE_PLUGINHOST_AU=1)
endif()
target_link_libraries(osl_shootout PRIVATE juce::juce_audio_processors juce::juce_audio_formats juce::juce_audio_utils
  PUBLIC juce::juce_recommended_config_flags)

# Renders the editor, fed by a real audio file, to PNG (docs + visual regression)
juce_add_console_app(osl_ui_snapshot PRODUCT_NAME "osl_ui_snapshot")
target_sources(osl_ui_snapshot PRIVATE tools/UiSnapshot.cpp Source/PluginProcessor.cpp Source/PluginEditor.cpp)
target_include_directories(osl_ui_snapshot PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/../cpp/include)
target_compile_definitions(osl_ui_snapshot PRIVATE JUCE_WEB_BROWSER=0 JUCE_USE_CURL=0 JucePlugin_VersionString="${PROJECT_VERSION}"
  JucePlugin_Name="os.limiter" JUCE_STANDALONE_APPLICATION=1 JUCE_MODAL_LOOPS_PERMITTED=1)
target_link_libraries(osl_ui_snapshot PRIVATE OslFonts PanelArt juce::juce_audio_utils juce::juce_audio_formats juce::juce_dsp
  PUBLIC juce::juce_recommended_config_flags)

# Presets / A-B / state round-trip tests on the real processor
juce_add_console_app(osl_plugin_selftest PRODUCT_NAME "osl_plugin_selftest")
target_sources(osl_plugin_selftest PRIVATE tools/SelfTest.cpp Source/PluginProcessor.cpp Source/PluginEditor.cpp)
target_include_directories(osl_plugin_selftest PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/../cpp/include)
target_include_directories(osl_plugin_selftest SYSTEM PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/../cpp/third_party)
target_compile_definitions(osl_plugin_selftest PRIVATE JUCE_WEB_BROWSER=0 JUCE_USE_CURL=0 JucePlugin_VersionString="${PROJECT_VERSION}"
  JucePlugin_Name="os.limiter" JUCE_STANDALONE_APPLICATION=1)
target_link_libraries(osl_plugin_selftest PRIVATE OslFonts PanelArt juce::juce_audio_utils juce::juce_dsp PUBLIC juce::juce_recommended_config_flags)
