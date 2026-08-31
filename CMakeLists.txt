cmake_minimum_required(VERSION 3.26)
project(OceanScribe VERSION 0.1.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

option(OCEANSCRIBE_BUILD_UI "Build the Dear ImGui desktop UI" OFF)

enable_testing()

function(oceanscribe_enable_test_assertions target)
    if(MSVC)
        target_compile_options(${target} PRIVATE /UNDEBUG)
    else()
        target_compile_options(${target} PRIVATE -UNDEBUG)
    endif()
endfunction()

add_library(oceanscribe_protocol STATIC
    src/protocol/jsonl_protocol.cpp
)
target_include_directories(oceanscribe_protocol
    PUBLIC include
    PRIVATE third_party/nlohmann-json/single_include
)

add_executable(oceanscribe-protocol-tests
    tests/jsonl_protocol_test.cpp
)
target_link_libraries(oceanscribe-protocol-tests PRIVATE oceanscribe_protocol)
target_include_directories(oceanscribe-protocol-tests PRIVATE
    third_party/nlohmann-json/single_include
)
add_test(NAME oceanscribe_protocol COMMAND oceanscribe-protocol-tests)
oceanscribe_enable_test_assertions(oceanscribe-protocol-tests)

add_executable(oceanscribe-technical-literal-tests
    tests/technical_literals_test.cpp
    src/workers/rewrite/technical_literals.cpp
)
target_include_directories(oceanscribe-technical-literal-tests PRIVATE src)
add_test(NAME oceanscribe_technical_literals COMMAND oceanscribe-technical-literal-tests)
oceanscribe_enable_test_assertions(oceanscribe-technical-literal-tests)

add_executable(oceanscribe-rewrite-contract-tests
    tests/rewrite_contract_test.cpp
    src/workers/rewrite/rewrite_contract.cpp
    src/workers/rewrite/technical_literals.cpp
)
target_include_directories(oceanscribe-rewrite-contract-tests PRIVATE
    src
    third_party/nlohmann-json/single_include
)
add_test(NAME oceanscribe_rewrite_contract COMMAND oceanscribe-rewrite-contract-tests)
oceanscribe_enable_test_assertions(oceanscribe-rewrite-contract-tests)

add_executable(oceanscribe-app-settings-tests
    tests/app_settings_test.cpp
    src/app/settings.cpp
)
target_include_directories(oceanscribe-app-settings-tests PRIVATE
    src
    include
    third_party/nlohmann-json/single_include
)
add_test(NAME oceanscribe_app_settings COMMAND oceanscribe-app-settings-tests)
oceanscribe_enable_test_assertions(oceanscribe-app-settings-tests)

add_executable(oceanscribe-audio-spectrum-tests
    tests/audio_spectrum_test.cpp
    src/workers/asr/audio_spectrum.cpp
)
target_include_directories(oceanscribe-audio-spectrum-tests PRIVATE src include)
add_test(NAME oceanscribe_audio_spectrum COMMAND oceanscribe-audio-spectrum-tests)
oceanscribe_enable_test_assertions(oceanscribe-audio-spectrum-tests)

find_package(Threads REQUIRED)

add_executable(oceanscribe-fake-process-worker tests/fake_worker_process.cpp)
target_include_directories(oceanscribe-fake-process-worker PRIVATE
    include
    third_party/nlohmann-json/single_include
)

add_executable(oceanscribe-worker-process-tests
    tests/worker_process_test.cpp
    src/app/worker_process.cpp
)
target_include_directories(oceanscribe-worker-process-tests PRIVATE
    src
    include
    third_party/nlohmann-json/single_include
)
target_link_libraries(oceanscribe-worker-process-tests PRIVATE oceanscribe_protocol Threads::Threads)
target_compile_definitions(oceanscribe-worker-process-tests PRIVATE
    OCEANSCRIBE_FAKE_PROCESS_WORKER="$<TARGET_FILE:oceanscribe-fake-process-worker>"
)
add_test(NAME oceanscribe_worker_process COMMAND oceanscribe-worker-process-tests)
set_tests_properties(oceanscribe_worker_process PROPERTIES TIMEOUT 15)
oceanscribe_enable_test_assertions(oceanscribe-worker-process-tests)

add_executable(oceanscribe-model-smoke
    tools/model_smoke.cpp
    src/app/worker_process.cpp
)
target_include_directories(oceanscribe-model-smoke PRIVATE
    src
    third_party/nlohmann-json/single_include
)
target_link_libraries(oceanscribe-model-smoke PRIVATE oceanscribe_protocol Threads::Threads)
target_compile_definitions(oceanscribe-model-smoke PRIVATE
    OCEANSCRIBE_SOURCE_ROOT="${CMAKE_CURRENT_SOURCE_DIR}"
)
if(MSVC)
    target_compile_options(oceanscribe-model-smoke PRIVATE /utf-8)
endif()

add_executable(oceanscribe-fake-asr-worker tests/fake_asr_worker.cpp)
add_executable(oceanscribe-fake-rewrite-worker tests/fake_rewrite_worker.cpp)
foreach(fake_worker oceanscribe-fake-asr-worker oceanscribe-fake-rewrite-worker)
    target_include_directories(${fake_worker} PRIVATE src third_party/nlohmann-json/single_include)
endforeach()
add_test(NAME oceanscribe_model_smoke_cli
    COMMAND oceanscribe-model-smoke workers
        --asr-worker $<TARGET_FILE:oceanscribe-fake-asr-worker>
        --rewrite-worker $<TARGET_FILE:oceanscribe-fake-rewrite-worker>
        --asr-model ${CMAKE_CURRENT_SOURCE_DIR}/CMakeLists.txt
        --rewrite-model ${CMAKE_CURRENT_SOURCE_DIR}/CMakeLists.txt
)
set_tests_properties(oceanscribe_model_smoke_cli PROPERTIES TIMEOUT 20)
add_test(NAME oceanscribe_rewrite_model_smoke_cli
    COMMAND oceanscribe-model-smoke rewrite-model
        --worker $<TARGET_FILE:oceanscribe-fake-rewrite-worker>
        --model ${CMAKE_CURRENT_SOURCE_DIR}/CMakeLists.txt
        --corpus ${CMAKE_CURRENT_SOURCE_DIR}/tests/data/rewrite_model_smoke_cli.json
        --json-report ${CMAKE_CURRENT_BINARY_DIR}/rewrite-model-smoke-report.json
)
set_tests_properties(oceanscribe_rewrite_model_smoke_cli PROPERTIES TIMEOUT 20)

add_executable(oceanscribe-app-controller-tests
    tests/app_controller_live_test.cpp
    src/app/app_controller.cpp
    src/app/worker_process.cpp
    src/ui/settings_actions.cpp
)
target_include_directories(oceanscribe-app-controller-tests PRIVATE
    src
    third_party/nlohmann-json/single_include
)
target_link_libraries(oceanscribe-app-controller-tests PRIVATE oceanscribe_protocol Threads::Threads)
target_compile_definitions(oceanscribe-app-controller-tests PRIVATE
    OCEANSCRIBE_FAKE_ASR_WORKER="$<TARGET_FILE:oceanscribe-fake-asr-worker>"
    OCEANSCRIBE_FAKE_REWRITE_WORKER="$<TARGET_FILE:oceanscribe-fake-rewrite-worker>"
)
add_test(NAME oceanscribe_app_controller COMMAND oceanscribe-app-controller-tests)
oceanscribe_enable_test_assertions(oceanscribe-app-controller-tests)

if(WIN32)
    add_executable(oceanscribe-win-text-injector-tests
        tests/win_text_injector_test.cpp
        src/platform/win/win_text_injector.cpp
    )
    target_include_directories(oceanscribe-win-text-injector-tests PRIVATE src)
    target_compile_definitions(oceanscribe-win-text-injector-tests PRIVATE UNICODE _UNICODE)
    if(MSVC)
        target_compile_options(oceanscribe-win-text-injector-tests PRIVATE /utf-8)
    endif()
    target_link_libraries(oceanscribe-win-text-injector-tests PRIVATE user32.lib)
    add_test(NAME oceanscribe_win_text_injector COMMAND oceanscribe-win-text-injector-tests)
    oceanscribe_enable_test_assertions(oceanscribe-win-text-injector-tests)
endif()

if(OCEANSCRIBE_BUILD_UI)
    set(IMGUI_DIR "${CMAKE_CURRENT_SOURCE_DIR}/third_party/imgui")
    if(NOT EXISTS "${IMGUI_DIR}/imgui.cpp")
        message(FATAL_ERROR
            "Dear ImGui is missing. Initialize the third_party/imgui submodule.")
    endif()
    if(WIN32)
        if(NOT EXISTS "${IMGUI_DIR}/backends/imgui_impl_dx11.cpp")
            message(FATAL_ERROR
                "The Dear ImGui Direct3D 11 backend is missing.")
        endif()
        set_source_files_properties(src/platform/win/oceanscribe.rc PROPERTIES
            OBJECT_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/assets/app-icon.ico"
        )
        add_executable(oceanscribe WIN32
            src/platform/win/oceanscribe.rc
            src/platform/win/win_main.cpp
            src/platform/win/win_imgui_overlay.cpp
            src/platform/win/win_imgui_renderer.cpp
            src/platform/win/win_pipeline_debug_window.cpp
            src/platform/win/win_settings_window.cpp
            src/platform/win/win_text_injector.cpp
            src/ui/imgui_overlay_view.cpp
            src/ui/imgui_settings_view.cpp
            src/ui/settings_actions.cpp
            src/protocol/jsonl_protocol.cpp
            src/app/app_controller.cpp
            src/app/model_discovery.cpp
            src/app/settings.cpp
            src/app/worker_process.cpp
            ${IMGUI_DIR}/imgui.cpp
            ${IMGUI_DIR}/imgui_draw.cpp
            ${IMGUI_DIR}/imgui_tables.cpp
            ${IMGUI_DIR}/imgui_widgets.cpp
            ${IMGUI_DIR}/backends/imgui_impl_dx11.cpp
            ${IMGUI_DIR}/backends/imgui_impl_win32.cpp
        )
    elseif(UNIX AND NOT APPLE)
        if(NOT EXISTS "${IMGUI_DIR}/backends/imgui_impl_glfw.cpp" OR
           NOT EXISTS "${IMGUI_DIR}/backends/imgui_impl_opengl3.cpp")
            message(FATAL_ERROR
                "The Dear ImGui GLFW/OpenGL3 backends are missing.")
        endif()
        include(FetchContent)
        set(GLFW_BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
        set(GLFW_BUILD_TESTS OFF CACHE BOOL "" FORCE)
        set(GLFW_BUILD_DOCS OFF CACHE BOOL "" FORCE)
        set(GLFW_INSTALL OFF CACHE BOOL "" FORCE)
        set(GLFW_BUILD_X11 ON CACHE BOOL "" FORCE)
        set(GLFW_BUILD_WAYLAND OFF CACHE BOOL "" FORCE)
        FetchContent_Declare(
            glfw
            GIT_REPOSITORY https://github.com/glfw/glfw.git
            GIT_TAG 3.4
        )
        FetchContent_MakeAvailable(glfw)

        find_package(OpenGL REQUIRED)
        find_package(X11 REQUIRED)
        if(NOT X11_XTest_FOUND)
            message(FATAL_ERROR "The Linux overlay requires the X11 XTEST development library")
        endif()
        add_executable(oceanscribe
            src/app/main.cpp
            src/platform/linux/linux_imgui_renderer.cpp
            src/platform/linux/linux_x11.cpp
            src/ui/imgui_dictation_window.cpp
            src/ui/imgui_overlay_view.cpp
            src/ui/imgui_settings_view.cpp
            src/ui/settings_actions.cpp
            src/protocol/jsonl_protocol.cpp
            src/app/app_controller.cpp
            src/app/model_discovery.cpp
            src/app/settings.cpp
            src/app/worker_process.cpp
            ${IMGUI_DIR}/imgui.cpp
            ${IMGUI_DIR}/imgui_draw.cpp
            ${IMGUI_DIR}/imgui_tables.cpp
            ${IMGUI_DIR}/imgui_widgets.cpp
            ${IMGUI_DIR}/backends/imgui_impl_glfw.cpp
            ${IMGUI_DIR}/backends/imgui_impl_opengl3.cpp
        )
    else()
        message(FATAL_ERROR "OceanScribe UI supports Windows and Linux/X11")
    endif()

    target_compile_definitions(oceanscribe PRIVATE
        OCEANSCRIBE_PROJECT_ROOT="${CMAKE_CURRENT_SOURCE_DIR}"
        OCEANSCRIBE_RUNTIME_VERSION="${PROJECT_VERSION}"
    )
    target_include_directories(oceanscribe PRIVATE
        src
        include
        third_party/nlohmann-json/single_include
        "${IMGUI_DIR}"
        "${IMGUI_DIR}/backends"
    )

    if(WIN32)
        target_compile_definitions(oceanscribe PRIVATE UNICODE _UNICODE)
        if(MSVC)
            target_compile_options(oceanscribe PRIVATE /utf-8)
            set_property(TARGET oceanscribe PROPERTY MSVC_RUNTIME_LIBRARY "MultiThreaded")
        endif()
        target_link_libraries(oceanscribe PRIVATE
            windowscodecs.lib
            dwrite.lib
            usp10.lib
            ole32.lib
            user32.lib
            gdi32.lib
            shell32.lib
            dwmapi.lib
            shcore.lib
            d3d11.lib
            dxgi.lib
            dcomp.lib
            d3dcompiler.lib
        )
    else()
        target_link_libraries(oceanscribe PRIVATE
            glfw
            OpenGL::GL
            X11::X11
            "${X11_XTest_LIB}"
            Threads::Threads
            ${CMAKE_DL_LIBS}
        )
    endif()

endif()
