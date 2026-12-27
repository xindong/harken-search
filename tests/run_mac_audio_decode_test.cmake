string(RANDOM LENGTH 12 fixture_id)
set(fixtures "${CMAKE_CURRENT_BINARY_DIR}/mac-audio-decode-${fixture_id}")
file(MAKE_DIRECTORY "${fixtures}")

# Transcode the macOS system alert to exercise each container with real AAC.
set(formats m4af adts mp4f)
set(extensions M4A aac mp4)
foreach(index RANGE 2)
    list(GET formats ${index} format)
    list(GET extensions ${index} extension)
    set(fixture "${fixtures}/音频 sample.${extension}")
    execute_process(
        COMMAND /usr/bin/afconvert -f ${format} -d aac@44100
                /System/Library/Sounds/Pop.aiff "${fixture}"
        RESULT_VARIABLE result)
    if(NOT result STREQUAL "0")
        file(REMOVE_RECURSE "${fixtures}")
        message(FATAL_ERROR "afconvert failed for ${format} (${result})")
    endif()
    list(APPEND files "${fixture}")
endforeach()

execute_process(COMMAND "${TEST_BINARY}" ${files} RESULT_VARIABLE result)
file(REMOVE_RECURSE "${fixtures}")
if(NOT result STREQUAL "0")
    message(FATAL_ERROR "Mac audio decode regression test failed (${result})")
endif()
