# Plugins: the small tool windows that are installed on demand (sdk/include/harken_plugin.h).
if(NOT WIN32 AND NOT APPLE)
    return()
endif()

set(HARKEN_PLUGIN_SOURCES
    src/plugins/PluginHost.cpp
    src/plugins/PluginHostApi.cpp
    src/plugins/PluginManifest.cpp
    src/plugins/PluginPackage.cpp
    src/plugins/PluginStore.cpp
    $<$<PLATFORM_ID:Windows>:src/platform/plugin_module_win32.cpp>
    $<$<PLATFORM_ID:Darwin>:src/platform/plugin_module_macos.cpp>)

target_sources(HarkenSearch PRIVATE ${HARKEN_PLUGIN_SOURCES})

if(APPLE)
    add_executable(HarkenPluginWorker tools/plugin_worker/main.cpp)
    target_include_directories(HarkenPluginWorker PRIVATE src)
    target_compile_features(HarkenPluginWorker PRIVATE cxx_std_17)
    add_dependencies(HarkenSearch HarkenPluginWorker)
    set_property(TARGET HarkenSearch APPEND PROPERTY LINK_DEPENDS "$<TARGET_FILE:HarkenPluginWorker>")
    add_custom_command(TARGET HarkenSearch POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different "$<TARGET_FILE:HarkenPluginWorker>" "$<TARGET_FILE_DIR:HarkenSearch>/"
        VERBATIM)
    add_library(MacPluginProbe MODULE EXCLUDE_FROM_ALL tests/plugins/mac_plugin_probe.cpp)
    add_executable(TestMacPluginHost EXCLUDE_FROM_ALL tests/plugins/test_mac_plugin_host.cpp
        src/platform/plugin_module_macos.cpp src/platform/harken_user_data_layout_macos.cpp)
    target_include_directories(TestMacPluginHost PRIVATE src)
    target_compile_features(TestMacPluginHost PRIVATE cxx_std_17)
    target_compile_features(MacPluginProbe PRIVATE cxx_std_17)
    add_dependencies(TestMacPluginHost HarkenPluginWorker MacPluginProbe)
    add_test(NAME MacPluginHost COMMAND TestMacPluginHost "$<TARGET_FILE:MacPluginProbe>")
    set_tests_properties(MacPluginHost PROPERTIES TIMEOUT 20)
    return()
endif()

add_library(PluginProbe MODULE EXCLUDE_FROM_ALL tests/plugins/probe_plugin.cpp)
target_compile_features(PluginProbe PRIVATE cxx_std_17)
target_compile_options(PluginProbe PRIVATE /utf-8 /W4)

add_library(PluginTestSupport STATIC EXCLUDE_FROM_ALL
    ${HARKEN_PLUGIN_SOURCES}
    src/ed25519/tweetnacl.c
    src/platform/file_hash_win32.cpp
    src/platform/filesystem_std.cpp
    src/platform/filesystem_win32.cpp
    src/platform/harken_legacy_data_migrator.cpp
    src/platform/harken_user_data_layout.cpp
    src/platform/system_win32.cpp
    src/platform/text_encoding_ascii.cpp
    src/platform/text_encoding_win32.cpp
    ${IMGUI_DIR}/imgui.cpp
    ${IMGUI_DIR}/imgui_draw.cpp
    ${IMGUI_DIR}/imgui_tables.cpp
    ${IMGUI_DIR}/imgui_widgets.cpp)
target_include_directories(PluginTestSupport PUBLIC src ${IMGUI_DIR})
target_compile_features(PluginTestSupport PUBLIC cxx_std_17)
target_compile_options(PluginTestSupport PUBLIC /utf-8 PRIVATE /W4)
target_link_libraries(PluginTestSupport PUBLIC bcrypt)

foreach(_plugin_test IN ITEMS store host)
    string(SUBSTRING ${_plugin_test} 0 1 _first)
    string(SUBSTRING ${_plugin_test} 1 -1 _rest)
    string(TOUPPER ${_first} _first)
    add_executable(TestPlugin${_first}${_rest} EXCLUDE_FROM_ALL tests/plugins/test_plugin_${_plugin_test}.cpp)
    target_link_libraries(TestPlugin${_first}${_rest} PRIVATE PluginTestSupport)
    add_test(NAME Plugin${_first}${_rest} COMMAND TestPlugin${_first}${_rest})
    set_tests_properties(Plugin${_first}${_rest} PROPERTIES TIMEOUT 120)
endforeach()

add_executable(TestSpectrogramColumns EXCLUDE_FROM_ALL tests/plugins/test_spectrogram_columns.cpp)
target_include_directories(TestSpectrogramColumns PRIVATE src)
target_compile_features(TestSpectrogramColumns PRIVATE cxx_std_17)
target_compile_options(TestSpectrogramColumns PRIVATE /utf-8 /W4)
add_test(NAME PluginSpectrogramColumns COMMAND TestSpectrogramColumns)

# Loads one package and measures it, for sdk/tools/check_plugin.py.
add_executable(HarkenPluginCheck EXCLUDE_FROM_ALL tools/plugin_check/main.cpp src/miniz_impl.cpp)
target_link_libraries(HarkenPluginCheck PRIVATE PluginTestSupport psapi)

target_compile_definitions(TestPluginHost PRIVATE PLUGIN_PROBE_PATH="$<TARGET_FILE:PluginProbe>")
add_dependencies(TestPluginHost PluginProbe)

add_test(NAME PluginTools COMMAND ${Python3_EXECUTABLE} "${CMAKE_CURRENT_SOURCE_DIR}/tests/plugins/test_plugin_tools.py"
    --build-dir "${CMAKE_CURRENT_BINARY_DIR}/Testing/plugin-tools" --cmake "${CMAKE_COMMAND}"
    --probe "$<TARGET_FILE:PluginProbe>" --runner "$<TARGET_FILE:HarkenPluginCheck>")
set_tests_properties(PluginTools PROPERTIES TIMEOUT 300)

# Harken Loopback. The plugin itself builds on its own, cmake -S plugins/loopback.
set(_loopback ${CMAKE_CURRENT_SOURCE_DIR}/plugins/loopback)
add_library(HarkenLoopbackSources INTERFACE)
target_include_directories(HarkenLoopbackSources INTERFACE ${_loopback}/src sdk/include thirdparty)
target_compile_features(HarkenLoopbackSources INTERFACE cxx_std_17)
target_compile_options(HarkenLoopbackSources INTERFACE /utf-8)
target_compile_definitions(HarkenLoopbackSources INTERFACE NOMINMAX WIN32_LEAN_AND_MEAN)

add_executable(TestLoopback EXCLUDE_FROM_ALL tests/plugins/test_loopback.cpp src/miniz_impl.cpp
    ${_loopback}/src/Capture.cpp ${_loopback}/src/Export.cpp ${_loopback}/src/History.cpp)
target_link_libraries(TestLoopback PRIVATE HarkenLoopbackSources PluginTestSupport)
add_test(NAME PluginLoopback COMMAND TestLoopback)

# The same plugin with a signal instead of a sound card.
add_library(LoopbackTestPlugin MODULE EXCLUDE_FROM_ALL tests/plugins/loopback_test_capture.cpp
    ${_loopback}/src/Export.cpp ${_loopback}/src/History.cpp ${_loopback}/src/Panel.cpp ${_loopback}/src/plugin.cpp)
target_link_libraries(LoopbackTestPlugin PRIVATE HarkenLoopbackSources)
add_executable(TestLoopbackPanel EXCLUDE_FROM_ALL tests/plugins/test_loopback_panel.cpp)
target_link_libraries(TestLoopbackPanel PRIVATE HarkenLoopbackSources PluginTestSupport)
target_compile_definitions(TestLoopbackPanel PRIVATE LOOPBACK_FOLDER="${_loopback}" LOOPBACK_TEST_PLUGIN="$<TARGET_FILE:LoopbackTestPlugin>")
add_dependencies(TestLoopbackPanel LoopbackTestPlugin)
add_test(NAME PluginLoopbackPanel COMMAND TestLoopbackPanel)

add_custom_target(PluginTests DEPENDS TestPluginStore TestPluginHost TestSpectrogramColumns PluginProbe HarkenPluginCheck
    TestLoopback TestLoopbackPanel)
