cmake_minimum_required(VERSION 3.16)
project(anonGameTools LANGUAGES C CXX)

# Qt 位置只从命令行 -DQt6_DIR=... 传入（构建命令见 AGENTS.md），这里不写死任何本机路径。
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)  # 给 clangd 等工具用的 compile_commands.json
set(CMAKE_AUTOMOC ON)
set(CMAKE_AUTORCC ON)
set(CMAKE_AUTOUIC ON)

find_package(Qt6 REQUIRED COMPONENTS Widgets Network Core Concurrent)

# 第三方静态库：Zydis (MIT)、AsmJit (Zlib)、AsmTK (Zlib)，仅用于原生内存调试与代码补丁
add_library(zydis_amalgamated STATIC
    third_party/zydis/Zydis.c
    third_party/zydis/Zydis.h
)
set_target_properties(zydis_amalgamated PROPERTIES AUTOMOC OFF AUTORCC OFF AUTOUIC OFF)
target_include_directories(zydis_amalgamated PUBLIC ${CMAKE_SOURCE_DIR}/third_party/zydis)
target_compile_definitions(zydis_amalgamated PUBLIC ZYDIS_STATIC_BUILD ZYCORE_STATIC_BUILD)
if(MSVC)
    target_compile_options(zydis_amalgamated PRIVATE /W0)
endif()

add_library(asmjit_static STATIC
    third_party/asmjit/asmjit/core/archtraits.cpp
    third_party/asmjit/asmjit/core/assembler.cpp
    third_party/asmjit/asmjit/core/builder.cpp
    third_party/asmjit/asmjit/core/codeholder.cpp
    third_party/asmjit/asmjit/core/codewriter.cpp
    third_party/asmjit/asmjit/core/compiler.cpp
    third_party/asmjit/asmjit/core/constpool.cpp
    third_party/asmjit/asmjit/core/cpuinfo.cpp
    third_party/asmjit/asmjit/core/emithelper.cpp
    third_party/asmjit/asmjit/core/emitter.cpp
    third_party/asmjit/asmjit/core/emitterutils.cpp
    third_party/asmjit/asmjit/core/environment.cpp
    third_party/asmjit/asmjit/core/errorhandler.cpp
    third_party/asmjit/asmjit/core/formatter.cpp
    third_party/asmjit/asmjit/core/func.cpp
    third_party/asmjit/asmjit/core/funcargscontext.cpp
    third_party/asmjit/asmjit/core/globals.cpp
    third_party/asmjit/asmjit/core/inst.cpp
    third_party/asmjit/asmjit/core/instdb.cpp
    third_party/asmjit/asmjit/core/jitallocator.cpp
    third_party/asmjit/asmjit/core/jitruntime.cpp
    third_party/asmjit/asmjit/core/logger.cpp
    third_party/asmjit/asmjit/core/operand.cpp
    third_party/asmjit/asmjit/core/osutils.cpp
    third_party/asmjit/asmjit/core/ralocal.cpp
    third_party/asmjit/asmjit/core/rapass.cpp
    third_party/asmjit/asmjit/core/rastack.cpp
    third_party/asmjit/asmjit/core/string.cpp
    third_party/asmjit/asmjit/core/target.cpp
    third_party/asmjit/asmjit/core/type.cpp
    third_party/asmjit/asmjit/core/virtmem.cpp
    third_party/asmjit/asmjit/support/arena.cpp
    third_party/asmjit/asmjit/support/arenabitset.cpp
    third_party/asmjit/asmjit/support/arenahash.cpp
    third_party/asmjit/asmjit/support/arenalist.cpp
    third_party/asmjit/asmjit/support/arenatree.cpp
    third_party/asmjit/asmjit/support/arenavector.cpp
    third_party/asmjit/asmjit/support/support.cpp
    third_party/asmjit/asmjit/x86/x86assembler.cpp
    third_party/asmjit/asmjit/x86/x86builder.cpp
    third_party/asmjit/asmjit/x86/x86compiler.cpp
    third_party/asmjit/asmjit/x86/x86emithelper.cpp
    third_party/asmjit/asmjit/x86/x86formatter.cpp
    third_party/asmjit/asmjit/x86/x86func.cpp
    third_party/asmjit/asmjit/x86/x86instapi.cpp
    third_party/asmjit/asmjit/x86/x86instdb.cpp
    third_party/asmjit/asmjit/x86/x86operand.cpp
    third_party/asmjit/asmjit/x86/x86rapass.cpp
)
set_target_properties(asmjit_static PROPERTIES AUTOMOC OFF AUTORCC OFF AUTOUIC OFF)
target_include_directories(asmjit_static PUBLIC ${CMAKE_SOURCE_DIR}/third_party/asmjit)
target_compile_definitions(asmjit_static PUBLIC ASMJIT_STATIC ASMJIT_NO_AARCH64 ASMJIT_NO_UJIT)
if(MSVC)
    target_compile_options(asmjit_static PRIVATE /W0 /MP)
endif()

add_library(asmtk_static STATIC
    third_party/asmtk/asmtk/asmparser.cpp
    third_party/asmtk/asmtk/asmtokenizer.cpp
)
set_target_properties(asmtk_static PROPERTIES AUTOMOC OFF AUTORCC OFF AUTOUIC OFF)
target_include_directories(asmtk_static PUBLIC ${CMAKE_SOURCE_DIR}/third_party/asmtk)
target_compile_definitions(asmtk_static PUBLIC ASMTK_STATIC)
target_link_libraries(asmtk_static PUBLIC asmjit_static)
if(MSVC)
    target_compile_options(asmtk_static PRIVATE /W0 /MP)
endif()

# 将 src/web_bridge/bridge_runtime.js 作为唯一源码嵌入 C++ 字节数组头文件，避免 MSVC C2026 16KB 字面量上限
set(WEB_BRIDGE_RUNTIME_JS "${CMAKE_CURRENT_SOURCE_DIR}/src/web_bridge/bridge_runtime.js")
set(WEB_BRIDGE_RUNTIME_HEADER "${CMAKE_CURRENT_BINARY_DIR}/generated/bridge_runtime_js.h")
add_custom_command(
    OUTPUT "${WEB_BRIDGE_RUNTIME_HEADER}"
    COMMAND ${CMAKE_COMMAND}
        "-DINPUT=${WEB_BRIDGE_RUNTIME_JS}"
        "-DOUTPUT=${WEB_BRIDGE_RUNTIME_HEADER}"
        "-DSYMBOL=kBridgeRuntimeJs"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/embed_file.cmake"
    DEPENDS "${WEB_BRIDGE_RUNTIME_JS}" "${CMAKE_CURRENT_SOURCE_DIR}/cmake/embed_file.cmake"
    COMMENT "Embedding src/web_bridge/bridge_runtime.js"
)

# 将 src/renpy_bridge/_anongametools_bridge.rpy 作为唯一源码嵌入 C++ 字节数组头文件
set(RENPY_BRIDGE_RPY "${CMAKE_CURRENT_SOURCE_DIR}/src/renpy_bridge/_anongametools_bridge.rpy")
set(RENPY_BRIDGE_RPY_HEADER "${CMAKE_CURRENT_BINARY_DIR}/generated/renpy_bridge_rpy.h")
add_custom_command(
    OUTPUT "${RENPY_BRIDGE_RPY_HEADER}"
    COMMAND ${CMAKE_COMMAND}
        "-DINPUT=${RENPY_BRIDGE_RPY}"
        "-DOUTPUT=${RENPY_BRIDGE_RPY_HEADER}"
        "-DSYMBOL=kRenPyBridgeRpy"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/embed_file.cmake"
    DEPENDS "${RENPY_BRIDGE_RPY}" "${CMAKE_CURRENT_SOURCE_DIR}/cmake/embed_file.cmake"
    COMMENT "Embedding src/renpy_bridge/_anongametools_bridge.rpy"
)

# 除 main.cpp 外的全部源码编成一个静态库，程序和每个测试可执行文件都链接它；新增 src/*.cpp 只登记在这里
add_library(unityTools_core STATIC
    "${WEB_BRIDGE_RUNTIME_HEADER}"
    "${RENPY_BRIDGE_RPY_HEADER}"
    src/MainWindow.h src/MainWindow.cpp src/MainWindowGlossary.cpp src/MainWindowSettings.cpp
    src/TranslationServer.cpp src/TranslationServer.h src/ConfigManager.cpp src/ConfigManager.h
    src/MToolTranslationStore.h src/MToolTranslationStore.cpp
    src/LocalModelServer.h src/LocalModelServer.cpp
    src/GameSessionCoordinator.h src/GameSessionCoordinator.cpp
    src/ThemeOverlays.h src/GlossaryHighlighter.h src/ClassicPresetDialog.h
    src/LoadingOverlay.h src/LogManager.h src/httplib.h src/json.hpp
    src/Deployment.h src/Deployment.cpp
    src/EngineDetector.h src/EngineDetector.cpp
    src/WebCdpBridge.h src/WebCdpBridge.cpp
    src/RenPyBridge.h src/RenPyBridge.cpp
    src/GameLauncherWidget.h src/GameLauncherWidget.cpp src/SwitchCheckBox.h src/SegmentedTabBar.h src/CardGroup.h
    src/GlossaryStore.h src/GlossaryStore.cpp
    src/CheatCenterWindow.h src/CheatCenterWindow.cpp
    src/AgentPage.h src/AgentPage.cpp
    src/ChatView.h src/ChatView.cpp
    src/CheatBridgeClient.h src/CheatBridgeClient.cpp
    src/UnityAgentController.h src/UnityAgentController.cpp
    src/MemoryCheatEngine.h src/MemoryCheatEngine.cpp
    src/MemoryCodePatcher.h src/MemoryCodePatcher.cpp
    src/NativeSpeedhack.h src/NativeSpeedhack.cpp
    src/GameDataIndex.h src/GameDataIndex.cpp
    src/parsers/RubyMarshal.h src/parsers/RubyMarshal.cpp
    src/parsers/RgssArchive.h src/parsers/RgssArchive.cpp
    src/parsers/WolfDatParser.h src/parsers/WolfDatParser.cpp
    src/GameHostInspector.h src/GameHostInspector.cpp
    src/GameWindowCapture.h src/GameWindowCapture.cpp
    src/AppVersion.h
    src/LlmApi.h src/LlmApi.cpp
    src/AgentContext.h src/AgentContext.cpp
    src/Theme.h src/Theme.cpp
    src/UpdateChecker.h src/UpdateChecker.cpp
    src/UpdateApplyHelper.h src/UpdateApplyHelper.cpp
)

# src/ 同时提供本项目头文件与内置的 httplib.h / json.hpp；generated/ 提供内嵌脚本头文件
target_include_directories(unityTools_core PUBLIC ${CMAKE_SOURCE_DIR}/src ${CMAKE_CURRENT_BINARY_DIR}/generated)
# version/shell32/user32/gdi32/advapi32/ws2_32/iphlpapi：Win32 文件版本、Shell、窗口、截屏、注册表与网络 API
target_link_libraries(unityTools_core PUBLIC Qt6::Core Qt6::Widgets Qt6::Network Qt6::Concurrent zydis_amalgamated asmjit_static asmtk_static version shell32 user32 gdi32 advapi32 ws2_32 iphlpapi)

add_executable(anonGameTools src/main.cpp src/theme.qrc logo.rc src/unityTools.ico)
target_link_libraries(anonGameTools PRIVATE unityTools_core)

if(WIN32)
    # cpp-httplib 要求 Windows 10 API 级别；程序为 GUI 子系统，启动不带控制台窗口
    target_compile_definitions(unityTools_core PUBLIC _WIN32_WINNT=0x0A00)
    set_target_properties(anonGameTools PROPERTIES WIN32_EXECUTABLE ON)

    # 全静音隐藏桌面测试执行器（独立 C++20 Win32 CLI，零 Qt/第三方依赖；tools/ 不进公开仓库）
    if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/tools/muted_runner.cpp")
        add_executable(muted_runner tools/muted_runner.cpp)
        set_target_properties(muted_runner PROPERTIES AUTOMOC OFF AUTORCC OFF AUTOUIC OFF)
        target_compile_features(muted_runner PRIVATE cxx_std_20)
        target_compile_definitions(muted_runner PRIVATE UNICODE _UNICODE _WIN32_WINNT=0x0A00 WIN32_LEAN_AND_MEAN NOMINMAX)
        target_link_libraries(muted_runner PRIVATE ole32 user32 kernel32 advapi32 psapi)
    endif()

    # 按需原生 Speedhack DLL（x64 + WOW64 x86，纯 Win32 + BSD-2-Clause MinHook，零 UI / 零图形钩子）
    if(MSVC)
        get_filename_component(_ut_msvc_bin_arch "${CMAKE_CXX_COMPILER}" DIRECTORY)
        get_filename_component(_ut_msvc_bin_host "${_ut_msvc_bin_arch}" DIRECTORY)
        get_filename_component(_ut_msvc_bin "${_ut_msvc_bin_host}" DIRECTORY)
        get_filename_component(_ut_msvc_ver_dir "${_ut_msvc_bin}" DIRECTORY)
        get_filename_component(_ut_msvc_root "${_ut_msvc_ver_dir}" DIRECTORY)
        get_filename_component(_ut_vc_tools "${_ut_msvc_root}" DIRECTORY)
        get_filename_component(_ut_vc_dir "${_ut_vc_tools}" DIRECTORY)
        find_file(MSVC_VCVARS_X86
            NAMES vcvarsamd64_x86.bat
            PATHS "${_ut_vc_dir}/Auxiliary/Build"
                  "C:/Program Files/Microsoft Visual Studio/18/Community/VC/Auxiliary/Build"
                  "C:/Program Files/Microsoft Visual Studio/2022/Community/VC/Auxiliary/Build"
                  "C:/Program Files/Microsoft Visual Studio/2022/Enterprise/VC/Auxiliary/Build"
                  "C:/Program Files/Microsoft Visual Studio/2022/Professional/VC/Auxiliary/Build"
            NO_DEFAULT_PATH)
    endif()

    set(_ut_speedhack_out_dir "${CMAKE_CURRENT_BINARY_DIR}$<$<BOOL:${CMAKE_CONFIGURATION_TYPES}>:/$<CONFIG>>/speedhack")

    add_library(speedhack_x64 SHARED
        src/speedhack/speedhack_dll.cpp
        src/speedhack/speedhack_shared.h
        third_party/minhook/src/buffer.c
        third_party/minhook/src/hook.c
        third_party/minhook/src/trampoline.c
        third_party/minhook/src/hde/hde64.c
    )
    set_target_properties(speedhack_x64 PROPERTIES
        AUTOMOC OFF AUTORCC OFF AUTOUIC OFF
        OUTPUT_NAME "speedhack_x64"
        MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>"
    )
    target_include_directories(speedhack_x64 PRIVATE
        "${CMAKE_CURRENT_SOURCE_DIR}/third_party/minhook/include"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/speedhack"
    )
    target_compile_definitions(speedhack_x64 PRIVATE UNICODE _UNICODE _WIN32_WINNT=0x0A00 WIN32_LEAN_AND_MEAN NOMINMAX)
    target_link_libraries(speedhack_x64 PRIVATE kernel32)
    add_custom_command(TARGET speedhack_x64 POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E make_directory "${_ut_speedhack_out_dir}"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
                "$<TARGET_FILE:speedhack_x64>"
                "${_ut_speedhack_out_dir}/speedhack_x64.dll"
        COMMENT "Staging speedhack_x64.dll"
    )
    add_dependencies(anonGameTools speedhack_x64)

    if(MSVC AND MSVC_VCVARS_X86)
        set(_ut_sh_x86_obj "${CMAKE_CURRENT_BINARY_DIR}/speedhack_x86_obj/$<CONFIG>")
        set(_ut_sh_x86_dll "${_ut_speedhack_out_dir}/speedhack_x86.dll")
        set(_ut_sh_x86_rsp "${CMAKE_CURRENT_BINARY_DIR}/speedhack_x86_$<CONFIG>.rsp")
        file(GENERATE OUTPUT "${_ut_sh_x86_rsp}" CONTENT
"/O2 /MT /LD /DUNICODE /D_UNICODE /D_WIN32_WINNT=0x0A00 /DWIN32_LEAN_AND_MEAN /DNOMINMAX\n\"/I${CMAKE_CURRENT_SOURCE_DIR}/third_party/minhook/include\"\n\"/I${CMAKE_CURRENT_SOURCE_DIR}/src/speedhack\"\n\"/Fo${_ut_sh_x86_obj}/\"\n\"/Fe${_ut_sh_x86_dll}\"\n\"${CMAKE_CURRENT_SOURCE_DIR}/src/speedhack/speedhack_dll.cpp\"\n\"${CMAKE_CURRENT_SOURCE_DIR}/third_party/minhook/src/buffer.c\"\n\"${CMAKE_CURRENT_SOURCE_DIR}/third_party/minhook/src/hook.c\"\n\"${CMAKE_CURRENT_SOURCE_DIR}/third_party/minhook/src/trampoline.c\"\n\"${CMAKE_CURRENT_SOURCE_DIR}/third_party/minhook/src/hde/hde32.c\"\n/link /DLL kernel32.lib\n")
        add_custom_target(speedhack_x86 ALL
            COMMAND ${CMAKE_COMMAND} -E make_directory "${_ut_speedhack_out_dir}" "${_ut_sh_x86_obj}"
            COMMAND cmd.exe /c call "${CMAKE_CURRENT_SOURCE_DIR}/cmake/build_x86_msvc.cmd" "${MSVC_VCVARS_X86}" "${_ut_sh_x86_rsp}"
            DEPENDS
                "${CMAKE_CURRENT_SOURCE_DIR}/src/speedhack/speedhack_dll.cpp"
                "${CMAKE_CURRENT_SOURCE_DIR}/src/speedhack/speedhack_shared.h"
                "${CMAKE_CURRENT_SOURCE_DIR}/third_party/minhook/src/buffer.c"
                "${CMAKE_CURRENT_SOURCE_DIR}/third_party/minhook/src/hook.c"
                "${CMAKE_CURRENT_SOURCE_DIR}/third_party/minhook/src/trampoline.c"
                "${CMAKE_CURRENT_SOURCE_DIR}/third_party/minhook/src/hde/hde32.c"
                "${CMAKE_CURRENT_SOURCE_DIR}/cmake/build_x86_msvc.cmd"
            COMMENT "Building 32-bit speedhack_x86.dll"
        )

        set(_ut_inj_x86_obj "${CMAKE_CURRENT_BINARY_DIR}/speedhack_inject_x86_obj/$<CONFIG>")
        set(_ut_inj_x86_exe "${_ut_speedhack_out_dir}/speedhack_inject_x86.exe")
        set(_ut_inj_x86_rsp "${CMAKE_CURRENT_BINARY_DIR}/speedhack_inject_x86_$<CONFIG>.rsp")
        file(GENERATE OUTPUT "${_ut_inj_x86_rsp}" CONTENT
"/O2 /MT /EHsc /DUNICODE /D_UNICODE /D_WIN32_WINNT=0x0A00 /DWIN32_LEAN_AND_MEAN /DNOMINMAX\n\"/Fo${_ut_inj_x86_obj}/\"\n\"/Fe${_ut_inj_x86_exe}\"\n\"${CMAKE_CURRENT_SOURCE_DIR}/src/speedhack/speedhack_inject_x86.cpp\"\n/link kernel32.lib\n")
        add_custom_target(speedhack_inject_x86 ALL
            COMMAND ${CMAKE_COMMAND} -E make_directory "${_ut_speedhack_out_dir}" "${_ut_inj_x86_obj}"
            COMMAND cmd.exe /c call "${CMAKE_CURRENT_SOURCE_DIR}/cmake/build_x86_msvc.cmd" "${MSVC_VCVARS_X86}" "${_ut_inj_x86_rsp}"
            DEPENDS
                "${CMAKE_CURRENT_SOURCE_DIR}/src/speedhack/speedhack_inject_x86.cpp"
                "${CMAKE_CURRENT_SOURCE_DIR}/cmake/build_x86_msvc.cmd"
            COMMENT "Building 32-bit speedhack_inject_x86.exe"
        )
        add_dependencies(anonGameTools speedhack_x86 speedhack_inject_x86)
    else()
        message(STATUS "x86 MSVC toolchain (vcvarsamd64_x86.bat) not found; skipping speedhack_x86.dll and speedhack_inject_x86.exe")
    endif()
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

add_executable(unityToolsEngineDetectorTests tests/test_engine_detector.cpp)
target_link_libraries(unityToolsEngineDetectorTests PRIVATE unityTools_core Qt6::Test)
add_test(NAME engine_detector COMMAND unityToolsEngineDetectorTests)

add_executable(unityToolsWebCdpBridgeTests tests/test_web_cdp_bridge.cpp)
target_link_libraries(unityToolsWebCdpBridgeTests PRIVATE unityTools_core Qt6::Test)
target_compile_definitions(unityToolsWebCdpBridgeTests PRIVATE WEB_BRIDGE_JS_SOURCE_PATH="${CMAKE_CURRENT_SOURCE_DIR}/src/web_bridge/bridge_runtime.js")
if(TARGET muted_runner)
    add_dependencies(unityToolsWebCdpBridgeTests muted_runner)
    target_compile_definitions(unityToolsWebCdpBridgeTests PRIVATE MUTED_RUNNER_EXE="$<TARGET_FILE:muted_runner>")
endif()
add_test(NAME web_cdp_bridge COMMAND unityToolsWebCdpBridgeTests)

add_executable(unityToolsRenPyBridgeTests tests/test_renpy_bridge.cpp)
target_link_libraries(unityToolsRenPyBridgeTests PRIVATE unityTools_core Qt6::Test)
target_compile_definitions(unityToolsRenPyBridgeTests PRIVATE RENPY_BRIDGE_RPY_SOURCE_PATH="${CMAKE_CURRENT_SOURCE_DIR}/src/renpy_bridge/_anongametools_bridge.rpy")
add_test(NAME renpy_bridge COMMAND unityToolsRenPyBridgeTests)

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

add_executable(unityToolsMToolTranslationTests tests/test_mtool_translation.cpp)
target_link_libraries(unityToolsMToolTranslationTests PRIVATE unityTools_core Qt6::Test)
add_test(NAME mtool_translation COMMAND unityToolsMToolTranslationTests)

add_executable(unityToolsGameDataIndexTests tests/test_game_data_index.cpp)
target_link_libraries(unityToolsGameDataIndexTests PRIVATE unityTools_core Qt6::Test)
add_test(NAME game_data_index COMMAND unityToolsGameDataIndexTests)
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
                ${CMAKE_CURRENT_SOURCE_DIR}/bridge/SafeRendererDemosaic.cs
                ${CMAKE_CURRENT_SOURCE_DIR}/bridge/vendor/SimpleJson.cs
        DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/bridge/UnityToolsBridge.cs ${CMAKE_CURRENT_SOURCE_DIR}/bridge/BridgeProtocol.cs ${CMAKE_CURRENT_SOURCE_DIR}/bridge/ObjectAccess.cs ${CMAKE_CURRENT_SOURCE_DIR}/bridge/NumericValue.cs ${CMAKE_CURRENT_SOURCE_DIR}/bridge/TranslationState.cs ${CMAKE_CURRENT_SOURCE_DIR}/bridge/TranslationSuppressor.cs ${CMAKE_CURRENT_SOURCE_DIR}/bridge/GameEntries.cs ${CMAKE_CURRENT_SOURCE_DIR}/bridge/MosaicNames.cs ${CMAKE_CURRENT_SOURCE_DIR}/bridge/MosaicTools.cs ${CMAKE_CURRENT_SOURCE_DIR}/bridge/StatFinder.cs ${CMAKE_CURRENT_SOURCE_DIR}/bridge/ValueFreeze.cs ${CMAKE_CURRENT_SOURCE_DIR}/bridge/WorldCheats.cs ${CMAKE_CURRENT_SOURCE_DIR}/bridge/ProgressionInspector.cs ${CMAKE_CURRENT_SOURCE_DIR}/bridge/CodeInspector.cs ${CMAKE_CURRENT_SOURCE_DIR}/bridge/DemosaicBridge.cs ${CMAKE_CURRENT_SOURCE_DIR}/bridge/GameSpeed.cs ${CMAKE_CURRENT_SOURCE_DIR}/bridge/MethodHooks.cs ${CMAKE_CURRENT_SOURCE_DIR}/bridge/FocusGuard.cs ${CMAKE_CURRENT_SOURCE_DIR}/bridge/FontFallback.cs ${CMAKE_CURRENT_SOURCE_DIR}/bridge/SafeRendererDemosaic.cs ${CMAKE_CURRENT_SOURCE_DIR}/bridge/vendor/SimpleJson.cs
        SOURCES ${CMAKE_CURRENT_SOURCE_DIR}/bridge/UnityToolsBridge.cs ${CMAKE_CURRENT_SOURCE_DIR}/bridge/BridgeProtocol.cs ${CMAKE_CURRENT_SOURCE_DIR}/bridge/ObjectAccess.cs ${CMAKE_CURRENT_SOURCE_DIR}/bridge/GameEntries.cs ${CMAKE_CURRENT_SOURCE_DIR}/bridge/MosaicNames.cs ${CMAKE_CURRENT_SOURCE_DIR}/bridge/MosaicTools.cs ${CMAKE_CURRENT_SOURCE_DIR}/bridge/StatFinder.cs ${CMAKE_CURRENT_SOURCE_DIR}/bridge/ValueFreeze.cs ${CMAKE_CURRENT_SOURCE_DIR}/bridge/WorldCheats.cs ${CMAKE_CURRENT_SOURCE_DIR}/bridge/ProgressionInspector.cs ${CMAKE_CURRENT_SOURCE_DIR}/bridge/CodeInspector.cs ${CMAKE_CURRENT_SOURCE_DIR}/bridge/DemosaicBridge.cs ${CMAKE_CURRENT_SOURCE_DIR}/bridge/GameSpeed.cs ${CMAKE_CURRENT_SOURCE_DIR}/bridge/MethodHooks.cs ${CMAKE_CURRENT_SOURCE_DIR}/bridge/FocusGuard.cs ${CMAKE_CURRENT_SOURCE_DIR}/bridge/FontFallback.cs ${CMAKE_CURRENT_SOURCE_DIR}/bridge/SafeRendererDemosaic.cs ${CMAKE_CURRENT_SOURCE_DIR}/bridge/vendor/SimpleJson.cs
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
        DEPENDS bridge/UnityToolsBridgeIl2Cpp.cs bridge/Il2CppNativeRuntime.cs bridge/Il2CppObjectAccess.cs bridge/NumericValue.cs bridge/GameEntries.cs bridge/TranslationState.cs bridge/TranslationSuppressor.cs bridge/BridgeProtocol.cs bridge/HttpListenerHost.cs bridge/MosaicNames.cs bridge/MosaicTools.cs bridge/StatFinder.cs bridge/ValueFreeze.cs bridge/WorldCheats.cs bridge/ProgressionInspector.cs bridge/DemosaicBridge.cs bridge/GameSpeed.cs bridge/MethodHooks.cs bridge/FocusGuard.cs bridge/FontFallback.cs bridge/SafeRendererDemosaic.cs bridge/vendor/SimpleJson.cs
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
add_dependencies(unityToolsAgentTests memory_test_target)
add_test(NAME agent_controller COMMAND unityToolsAgentTests)
add_executable(unityToolsAgentContextTests tests/test_agent_context.cpp)
target_link_libraries(unityToolsAgentContextTests PRIVATE unityTools_core Qt6::Test)
add_test(NAME agent_context COMMAND unityToolsAgentContextTests)
add_executable(memory_test_target tests/memory_test_target.cpp)
add_executable(unityToolsMemoryCheatTests tests/test_memory_cheat_engine.cpp)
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
    unityToolsRenPyBridgeTests
    unityToolsApiUrlTests
    unityToolsLlmApiTests
    unityToolsUpdateTests
    unityToolsServerTests
    unityToolsLocalModelTests
    unityToolsMToolTranslationTests
    unityToolsGameDataIndexTests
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
    deployment engine_detector web_cdp_bridge renpy_bridge api_url llm_api
    update_checker server_concurrency local_model_server mtool_translation game_data_index ui_startup live_console
    translation_toggle cheat_center cheat_operations cheat_client agent_controller
    agent_context memory_cheat_engine native_speedhack muted_runner)
    if(TEST ${_ut_test_name})
        set_tests_properties(${_ut_test_name} PROPERTIES
            ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Core>")
    endif()
endforeach()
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
