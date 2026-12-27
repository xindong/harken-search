add_library(HarkenExternalAiFileSystem STATIC EXCLUDE_FROM_ALL src/platform/filesystem_std.cpp)
if(WIN32)
    target_sources(HarkenExternalAiFileSystem PRIVATE
        src/platform/filesystem_win32.cpp src/platform/text_encoding_win32.cpp
        src/platform/text_encoding_ascii.cpp
        src/platform/protected_config_file_win32.cpp)
    target_link_libraries(HarkenExternalAiFileSystem PRIVATE shlwapi advapi32)
else()
    target_sources(HarkenExternalAiFileSystem PRIVATE src/platform/protected_config_file_posix.cpp)
endif()

add_library(HarkenExternalAiLibrary STATIC EXCLUDE_FROM_ALL
    src/ExternalAiLibrary.cpp
    src/ExternalAiAuthorization.cpp
    src/ExternalAiAuthorizationStore.cpp
    ${_similarity_store_sources}
    ${AURO_SEARCH_TEXT_GB2312_SOURCE})
target_include_directories(HarkenExternalAiLibrary PUBLIC src thirdparty PRIVATE "${SQLITE_DIR}")
target_link_libraries(HarkenExternalAiLibrary PRIVATE Threads::Threads HarkenExternalAiFileSystem)
if(WIN32)
    target_sources(HarkenExternalAiLibrary PRIVATE src/platform/external_ai_library_win32.cpp)
    target_link_libraries(HarkenExternalAiLibrary PRIVATE bcrypt)
elseif(APPLE)
    target_sources(HarkenExternalAiLibrary PRIVATE src/platform/external_ai_library_macos.cpp)
endif()
if(MSVC)
    target_compile_options(HarkenExternalAiLibrary PRIVATE /W3 /utf-8)
endif()

add_executable(TestExternalAiLibrary EXCLUDE_FROM_ALL tests/test_external_ai_library.cpp)
target_include_directories(TestExternalAiLibrary PRIVATE "${SQLITE_DIR}")
target_link_libraries(TestExternalAiLibrary PRIVATE HarkenExternalAiLibrary)
if(MSVC)
    target_compile_options(TestExternalAiLibrary PRIVATE /W3 /utf-8)
endif()
add_test(NAME TestExternalAiLibrary COMMAND TestExternalAiLibrary "${CMAKE_CURRENT_BINARY_DIR}")
set_tests_properties(TestExternalAiLibrary PROPERTIES TIMEOUT 30)
aura_set_test_labels(TestExternalAiLibrary core)

add_executable(HarkenExternalAiMcp EXCLUDE_FROM_ALL src/ExternalAiMcp.cpp src/ExternalAiClientLink.cpp src/platform/named_pipe_exchange.cpp)
target_link_libraries(HarkenExternalAiMcp PRIVATE HarkenExternalAiLibrary)
if(MSVC)
    target_compile_options(HarkenExternalAiMcp PRIVATE /W3 /utf-8)
endif()
if(Python3_Interpreter_FOUND)
    add_test(NAME TestExternalAiMcp
        COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_external_ai_mcp.py"
            "$<TARGET_FILE:HarkenExternalAiMcp>" "--link-fixture=$<TARGET_FILE:TestExternalAiClientLink>")
    set_tests_properties(TestExternalAiMcp PROPERTIES TIMEOUT 120 ENVIRONMENT
        "TEMP=${CMAKE_CURRENT_BINARY_DIR};TMP=${CMAKE_CURRENT_BINARY_DIR};TMPDIR=${CMAKE_CURRENT_BINARY_DIR};PYTHONDONTWRITEBYTECODE=1")
    aura_set_test_labels(TestExternalAiMcp core)
endif()

add_executable(TestExternalAiAuthorization EXCLUDE_FROM_ALL
    tests/test_external_ai_authorization.cpp
    src/ExternalAiAuthorization.cpp
    src/ExternalAiAuthorizationStore.cpp)
target_include_directories(TestExternalAiAuthorization PRIVATE src thirdparty)
target_link_libraries(TestExternalAiAuthorization PRIVATE HarkenExternalAiFileSystem)
if(MSVC)
    target_compile_options(TestExternalAiAuthorization PRIVATE /W3 /utf-8)
endif()
add_test(NAME TestExternalAiAuthorization COMMAND TestExternalAiAuthorization "${CMAKE_CURRENT_BINARY_DIR}")
set_tests_properties(TestExternalAiAuthorization PROPERTIES TIMEOUT 30)
aura_set_test_labels(TestExternalAiAuthorization core)

add_executable(TestExternalAiClientLink EXCLUDE_FROM_ALL
    tests/test_external_ai_client_link.cpp
    src/ExternalAiClientLink.cpp)
target_include_directories(TestExternalAiClientLink PRIVATE src thirdparty)
target_link_libraries(TestExternalAiClientLink PRIVATE HarkenExternalAiFileSystem)
if(MSVC)
    target_compile_options(TestExternalAiClientLink PRIVATE /W3 /utf-8)
endif()
add_test(NAME TestExternalAiClientLink COMMAND TestExternalAiClientLink "${CMAKE_CURRENT_BINARY_DIR}")
set_tests_properties(TestExternalAiClientLink PROPERTIES TIMEOUT 30)
aura_set_test_labels(TestExternalAiClientLink core)

# The connector ships beside the application executable, so one-click links can point the
# client at a path that already exists on the user's machine.
if((WIN32 OR APPLE) AND TARGET HarkenSearch AND TARGET HarkenExternalAiMcp)
    add_dependencies(HarkenSearch HarkenExternalAiMcp)
    if(APPLE)
        set_property(TARGET HarkenSearch APPEND PROPERTY LINK_DEPENDS "$<TARGET_FILE:HarkenExternalAiMcp>")
    endif()
    add_custom_command(TARGET HarkenSearch POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
            "$<TARGET_FILE:HarkenExternalAiMcp>"
            "$<TARGET_FILE_DIR:HarkenSearch>/$<TARGET_FILE_NAME:HarkenExternalAiMcp>"
        COMMENT "Copying HarkenExternalAiMcp beside the application executable..."
        VERBATIM)
endif()

# Harken-side rules for one confirmed Playlist write. The database adapter and the
# pipe are separate; this target pins the decision logic on its own.
add_executable(TestExternalAiPlaylistBridge EXCLUDE_FROM_ALL
    tests/test_external_ai_playlist_bridge.cpp
    src/ExternalAiPlaylistBridge.cpp
    src/ExternalAiClientLink.cpp
    src/ExternalAiAuthorization.cpp)
target_include_directories(TestExternalAiPlaylistBridge PRIVATE src thirdparty)
target_link_libraries(TestExternalAiPlaylistBridge PRIVATE HarkenExternalAiFileSystem)
if(MSVC)
    target_compile_options(TestExternalAiPlaylistBridge PRIVATE /W3 /utf-8)
endif()
add_test(NAME TestExternalAiPlaylistBridge COMMAND TestExternalAiPlaylistBridge "${CMAKE_CURRENT_BINARY_DIR}")
set_tests_properties(TestExternalAiPlaylistBridge PROPERTIES TIMEOUT 30)
aura_set_test_labels(TestExternalAiPlaylistBridge core)

if(WIN32)
    add_executable(TestExternalAiBridgeServer EXCLUDE_FROM_ALL
        tests/test_external_ai_bridge_server.cpp
        src/platform/external_ai_bridge_server.cpp)
    target_include_directories(TestExternalAiBridgeServer PRIVATE src)
    foreach(scenario IN ITEMS startup listening silent partial queued reply unread reuse backpressure)
        add_test(NAME TestExternalAiBridgeServer_${scenario} COMMAND TestExternalAiBridgeServer ${scenario})
        set_tests_properties(TestExternalAiBridgeServer_${scenario} PROPERTIES TIMEOUT 10)
        aura_set_test_labels(TestExternalAiBridgeServer_${scenario} core)
    endforeach()
elseif(APPLE)
    add_executable(TestExternalAiBridgeServer EXCLUDE_FROM_ALL
        tests/test_external_ai_bridge_server.cpp
        src/platform/external_ai_bridge_server.cpp
        src/platform/named_pipe_exchange.cpp)
    target_include_directories(TestExternalAiBridgeServer PRIVATE src)
    target_link_libraries(TestExternalAiBridgeServer PRIVATE Threads::Threads)
    add_test(NAME TestExternalAiBridgeServer_Mac COMMAND TestExternalAiBridgeServer)
    set_tests_properties(TestExternalAiBridgeServer_Mac PROPERTIES TIMEOUT 10)
    aura_set_test_labels(TestExternalAiBridgeServer_Mac core)
endif()
