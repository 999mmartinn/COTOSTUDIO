cmake_minimum_required(VERSION 3.22)
project(CotoPocketProbe VERSION 0.1.0 LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(root "${CMAKE_CURRENT_SOURCE_DIR}/..")
set(TRACKTION_DIR "${root}/external/tracktion_engine" CACHE PATH "Tracktion Engine with JUCE")

# Keep the simulator and Linux validation builds independent of the desktop
# target, its plugin SDKs, release settings and shared preferences.
if(CMAKE_SYSTEM_NAME STREQUAL "iOS")
    if(NOT CMAKE_OSX_SYSROOT MATCHES "[iI][pP]hone[sS]imulator")
        message(FATAL_ERROR "The Pocket probe targets the iPhone simulator only")
    endif()
    enable_language(OBJC OBJCXX)
    set(CMAKE_OBJCXX_STANDARD 20)
    set(CMAKE_OBJCXX_STANDARD_REQUIRED ON)
elseif(NOT CMAKE_SYSTEM_NAME STREQUAL "Linux")
    message(FATAL_ERROR "Choose the iOS simulator or the Linux validation build")
endif()

if(NOT EXISTS "${TRACKTION_DIR}/modules/juce/modules/juce_core/juce_core.h")
    message(FATAL_ERROR "Initialise the pinned Tracktion and JUCE submodules or set TRACKTION_DIR")
endif()
add_subdirectory("${TRACKTION_DIR}/modules/juce" juce)
add_subdirectory("${TRACKTION_DIR}/modules" tracktion)

juce_add_gui_app(CotoPocketProbe
    PRODUCT_NAME "CotoPocketProbe"
    BUNDLE_ID "org.cotostudio.pocket.probe"
    COMPANY_NAME "COTOSTUDIO contributors"
    MICROPHONE_PERMISSION_ENABLED FALSE
    NEEDS_CURL FALSE
    NEEDS_WEB_BROWSER FALSE)
juce_generate_juce_header(CotoPocketProbe)
target_include_directories(CotoPocketProbe PRIVATE "${root}/Source")
target_sources(CotoPocketProbe PRIVATE
    Main.cpp
    "${root}/Source/AppData.cpp"
    "${root}/Source/AssetStore.cpp"
    "${root}/Source/ProjectFile.cpp"
    "${root}/Source/ProjectTransfer.cpp")
target_compile_definitions(CotoPocketProbe PRIVATE
    JUCE_PLUGINHOST_VST=0 JUCE_PLUGINHOST_VST3=0 JUCE_PLUGINHOST_AU=0
    JUCE_PLUGINHOST_LADSPA=0 JUCE_PLUGINHOST_LV2=0
    JUCE_WEB_BROWSER=0 JUCE_USE_CURL=0 JUCE_MODAL_LOOPS_PERMITTED=0
    JUCE_STRICT_REFCOUNTEDPOINTER=1
    TRACKTION_ENABLE_TIMESTRETCH_SIGNALSMITH=1)
target_link_libraries(CotoPocketProbe PRIVATE
    tracktion::tracktion_core tracktion::tracktion_engine tracktion::tracktion_graph
    juce::juce_audio_utils juce::juce_cryptography)
if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    target_compile_definitions(CotoPocketProbe PRIVATE
        JUCE_ALSA=0 JUCE_JACK=0 JUCE_USE_XSHM=0 JUCE_USE_XRANDR=0
        JUCE_USE_XINERAMA=0 JUCE_USE_XCURSOR=0 JUCE_USE_XRENDER=0 JUCE_USE_XINPUT=0)
    target_link_libraries(CotoPocketProbe PRIVATE "-latomic")
endif()
