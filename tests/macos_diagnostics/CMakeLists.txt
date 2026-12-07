cmake_minimum_required(VERSION 3.20)
project(HarkenMacDiagnostics LANGUAGES C CXX OBJCXX)

if(NOT APPLE)
    message(FATAL_ERROR "The native diagnostics checks require macOS")
endif()

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_OBJCXX_STANDARD 17)
set(CMAKE_OBJCXX_STANDARD_REQUIRED ON)
enable_testing()
find_package(Threads REQUIRED)
find_library(APPKIT_FRAMEWORK AppKit REQUIRED)
find_library(FOUNDATION_FRAMEWORK Foundation REQUIRED)
find_library(IOKIT_FRAMEWORK IOKit REQUIRED)

get_filename_component(HARKEN_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/../.." ABSOLUTE)
set(HARKEN_SRC "${HARKEN_ROOT}/src")
set(AIRS_BUILD_ID "mac-diagnostics-test")
configure_file("${HARKEN_SRC}/CueviFeedbackBuildConfig.h.in"
    generated/CueviFeedbackBuildConfig.h @ONLY)

file(READ "${HARKEN_ROOT}/thirdparty/rlottie/src/lottie/zip/miniz.h" MINIZ_SOURCE)
set(MINIZ_DECL_END "#endif /* MINIZ_NO_ARCHIVE_APIS */")
string(FIND "${MINIZ_SOURCE}" "${MINIZ_DECL_END}" MINIZ_DECL_SIZE)
if(MINIZ_DECL_SIZE LESS 0)
    message(FATAL_ERROR "Cannot locate the bundled miniz declarations")
endif()
string(LENGTH "${MINIZ_DECL_END}" MINIZ_MARKER_SIZE)
math(EXPR MINIZ_DECL_SIZE "${MINIZ_DECL_SIZE} + ${MINIZ_MARKER_SIZE}")
string(SUBSTRING "${MINIZ_SOURCE}" 0 ${MINIZ_DECL_SIZE} MINIZ_DECLS)
file(GENERATE OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/generated/DiagnosticBundleMinizDecls.h"
    CONTENT "${MINIZ_DECLS}\n")

add_executable(TestMacProcessDiagnostics
    test_process_diagnostics.cpp
    "${HARKEN_SRC}/platform/system_macos.mm"
    "${HARKEN_SRC}/platform/text_encoding_std.cpp")
target_include_directories(TestMacProcessDiagnostics PRIVATE "${HARKEN_SRC}")
target_link_libraries(TestMacProcessDiagnostics PRIVATE
    Threads::Threads "${APPKIT_FRAMEWORK}" "${FOUNDATION_FRAMEWORK}" "${IOKIT_FRAMEWORK}")
add_test(NAME MacProcessDiagnostics COMMAND TestMacProcessDiagnostics)

add_executable(TestDiagnosticLogBundle
    "${HARKEN_ROOT}/tests/test_diagnostic_log_bundle.cpp"
    "${HARKEN_SRC}/DiagnosticLogBundle.cpp"
    "${HARKEN_SRC}/update/UpdateStateStore.cpp"
    "${HARKEN_SRC}/DiagnosticsLogger.cpp"
    "${HARKEN_SRC}/platform/diagnostic_log_bundle_file.cpp"
    "${HARKEN_SRC}/platform/filesystem_std.cpp"
    "${HARKEN_SRC}/platform/emergency_file_writer_std.cpp"
    "${HARKEN_SRC}/platform/thread_id_std.cpp")
target_include_directories(TestDiagnosticLogBundle PRIVATE
    "${HARKEN_SRC}" "${HARKEN_ROOT}/thirdparty" "${CMAKE_CURRENT_BINARY_DIR}/generated")
target_compile_definitions(TestDiagnosticLogBundle PRIVATE AURA_BUILD_DIAGNOSTICS=1)
target_link_libraries(TestDiagnosticLogBundle PRIVATE Threads::Threads)
add_test(NAME DiagnosticLogBundle COMMAND TestDiagnosticLogBundle)
