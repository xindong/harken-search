set(HARKEN_ONNXRUNTIME_ROOT "" CACHE PATH "Pinned ONNX Runtime C++ SDK")
set(HARKEN_HNSWLIB_ROOT "" CACHE PATH "Pinned hnswlib header checkout")
set(HARKEN_SIMILARITY_MODEL_DIR "" CACHE PATH "Verified exported CLAP audio resources to bundle")
if(Python3_Interpreter_FOUND)
    add_custom_command(TARGET HarkenSearch POST_BUILD
        COMMAND ${Python3_EXECUTABLE} "${CMAKE_SOURCE_DIR}/tools/stage_similarity_metadata.py"
            --source "${CMAKE_SOURCE_DIR}/THIRD_PARTY_COMPONENTS.json"
            --output "$<TARGET_FILE_DIR:HarkenSearch>"
            --onnx $<BOOL:${HARKEN_ONNXRUNTIME_ROOT}>
            --hnsw $<BOOL:${HARKEN_HNSWLIB_ROOT}>
            --model $<BOOL:${HARKEN_SIMILARITY_MODEL_DIR}>
        COMMENT "Recording the configured similarity dependencies in release metadata"
        VERBATIM)
endif()
target_sources(HarkenSearch PRIVATE
    src/AcousticSimilarity.cpp src/AcousticSimilarityFile.cpp
    src/AcousticStorageCodec.cpp
    src/AudioEmbeddingService.cpp src/SimilarityAnalysisStore.cpp
    src/SimilarityIndexer.cpp src/SimilarityQueryV2.cpp)
set_property(SOURCE src/AcousticStorageCodec.cpp APPEND PROPERTY INCLUDE_DIRECTORIES
    "${CMAKE_CURRENT_BINARY_DIR}/generated")
if(HARKEN_ONNXRUNTIME_ROOT)
    target_compile_definitions(HarkenSearch PRIVATE HARKEN_WITH_ONNX=1)
    target_include_directories(HarkenSearch SYSTEM PRIVATE ${HARKEN_ONNXRUNTIME_ROOT}/include)
    find_library(HARKEN_ONNX_LIBRARY NAMES onnxruntime PATHS ${HARKEN_ONNXRUNTIME_ROOT}/lib NO_DEFAULT_PATH REQUIRED)
    target_link_libraries(HarkenSearch PRIVATE ${HARKEN_ONNX_LIBRARY})
    if(WIN32)
        add_custom_command(TARGET HarkenSearch POST_BUILD
            COMMAND ${CMAKE_COMMAND} -E copy_if_different
                ${HARKEN_ONNXRUNTIME_ROOT}/lib/onnxruntime.dll $<TARGET_FILE_DIR:HarkenSearch>)
    elseif(APPLE)
        # The pinned SDK uses an @rpath install name. Keep the app usable after
        # moving the bundle or removing the build inputs.
        get_filename_component(_onnx_dylib "${HARKEN_ONNX_LIBRARY}" REALPATH)
        set_target_properties(HarkenSearch PROPERTIES BUILD_WITH_INSTALL_RPATH TRUE)
        set_property(TARGET HarkenSearch APPEND PROPERTY INSTALL_RPATH "@loader_path/../Frameworks")
        add_custom_command(TARGET HarkenSearch POST_BUILD
            COMMAND ${CMAKE_COMMAND} -E make_directory
                "$<TARGET_BUNDLE_CONTENT_DIR:HarkenSearch>/Frameworks"
            COMMAND ${CMAKE_COMMAND} -E copy_if_different "${_onnx_dylib}"
                "$<TARGET_BUNDLE_CONTENT_DIR:HarkenSearch>/Frameworks"
            COMMENT "Bundling the macOS ONNX Runtime"
            VERBATIM)
    endif()
endif()
if(HARKEN_HNSWLIB_ROOT)
    target_include_directories(HarkenSearch SYSTEM PRIVATE ${HARKEN_HNSWLIB_ROOT})
    target_compile_definitions(HarkenSearch PRIVATE HARKEN_WITH_HNSW=1)
endif()
if(HARKEN_SIMILARITY_MODEL_DIR)
    if(NOT HARKEN_ONNXRUNTIME_ROOT)
        message(FATAL_ERROR "A bundled similarity model requires the ONNX Runtime SDK")
    endif()
    set(_clap_resources "")
    foreach(_name IN ITEMS clap-audio.onnx clap-mel-filters.f64 clap-window.f64)
        set(_resource "${HARKEN_SIMILARITY_MODEL_DIR}/${_name}")
        if(NOT EXISTS "${_resource}")
            message(FATAL_ERROR "Missing CLAP resource: ${_resource}")
        endif()
        list(APPEND _clap_resources "${_resource}")
    endforeach()
    set_property(TARGET HarkenSearch APPEND PROPERTY LINK_DEPENDS "${_clap_resources}")
    add_custom_command(TARGET HarkenSearch POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E make_directory "$<TARGET_FILE_DIR:HarkenSearch>/models/clap"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
            ${_clap_resources} "$<TARGET_FILE_DIR:HarkenSearch>/models/clap"
        COMMENT "Bundling the CLAP model and preprocessing data"
        VERBATIM)
endif()
