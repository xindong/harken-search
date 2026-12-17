cmake_minimum_required(VERSION 3.16)
project(HarkenLoopback LANGUAGES CXX)

if(NOT COMMAND harken_add_plugin)
    set(HARKEN_SDK "${CMAKE_CURRENT_SOURCE_DIR}/../../sdk" CACHE PATH "The sdk folder of harken-search")
    include("${HARKEN_SDK}/cmake/HarkenPlugin.cmake")
endif()

harken_add_plugin(HarkenLoopback
    src/Capture.cpp src/Export.cpp src/History.cpp src/Panel.cpp src/miniaudio.cpp src/plugin.cpp)
target_include_directories(HarkenLoopback PRIVATE ../../thirdparty)
# Only what converts samples and writes WAV files.
target_compile_definitions(HarkenLoopback PRIVATE MA_NO_DEVICE_IO MA_NO_DECODING MA_NO_GENERATION
    MA_NO_ENGINE MA_NO_NODE_GRAPH MA_NO_RESOURCE_MANAGER)
set_source_files_properties(src/miniaudio.cpp PROPERTIES COMPILE_OPTIONS "/wd4505")
