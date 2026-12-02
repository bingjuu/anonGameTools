# Unit & Integration Tests (QtTest + Python runtime suites), included from CMakeLists.txt
enable_testing()
find_package(Qt6 REQUIRED COMPONENTS Test)

add_executable(unityToolsTests
    tests/test_deployment_fixture.h
    tests/test_deployment.cpp
    tests/test_deployment_restore.cpp
    tests/test_deployment_bepinex.cpp
    tests/test_deployment_xuat.cpp
    tests/test_deployment_demosaic.cpp
    tests/test_deployment_compat.cpp
)
target_link_libraries(unityToolsTests PRIVATE unityTools_core Qt6::Test)
add_test(NAME deployment COMMAND unityToolsTests)

add_executable(unityToolsEngineDetectorTests tests/test_engine_detector.cpp)
target_link_libraries(unityToolsEngineDetectorTests PRIVATE unityTools_core Qt6::Test)
add_test(NAME engine_detector COMMAND unityToolsEngineDetectorTests)

add_executable(unityToolsWebCdpBridgeTests
    tests/test_web_cdp_bridge_fixture.h
    tests/test_web_cdp_bridge.cpp
    tests/test_web_cdp_bridge_runtime.cpp
    tests/test_web_cdp_bridge_live.cpp
)
target_link_libraries(unityToolsWebCdpBridgeTests PRIVATE unityTools_core Qt6::Test)
target_compile_definitions(unityToolsWebCdpBridgeTests PRIVATE
    WEB_BRIDGE_JS_SOURCE_PATH="${WEB_BRIDGE_RUNTIME_CONCAT}"
    WEB_BRIDGE_JS_PARTS_DIR="${CMAKE_CURRENT_SOURCE_DIR}/src/web_bridge/runtime"
)
if(TARGET muted_runner)
    add_dependencies(unityToolsWebCdpBridgeTests muted_runner)
    target_compile_definitions(unityToolsWebCdpBridgeTests PRIVATE MUTED_RUNNER_EXE="$<TARGET_FILE:muted_runner>")
endif()
add_test(NAME web_cdp_bridge COMMAND unityToolsWebCdpBridgeTests)

add_executable(unityToolsNwjsPluginBridgeTests
    tests/test_nwjs_plugin_bridge_fixture.h
    tests/test_nwjs_plugin_bridge.cpp
    tests/test_nwjs_plugin_bridge_live.cpp
)
target_link_libraries(unityToolsNwjsPluginBridgeTests PRIVATE unityTools_core Qt6::Test)
if(TARGET muted_runner)
    add_dependencies(unityToolsNwjsPluginBridgeTests muted_runner)
    target_compile_definitions(unityToolsNwjsPluginBridgeTests PRIVATE MUTED_RUNNER_EXE="$<TARGET_FILE:muted_runner>")
endif()
add_test(NAME nwjs_plugin_bridge COMMAND unityToolsNwjsPluginBridgeTests)

add_executable(unityToolsRenPyBridgeTests
    tests/test_renpy_bridge_fixture.h
    tests/test_renpy_bridge.cpp
    tests/test_renpy_bridge_live.cpp
    tests/test_renpy_bridge_features.cpp
)
target_link_libraries(unityToolsRenPyBridgeTests PRIVATE unityTools_core Qt6::Test)
target_compile_definitions(unityToolsRenPyBridgeTests PRIVATE
    RENPY_BRIDGE_RPY_SOURCE_PATH="${RENPY_BRIDGE_RPY_CONCAT}"
    RENPY_BRIDGE_RPY_PARTS_DIR="${CMAKE_CURRENT_SOURCE_DIR}/src/renpy_bridge/parts"
)
add_test(NAME renpy_bridge COMMAND unityToolsRenPyBridgeTests)

add_executable(unityToolsApiUrlTests tests/test_api_url.cpp)
target_link_libraries(unityToolsApiUrlTests PRIVATE unityTools_core Qt6::Test)
add_test(NAME api_url COMMAND unityToolsApiUrlTests)

add_executable(unityToolsLlmApiTests
    tests/test_llm_api.cpp
    tests/test_llm_api_reasoning.cpp
)
target_link_libraries(unityToolsLlmApiTests PRIVATE unityTools_core Qt6::Test)
add_test(NAME llm_api COMMAND unityToolsLlmApiTests)

add_executable(unityToolsUpdateTests tests/test_update_checker.cpp)
target_link_libraries(unityToolsUpdateTests PRIVATE unityTools_core Qt6::Test)
add_test(NAME update_checker COMMAND unityToolsUpdateTests)

# 真并发测试（独立小型测试环境：进程内 mock LLM + TranslationServer）
add_executable(unityToolsServerTests tests/test_server_concurrency.cpp)
target_link_libraries(unityToolsServerTests PRIVATE unityTools_core Qt6::Test)
add_test(NAME server_concurrency COMMAND unityToolsServerTests)

add_executable(unityToolsLocalModelTests
    tests/test_local_model_server_fixture.h
    tests/test_local_model_server.cpp
    tests/test_local_model_server_download.cpp
    tests/test_local_model_server_runtime.cpp
)
target_link_libraries(unityToolsLocalModelTests PRIVATE unityTools_core Qt6::Test)
add_test(NAME local_model_server COMMAND unityToolsLocalModelTests)

add_executable(unityToolsMToolTranslationTests tests/test_mtool_translation.cpp)
target_link_libraries(unityToolsMToolTranslationTests PRIVATE unityTools_core Qt6::Test)
add_test(NAME mtool_translation COMMAND unityToolsMToolTranslationTests)

add_executable(unityToolsGameDataIndexTests
    tests/test_game_data_index_fixture.h
    tests/test_game_data_index.cpp
    tests/test_game_data_index_engines.cpp
)
target_link_libraries(unityToolsGameDataIndexTests PRIVATE unityTools_core Qt6::Test)
add_test(NAME game_data_index COMMAND unityToolsGameDataIndexTests)

add_executable(unityToolsOfflineSerializersTests
    tests/test_offline_serializers_fixture.h
    tests/test_offline_serializers.cpp
    tests/test_offline_serializers_dxarchive.cpp
    tests/test_offline_serializers_wolf.cpp
)
target_link_libraries(unityToolsOfflineSerializersTests PRIVATE unityTools_core Qt6::Test)
add_test(NAME offline_serializers COMMAND unityToolsOfflineSerializersTests)

add_executable(unityToolsOfflineWorkshopTests
    tests/test_offline_workshop_fixture.h
    tests/test_offline_workshop.cpp
    tests/test_offline_workshop_batch.cpp
    tests/test_offline_workshop_regressions.cpp
    src/theme.qrc
)
target_link_libraries(unityToolsOfflineWorkshopTests PRIVATE unityTools_core Qt6::Test)
add_test(NAME offline_workshop COMMAND unityToolsOfflineWorkshopTests)

add_executable(unityToolsUnrealTranslationTests
    tests/test_unreal_translation_fixture.h
    tests/test_unreal_translation.cpp
    tests/test_unreal_translation_live.cpp
)
target_link_libraries(unityToolsUnrealTranslationTests PRIVATE unityTools_core Qt6::Test)
add_test(NAME unreal_translation COMMAND unityToolsUnrealTranslationTests)

add_executable(unityToolsLongtailCodecsTests
    tests/test_longtail_codecs_fixture.h
    tests/test_longtail_codecs.cpp
    tests/test_longtail_codecs_extra.cpp
)
target_link_libraries(unityToolsLongtailCodecsTests PRIVATE unityTools_core Qt6::Test)
add_test(NAME longtail_codecs COMMAND unityToolsLongtailCodecsTests)

add_executable(unityToolsImageOcrTests tests/test_image_ocr.cpp)
target_link_libraries(unityToolsImageOcrTests PRIVATE unityTools_core Qt6::Test)
add_test(NAME image_ocr COMMAND unityToolsImageOcrTests)

add_executable(unityToolsImageRenderTests
    tests/test_image_render_fixture.h
    tests/test_image_render.cpp
    tests/test_image_render_cases.cpp
)
target_link_libraries(unityToolsImageRenderTests PRIVATE unityTools_core Qt6::Test)
add_test(NAME image_render COMMAND unityToolsImageRenderTests)

add_executable(unityToolsImagePipelineTests
    tests/test_image_pipeline_fixture.h
    tests/test_image_pipeline.cpp
    tests/test_image_pipeline_guards.cpp
)
target_link_libraries(unityToolsImagePipelineTests PRIVATE unityTools_core Qt6::Test)
add_test(NAME image_pipeline COMMAND unityToolsImagePipelineTests)

add_executable(unityToolsComplexityScalingTests tests/test_complexity_scaling.cpp)
target_link_libraries(unityToolsComplexityScalingTests PRIVATE unityTools_core Qt6::Test)
target_compile_definitions(unityToolsComplexityScalingTests PRIVATE
    WEB_BRIDGE_JS_SOURCE_PATH="${WEB_BRIDGE_RUNTIME_CONCAT}"
    RENPY_BRIDGE_RPY_SOURCE_PATH="${RENPY_BRIDGE_RPY_CONCAT}"
    UE4SS_BRIDGE_LUA_SOURCE_PATH="${CMAKE_CURRENT_SOURCE_DIR}/src/ue4ss_bridge/main.lua"
)
add_test(NAME complexity_scaling COMMAND unityToolsComplexityScalingTests)

# UI tests also need the theme resources that the app executable embeds.
add_executable(unityToolsUiTests
    tests/test_ui_startup_fixture.h
    tests/test_ui_startup.cpp
    tests/test_ui_startup_settings.cpp
    tests/test_ui_startup_theme.cpp
    tests/test_ui_startup_layout.cpp
    tests/test_ui_startup_widgets.cpp
    tests/test_ui_startup_agent.cpp
    tests/test_ui_startup_local_model.cpp
    tests/test_ui_startup_walkthrough.cpp
    src/theme.qrc
)
target_link_libraries(unityToolsUiTests PRIVATE unityTools_core Qt6::Test)
add_test(NAME ui_startup COMMAND unityToolsUiTests)
add_executable(unityToolsLiveConsoleTests tests/test_live_console.cpp src/theme.qrc)
target_link_libraries(unityToolsLiveConsoleTests PRIVATE unityTools_core Qt6::Test)
add_test(NAME live_console COMMAND unityToolsLiveConsoleTests)

add_executable(unityToolsTranslationToggleTests tests/test_translation_toggle.cpp src/theme.qrc)
target_link_libraries(unityToolsTranslationToggleTests PRIVATE unityTools_core Qt6::Test)
add_test(NAME translation_toggle COMMAND unityToolsTranslationToggleTests)

# Test the compiled endpoint against the selected game's runtime without launching the game.
find_package(Python3 QUIET COMPONENTS Interpreter)
get_filename_component(MONO_TEST_DATA "${GAME_MANAGED}" DIRECTORY)
get_filename_component(MONO_TEST_GAME "${MONO_TEST_DATA}" DIRECTORY)
if(Python3_Interpreter_FOUND AND EXISTS "${MONO_TEST_GAME}/MonoBleedingEdge/EmbedRuntime/mono-2.0-bdwgc.dll")
    add_test(NAME endpoint_mono_runtime COMMAND ${Python3_EXECUTABLE}
        "${CMAKE_SOURCE_DIR}/tests/run_endpoint_mono.py"
        --project "${CMAKE_SOURCE_DIR}" --game "${MONO_TEST_GAME}"
        --artifact "${CMAKE_CURRENT_BINARY_DIR}/bridge/UnityToolsTranslate.dll")
endif()

add_executable(unityToolsCheatCenterTests
    tests/test_cheat_center_fixture.h
    tests/test_cheat_center.cpp
    tests/test_cheat_center_chat.cpp
    tests/test_cheat_center_console.cpp
    src/theme.qrc # 主题箭头图：像素测试要画出下拉箭头
)
target_link_libraries(unityToolsCheatCenterTests PRIVATE unityTools_core Qt6::Test)
add_test(NAME cheat_center COMMAND unityToolsCheatCenterTests)
add_executable(unityToolsCheatOperationTests tests/test_cheat_operations.cpp)
target_link_libraries(unityToolsCheatOperationTests PRIVATE unityTools_core Qt6::Test)
add_test(NAME cheat_operations COMMAND unityToolsCheatOperationTests)
add_executable(unityToolsCheatClientTests tests/test_cheat_client.cpp)
target_link_libraries(unityToolsCheatClientTests PRIVATE unityTools_core Qt6::Test)
add_test(NAME cheat_client COMMAND unityToolsCheatClientTests)
add_executable(unityToolsAgentTests
    tests/test_agent_controller_fixture.h
    tests/test_agent_controller.cpp
    tests/test_agent_controller_formats.cpp
    tests/test_agent_controller_loop.cpp
    tests/test_agent_controller_confirm.cpp
    tests/test_agent_controller_demosaic.cpp
    tests/test_agent_controller_paging.cpp
    tests/test_agent_controller_app.cpp
    tests/test_agent_controller_compaction.cpp
    tests/test_agent_controller_checkin.cpp
    tests/test_agent_controller_compound.cpp
    tests/test_agent_controller_bridges.cpp
    tests/test_agent_controller_db_native.cpp
)
target_link_libraries(unityToolsAgentTests PRIVATE unityTools_core Qt6::Test)
add_dependencies(unityToolsAgentTests memory_test_target)
add_test(NAME agent_controller COMMAND unityToolsAgentTests)
add_executable(unityToolsAgentContextTests tests/test_agent_context.cpp)
target_link_libraries(unityToolsAgentContextTests PRIVATE unityTools_core Qt6::Test)
add_test(NAME agent_context COMMAND unityToolsAgentContextTests)
add_executable(memory_test_target tests/memory_test_target.cpp)
add_executable(unityToolsMemoryCheatTests
    tests/test_memory_cheat_engine_fixture.h
    tests/test_memory_cheat_engine.cpp
    tests/test_memory_cheat_engine_patches.cpp
    tests/test_memory_cheat_engine_engines.cpp
)
target_link_libraries(unityToolsMemoryCheatTests PRIVATE unityTools_core Qt6::Test)
add_dependencies(unityToolsMemoryCheatTests memory_test_target)
add_test(NAME memory_cheat_engine COMMAND unityToolsMemoryCheatTests)

if(WIN32)
    add_executable(speedhack_probe_x64 tests/speedhack_probe.cpp)
    set_target_properties(speedhack_probe_x64 PROPERTIES AUTOMOC OFF AUTORCC OFF AUTOUIC OFF)
    target_compile_definitions(speedhack_probe_x64 PRIVATE UNICODE _UNICODE _WIN32_WINNT=0x0A00 WIN32_LEAN_AND_MEAN NOMINMAX)
    target_link_libraries(speedhack_probe_x64 PRIVATE kernel32)

    set(_ut_speedhack_probe_x86_exe "$<TARGET_FILE_DIR:anonGameTools>/speedhack_probe_x86.exe")
    if(MSVC AND MSVC_VCVARS_X86)
        set(_ut_probe_x86_obj_dir "${CMAKE_CURRENT_BINARY_DIR}/speedhack_probe_x86_obj/$<CONFIG>")
        set(_ut_probe_x86_rsp "${CMAKE_CURRENT_BINARY_DIR}/speedhack_probe_x86_$<CONFIG>.rsp")
        file(GENERATE OUTPUT "${_ut_probe_x86_rsp}" CONTENT
"/O2 /MT /EHsc /DUNICODE /D_UNICODE /D_WIN32_WINNT=0x0A00 /DWIN32_LEAN_AND_MEAN /DNOMINMAX\n\"/Fo${_ut_probe_x86_obj_dir}/\"\n\"/Fe${_ut_speedhack_probe_x86_exe}\"\n\"${CMAKE_CURRENT_SOURCE_DIR}/tests/speedhack_probe.cpp\"\n/link kernel32.lib\n")
        add_custom_target(speedhack_probe_x86
            COMMAND ${CMAKE_COMMAND} -E make_directory "$<TARGET_FILE_DIR:anonGameTools>" "${_ut_probe_x86_obj_dir}"
            COMMAND cmd.exe /c call "${CMAKE_CURRENT_SOURCE_DIR}/cmake/build_x86_msvc.cmd" "${MSVC_VCVARS_X86}" "${_ut_probe_x86_rsp}"
            DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/tests/speedhack_probe.cpp" "${CMAKE_CURRENT_SOURCE_DIR}/cmake/build_x86_msvc.cmd"
            COMMENT "Building 32-bit speedhack_probe_x86.exe"
        )
    else()
        message(STATUS "x86 MSVC toolchain (vcvarsamd64_x86.bat) not found; skipping speedhack_probe_x86.exe")
    endif()

    add_executable(unityToolsNativeSpeedhackTests tests/test_native_speedhack.cpp)
    target_link_libraries(unityToolsNativeSpeedhackTests PRIVATE unityTools_core Qt6::Test)
    add_dependencies(unityToolsNativeSpeedhackTests speedhack_x64 speedhack_probe_x64)
    target_compile_definitions(unityToolsNativeSpeedhackTests PRIVATE SPEEDHACK_PROBE_X64_EXE="$<TARGET_FILE:speedhack_probe_x64>")
    if(TARGET speedhack_x86)
        add_dependencies(unityToolsNativeSpeedhackTests speedhack_x86 speedhack_inject_x86)
    endif()
    if(TARGET speedhack_probe_x86)
        add_dependencies(unityToolsNativeSpeedhackTests speedhack_probe_x86)
        target_compile_definitions(unityToolsNativeSpeedhackTests PRIVATE SPEEDHACK_PROBE_X86_EXE="${_ut_speedhack_probe_x86_exe}")
    endif()
    add_test(NAME native_speedhack COMMAND unityToolsNativeSpeedhackTests)

    # 32 位 RGSS 模拟宿主与模拟 RGSS301.dll（用于 rgss_bridge 真实 WOW64 注入单元测试）
    set(_ut_rgss_mock_dir "$<TARGET_FILE_DIR:anonGameTools>/rgss_mock")
    set(_ut_rgss_mock_host_exe "${_ut_rgss_mock_dir}/rgss_mock_host.exe")
    if(MSVC AND MSVC_VCVARS_X86)
        set(_ut_rgss_mock_dll_obj "${CMAKE_CURRENT_BINARY_DIR}/rgss_mock_dll_obj/$<CONFIG>")
        set(_ut_rgss_mock_dll_out "${_ut_rgss_mock_dir}/RGSS301.dll")
        set(_ut_rgss_mock_dll_rsp "${CMAKE_CURRENT_BINARY_DIR}/rgss_mock_dll_$<CONFIG>.rsp")
        file(GENERATE OUTPUT "${_ut_rgss_mock_dll_rsp}" CONTENT
"/O2 /MT /LD /DUNICODE /D_UNICODE /D_WIN32_WINNT=0x0A00 /DWIN32_LEAN_AND_MEAN /DNOMINMAX\n\"/Fo${_ut_rgss_mock_dll_obj}/\"\n\"/Fe${_ut_rgss_mock_dll_out}\"\n\"${CMAKE_CURRENT_SOURCE_DIR}/tests/rgss_mock_dll.cpp\"\n/link /DLL kernel32.lib\n")
        add_custom_target(rgss_mock_dll
            COMMAND ${CMAKE_COMMAND} -E make_directory "${_ut_rgss_mock_dir}" "${_ut_rgss_mock_dll_obj}"
            COMMAND cmd.exe /c call "${CMAKE_CURRENT_SOURCE_DIR}/cmake/build_x86_msvc.cmd" "${MSVC_VCVARS_X86}" "${_ut_rgss_mock_dll_rsp}"
            DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/tests/rgss_mock_dll.cpp" "${CMAKE_CURRENT_SOURCE_DIR}/cmake/build_x86_msvc.cmd"
            COMMENT "Building 32-bit mock RGSS301.dll"
        )

        set(_ut_rgss_mock_host_obj "${CMAKE_CURRENT_BINARY_DIR}/rgss_mock_host_obj/$<CONFIG>")
        set(_ut_rgss_mock_host_rsp "${CMAKE_CURRENT_BINARY_DIR}/rgss_mock_host_$<CONFIG>.rsp")
        file(GENERATE OUTPUT "${_ut_rgss_mock_host_rsp}" CONTENT
"/O2 /MT /EHsc /std:c++17 /DUNICODE /D_UNICODE /D_WIN32_WINNT=0x0A00 /DWIN32_LEAN_AND_MEAN /DNOMINMAX\n\"/Fo${_ut_rgss_mock_host_obj}/\"\n\"/Fe${_ut_rgss_mock_host_exe}\"\n\"${CMAKE_CURRENT_SOURCE_DIR}/tests/rgss_mock_host.cpp\"\n/link kernel32.lib user32.lib\n")
        add_custom_target(rgss_mock_host
            COMMAND ${CMAKE_COMMAND} -E make_directory "${_ut_rgss_mock_dir}" "${_ut_rgss_mock_host_obj}"
            COMMAND cmd.exe /c call "${CMAKE_CURRENT_SOURCE_DIR}/cmake/build_x86_msvc.cmd" "${MSVC_VCVARS_X86}" "${_ut_rgss_mock_host_rsp}"
            DEPENDS rgss_mock_dll "${CMAKE_CURRENT_SOURCE_DIR}/tests/rgss_mock_host.cpp" "${CMAKE_CURRENT_SOURCE_DIR}/cmake/build_x86_msvc.cmd"
            COMMENT "Building 32-bit rgss_mock_host.exe"
        )
    else()
        message(STATUS "x86 MSVC toolchain (vcvarsamd64_x86.bat) not found; skipping rgss_mock_dll and rgss_mock_host")
    endif()

    add_executable(unityToolsRgssBridgeTests
        tests/test_rgss_bridge_fixture.h
        tests/test_rgss_bridge.cpp
        tests/test_rgss_bridge_async.cpp
    )
    target_link_libraries(unityToolsRgssBridgeTests PRIVATE unityTools_core Qt6::Test)
    if(TARGET rgss_bridge_x86)
        add_dependencies(unityToolsRgssBridgeTests rgss_bridge_x86 speedhack_inject_x86)
    endif()
    if(TARGET rgss_mock_host)
        add_dependencies(unityToolsRgssBridgeTests rgss_mock_dll rgss_mock_host)
        target_compile_definitions(unityToolsRgssBridgeTests PRIVATE RGSS_MOCK_HOST_EXE="${_ut_rgss_mock_host_exe}")
    endif()
    add_test(NAME rgss_bridge COMMAND unityToolsRgssBridgeTests)

    # 通用原位 Win32 GDI/DirectWrite 文本钩子探针（x64 + WOW64 x86）与单元测试
    add_executable(native_text_probe_x64 tests/native_text_probe.cpp)
    set_target_properties(native_text_probe_x64 PROPERTIES AUTOMOC OFF AUTORCC OFF AUTOUIC OFF)
    target_compile_definitions(native_text_probe_x64 PRIVATE UNICODE _UNICODE _WIN32_WINNT=0x0A00 WIN32_LEAN_AND_MEAN NOMINMAX)
    target_link_libraries(native_text_probe_x64 PRIVATE kernel32 user32 gdi32)

    set(_ut_ntext_probe_x86_exe "$<TARGET_FILE_DIR:anonGameTools>/native_text_probe_x86.exe")
    if(MSVC AND MSVC_VCVARS_X86)
        set(_ut_ntext_probe_x86_obj "${CMAKE_CURRENT_BINARY_DIR}/native_text_probe_x86_obj/$<CONFIG>")
        set(_ut_ntext_probe_x86_rsp "${CMAKE_CURRENT_BINARY_DIR}/native_text_probe_x86_$<CONFIG>.rsp")
        file(GENERATE OUTPUT "${_ut_ntext_probe_x86_rsp}" CONTENT
"/O2 /MT /EHsc /std:c++17 /DUNICODE /D_UNICODE /D_WIN32_WINNT=0x0A00 /DWIN32_LEAN_AND_MEAN /DNOMINMAX\n\"/Fo${_ut_ntext_probe_x86_obj}/\"\n\"/Fe${_ut_ntext_probe_x86_exe}\"\n\"${CMAKE_CURRENT_SOURCE_DIR}/tests/native_text_probe.cpp\"\n/link kernel32.lib user32.lib gdi32.lib\n")
        add_custom_target(native_text_probe_x86
            COMMAND ${CMAKE_COMMAND} -E make_directory "$<TARGET_FILE_DIR:anonGameTools>" "${_ut_ntext_probe_x86_obj}"
            COMMAND cmd.exe /c call "${CMAKE_CURRENT_SOURCE_DIR}/cmake/build_x86_msvc.cmd" "${MSVC_VCVARS_X86}" "${_ut_ntext_probe_x86_rsp}"
            DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/tests/native_text_probe.cpp" "${CMAKE_CURRENT_SOURCE_DIR}/cmake/build_x86_msvc.cmd"
            COMMENT "Building 32-bit native_text_probe_x86.exe"
        )
    else()
        message(STATUS "x86 MSVC toolchain (vcvarsamd64_x86.bat) not found; skipping native_text_probe_x86.exe")
    endif()

    add_executable(unityToolsNativeTextBridgeTests
        tests/test_native_text_bridge_fixture.h
        tests/test_native_text_bridge.cpp
        tests/test_native_text_bridge_live.cpp
    )
    target_link_libraries(unityToolsNativeTextBridgeTests PRIVATE unityTools_core Qt6::Test)
    add_dependencies(unityToolsNativeTextBridgeTests native_text_bridge_x64 native_text_probe_x64 speedhack_x64)
    target_compile_definitions(unityToolsNativeTextBridgeTests PRIVATE NATIVE_TEXT_PROBE_X64_EXE="$<TARGET_FILE:native_text_probe_x64>")
    if(TARGET native_text_bridge_x86)
        add_dependencies(unityToolsNativeTextBridgeTests native_text_bridge_x86 speedhack_inject_x86)
    endif()
    if(TARGET native_text_probe_x86)
        add_dependencies(unityToolsNativeTextBridgeTests native_text_probe_x86)
        target_compile_definitions(unityToolsNativeTextBridgeTests PRIVATE NATIVE_TEXT_PROBE_X86_EXE="${_ut_ntext_probe_x86_exe}")
    endif()
    add_test(NAME native_text_bridge COMMAND unityToolsNativeTextBridgeTests)
endif()

if(TARGET muted_runner)
    add_executable(test_muted_runner tests/test_muted_runner.cpp)
    target_link_libraries(test_muted_runner PRIVATE Qt6::Core Qt6::Test ole32)
    add_dependencies(test_muted_runner muted_runner)
    target_compile_definitions(test_muted_runner PRIVATE MUTED_RUNNER_EXE="$<TARGET_FILE:muted_runner>")
    add_test(NAME muted_runner COMMAND test_muted_runner)
endif()
if(Python3_Interpreter_FOUND AND CSC_EXE)
    add_test(NAME il2cpp_bridge_metadata COMMAND ${Python3_EXECUTABLE} "${CMAKE_SOURCE_DIR}/tests/test_il2cpp_bridge.py" --project "${CMAKE_SOURCE_DIR}"
        --assembly "${CMAKE_CURRENT_BINARY_DIR}/bridge/UnityToolsBridge-il2cpp.dll")
    # IL2CPP 桥构建了就同时对 be.788 BepInEx.Core 跑去马赛克配置测试
    set(_ut_il2cpp_core_args "")
    if(TARGET unityToolsBridgeIl2cpp)
        set(_ut_il2cpp_core_args --il2cpp-assembly "${CMAKE_CURRENT_BINARY_DIR}/bridge/UnityToolsBridge-il2cpp.dll" --il2cpp-core "${IL2CPP_CORE}" --dotnet "${DOTNET_EXE}")
    endif()
    add_test(NAME bridge_core COMMAND ${Python3_EXECUTABLE} "${CMAKE_SOURCE_DIR}/tests/run_bridge_core.py"
        --project "${CMAKE_SOURCE_DIR}" --assembly "${CMAKE_CURRENT_BINARY_DIR}/bridge/UnityToolsBridge.dll" --csc "${CSC_EXE}" ${_ut_il2cpp_core_args})
    if(EXISTS "${MONO_TEST_GAME}/MonoBleedingEdge/EmbedRuntime/mono-2.0-bdwgc.dll")
        add_test(NAME bridge_mono_runtime COMMAND ${Python3_EXECUTABLE} "${CMAKE_SOURCE_DIR}/tests/run_bridge_core.py"
            --project "${CMAKE_SOURCE_DIR}" --assembly "${CMAKE_CURRENT_BINARY_DIR}/bridge/UnityToolsBridge.dll" --csc "${CSC_EXE}" --game "${MONO_TEST_GAME}")
    endif()
endif()

# 所有 Qt 测试可执行文件统一：
# 1) Windows 下将 MSVC Qt6Test.dll 同步复制到 build/Release/（避免回退到 PATH 中的 MinGW Qt6Test.dll 弹 0xc0000139 错框）；
# 2) CTest 运行时将 MSVC Qt6 bin 前置到 PATH。
set(_ut_qt_test_targets
    unityToolsTests
    unityToolsEngineDetectorTests
    unityToolsWebCdpBridgeTests
    unityToolsNwjsPluginBridgeTests
    unityToolsRenPyBridgeTests
    unityToolsApiUrlTests
    unityToolsLlmApiTests
    unityToolsUpdateTests
    unityToolsServerTests
    unityToolsLocalModelTests
    unityToolsMToolTranslationTests
    unityToolsGameDataIndexTests
    unityToolsOfflineSerializersTests
    unityToolsOfflineWorkshopTests
    unityToolsUnrealTranslationTests
    unityToolsLongtailCodecsTests
    unityToolsImageOcrTests
    unityToolsImageRenderTests
    unityToolsImagePipelineTests
    unityToolsComplexityScalingTests
    unityToolsUiTests
    unityToolsLiveConsoleTests
    unityToolsTranslationToggleTests
    unityToolsCheatCenterTests
    unityToolsCheatOperationTests
    unityToolsCheatClientTests
    unityToolsAgentTests
    unityToolsAgentContextTests
    unityToolsMemoryCheatTests
    unityToolsNativeSpeedhackTests
    unityToolsRgssBridgeTests
    unityToolsNativeTextBridgeTests
    test_muted_runner
)
if(WIN32)
    add_custom_target(stage_qt6_test_dll ALL
        COMMAND ${CMAKE_COMMAND} -E make_directory "$<TARGET_FILE_DIR:anonGameTools>"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
                "$<TARGET_FILE:Qt6::Test>"
                "$<TARGET_FILE_DIR:anonGameTools>/$<TARGET_FILE_NAME:Qt6::Test>"
        COMMENT "Staging Qt6 Test DLL alongside test binaries"
    )
    foreach(_ut_test_target ${_ut_qt_test_targets})
        if(TARGET ${_ut_test_target})
            add_dependencies(${_ut_test_target} stage_qt6_test_dll)
        endif()
    endforeach()
endif()
foreach(_ut_test_name
    deployment engine_detector web_cdp_bridge nwjs_plugin_bridge renpy_bridge api_url llm_api
    update_checker server_concurrency local_model_server mtool_translation game_data_index offline_serializers offline_workshop unreal_translation longtail_codecs image_ocr image_render image_pipeline complexity_scaling ui_startup live_console
    translation_toggle cheat_center cheat_operations cheat_client agent_controller
    agent_context memory_cheat_engine native_speedhack rgss_bridge native_text_bridge muted_runner)
    if(TEST ${_ut_test_name})
        set_tests_properties(${_ut_test_name} PROPERTIES
            ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Core>")
    endif()
endforeach()

# 更新 helper 必须与每个测试可执行文件同目录（UpdateChecker 从 applicationDirPath 定位）
foreach(_ut_target unityToolsUpdateTests unityToolsUiTests unityToolsLiveConsoleTests unityToolsTranslationToggleTests)
    if(NOT TARGET ${_ut_target})
        continue()
    endif()
    add_custom_command(TARGET ${_ut_target} POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
                ${CMAKE_CURRENT_SOURCE_DIR}/src/UpdateHelper.ps1
                $<TARGET_FILE_DIR:${_ut_target}>/UpdateHelper.ps1)
endforeach()
