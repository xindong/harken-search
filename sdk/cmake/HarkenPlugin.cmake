# harken_add_plugin(<target> <sources>...)
# Builds the plugin in the current folder and packs it into
# <build folder>/<target>-<version>-win-x64.harkenplugin.
set(HARKEN_PLUGIN_SDK "${CMAKE_CURRENT_LIST_DIR}/.." CACHE INTERNAL "")
find_package(Python3 REQUIRED COMPONENTS Interpreter)

function(harken_add_plugin target)
    add_library(${target} MODULE ${ARGN})
    target_include_directories(${target} PRIVATE "${HARKEN_PLUGIN_SDK}/include")
    target_compile_features(${target} PRIVATE cxx_std_17)
    if(MSVC)
        # The C runtime goes into the library: a plugin may only need what Windows itself has.
        set_target_properties(${target} PROPERTIES MSVC_RUNTIME_LIBRARY "MultiThreaded")
        target_compile_definitions(${target} PRIVATE UNICODE _UNICODE NOMINMAX WIN32_LEAN_AND_MEAN)
        target_compile_options(${target} PRIVATE /utf-8 /W4 /guard:cf)
        target_link_options(${target} PRIVATE /guard:cf)
    endif()
    # With every build: a change in plugin.json or locale/ alone has to end up in the package, too.
    add_custom_target(${target}-package ALL
        COMMAND ${Python3_EXECUTABLE} "${HARKEN_PLUGIN_SDK}/tools/pack_plugin.py"
            "${CMAKE_CURRENT_SOURCE_DIR}" --library "$<TARGET_FILE:${target}>" --out "${CMAKE_CURRENT_BINARY_DIR}"
        VERBATIM)
    add_dependencies(${target}-package ${target})
endfunction()
