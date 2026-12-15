cmake_minimum_required(VERSION 3.22)
project(CotoPocket VERSION 0.4.0 LANGUAGES C CXX)
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
if(CMAKE_SYSTEM_NAME STREQUAL "iOS")
    enable_language(OBJC OBJCXX)
    set(CMAKE_OBJCXX_STANDARD 20)
elseif(NOT CMAKE_SYSTEM_NAME STREQUAL "Linux")
    message(FATAL_ERROR "Use iOS or Linux for the recording prototype")
endif()
option(POCKET_SIMULATOR_TEST "Run synthetic tests in the iPhone simulator window" OFF)
if(POCKET_SIMULATOR_TEST)
    if(NOT CMAKE_SYSTEM_NAME STREQUAL "iOS" OR NOT CMAKE_OSX_SYSROOT MATCHES "[iI][pP]hone[sS]imulator")
        message(FATAL_ERROR "POCKET_SIMULATOR_TEST requires the iPhone simulator SDK")
    endif()
endif()
set(TRACKTION_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../../external/tracktion_engine" CACHE PATH "Tracktion with pinned JUCE")
add_subdirectory("${TRACKTION_DIR}/modules/juce" juce)
juce_add_binary_data(PocketArt NAMESPACE PocketArt HEADER_NAME PocketArt.h
    SOURCES "${CMAKE_CURRENT_SOURCE_DIR}/../../Resources/logo-badge.jpg" CotoStudio.jpg)
juce_add_gui_app(CotoPocket
    ICON_BIG "${CMAKE_CURRENT_SOURCE_DIR}/CotoStudio.jpg"
    PRODUCT_NAME "CotoStudio Pocket"
    COMPANY_NAME "COTOSTUDIO contributors"
    BUNDLE_ID "org.cotostudio.pocket.studio"
    MICROPHONE_PERMISSION_ENABLED TRUE
    MICROPHONE_PERMISSION_TEXT "Record your voice over a backing track of your choice."
    FILE_SHARING_ENABLED TRUE
    PLIST_TO_MERGE "<plist><dict><key>LSSupportsOpeningDocumentsInPlace</key><true/><key>NSLocalNetworkUsageDescription</key><string>Transfer projects between Pocket and your computer over Tailscale when you choose Send or Receive.</string></dict></plist>"
    NEEDS_CURL FALSE NEEDS_WEB_BROWSER FALSE)
juce_generate_juce_header(CotoPocket)
target_sources(CotoPocket PRIVATE Main.cpp)
if(CMAKE_SYSTEM_NAME STREQUAL "iOS")
    target_sources(CotoPocket PRIVATE SafeArea.mm)
endif()
target_compile_definitions(CotoPocket PRIVATE JUCE_WEB_BROWSER=0 JUCE_USE_CURL=0 JUCE_MODAL_LOOPS_PERMITTED=0)
target_link_libraries(CotoPocket PRIVATE PocketArt juce::juce_audio_utils juce::juce_cryptography)
if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    target_link_libraries(CotoPocket PRIVATE "-latomic")
endif()

if(POCKET_SIMULATOR_TEST)
    set_source_files_properties(Main.cpp PROPERTIES COMPILE_DEFINITIONS POCKET_SIMULATOR_TEST=1)
endif()
