# Unit & Integration Tests (QtTest + Python runtime suites), included from CMakeLists.txt
enable_testing()
find_package(Qt6 REQUIRED COMPONENTS Test)

# 所有 Qt 测试可执行文件统一将 MSVC Qt6Test.dll 同步复制到 build/<Config>/
# （避免回退到 PATH 中的 MinGW Qt6Test.dll 弹 0xc0000139 错框）。
if(WIN32)
    add_custom_target(stage_qt6_test_dll ALL
        COMMAND ${CMAKE_COMMAND} -E make_directory "$<TARGET_FILE_DIR:anonGameTools>"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
                "$<TARGET_FILE:Qt6::Test>"
                "$<TARGET_FILE_DIR:anonGameTools>/$<TARGET_FILE_NAME:Qt6::Test>"
        COMMENT "Staging Qt6 Test DLL alongside test binaries"
    )
endif()

# 统一强制后台隐藏静音测试注册宏（禁止在 tests.cmake 中新增裸 add_test）：
# - MODE HIDDEN_MUTED：Windows 下统一经 muted_runner --inherit-stdio 在独立隐藏桌面 + JobObject + WASAPI 全静音运行；
# - MODE OFFSCREEN：无窗口纯逻辑测试统一附加 QT_QPA_PLATFORM=offscreen + MSVC Qt6 bin 前置 PATH。
function(agt_register_test)
    cmake_parse_arguments(_arg "" "NAME;TARGET;MODE;TIMEOUT_MS" "" ${ARGN})
    if(_arg_UNPARSED_ARGUMENTS)
        message(FATAL_ERROR "agt_register_test(${_arg_NAME}): unrecognized arguments: ${_arg_UNPARSED_ARGUMENTS}")
    endif()
    if(NOT _arg_NAME OR NOT _arg_TARGET OR NOT _arg_MODE)
        message(FATAL_ERROR "agt_register_test requires NAME, TARGET, and MODE (HIDDEN_MUTED|OFFSCREEN)")
    endif()
    if(NOT _arg_TIMEOUT_MS)
        set(_arg_TIMEOUT_MS 180000)
    endif()
    math(EXPR _arg_TIMEOUT_SEC "(${_arg_TIMEOUT_MS} + 999) / 1000")
    if(_arg_TIMEOUT_SEC LESS 1)
        set(_arg_TIMEOUT_SEC 1)
    endif()

    if(WIN32 AND TARGET stage_qt6_test_dll)
        add_dependencies(${_arg_TARGET} stage_qt6_test_dll)
    endif()

    if(_arg_MODE STREQUAL "HIDDEN_MUTED")
        if(WIN32 AND TARGET muted_runner)
            add_dependencies(${_arg_TARGET} muted_runner)
            add_test(NAME ${_arg_NAME}
                COMMAND $<TARGET_FILE:muted_runner> --inherit-stdio --timeout-ms ${_arg_TIMEOUT_MS} -- $<TARGET_FILE:${_arg_TARGET}>)
            set_tests_properties(${_arg_NAME} PROPERTIES
                ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Core>")
        else()
            add_test(NAME ${_arg_NAME} COMMAND ${_arg_TARGET})
            set_tests_properties(${_arg_NAME} PROPERTIES
                TIMEOUT ${_arg_TIMEOUT_SEC}
                ENVIRONMENT "QT_QPA_PLATFORM=offscreen"
                ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Core>")
        endif()
    elseif(_arg_MODE STREQUAL "OFFSCREEN")
        add_test(NAME ${_arg_NAME} COMMAND ${_arg_TARGET})
        set_tests_properties(${_arg_NAME} PROPERTIES
            TIMEOUT ${_arg_TIMEOUT_SEC}
            ENVIRONMENT "QT_QPA_PLATFORM=offscreen"
            ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Core>")
    else()
        message(FATAL_ERROR "agt_register_test(${_arg_NAME}): MODE must be HIDDEN_MUTED or OFFSCREEN, got '${_arg_MODE}'")
    endif()
endfunction()

# ---------------------------------------------------------------------------
# Layer 0 tests (ZERO Qt6::Widgets)
# ---------------------------------------------------------------------------

add_executable(unityToolsSafeFsTests tests/test_safe_fs.cpp)
target_link_libraries(unityToolsSafeFsTests PRIVATE agt_foundation Qt6::Test)
agt_register_test(NAME safe_fs TARGET unityToolsSafeFsTests MODE HIDDEN_MUTED)

add_executable(unityToolsLogManagerTests tests/test_log_manager.cpp)
target_link_libraries(unityToolsLogManagerTests PRIVATE agt_foundation Qt6::Test)
agt_register_test(NAME log_manager TARGET unityToolsLogManagerTests MODE OFFSCREEN)

add_executable(unityToolsArchiveUtilTests tests/test_archive_util.cpp)
target_link_libraries(unityToolsArchiveUtilTests PRIVATE agt_foundation Qt6::Test)
agt_register_test(NAME archive_util TARGET unityToolsArchiveUtilTests MODE OFFSCREEN)

# ---------------------------------------------------------------------------
# Layer 1 tests
# ---------------------------------------------------------------------------

add_executable(unityToolsResiliencePolicyTests tests/test_resilience_policy.cpp)
target_link_libraries(unityToolsResiliencePolicyTests PRIVATE agt_net_runtime agt_llm_core Qt6::Test $<$<BOOL:${WIN32}>:winhttp>)
agt_register_test(NAME resilience_policy TARGET unityToolsResiliencePolicyTests MODE OFFSCREEN)

add_executable(unityToolsFairSchedulerTests tests/test_fair_scheduler.cpp)
target_include_directories(unityToolsFairSchedulerTests PRIVATE
    "${CMAKE_SOURCE_DIR}/third_party/httplib"
    "${CMAKE_SOURCE_DIR}/third_party/nlohmann"
)
target_link_libraries(unityToolsFairSchedulerTests PRIVATE
    agt_net_runtime agt_llm_core agt_translation_proxy agt_offline_image Qt6::Test $<$<BOOL:${WIN32}>:ws2_32>)
agt_register_test(NAME fair_scheduler TARGET unityToolsFairSchedulerTests MODE OFFSCREEN)

add_executable(unityToolsApiUrlTests tests/test_api_url.cpp)
target_link_libraries(unityToolsApiUrlTests PRIVATE agt_llm_core Qt6::Test)
agt_register_test(NAME api_url TARGET unityToolsApiUrlTests MODE OFFSCREEN)

add_executable(unityToolsLlmApiTests
    tests/test_llm_api.cpp
    tests/test_llm_api_reasoning.cpp
)
target_link_libraries(unityToolsLlmApiTests PRIVATE agt_llm_core Qt6::Test)
agt_register_test(NAME llm_api TARGET unityToolsLlmApiTests MODE OFFSCREEN)

add_executable(unityToolsLlmAdaptersTests tests/test_llm_adapters.cpp)
target_link_libraries(unityToolsLlmAdaptersTests PRIVATE agt_llm_core Qt6::Test)
agt_register_test(NAME llm_adapters TARGET unityToolsLlmAdaptersTests MODE OFFSCREEN)

add_executable(unityToolsEngineDescriptorTests tests/test_engine_descriptor.cpp)
target_link_libraries(unityToolsEngineDescriptorTests PRIVATE agt_engine_detect Qt6::Test)
agt_register_test(NAME engine_descriptor TARGET unityToolsEngineDescriptorTests MODE OFFSCREEN)

add_executable(unityToolsEngineDetectorTests tests/test_engine_detector.cpp)
target_link_libraries(unityToolsEngineDetectorTests PRIVATE agt_engine_detect agt_memory_cheat agt_deployment agt_app_ui Qt6::Test)
agt_register_test(NAME engine_detector TARGET unityToolsEngineDetectorTests MODE HIDDEN_MUTED)

add_executable(unityToolsMToolTranslationTests tests/test_mtool_translation.cpp)
target_include_directories(unityToolsMToolTranslationTests PRIVATE
    "${CMAKE_SOURCE_DIR}/third_party/httplib"
    "${CMAKE_SOURCE_DIR}/third_party/nlohmann"
)
target_link_libraries(unityToolsMToolTranslationTests PRIVATE
    agt_mtool_store agt_translation_proxy agt_deployment Qt6::Test $<$<BOOL:${WIN32}>:ws2_32>)
agt_register_test(NAME mtool_translation TARGET unityToolsMToolTranslationTests MODE OFFSCREEN)

add_executable(memory_test_target tests/memory_test_target.cpp)
add_executable(unityToolsMemoryCheatTests
    tests/test_memory_cheat_engine_fixture.h
    tests/test_memory_cheat_engine.cpp
    tests/test_memory_cheat_engine_patches.cpp
    tests/test_memory_cheat_engine_engines.cpp
)
target_link_libraries(unityToolsMemoryCheatTests PRIVATE agt_memory_cheat agt_agent_core agt_engine_detect agt_ui_kit Qt6::Test)
add_dependencies(unityToolsMemoryCheatTests memory_test_target)
agt_register_test(NAME memory_cheat_engine TARGET unityToolsMemoryCheatTests MODE HIDDEN_MUTED)

# ---------------------------------------------------------------------------
# Layer 2 tests
# ---------------------------------------------------------------------------

add_executable(unityToolsTests
    tests/test_deployment_fixture.h
    tests/test_deployment.cpp
    tests/test_deployment_restore.cpp
    tests/test_deployment_bepinex.cpp
    tests/test_deployment_xuat.cpp
    tests/test_deployment_demosaic.cpp
    tests/test_deployment_demosaic_urp.cpp
    tests/test_deployment_compat.cpp
)
target_link_libraries(unityToolsTests PRIVATE agt_deployment agt_app_ui Qt6::Test)
agt_register_test(NAME deployment TARGET unityToolsTests MODE HIDDEN_MUTED TIMEOUT_MS 240000)

add_executable(unityToolsWebCdpBridgeTests
    tests/test_web_cdp_bridge_fixture.h
    tests/test_web_cdp_bridge.cpp
    tests/test_web_cdp_bridge_runtime.cpp
    tests/test_web_cdp_bridge_live.cpp
)
# agt-guard-allow-bridge-detail: dedicated low-level WebCdpBridge unit test
target_include_directories(unityToolsWebCdpBridgeTests PRIVATE "${CMAKE_SOURCE_DIR}/src/bridges/web/detail")
target_link_libraries(unityToolsWebCdpBridgeTests PRIVATE agt_bridges agt_app_ui Qt6::Test)
target_compile_definitions(unityToolsWebCdpBridgeTests PRIVATE
    WEB_BRIDGE_JS_SOURCE_PATH="${WEB_BRIDGE_RUNTIME_CONCAT}"
    WEB_BRIDGE_JS_PARTS_DIR="${CMAKE_CURRENT_SOURCE_DIR}/src/bridges/web/runtime"
)
if(TARGET muted_runner)
    add_dependencies(unityToolsWebCdpBridgeTests muted_runner)
    target_compile_definitions(unityToolsWebCdpBridgeTests PRIVATE MUTED_RUNNER_EXE="$<TARGET_FILE:muted_runner>")
endif()
agt_register_test(NAME web_cdp_bridge TARGET unityToolsWebCdpBridgeTests MODE HIDDEN_MUTED)

add_executable(unityToolsNwjsPluginBridgeTests
    tests/test_nwjs_plugin_bridge_fixture.h
    tests/test_nwjs_plugin_bridge.cpp
    tests/test_nwjs_plugin_bridge_live.cpp
)
# agt-guard-allow-bridge-detail: dedicated low-level NwjsPluginBridge unit test
target_include_directories(unityToolsNwjsPluginBridgeTests PRIVATE
    "${CMAKE_SOURCE_DIR}/src/bridges/nwjs/detail"
    "${CMAKE_SOURCE_DIR}/src/bridges/web/detail"
)
target_link_libraries(unityToolsNwjsPluginBridgeTests PRIVATE agt_bridges agt_deployment agt_translation_proxy Qt6::Test)
if(TARGET muted_runner)
    add_dependencies(unityToolsNwjsPluginBridgeTests muted_runner)
    target_compile_definitions(unityToolsNwjsPluginBridgeTests PRIVATE MUTED_RUNNER_EXE="$<TARGET_FILE:muted_runner>")
endif()
agt_register_test(NAME nwjs_plugin_bridge TARGET unityToolsNwjsPluginBridgeTests MODE HIDDEN_MUTED)

add_executable(unityToolsRenPyBridgeTests
    tests/test_renpy_bridge_fixture.h
    tests/test_renpy_bridge.cpp
    tests/test_renpy_bridge_live.cpp
    tests/test_renpy_bridge_features.cpp
)
# agt-guard-allow-bridge-detail: dedicated low-level RenPyBridge unit test
target_include_directories(unityToolsRenPyBridgeTests PRIVATE
    "${CMAKE_SOURCE_DIR}/src/bridges/renpy/detail"
    "${CMAKE_SOURCE_DIR}/third_party/httplib"
    "${CMAKE_SOURCE_DIR}/third_party/nlohmann"
)
target_link_libraries(unityToolsRenPyBridgeTests PRIVATE
    agt_bridges agt_deployment agt_translation_proxy Qt6::Test $<$<BOOL:${WIN32}>:ws2_32>)
target_compile_definitions(unityToolsRenPyBridgeTests PRIVATE
    RENPY_BRIDGE_RPY_SOURCE_PATH="${RENPY_BRIDGE_RPY_CONCAT}"
    RENPY_BRIDGE_RPY_PARTS_DIR="${CMAKE_CURRENT_SOURCE_DIR}/src/bridges/renpy/parts"
)
agt_register_test(NAME renpy_bridge TARGET unityToolsRenPyBridgeTests MODE HIDDEN_MUTED)

# 真并发测试（独立小型测试环境：进程内 mock LLM + TranslationServer）
add_executable(unityToolsServerTests tests/test_server_concurrency.cpp)
target_include_directories(unityToolsServerTests PRIVATE
    "${CMAKE_SOURCE_DIR}/third_party/httplib"
    "${CMAKE_SOURCE_DIR}/third_party/nlohmann"
)
target_link_libraries(unityToolsServerTests PRIVATE
    agt_translation_proxy agt_local_model Qt6::Test $<$<BOOL:${WIN32}>:ws2_32>)
agt_register_test(NAME server_concurrency TARGET unityToolsServerTests MODE OFFSCREEN)

add_executable(unityToolsLocalModelTests
    tests/test_local_model_server_fixture.h
    tests/test_local_model_server.cpp
    tests/test_local_model_server_download.cpp
    tests/test_local_model_server_runtime.cpp
)
target_include_directories(unityToolsLocalModelTests PRIVATE
    "${CMAKE_SOURCE_DIR}/third_party/httplib"
    "${CMAKE_SOURCE_DIR}/third_party/nlohmann"
)
target_link_libraries(unityToolsLocalModelTests PRIVATE
    agt_local_model agt_translation_proxy agt_deployment Qt6::Test $<$<BOOL:${WIN32}>:ws2_32>)
agt_register_test(NAME local_model_server TARGET unityToolsLocalModelTests MODE HIDDEN_MUTED)

add_executable(unityToolsGameDataIndexTests
    tests/test_game_data_index_fixture.h
    tests/test_game_data_index.cpp
    tests/test_game_data_index_engines.cpp
)
target_link_libraries(unityToolsGameDataIndexTests PRIVATE agt_offline_image Qt6::Test)
agt_register_test(NAME game_data_index TARGET unityToolsGameDataIndexTests MODE OFFSCREEN)

add_executable(unityToolsOfflineSerializersTests
    tests/test_offline_serializers_fixture.h
    tests/test_offline_serializers.cpp
    tests/test_offline_serializers_dxarchive.cpp
    tests/test_offline_serializers_wolf.cpp
)
target_link_libraries(unityToolsOfflineSerializersTests PRIVATE agt_parsers Qt6::Test)
agt_register_test(NAME offline_serializers TARGET unityToolsOfflineSerializersTests MODE OFFSCREEN)

add_executable(unityToolsUnrealTranslationTests
    tests/test_unreal_translation_fixture.h
    tests/test_unreal_translation.cpp
    tests/test_unreal_translation_live.cpp
)
# agt-guard-allow-bridge-detail: dedicated low-level Ue4ssLiveBridge unit test
target_include_directories(unityToolsUnrealTranslationTests PRIVATE
    "${CMAKE_SOURCE_DIR}/src/bridges/ue4ss/detail"
    "${CMAKE_SOURCE_DIR}/third_party/httplib"
    "${CMAKE_SOURCE_DIR}/third_party/nlohmann"
)
target_link_libraries(unityToolsUnrealTranslationTests PRIVATE
    agt_bridges agt_offline_image agt_deployment agt_translation_proxy agt_memory_cheat Qt6::Test $<$<BOOL:${WIN32}>:ws2_32>)
target_compile_definitions(unityToolsUnrealTranslationTests PRIVATE
    UE4SS_IPC_PUMP_SOURCE_PATH="${CMAKE_CURRENT_SOURCE_DIR}/src/bridges/ue4ss/Ue4ssLiveBridge_IpcPump.cpp"
)
agt_register_test(NAME unreal_translation TARGET unityToolsUnrealTranslationTests MODE HIDDEN_MUTED)

add_executable(unityToolsLongtailCodecsTests
    tests/test_longtail_codecs_fixture.h
    tests/test_longtail_codecs.cpp
    tests/test_longtail_codecs_extra.cpp
)
target_link_libraries(unityToolsLongtailCodecsTests PRIVATE agt_offline_image agt_deployment Qt6::Test)
agt_register_test(NAME longtail_codecs TARGET unityToolsLongtailCodecsTests MODE OFFSCREEN)

add_executable(unityToolsImageOcrTests tests/test_image_ocr.cpp)
target_link_libraries(unityToolsImageOcrTests PRIVATE agt_offline_image agt_local_model Qt6::Test)
agt_register_test(NAME image_ocr TARGET unityToolsImageOcrTests MODE HIDDEN_MUTED)

add_executable(unityToolsImageRenderTests
    tests/test_image_render_fixture.h
    tests/test_image_render.cpp
    tests/test_image_render_cases.cpp
)
target_link_libraries(unityToolsImageRenderTests PRIVATE agt_offline_image Qt6::Test)
agt_register_test(NAME image_render TARGET unityToolsImageRenderTests MODE HIDDEN_MUTED)

add_executable(unityToolsImagePipelineTests
    tests/test_image_pipeline_fixture.h
    tests/test_image_pipeline.cpp
    tests/test_image_pipeline_guards.cpp
)
target_link_libraries(unityToolsImagePipelineTests PRIVATE agt_offline_image agt_local_model agt_deployment Qt6::Concurrent Qt6::Test)
agt_register_test(NAME image_pipeline TARGET unityToolsImagePipelineTests MODE HIDDEN_MUTED)

add_executable(unityToolsComplexityScalingTests tests/test_complexity_scaling.cpp)
target_link_libraries(unityToolsComplexityScalingTests PRIVATE
    agt_net_runtime agt_llm_core agt_offline_image agt_translation_proxy agt_bridges agt_memory_cheat Qt6::Test)
target_compile_definitions(unityToolsComplexityScalingTests PRIVATE
    WEB_BRIDGE_JS_SOURCE_PATH="${WEB_BRIDGE_RUNTIME_CONCAT}"
    RENPY_BRIDGE_RPY_SOURCE_PATH="${RENPY_BRIDGE_RPY_CONCAT}"
    UE4SS_BRIDGE_LUA_SOURCE_PATH="${CMAKE_CURRENT_SOURCE_DIR}/src/bridges/ue4ss/main.lua"
)
agt_register_test(NAME complexity_scaling TARGET unityToolsComplexityScalingTests MODE HIDDEN_MUTED)

add_executable(unityToolsComplexityScalingWave5Tests
    tests/test_complexity_scaling_wave5_scripts.h
    tests/test_complexity_scaling_wave5.cpp
    src/resources/theme.qrc
)
target_link_libraries(unityToolsComplexityScalingWave5Tests PRIVATE
    agt_foundation agt_llm_core agt_offline_image agt_agent_core agt_memory_cheat agt_mtool_store agt_bridges agt_app_ui Qt6::Test)
add_dependencies(unityToolsComplexityScalingWave5Tests memory_test_target)
target_compile_definitions(unityToolsComplexityScalingWave5Tests PRIVATE
    WEB_BRIDGE_JS_SOURCE_PATH="${WEB_BRIDGE_RUNTIME_CONCAT}"
    UE4SS_BRIDGE_LUA_SOURCE_PATH="${CMAKE_CURRENT_SOURCE_DIR}/src/bridges/ue4ss/main.lua"
    MEMORY_TEST_TARGET_EXE="$<TARGET_FILE:memory_test_target>"
)
agt_register_test(NAME complexity_scaling_wave5 TARGET unityToolsComplexityScalingWave5Tests MODE HIDDEN_MUTED)

add_executable(unityToolsCheatClientTests tests/test_cheat_client.cpp)
# agt-guard-allow-bridge-detail: dedicated low-level CheatBridgeClient unit test
target_include_directories(unityToolsCheatClientTests PRIVATE "${CMAKE_SOURCE_DIR}/src/bridges/unity/detail")
target_link_libraries(unityToolsCheatClientTests PRIVATE agt_bridges Qt6::Test)
agt_register_test(NAME cheat_client TARGET unityToolsCheatClientTests MODE OFFSCREEN)

add_executable(unityToolsBridgeContractTests
    tests/test_bridge_contract_fixture.h
    tests/test_bridge_contract.cpp
    tests/test_bridge_contract_algebra.cpp
    tests/test_bridge_contract_security.cpp
)
target_link_libraries(unityToolsBridgeContractTests PRIVATE
    agt_bridge_spi agt_bridges agt_engine_detect agt_translation_proxy Qt6::Test)
target_compile_definitions(unityToolsBridgeContractTests PRIVATE
    UE4SS_BRIDGE_LUA_SOURCE_PATH="${CMAKE_CURRENT_SOURCE_DIR}/src/bridges/ue4ss/main.lua"
    RENPY_BRIDGE_RPY_SOURCE_PATH="${RENPY_BRIDGE_RPY_CONCAT}"
    NWJS_PLUGIN_SHELL_JS_PATH="${CMAKE_CURRENT_SOURCE_DIR}/src/bridges/nwjs/nwjs_plugin_shell.js"
    BRIDGE_PROTOCOL_CS_PATH="${CMAKE_CURRENT_SOURCE_DIR}/bridge/BridgeProtocol.cs"
    HTTP_LISTENER_HOST_CS_PATH="${CMAKE_CURRENT_SOURCE_DIR}/bridge/HttpListenerHost.cs"
)
if(TARGET bridge AND CSC_EXE)
    add_dependencies(unityToolsBridgeContractTests bridge)
    target_compile_definitions(unityToolsBridgeContractTests PRIVATE
        CSC_EXE_PATH="${CSC_EXE}"
        UNITY_BRIDGE_DLL_PATH="${CMAKE_CURRENT_BINARY_DIR}/bridge/UnityToolsBridge.dll"
        BRIDGE_BEPINEX_DLL_PATH="${CMAKE_CURRENT_SOURCE_DIR}/bridge/refs/BepInEx.dll"
        BRIDGE_TESTS_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}/tests"
    )
endif()
agt_register_test(NAME bridge_contract TARGET unityToolsBridgeContractTests MODE HIDDEN_MUTED)

add_executable(unityToolsSpiExtensibilityTests tests/test_spi_extensibility.cpp)
target_link_libraries(unityToolsSpiExtensibilityTests PRIVATE
    agt_session_app agt_agent_core agt_bridges agt_bridge_spi agt_memory_cheat agt_engine_detect Qt6::Test Qt6::Network)
add_dependencies(unityToolsSpiExtensibilityTests memory_test_target)
agt_register_test(NAME spi_extensibility TARGET unityToolsSpiExtensibilityTests MODE HIDDEN_MUTED)

# ---------------------------------------------------------------------------
# Layer 3 & Layer 4 tests
# ---------------------------------------------------------------------------

add_executable(unityToolsUpdateTests tests/test_update_checker.cpp)
target_include_directories(unityToolsUpdateTests PRIVATE
    "${CMAKE_CURRENT_BINARY_DIR}/generated"
    "${CMAKE_SOURCE_DIR}/third_party/httplib"
)
target_link_libraries(unityToolsUpdateTests PRIVATE agt_session_app miniz_static Qt6::Test $<$<BOOL:${WIN32}>:ws2_32>)
target_compile_definitions(unityToolsUpdateTests PRIVATE AGT_EXPECTED_VERSION="${AGT_VERSION_STRING}")
agt_register_test(NAME update_checker TARGET unityToolsUpdateTests MODE HIDDEN_MUTED)

add_executable(unityToolsStartupSweeperTests tests/test_startup_sweeper.cpp)
target_link_libraries(unityToolsStartupSweeperTests PRIVATE agt_session_app agt_bridge_spi agt_offline_image Qt6::Test)
agt_register_test(NAME startup_sweeper TARGET unityToolsStartupSweeperTests MODE OFFSCREEN)

add_executable(unityToolsAgentContextTests tests/test_agent_context.cpp)
target_link_libraries(unityToolsAgentContextTests PRIVATE agt_agent_core Qt6::Test)
agt_register_test(NAME agent_context TARGET unityToolsAgentContextTests MODE OFFSCREEN)

add_executable(unityToolsToolRegistryTests tests/test_tool_registry.cpp)
target_link_libraries(unityToolsToolRegistryTests PRIVATE agt_agent_core agt_ui_kit agt_bridge_spi agt_memory_cheat agt_offline_image Qt6::Test)
agt_register_test(NAME tool_registry TARGET unityToolsToolRegistryTests MODE OFFSCREEN)

add_executable(unityToolsDeclarativeToolsTests
    tests/test_declarative_tools_and_fallback.cpp
    src/resources/theme.qrc
)
target_link_libraries(unityToolsDeclarativeToolsTests PRIVATE
    agt_agent_core agt_bridges agt_bridge_spi agt_memory_cheat agt_engine_detect agt_app_ui agt_ui_kit Qt6::Test Qt6::Network)
add_dependencies(unityToolsDeclarativeToolsTests memory_test_target)
agt_register_test(NAME declarative_tools_and_fallback TARGET unityToolsDeclarativeToolsTests MODE HIDDEN_MUTED)

add_executable(unityToolsFallbackAndFacetHardeningTests
    tests/test_fallback_and_facet_hardening.cpp
    src/resources/theme.qrc
)
target_link_libraries(unityToolsFallbackAndFacetHardeningTests PRIVATE
    agt_agent_core agt_session_app agt_bridges agt_bridge_spi agt_memory_cheat agt_engine_detect agt_app_ui agt_ui_kit Qt6::Test Qt6::Network)
add_dependencies(unityToolsFallbackAndFacetHardeningTests memory_test_target)
agt_register_test(NAME fallback_and_facet_hardening TARGET unityToolsFallbackAndFacetHardeningTests MODE HIDDEN_MUTED)

add_executable(unityToolsSessionLifecycleHardeningTests
    tests/test_session_lifecycle_hardening.cpp
)
target_link_libraries(unityToolsSessionLifecycleHardeningTests PRIVATE
    agt_agent_core agt_session_app agt_bridges agt_bridge_spi agt_memory_cheat agt_engine_detect Qt6::Test Qt6::Network)
add_dependencies(unityToolsSessionLifecycleHardeningTests memory_test_target)
agt_register_test(NAME session_lifecycle_hardening TARGET unityToolsSessionLifecycleHardeningTests MODE HIDDEN_MUTED)

add_executable(unityToolsWave2DecouplingTests tests/test_wave2_decoupling.cpp src/resources/theme.qrc)
target_link_libraries(unityToolsWave2DecouplingTests PRIVATE
    agt_ui_kit agt_engine_detect agt_llm_core agt_memory_cheat agt_foundation Qt6::Test)
agt_register_test(NAME wave2_decoupling TARGET unityToolsWave2DecouplingTests MODE HIDDEN_MUTED)

add_executable(unityToolsWave3AsyncUiTests tests/test_wave3_async_ui.cpp src/resources/theme.qrc)
target_link_libraries(unityToolsWave3AsyncUiTests PRIVATE
    agt_app_ui agt_agent_core agt_bridges agt_memory_cheat agt_offline_image agt_deployment agt_foundation Qt6::Test)
add_dependencies(unityToolsWave3AsyncUiTests memory_test_target)
agt_register_test(NAME wave3_async_ui TARGET unityToolsWave3AsyncUiTests MODE HIDDEN_MUTED)

add_executable(unityToolsOfflineWorkshopTests
    tests/test_offline_workshop_fixture.h
    tests/test_offline_workshop.cpp
    tests/test_offline_workshop_batch.cpp
    tests/test_offline_workshop_regressions.cpp
    src/resources/theme.qrc
)
target_include_directories(unityToolsOfflineWorkshopTests PRIVATE
    "${CMAKE_SOURCE_DIR}/third_party/httplib"
    "${CMAKE_SOURCE_DIR}/third_party/nlohmann"
)
target_link_libraries(unityToolsOfflineWorkshopTests PRIVATE
    agt_offline_image agt_app_ui agt_deployment Qt6::Test $<$<BOOL:${WIN32}>:ws2_32>)
agt_register_test(NAME offline_workshop TARGET unityToolsOfflineWorkshopTests MODE HIDDEN_MUTED)

add_executable(unityToolsUiKitTests tests/test_ui_kit.cpp src/resources/theme.qrc)
target_include_directories(unityToolsUiKitTests PRIVATE
    "${CMAKE_CURRENT_BINARY_DIR}/generated"
    "${CMAKE_SOURCE_DIR}/third_party/httplib"
    "${CMAKE_SOURCE_DIR}/third_party/nlohmann"
)
target_link_libraries(unityToolsUiKitTests PRIVATE agt_app_ui agt_bridges Qt6::Test $<$<BOOL:${WIN32}>:ws2_32>)
agt_register_test(NAME ui_kit TARGET unityToolsUiKitTests MODE HIDDEN_MUTED)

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
    src/resources/theme.qrc
)
target_include_directories(unityToolsUiTests PRIVATE
    "${CMAKE_CURRENT_BINARY_DIR}/generated"
    "${CMAKE_SOURCE_DIR}/third_party/httplib"
    "${CMAKE_SOURCE_DIR}/third_party/nlohmann"
)
target_link_libraries(unityToolsUiTests PRIVATE agt_app_ui agt_bridges Qt6::Test $<$<BOOL:${WIN32}>:ws2_32>)
agt_register_test(NAME ui_startup TARGET unityToolsUiTests MODE HIDDEN_MUTED)

add_executable(unityToolsLiveConsoleTests tests/test_live_console.cpp src/resources/theme.qrc)
target_link_libraries(unityToolsLiveConsoleTests PRIVATE agt_app_ui agt_bridges Qt6::Test)
agt_register_test(NAME live_console TARGET unityToolsLiveConsoleTests MODE HIDDEN_MUTED)

add_executable(unityToolsTranslationToggleTests tests/test_translation_toggle.cpp src/resources/theme.qrc)
target_link_libraries(unityToolsTranslationToggleTests PRIVATE agt_app_ui agt_bridges Qt6::Test)
agt_register_test(NAME translation_toggle TARGET unityToolsTranslationToggleTests MODE HIDDEN_MUTED)

# Test the compiled endpoint against the selected game's runtime without launching the game.
find_package(Python3 QUIET COMPONENTS Interpreter)
get_filename_component(MONO_TEST_DATA "${GAME_MANAGED}" DIRECTORY)
get_filename_component(MONO_TEST_GAME "${MONO_TEST_DATA}" DIRECTORY)
if(Python3_Interpreter_FOUND AND EXISTS "${MONO_TEST_GAME}/MonoBleedingEdge/EmbedRuntime/mono-2.0-bdwgc.dll")
    # agt-guard-allow-raw-test: headless Python/Mono console runtime test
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
    src/resources/theme.qrc # 主题箭头图：像素测试要画出下拉箭头
)
target_link_libraries(unityToolsCheatCenterTests PRIVATE agt_app_ui agt_bridges Qt6::Test)
agt_register_test(NAME cheat_center TARGET unityToolsCheatCenterTests MODE HIDDEN_MUTED)

add_executable(unityToolsCheatOperationTests tests/test_cheat_operations.cpp)
target_link_libraries(unityToolsCheatOperationTests PRIVATE agt_app_ui agt_bridges Qt6::Test)
agt_register_test(NAME cheat_operations TARGET unityToolsCheatOperationTests MODE HIDDEN_MUTED)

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
target_link_libraries(unityToolsAgentTests PRIVATE agt_agent_core agt_app_ui agt_bridges Qt6::Test)
add_dependencies(unityToolsAgentTests memory_test_target)
agt_register_test(NAME agent_controller TARGET unityToolsAgentTests MODE HIDDEN_MUTED TIMEOUT_MS 240000)

# ---------------------------------------------------------------------------
# Windows-only native probe / bridge tests (ZERO Qt6::Widgets)
# ---------------------------------------------------------------------------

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

    add_executable(unityToolsProcessSupervisorTests tests/test_process_supervisor.cpp)
    target_link_libraries(unityToolsProcessSupervisorTests PRIVATE agt_foundation agt_bridges Qt6::Test)
    add_dependencies(unityToolsProcessSupervisorTests speedhack_x64 speedhack_probe_x64)
    target_compile_definitions(unityToolsProcessSupervisorTests PRIVATE
        SPEEDHACK_PROBE_X64_EXE="$<TARGET_FILE:speedhack_probe_x64>"
        SPEEDHACK_X64_DLL="$<TARGET_FILE:speedhack_x64>"
    )
    agt_register_test(NAME process_supervisor TARGET unityToolsProcessSupervisorTests MODE HIDDEN_MUTED)

    add_executable(unityToolsNativeSpeedhackTests tests/test_native_speedhack.cpp)
    # agt-guard-allow-bridge-detail: dedicated low-level NativeSpeedhack unit test
    target_include_directories(unityToolsNativeSpeedhackTests PRIVATE "${CMAKE_SOURCE_DIR}/src/bridges/speedhack/detail")
    target_link_libraries(unityToolsNativeSpeedhackTests PRIVATE agt_bridges Qt6::Test)
    add_dependencies(unityToolsNativeSpeedhackTests speedhack_x64 speedhack_probe_x64)
    target_compile_definitions(unityToolsNativeSpeedhackTests PRIVATE SPEEDHACK_PROBE_X64_EXE="$<TARGET_FILE:speedhack_probe_x64>")
    if(TARGET speedhack_x86)
        add_dependencies(unityToolsNativeSpeedhackTests speedhack_x86 speedhack_inject_x86)
    endif()
    if(TARGET speedhack_probe_x86)
        add_dependencies(unityToolsNativeSpeedhackTests speedhack_probe_x86)
        target_compile_definitions(unityToolsNativeSpeedhackTests PRIVATE SPEEDHACK_PROBE_X86_EXE="${_ut_speedhack_probe_x86_exe}")
    endif()
    agt_register_test(NAME native_speedhack TARGET unityToolsNativeSpeedhackTests MODE HIDDEN_MUTED)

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
    # agt-guard-allow-bridge-detail: dedicated low-level RgssLiveBridge unit test
    target_include_directories(unityToolsRgssBridgeTests PRIVATE "${CMAKE_SOURCE_DIR}/src/bridges/rgss/detail")
    target_link_libraries(unityToolsRgssBridgeTests PRIVATE agt_bridges agt_translation_proxy Qt6::Test)
    target_compile_definitions(unityToolsRgssBridgeTests PRIVATE
        RGSS_BRIDGE_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}/src/bridges/rgss"
    )
    if(TARGET rgss_bridge_x86)
        add_dependencies(unityToolsRgssBridgeTests rgss_bridge_x86 speedhack_inject_x86)
    endif()
    if(TARGET rgss_mock_host)
        add_dependencies(unityToolsRgssBridgeTests rgss_mock_dll rgss_mock_host)
        target_compile_definitions(unityToolsRgssBridgeTests PRIVATE RGSS_MOCK_HOST_EXE="${_ut_rgss_mock_host_exe}")
    endif()
    agt_register_test(NAME rgss_bridge TARGET unityToolsRgssBridgeTests MODE HIDDEN_MUTED)

    # 通用原位 Win32 GDI/DirectWrite 文本钩子探针（x64 + WOW64 x86）与单元测试
    add_executable(native_text_probe_x64 tests/native_text_probe.cpp)
    set_target_properties(native_text_probe_x64 PROPERTIES AUTOMOC OFF AUTORCC OFF AUTOUIC OFF)
    target_compile_definitions(native_text_probe_x64 PRIVATE UNICODE _UNICODE _WIN32_WINNT=0x0A00 WIN32_LEAN_AND_MEAN NOMINMAX)
    target_link_libraries(native_text_probe_x64 PRIVATE kernel32 user32 gdi32)
    add_dependencies(unityToolsAgentTests native_text_probe_x64)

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
    # agt-guard-allow-bridge-detail: dedicated low-level NativeTextBridge unit test
    target_include_directories(unityToolsNativeTextBridgeTests PRIVATE
        "${CMAKE_SOURCE_DIR}/src/bridges/native_text/detail"
        "${CMAKE_SOURCE_DIR}/src/bridges/speedhack/detail"
    )
    target_link_libraries(unityToolsNativeTextBridgeTests PRIVATE agt_bridges agt_translation_proxy Qt6::Test)
    add_dependencies(unityToolsNativeTextBridgeTests native_text_bridge_x64 native_text_probe_x64 speedhack_x64)
    target_compile_definitions(unityToolsNativeTextBridgeTests PRIVATE
        NATIVE_TEXT_PROBE_X64_EXE="$<TARGET_FILE:native_text_probe_x64>"
        NATIVE_TEXT_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}/src/bridges/native_text"
        NATIVE_SHARED_HEADER_PATH="${CMAKE_CURRENT_SOURCE_DIR}/src/bridges/native_shared/native_winhttp_client.h"
    )
    if(TARGET native_text_bridge_x86)
        add_dependencies(unityToolsNativeTextBridgeTests native_text_bridge_x86 speedhack_inject_x86)
    endif()
    if(TARGET native_text_probe_x86)
        add_dependencies(unityToolsNativeTextBridgeTests native_text_probe_x86)
        target_compile_definitions(unityToolsNativeTextBridgeTests PRIVATE NATIVE_TEXT_PROBE_X86_EXE="${_ut_ntext_probe_x86_exe}")
    endif()
    agt_register_test(NAME native_text_bridge TARGET unityToolsNativeTextBridgeTests MODE HIDDEN_MUTED)
endif()

if(TARGET muted_runner)
    add_executable(test_muted_runner tests/test_muted_runner.cpp)
    target_link_libraries(test_muted_runner PRIVATE Qt6::Core Qt6::Test ole32 user32)
    add_dependencies(test_muted_runner muted_runner)
    if(WIN32 AND TARGET stage_qt6_test_dll)
        add_dependencies(test_muted_runner stage_qt6_test_dll)
    endif()
    target_compile_definitions(test_muted_runner PRIVATE MUTED_RUNNER_EXE="$<TARGET_FILE:muted_runner>")
    # agt-guard-allow-raw-test: muted_runner self-test (QCoreApplication)
    add_test(NAME muted_runner COMMAND test_muted_runner)
    set_tests_properties(muted_runner PROPERTIES
        ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Core>")
endif()

if(Python3_Interpreter_FOUND)
    # agt-guard-allow-raw-test: headless Python bridge safety guardrail check
    add_test(NAME bridge_guards COMMAND ${Python3_EXECUTABLE} "${CMAKE_SOURCE_DIR}/tools/check_bridge_guards.py" --repo "${CMAKE_SOURCE_DIR}")
    # agt-guard-allow-raw-test: headless Python bridge safety guardrail self-test
    add_test(NAME bridge_guards_selftest COMMAND ${Python3_EXECUTABLE} "${CMAKE_SOURCE_DIR}/tools/check_bridge_guards.py" --self-test)
endif()

if(Python3_Interpreter_FOUND AND CSC_EXE)
    # agt-guard-allow-raw-test: headless Python metadata inspection test
    add_test(NAME il2cpp_bridge_metadata COMMAND ${Python3_EXECUTABLE} "${CMAKE_SOURCE_DIR}/tests/test_il2cpp_bridge.py" --project "${CMAKE_SOURCE_DIR}"
        --assembly "${CMAKE_CURRENT_BINARY_DIR}/bridge/UnityToolsBridge-il2cpp.dll")
    # IL2CPP 桥构建了就同时对 be.788 BepInEx.Core 跑去马赛克配置测试
    set(_ut_il2cpp_core_args "")
    if(TARGET unityToolsBridgeIl2cpp)
        set(_ut_il2cpp_core_args --il2cpp-assembly "${CMAKE_CURRENT_BINARY_DIR}/bridge/UnityToolsBridge-il2cpp.dll" --il2cpp-core "${IL2CPP_CORE}" --dotnet "${DOTNET_EXE}")
    endif()
    # agt-guard-allow-raw-test: headless Python/csc console test
    add_test(NAME bridge_core COMMAND ${Python3_EXECUTABLE} "${CMAKE_SOURCE_DIR}/tests/run_bridge_core.py"
        --project "${CMAKE_SOURCE_DIR}" --assembly "${CMAKE_CURRENT_BINARY_DIR}/bridge/UnityToolsBridge.dll" --csc "${CSC_EXE}" ${_ut_il2cpp_core_args})
    if(EXISTS "${MONO_TEST_GAME}/MonoBleedingEdge/EmbedRuntime/mono-2.0-bdwgc.dll")
        # agt-guard-allow-raw-test: headless Python/Mono console runtime test
        add_test(NAME bridge_mono_runtime COMMAND ${Python3_EXECUTABLE} "${CMAKE_SOURCE_DIR}/tests/run_bridge_core.py"
            --project "${CMAKE_SOURCE_DIR}" --assembly "${CMAKE_CURRENT_BINARY_DIR}/bridge/UnityToolsBridge.dll" --csc "${CSC_EXE}" --game "${MONO_TEST_GAME}")
    endif()
endif()

# 更新 helper 必须与每个测试可执行文件同目录（UpdateChecker 从 applicationDirPath 定位）
foreach(_ut_target unityToolsUpdateTests unityToolsUiTests unityToolsLiveConsoleTests unityToolsTranslationToggleTests)
    if(NOT TARGET ${_ut_target})
        continue()
    endif()
    add_custom_command(TARGET ${_ut_target} POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
                ${CMAKE_CURRENT_SOURCE_DIR}/src/resources/UpdateHelper.ps1
                $<TARGET_FILE_DIR:${_ut_target}>/UpdateHelper.ps1)
endforeach()
