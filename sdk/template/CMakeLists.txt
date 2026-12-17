cmake_minimum_required(VERSION 3.16)
project(@TARGET@ LANGUAGES CXX)

if(NOT COMMAND harken_add_plugin)
    set(HARKEN_SDK "" CACHE PATH "The sdk folder of harken-search")
    include("${HARKEN_SDK}/cmake/HarkenPlugin.cmake")
endif()

harken_add_plugin(@TARGET@ src/plugin.cpp)
