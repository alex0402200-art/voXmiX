cmake_minimum_required(VERSION 3.22)
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded")   # exe mandiri, tanpa perlu runtime VC++
project(VoxMix VERSION 1.0.1 LANGUAGES C CXX)
set(CMAKE_CXX_STANDARD 20)

include(FetchContent)
FetchContent_Declare(JUCE GIT_REPOSITORY https://github.com/juce-framework/JUCE.git GIT_TAG 8.0.6 GIT_SHALLOW ON)
FetchContent_MakeAvailable(JUCE)

juce_add_gui_app(VoxMix PRODUCT_NAME "VoxMix" NEEDS_WEBVIEW2 TRUE
  ICON_BIG "${CMAKE_CURRENT_SOURCE_DIR}/UI/VoxMix.png")
juce_add_binary_data(UIData SOURCES UI/voXmiX_mixer.html)   # UI HTML ditanam ke dalam exe
target_sources(VoxMix PRIVATE Source/Main.cpp)
target_compile_definitions(VoxMix PRIVATE
  JUCE_WEB_BROWSER=1 JUCE_USE_WIN_WEBVIEW2_WITH_STATIC_LINKING=1
  JUCE_PLUGINHOST_VST3=1 JUCE_USE_CURL=0 JUCE_STRICT_REFCOUNTEDPOINTER=1)
target_link_libraries(VoxMix PRIVATE UIData
  juce::juce_gui_extra juce::juce_audio_utils juce::juce_audio_processors juce::juce_dsp
  juce::juce_recommended_config_flags juce::juce_recommended_warning_flags)
