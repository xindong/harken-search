# reaper_harken.dll — REAPER Extension for Aris "Send to DAW"
# Build: cmake --build build_dbg --config Debug --target reaper_harken

cmake_minimum_required(VERSION 3.16)

if(APPLE)
    add_library(reaper_harken MODULE
        ClipPackageDrop_macos.mm
        reaper_harken.cpp
        ${CMAKE_SOURCE_DIR}/src/clippackage/Draft.cpp
        ${CMAKE_SOURCE_DIR}/thirdparty/tinyxml2/tinyxml2.cpp
        ${CMAKE_SOURCE_DIR}/src/platform/filesystem_std.cpp
    )
    target_compile_features(reaper_harken PRIVATE cxx_std_17)
    target_include_directories(reaper_harken PRIVATE ${CMAKE_SOURCE_DIR}/src ${CMAKE_SOURCE_DIR}/thirdparty)
    target_link_libraries(reaper_harken PRIVATE "-framework Cocoa")
    set_target_properties(reaper_harken PROPERTIES PREFIX "" SUFFIX ".dylib"
        LIBRARY_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/reaper-plugin")
    return()
endif()

add_library(reaper_harken SHARED
    reaper_harken.cpp
    ClipPackageDrop.cpp
    reaper_harken.rc
    ${CMAKE_SOURCE_DIR}/src/clippackage/Draft.cpp
    ${CMAKE_SOURCE_DIR}/thirdparty/tinyxml2/tinyxml2.cpp
    ${CMAKE_SOURCE_DIR}/src/platform/filesystem_std.cpp
    ${CMAKE_SOURCE_DIR}/src/platform/filesystem_win32.cpp
    ${CMAKE_SOURCE_DIR}/src/platform/text_encoding_win32.cpp
)

target_compile_features(reaper_harken PRIVATE cxx_std_17)
target_include_directories(reaper_harken PRIVATE
    ${CMAKE_SOURCE_DIR}/src
    ${CMAKE_SOURCE_DIR}/thirdparty
    ${CMAKE_SOURCE_DIR}/resources/reaper
)
set_property(SOURCE reaper_harken.rc APPEND PROPERTY OBJECT_DEPENDS
    "${CMAKE_SOURCE_DIR}/resources/reaper/Harken_ExportProject.lua"
    "${CMAKE_SOURCE_DIR}/resources/reaper/Harken_ExportProjectToFolder.lua")

# Windows-only, link kernel32 for Named Pipes + process APIs
target_link_libraries(reaper_harken PRIVATE kernel32 ole32 shell32 user32 gdi32)

# Output name must be reaper_*.dll for REAPER to auto-load
set_target_properties(reaper_harken PROPERTIES
    OUTPUT_NAME "reaper_harken"
    PREFIX ""                     # No "lib" prefix
    RUNTIME_OUTPUT_DIRECTORY_DEBUG "${CMAKE_BINARY_DIR}/Debug"
    RUNTIME_OUTPUT_DIRECTORY_RELEASE "${CMAKE_BINARY_DIR}/Release"
)

# MSVC: /utf-8, /EHsc, no incremental for DLL stability
if(MSVC)
    target_compile_options(reaper_harken PRIVATE /utf-8 /EHsc /W3)
endif()
