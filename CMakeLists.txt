cmake_minimum_required(VERSION 3.16)
project(anonGameTools LANGUAGES CXX)

# Qt 位置只从命令行 -DQt6_DIR=... 传入（构建命令见 AGENTS.md），这里不写死任何本机路径。
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)  # 给 clangd 等工具用的 compile_commands.json
set(CMAKE_AUTOMOC ON)
set(CMAKE_AUTORCC ON)
set(CMAKE_AUTOUIC ON)

find_package(Qt6 REQUIRED COMPONENTS Widgets Network Core Concurrent)

# 除 main.cpp 外的全部源码编成一个静态库，程序和每个测试可执行文件都链接它；新增 src/*.cpp 只登记在这里
add_library(unityTools_core STATIC
    src/MainWindow.h src/MainWindow.cpp src/MainWindowGlossary.cpp src/MainWindowSettings.cpp
    src/TranslationServer.cpp src/TranslationServer.h src/ConfigManager.cpp src/ConfigManager.h
    src/LocalModelServer.h src/LocalModelServer.cpp
    src/GameSessionCoordinator.h src/GameSessionCoordinator.cpp
    src/ThemeOverlays.h src/GlossaryHighlighter.h src/ClassicPresetDialog.h
    src/LoadingOverlay.h src/LogManager.h src/httplib.h src/json.hpp
    src/Deployment.h src/Deployment.cpp
    src/GameLauncherWidget.h src/GameLauncherWidget.cpp src/SwitchCheckBox.h src/SegmentedTabBar.h src/CardGroup.h
    src/GlossaryStore.h src/GlossaryStore.cpp
    src/CheatCenterWindow.h src/CheatCenterWindow.cpp
    src/AgentPage.h src/AgentPage.cpp
    src/ChatView.h src/ChatView.cpp
    src/CheatBridgeClient.h src/CheatBridgeClient.cpp
    src/UnityAgentController.h src/UnityAgentController.cpp
    src/GameHostInspector.h src/GameHostInspector.cpp
    src/GameWindowCapture.h src/GameWindowCapture.cpp
    src/AppVersion.h
    src/LlmApi.h src/LlmApi.cpp
    src/AgentContext.h src/AgentContext.cpp
    src/Theme.h src/Theme.cpp
    src/UpdateChecker.h src/UpdateChecker.cpp
    src/UpdateApplyHelper.h src/UpdateApplyHelper.cpp
)

# src/ 同时提供本项目头文件与内置的 httplib.h / json.hpp
target_include_directories(unityTools_core PUBLIC ${CMAKE_SOURCE_DIR}/src)
# version/shell32/user32/gdi32/advapi32/ws2_32/iphlpapi：Win32 文件版本、Shell、窗口、截屏、注册表与网络 API
target_link_libraries(unityTools_core PUBLIC Qt6::Core Qt6::Widgets Qt6::Network Qt6::Concurrent version shell32 user32 gdi32 advapi32 ws2_32 iphlpapi)

add_executable(anonGameTools src/main.cpp src/theme.qrc logo.rc src/unityTools.ico)
target_link_libraries(anonGameTools PRIVATE unityTools_core)

if(WIN32)
    # cpp-httplib 要求 Windows 10 API 级别；程序为 GUI 子系统，启动不带控制台窗口
    target_compile_definitions(unityTools_core PUBLIC _WIN32_WINNT=0x0A00)
    set_target_properties(anonGameTools PROPERTIES WIN32_EXECUTABLE ON)
endif()
configure_file(${CMAKE_CURRENT_SOURCE_DIR}/src/UpdateHelper.ps1 ${CMAKE_CURRENT_BINARY_DIR}/UpdateHelper.ps1 COPYONLY)

# ==========================================
# Unit Tests (QtTest)
# ==========================================
if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/tests")  # tests/ 不进公开仓库：缺失时跳过测试目标
enable_testing()
find_package(Qt6 REQUIRED COMPONENTS Test)
add_executable(unityToolsTests tests/test_deployment.cpp)
target_link_libraries(unityToolsTests PRIVATE unityTools_core Qt6::Test)
add_test(NAME deployment COMMAND unityToolsTests)

add_executable(unityToolsApiUrlTests tests/test_api_url.cpp)
target_link_libraries(unityToolsApiUrlTests PRIVATE unityTools_core Qt6::Test)
add_test(NAME api_url COMMAND unityToolsApiUrlTests)

add_executable(unityToolsLlmApiTests tests/test_llm_api.cpp)
target_link_libraries(unityToolsLlmApiTests PRIVATE unityTools_core Qt6::Test)
add_test(NAME llm_api COMMAND unityToolsLlmApiTests)

add_executable(unityToolsUpdateTests tests/test_update_checker.cpp)
target_link_libraries(unityToolsUpdateTests PRIVATE unityTools_core Qt6::Test)
add_test(NAME update_checker COMMAND unityToolsUpdateTests)

# 真并发测试（独立小型测试环境：进程内 mock LLM + TranslationServer）
add_executable(unityToolsServerTests tests/test_server_concurrency.cpp)
target_link_libraries(unityToolsServerTests PRIVATE unityTools_core Qt6::Test)
add_test(NAME server_concurrency COMMAND unityToolsServerTests)

add_executable(unityToolsLocalModelTests tests/test_local_model_server.cpp)
target_link_libraries(unityToolsLocalModelTests PRIVATE unityTools_core Qt6::Test)
add_test(NAME local_model_server COMMAND unityToolsLocalModelTests)
endif()

# ==========================================
# UnityToolsBridge (C# BepInEx plugin, csc single-file build)
# ==========================================
set(GAME_MANAGED "" CACHE PATH "Unity 游戏 Managed 目录（UnityEngine.CoreModule.dll 所在）")
find_program(CSC_EXE csc.exe
    PATHS "C:/Program Files/Microsoft Visual Studio/18/Community/MSBuild/Current/Bin/Roslyn"
          "C:/Program Files/Microsoft Visual Studio/2022/Community/MSBuild/Current/Bin/Roslyn")
if(CSC_EXE AND EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/bridge/refs/BepInEx.dll")
    add_custom_target(bridge ALL
        COMMAND ${CMAKE_COMMAND} -E make_directory ${CMAKE_CURRENT_BINARY_DIR}/bridge
        COMMAND ${CSC_EXE} -nologo -target:library -out:${CMAKE_CURRENT_BINARY_DIR}/bridge/UnityToolsBridge.dll
                -r:${CMAKE_CURRENT_SOURCE_DIR}/bridge/refs/BepInEx.dll
                -r:${CMAKE_CURRENT_SOURCE_DIR}/bridge/refs/0Harmony.dll
                -r:${CMAKE_CURRENT_SOURCE_DIR}/bridge/refs/Mono.Cecil.dll
                -r:${GAME_MANAGED}/UnityEngine.dll
                $<$<NOT:$<STREQUAL:"${GAME_MANAGED}","">>:-r:${GAME_MANAGED}/UnityEngine.CoreModule.dll>
                ${CMAKE_CURRENT_SOURCE_DIR}/bridge/UnityToolsBridge.cs
                ${CMAKE_CURRENT_SOURCE_DIR}/bridge/BridgeProtocol.cs
                ${CMAKE_CURRENT_SOURCE_DIR}/bridge/ObjectAccess.cs
                ${CMAKE_CURRENT_SOURCE_DIR}/bridge/NumericValue.cs
                ${CMAKE_CURRENT_SOURCE_DIR}/bridge/TranslationState.cs
                ${CMAKE_CURRENT_SOURCE_DIR}/bridge/TranslationSuppressor.cs
                ${CMAKE_CURRENT_SOURCE_DIR}/bridge/GameEntries.cs
                ${CMAKE_CURRENT_SOURCE_DIR}/bridge/MosaicNames.cs
                ${CMAKE_CURRENT_SOURCE_DIR}/bridge/MosaicTools.cs
                ${CMAKE_CURRENT_SOURCE_DIR}/bridge/StatFinder.cs
                ${CMAKE_CURRENT_SOURCE_DIR}/bridge/ValueFreeze.cs
                ${CMAKE_CURRENT_SOURCE_DIR}/bridge/WorldCheats.cs
                ${CMAKE_CURRENT_SOURCE_DIR}/bridge/ProgressionInspector.cs
                ${CMAKE_CURRENT_SOURCE_DIR}/bridge/CodeInspector.cs
                ${CMAKE_CURRENT_SOURCE_DIR}/bridge/DemosaicBridge.cs
                ${CMAKE_CURRENT_SOURCE_DIR}/bridge/GameSpeed.cs
                ${CMAKE_CURRENT_SOURCE_DIR}/bridge/MethodHooks.cs
                ${CMAKE_CURRENT_SOURCE_DIR}/bridge/FocusGuard.cs
                ${CMAKE_CURRENT_SOURCE_DIR}/bridge/FontFallback.cs
                ${CMAKE_CURRENT_SOURCE_DIR}/bridge/vendor/SimpleJson.cs
        DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/bridge/UnityToolsBridge.cs ${CMAKE_CURRENT_SOURCE_DIR}/bridge/BridgeProtocol.cs ${CMAKE_CURRENT_SOURCE_DIR}/bridge/ObjectAccess.cs ${CMAKE_CURRENT_SOURCE_DIR}/bridge/NumericValue.cs ${CMAKE_CURRENT_SOURCE_DIR}/bridge/TranslationState.cs ${CMAKE_CURRENT_SOURCE_DIR}/bridge/TranslationSuppressor.cs ${CMAKE_CURRENT_SOURCE_DIR}/bridge/GameEntries.cs ${CMAKE_CURRENT_SOURCE_DIR}/bridge/MosaicNames.cs ${CMAKE_CURRENT_SOURCE_DIR}/bridge/MosaicTools.cs ${CMAKE_CURRENT_SOURCE_DIR}/bridge/StatFinder.cs ${CMAKE_CURRENT_SOURCE_DIR}/bridge/ValueFreeze.cs ${CMAKE_CURRENT_SOURCE_DIR}/bridge/WorldCheats.cs ${CMAKE_CURRENT_SOURCE_DIR}/bridge/ProgressionInspector.cs ${CMAKE_CURRENT_SOURCE_DIR}/bridge/CodeInspector.cs ${CMAKE_CURRENT_SOURCE_DIR}/bridge/DemosaicBridge.cs ${CMAKE_CURRENT_SOURCE_DIR}/bridge/GameSpeed.cs ${CMAKE_CURRENT_SOURCE_DIR}/bridge/MethodHooks.cs ${CMAKE_CURRENT_SOURCE_DIR}/bridge/FocusGuard.cs ${CMAKE_CURRENT_SOURCE_DIR}/bridge/FontFallback.cs ${CMAKE_CURRENT_SOURCE_DIR}/bridge/vendor/SimpleJson.cs
        SOURCES ${CMAKE_CURRENT_SOURCE_DIR}/bridge/UnityToolsBridge.cs ${CMAKE_CURRENT_SOURCE_DIR}/bridge/BridgeProtocol.cs ${CMAKE_CURRENT_SOURCE_DIR}/bridge/ObjectAccess.cs ${CMAKE_CURRENT_SOURCE_DIR}/bridge/GameEntries.cs ${CMAKE_CURRENT_SOURCE_DIR}/bridge/MosaicNames.cs ${CMAKE_CURRENT_SOURCE_DIR}/bridge/MosaicTools.cs ${CMAKE_CURRENT_SOURCE_DIR}/bridge/StatFinder.cs ${CMAKE_CURRENT_SOURCE_DIR}/bridge/ValueFreeze.cs ${CMAKE_CURRENT_SOURCE_DIR}/bridge/WorldCheats.cs ${CMAKE_CURRENT_SOURCE_DIR}/bridge/ProgressionInspector.cs ${CMAKE_CURRENT_SOURCE_DIR}/bridge/CodeInspector.cs ${CMAKE_CURRENT_SOURCE_DIR}/bridge/DemosaicBridge.cs ${CMAKE_CURRENT_SOURCE_DIR}/bridge/GameSpeed.cs ${CMAKE_CURRENT_SOURCE_DIR}/bridge/MethodHooks.cs ${CMAKE_CURRENT_SOURCE_DIR}/bridge/FocusGuard.cs ${CMAKE_CURRENT_SOURCE_DIR}/bridge/FontFallback.cs ${CMAKE_CURRENT_SOURCE_DIR}/bridge/vendor/SimpleJson.cs
        COMMENT "Building UnityToolsBridge.dll")
    add_dependencies(anonGameTools bridge)
else()
    message(WARNING "csc.exe 或 bridge/refs/BepInEx.dll 缺失，UnityToolsBridge 将不构建（作弊面板将显示桥接未加载）")
endif()

# ==========================================
# UnityToolsTranslate (XUAT 外部端点插件：真并发，双目标编译)
# ==========================================
set(IL2CPP_INTEROP "" CACHE PATH "IL2CPP 游戏 BepInEx/interop 目录（UnityEngine.CoreModule.dll interop 版）")
if(CSC_EXE AND EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/bridge/refs/XUnity.AutoTranslator.Plugin.Core.dll")
    add_custom_target(unityToolsTranslateMono ALL
        COMMAND ${CSC_EXE} -nologo -target:library -out:${CMAKE_CURRENT_BINARY_DIR}/bridge/UnityToolsTranslate.dll
                -r:${CMAKE_CURRENT_SOURCE_DIR}/bridge/refs/XUnity.AutoTranslator.Plugin.Core.dll
                -r:${GAME_MANAGED}/UnityEngine.dll
                $<$<NOT:$<STREQUAL:"${GAME_MANAGED}","">>:-r:${GAME_MANAGED}/UnityEngine.CoreModule.dll>
                ${CMAKE_CURRENT_SOURCE_DIR}/bridge/UnityToolsTranslate.cs
        DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/bridge/UnityToolsTranslate.cs
        SOURCES ${CMAKE_CURRENT_SOURCE_DIR}/bridge/UnityToolsTranslate.cs
        COMMENT "Building UnityToolsTranslate.dll (Mono)")
    add_dependencies(anonGameTools unityToolsTranslateMono)
else()
    message(WARNING "csc.exe 或 bridge/refs/XUnity.AutoTranslator.Plugin.Core.dll 缺失，UnityToolsTranslate (Mono) 将不构建")
endif()

find_program(DOTNET_EXE dotnet PATHS "C:/Program Files/dotnet")
get_filename_component(IL2CPP_BEPINEX "${IL2CPP_INTEROP}" DIRECTORY)
set(IL2CPP_CORE "${IL2CPP_BEPINEX}/core" CACHE PATH "BepInEx 6 IL2CPP core directory")
if(DOTNET_EXE AND EXISTS "${IL2CPP_CORE}/BepInEx.Unity.IL2CPP.dll" AND EXISTS "${IL2CPP_INTEROP}/UnityEngine.CoreModule.dll")
    add_custom_target(unityToolsBridgeIl2cpp ALL
        COMMAND ${DOTNET_EXE} build ${CMAKE_CURRENT_SOURCE_DIR}/bridge/UnityToolsBridge.IL2CPP.csproj -c Release -o ${CMAKE_CURRENT_BINARY_DIR}/bridge -p:BaseIntermediateOutputPath=${CMAKE_CURRENT_BINARY_DIR}/bridge/obj/ -p:IL2CPP_INTEROP=${IL2CPP_INTEROP} -p:IL2CPP_CORE=${IL2CPP_CORE}
        DEPENDS bridge/UnityToolsBridgeIl2Cpp.cs bridge/Il2CppObjectAccess.cs bridge/NumericValue.cs bridge/GameEntries.cs bridge/TranslationState.cs bridge/TranslationSuppressor.cs bridge/BridgeProtocol.cs bridge/HttpListenerHost.cs bridge/MosaicNames.cs bridge/MosaicTools.cs bridge/StatFinder.cs bridge/ValueFreeze.cs bridge/WorldCheats.cs bridge/ProgressionInspector.cs bridge/DemosaicBridge.cs bridge/GameSpeed.cs bridge/MethodHooks.cs bridge/FocusGuard.cs bridge/FontFallback.cs bridge/vendor/SimpleJson.cs
        COMMENT "Building UnityToolsBridge-il2cpp.dll (BepInEx 6)")
    add_dependencies(anonGameTools unityToolsBridgeIl2cpp)
endif()
if(DOTNET_EXE AND EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/bridge/refs/il2cpp/XUnity.AutoTranslator.Plugin.Core.dll" AND EXISTS "${IL2CPP_INTEROP}/UnityEngine.CoreModule.dll")
    add_custom_target(unityToolsTranslateIl2cpp ALL
        COMMAND ${DOTNET_EXE} build ${CMAKE_CURRENT_SOURCE_DIR}/bridge/UnityToolsTranslate.IL2CPP.csproj -c Release -o ${CMAKE_CURRENT_BINARY_DIR}/bridge -p:BaseIntermediateOutputPath=${CMAKE_CURRENT_BINARY_DIR}/bridge/translate-obj/ -p:MSBuildProjectExtensionsPath=${CMAKE_CURRENT_BINARY_DIR}/bridge/translate-obj/ -p:IL2CPP_INTEROP=${IL2CPP_INTEROP}
        DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/bridge/UnityToolsTranslate.cs
        COMMENT "Building UnityToolsTranslate-il2cpp.dll (net6)")
    add_dependencies(anonGameTools unityToolsTranslateIl2cpp)
else()
    message(WARNING "dotnet/IL2CPP refs 缺失（需 -DIL2CPP_INTEROP=<游戏>/BepInEx/interop），IL2CPP 端点变体不构建（IL2CPP 游戏回退 CustomTranslate 串行）")
endif()

if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/tests")  # tests/ 不进公开仓库：缺失时跳过测试目标
# UI tests also need the theme resources that the app executable embeds.
add_executable(unityToolsUiTests tests/test_ui_startup.cpp src/theme.qrc)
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

add_executable(unityToolsCheatCenterTests tests/test_cheat_center.cpp src/theme.qrc) # 主题箭头图：像素测试要画出下拉箭头
target_link_libraries(unityToolsCheatCenterTests PRIVATE unityTools_core Qt6::Test)
add_test(NAME cheat_center COMMAND unityToolsCheatCenterTests)
add_executable(unityToolsCheatOperationTests tests/test_cheat_operations.cpp)
target_link_libraries(unityToolsCheatOperationTests PRIVATE unityTools_core Qt6::Test)
add_test(NAME cheat_operations COMMAND unityToolsCheatOperationTests)
add_executable(unityToolsCheatClientTests tests/test_cheat_client.cpp)
target_link_libraries(unityToolsCheatClientTests PRIVATE unityTools_core Qt6::Test)
add_test(NAME cheat_client COMMAND unityToolsCheatClientTests)
add_executable(unityToolsAgentTests tests/test_agent_controller.cpp)
target_link_libraries(unityToolsAgentTests PRIVATE unityTools_core Qt6::Test)
add_test(NAME agent_controller COMMAND unityToolsAgentTests)
add_executable(unityToolsAgentContextTests tests/test_agent_context.cpp)
target_link_libraries(unityToolsAgentContextTests PRIVATE unityTools_core Qt6::Test)
add_test(NAME agent_context COMMAND unityToolsAgentContextTests)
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
endif()

# 更新 helper 必须与每个可执行文件同目录（UpdateChecker 从 applicationDirPath 定位）
foreach(_ut_target anonGameTools unityToolsUpdateTests unityToolsUiTests unityToolsLiveConsoleTests unityToolsTranslationToggleTests)
    if(NOT TARGET ${_ut_target})
        continue()
    endif()
    add_custom_command(TARGET ${_ut_target} POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
                ${CMAKE_CURRENT_SOURCE_DIR}/src/UpdateHelper.ps1
                $<TARGET_FILE_DIR:${_ut_target}>/UpdateHelper.ps1)
endforeach()
