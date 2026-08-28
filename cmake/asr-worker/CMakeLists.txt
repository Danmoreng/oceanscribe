cmake_minimum_required(VERSION 3.26)
project(oceanscribe_asr_worker VERSION 0.1.0 LANGUAGES C CXX)

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

get_filename_component(OCEANSCRIBE_ROOT "${CMAKE_CURRENT_LIST_DIR}/../.." ABSOLUTE)

find_package(NeMoSpeech REQUIRED COMPONENTS ASR)
find_package(Threads REQUIRED)

add_library(oceanscribe_miniaudio STATIC
    "${OCEANSCRIBE_ROOT}/third_party/miniaudio/miniaudio.c"
)
target_include_directories(oceanscribe_miniaudio PUBLIC
    "${OCEANSCRIBE_ROOT}/third_party/miniaudio"
)

add_executable(oceanscribe-asr-worker
    "${OCEANSCRIBE_ROOT}/src/protocol/jsonl_protocol.cpp"
    "${OCEANSCRIBE_ROOT}/src/workers/asr/audio_capture.cpp"
    "${OCEANSCRIBE_ROOT}/src/workers/asr/audio_spectrum.cpp"
    "${OCEANSCRIBE_ROOT}/src/workers/asr/main.cpp"
    "${OCEANSCRIBE_ROOT}/src/workers/asr/runtime_controller.cpp"
    "${OCEANSCRIBE_ROOT}/src/workers/asr/transcription_engine.cpp"
)
target_include_directories(oceanscribe-asr-worker PRIVATE
    "${OCEANSCRIBE_ROOT}/include"
    "${OCEANSCRIBE_ROOT}/src/workers/asr"
    "${OCEANSCRIBE_ROOT}/third_party/nlohmann-json/single_include"
)
target_link_libraries(oceanscribe-asr-worker PRIVATE
    NeMoSpeech::ASR
    oceanscribe_miniaudio
    Threads::Threads
    ${CMAKE_DL_LIBS}
)
if(UNIX)
    target_link_libraries(oceanscribe-asr-worker PRIVATE m)
endif()

target_compile_definitions(oceanscribe-asr-worker PRIVATE
    OCEANSCRIBE_RUNTIME_VERSION="${PROJECT_VERSION}"
)

if(WIN32)
    get_filename_component(
        NEMO_SPEECH_PREFIX "${NeMoSpeech_DIR}/../../.." ABSOLUTE)
    file(GLOB NEMO_SPEECH_RUNTIME_DLLS
        "${NEMO_SPEECH_PREFIX}/bin/*.dll")
    if(NOT NEMO_SPEECH_RUNTIME_DLLS)
        message(FATAL_ERROR "No NeMo Speech runtime DLLs found in ${NEMO_SPEECH_PREFIX}/bin")
    endif()
    add_custom_command(TARGET oceanscribe-asr-worker POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
            ${NEMO_SPEECH_RUNTIME_DLLS}
            $<TARGET_FILE_DIR:oceanscribe-asr-worker>
        COMMAND_EXPAND_LISTS
    )
    install(FILES ${NEMO_SPEECH_RUNTIME_DLLS} DESTINATION bin)
endif()

if(APPLE)
    set_target_properties(oceanscribe-asr-worker PROPERTIES
        BUILD_RPATH "@loader_path/../lib"
        INSTALL_RPATH "@loader_path/../lib"
    )
elseif(UNIX)
    set_target_properties(oceanscribe-asr-worker PROPERTIES
        BUILD_RPATH "$ORIGIN/../nemo-install/lib"
        INSTALL_RPATH "$ORIGIN/../lib"
    )
endif()

install(TARGETS oceanscribe-asr-worker RUNTIME DESTINATION bin)
