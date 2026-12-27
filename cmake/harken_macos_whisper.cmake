# The checked-in .lib files are for Windows only. Build whisper and its
# matching ggml headers together. Offline builds may set
# FETCHCONTENT_SOURCE_DIR_HARKEN_WHISPER to the extracted v1.8.2 tree.
include(FetchContent)
function(harken_add_macos_whisper)
    set(CMAKE_POLICY_DEFAULT_CMP0077 NEW)
    set(BUILD_SHARED_LIBS OFF)
    set(WHISPER_BUILD_EXAMPLES OFF)
    set(WHISPER_BUILD_TESTS OFF)
    set(WHISPER_BUILD_SERVER OFF)
    set(WHISPER_ALL_WARNINGS OFF)
    set(GGML_NATIVE OFF)
    set(GGML_OPENMP OFF)
    set(GGML_METAL OFF)
    set(GGML_ACCELERATE ON)
    set(GGML_BLAS OFF)
    set(GGML_BUILD_TESTS OFF)
    set(GGML_BUILD_EXAMPLES OFF)
    if(POLICY CMP0135)
        cmake_policy(SET CMP0135 NEW)
    endif()
    FetchContent_Declare(harken_whisper
        URL https://codeload.github.com/ggml-org/whisper.cpp/tar.gz/refs/tags/v1.8.2
        URL_HASH SHA256=bcee25589bb8052d9e155369f6759a05729a2022d2a8085c1aa4345108523077)
    FetchContent_MakeAvailable(harken_whisper)
    # The app also includes the Windows headers for other configurations.
    target_include_directories(HarkenSearch BEFORE PRIVATE
        "${harken_whisper_SOURCE_DIR}/include" "${harken_whisper_SOURCE_DIR}/ggml/include")
endfunction()
harken_add_macos_whisper()
