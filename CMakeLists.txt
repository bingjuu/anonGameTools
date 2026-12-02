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

# 将 src/web_bridge/runtime/*.js 按序拼接为生成脚本并嵌入 C++ 字节数组头文件，避免 MSVC C2026 16KB 字面量上限
set(WEB_BRIDGE_RUNTIME_PARTS
    "${CMAKE_CURRENT_SOURCE_DIR}/src/web_bridge/runtime/00_prelude_collections.js"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/web_bridge/runtime/10_stats_and_freeze.js"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/web_bridge/runtime/20_demosaic.js"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/web_bridge/runtime/30_speed_and_translation.js"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/web_bridge/runtime/40_rpc_and_boot.js"
)
set(WEB_BRIDGE_RUNTIME_CONCAT "${CMAKE_CURRENT_BINARY_DIR}/generated/bridge_runtime.js")
set(WEB_BRIDGE_RUNTIME_HEADER "${CMAKE_CURRENT_BINARY_DIR}/generated/bridge_runtime_js.h")
add_custom_command(
    OUTPUT "${WEB_BRIDGE_RUNTIME_HEADER}" "${WEB_BRIDGE_RUNTIME_CONCAT}"
    COMMAND ${CMAKE_COMMAND}
        "-DINPUT_LIST=${WEB_BRIDGE_RUNTIME_PARTS}"
        "-DOUTPUT=${WEB_BRIDGE_RUNTIME_HEADER}"
        "-DCONCAT_OUT=${WEB_BRIDGE_RUNTIME_CONCAT}"
        "-DSYMBOL=kBridgeRuntimeJs"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/embed_file.cmake"
    DEPENDS ${WEB_BRIDGE_RUNTIME_PARTS} "${CMAKE_CURRENT_SOURCE_DIR}/cmake/embed_file.cmake"
    VERBATIM
    COMMENT "Embedding src/web_bridge/runtime/*.js"
)

# 将 src/web_bridge/nwjs_plugin_shell.js 作为唯一源码嵌入 C++ 字节数组头文件
set(NWJS_PLUGIN_SHELL_JS "${CMAKE_CURRENT_SOURCE_DIR}/src/web_bridge/nwjs_plugin_shell.js")
set(NWJS_PLUGIN_SHELL_HEADER "${CMAKE_CURRENT_BINARY_DIR}/generated/nwjs_plugin_shell_js.h")
add_custom_command(
    OUTPUT "${NWJS_PLUGIN_SHELL_HEADER}"
    COMMAND ${CMAKE_COMMAND}
        "-DINPUT=${NWJS_PLUGIN_SHELL_JS}"
        "-DOUTPUT=${NWJS_PLUGIN_SHELL_HEADER}"
        "-DSYMBOL=kNwjsPluginShellJs"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/embed_file.cmake"
    DEPENDS "${NWJS_PLUGIN_SHELL_JS}" "${CMAKE_CURRENT_SOURCE_DIR}/cmake/embed_file.cmake"
    COMMENT "Embedding src/web_bridge/nwjs_plugin_shell.js"
)

# 将 src/renpy_bridge/parts/*.rpy 按序拼接为生成脚本并嵌入 C++ 字节数组头文件
set(RENPY_BRIDGE_RPY_PARTS
    "${CMAKE_CURRENT_SOURCE_DIR}/src/renpy_bridge/parts/00_header_compat.rpy"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/renpy_bridge/parts/10_state_and_introspect.rpy"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/renpy_bridge/parts/20_demosaic_and_speed.rpy"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/renpy_bridge/parts/30_translation_hooks.rpy"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/renpy_bridge/parts/40_http_server.rpy"
)
set(RENPY_BRIDGE_RPY_CONCAT "${CMAKE_CURRENT_BINARY_DIR}/generated/_anongametools_bridge.rpy")
set(RENPY_BRIDGE_RPY_HEADER "${CMAKE_CURRENT_BINARY_DIR}/generated/renpy_bridge_rpy.h")
add_custom_command(
    OUTPUT "${RENPY_BRIDGE_RPY_HEADER}" "${RENPY_BRIDGE_RPY_CONCAT}"
    COMMAND ${CMAKE_COMMAND}
        "-DINPUT_LIST=${RENPY_BRIDGE_RPY_PARTS}"
        "-DOUTPUT=${RENPY_BRIDGE_RPY_HEADER}"
        "-DCONCAT_OUT=${RENPY_BRIDGE_RPY_CONCAT}"
        "-DSYMBOL=kRenPyBridgeRpy"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/embed_file.cmake"
    DEPENDS ${RENPY_BRIDGE_RPY_PARTS} "${CMAKE_CURRENT_SOURCE_DIR}/cmake/embed_file.cmake"
    VERBATIM
    COMMENT "Embedding src/renpy_bridge/parts/*.rpy"
)

# 将 src/rgss_bridge/rgss_hook.rb 作为唯一源码嵌入 C++ 字节数组头文件
set(RGSS_HOOK_RB "${CMAKE_CURRENT_SOURCE_DIR}/src/rgss_bridge/rgss_hook.rb")
set(RGSS_HOOK_RB_HEADER "${CMAKE_CURRENT_BINARY_DIR}/generated/rgss_hook_rb.h")
add_custom_command(
    OUTPUT "${RGSS_HOOK_RB_HEADER}"
    COMMAND ${CMAKE_COMMAND}
        "-DINPUT=${RGSS_HOOK_RB}"
        "-DOUTPUT=${RGSS_HOOK_RB_HEADER}"
        "-DSYMBOL=kRgssRubyHookScript"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/embed_file.cmake"
    DEPENDS "${RGSS_HOOK_RB}" "${CMAKE_CURRENT_SOURCE_DIR}/cmake/embed_file.cmake"
    COMMENT "Embedding src/rgss_bridge/rgss_hook.rb"
)
add_custom_target(embed_rgss_hook_rb DEPENDS "${RGSS_HOOK_RB_HEADER}")

# 将 src/ue4ss_bridge/main.lua 作为唯一源码嵌入 C++ 字节数组头文件
set(UE4SS_TRANSLATE_LUA "${CMAKE_CURRENT_SOURCE_DIR}/src/ue4ss_bridge/main.lua")
set(UE4SS_TRANSLATE_LUA_HEADER "${CMAKE_CURRENT_BINARY_DIR}/generated/ue4ss_translate_lua.h")
add_custom_command(
    OUTPUT "${UE4SS_TRANSLATE_LUA_HEADER}"
    COMMAND ${CMAKE_COMMAND}
        "-DINPUT=${UE4SS_TRANSLATE_LUA}"
        "-DOUTPUT=${UE4SS_TRANSLATE_LUA_HEADER}"
        "-DSYMBOL=kUe4ssTranslateLua"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/embed_file.cmake"
    DEPENDS "${UE4SS_TRANSLATE_LUA}" "${CMAKE_CURRENT_SOURCE_DIR}/cmake/embed_file.cmake"
    COMMENT "Embedding src/ue4ss_bridge/main.lua"
)

# 除 main.cpp 外的全部源码编成一个静态库，程序和每个测试可执行文件都链接它；新增 src/*.cpp 登记在 cmake/core_sources.cmake
include(cmake/core_sources.cmake)
add_library(unityTools_core STATIC ${UNITYTOOLS_CORE_SOURCES})

# src/ 同时提供本项目头文件与内置的 httplib.h / json.hpp；generated/ 提供内嵌脚本头文件
target_include_directories(unityTools_core PUBLIC ${CMAKE_SOURCE_DIR}/src ${CMAKE_CURRENT_BINARY_DIR}/generated)
# version/shell32/user32/gdi32/advapi32/ws2_32/iphlpapi：Win32 文件版本、Shell、窗口、截屏、注册表与网络 API；runtimeobject/ole32：Windows.Media.Ocr WinRT ABI
target_link_libraries(unityTools_core PUBLIC Qt6::Core Qt6::Widgets Qt6::Network Qt6::Concurrent zydis_amalgamated asmjit_static asmtk_static version shell32 user32 gdi32 advapi32 ws2_32 iphlpapi $<$<BOOL:${WIN32}>:runtimeobject> $<$<BOOL:${WIN32}>:ole32>)

add_executable(anonGameTools src/main.cpp src/theme.qrc logo.rc src/unityTools.ico)
target_link_libraries(anonGameTools PRIVATE unityTools_core)

if(WIN32)
    # cpp-httplib 要求 Windows 10 API 级别；程序为 GUI 子系统，启动不带控制台窗口
    target_compile_definitions(unityTools_core PUBLIC _WIN32_WINNT=0x0A00)
    set_target_properties(anonGameTools PROPERTIES WIN32_EXECUTABLE ON)

    # 全静音隐藏桌面测试执行器（独立 C++20 Win32 CLI，零 Qt/第三方依赖；tools/ 不进公开仓库）
    if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/tools/muted_runner.cpp")
        add_executable(muted_runner
            tools/muted_runner_internal.h
            tools/muted_runner_wasapi.h
            tools/muted_runner_win32.cpp
            tools/muted_runner.cpp
        )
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

    # 通用原位 Win32 文本钩子 DLL（x64 + WOW64 x86，纯 Win32 GDI/DirectWrite + MinHook + WinHTTP，零外挂浮窗）
    set(_ut_ntext_out_dir "${CMAKE_CURRENT_BINARY_DIR}$<$<BOOL:${CMAKE_CONFIGURATION_TYPES}>:/$<CONFIG>>/native_text")

    add_library(native_text_bridge_x64 SHARED
        src/native_text_bridge/native_text_dll.cpp
        src/native_text_bridge/native_text_batch.cpp
        src/native_text_bridge/native_text_hooks.cpp
        src/native_text_bridge/native_text_internal.h
        src/native_text_bridge/native_text_shared.h
        third_party/minhook/src/buffer.c
        third_party/minhook/src/hook.c
        third_party/minhook/src/trampoline.c
        third_party/minhook/src/hde/hde64.c
    )
    set_target_properties(native_text_bridge_x64 PROPERTIES
        AUTOMOC OFF AUTORCC OFF AUTOUIC OFF
        OUTPUT_NAME "native_text_bridge_x64"
        CXX_STANDARD 20
        CXX_STANDARD_REQUIRED ON
        MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>"
    )
    target_include_directories(native_text_bridge_x64 PRIVATE
        "${CMAKE_CURRENT_SOURCE_DIR}/third_party/minhook/include"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/native_text_bridge"
    )
    target_compile_definitions(native_text_bridge_x64 PRIVATE UNICODE _UNICODE _WIN32_WINNT=0x0A00 WIN32_LEAN_AND_MEAN NOMINMAX)
    target_link_libraries(native_text_bridge_x64 PRIVATE kernel32 user32 gdi32 winhttp)
    add_custom_command(TARGET native_text_bridge_x64 POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E make_directory "${_ut_ntext_out_dir}"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
                "$<TARGET_FILE:native_text_bridge_x64>"
                "${_ut_ntext_out_dir}/native_text_bridge_x64.dll"
        COMMENT "Staging native_text_bridge_x64.dll"
    )
    add_dependencies(anonGameTools native_text_bridge_x64)

    if(MSVC AND MSVC_VCVARS_X86)
        set(_ut_sh_x86_obj "${CMAKE_CURRENT_BINARY_DIR}/speedhack_x86_obj/$<CONFIG>")
        set(_ut_sh_x86_dll "${_ut_speedhack_out_dir}/speedhack_x86.dll")
        set(_ut_sh_x86_rsp "${CMAKE_CURRENT_BINARY_DIR}/speedhack_x86_$<CONFIG>.rsp")
        file(GENERATE OUTPUT "${_ut_sh_x86_rsp}" CONTENT
"/O2 /MT /EHsc /LD /std:c++17 /DUNICODE /D_UNICODE /D_WIN32_WINNT=0x0A00 /DWIN32_LEAN_AND_MEAN /DNOMINMAX\n\"/I${CMAKE_CURRENT_SOURCE_DIR}/third_party/minhook/include\"\n\"/I${CMAKE_CURRENT_SOURCE_DIR}/src/speedhack\"\n\"/Fo${_ut_sh_x86_obj}/\"\n\"/Fe${_ut_sh_x86_dll}\"\n\"${CMAKE_CURRENT_SOURCE_DIR}/src/speedhack/speedhack_dll.cpp\"\n\"${CMAKE_CURRENT_SOURCE_DIR}/third_party/minhook/src/buffer.c\"\n\"${CMAKE_CURRENT_SOURCE_DIR}/third_party/minhook/src/hook.c\"\n\"${CMAKE_CURRENT_SOURCE_DIR}/third_party/minhook/src/trampoline.c\"\n\"${CMAKE_CURRENT_SOURCE_DIR}/third_party/minhook/src/hde/hde32.c\"\n/link /DLL kernel32.lib\n")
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

        # 32 位 RGSS 实时翻译钩子 DLL（纯 Win32 + MinHook + WinHTTP，零 UI/图形钩子）
        set(_ut_rgss_out_dir "${CMAKE_CURRENT_BINARY_DIR}$<$<BOOL:${CMAKE_CONFIGURATION_TYPES}>:/$<CONFIG>>/rgss")
        set(_ut_rgss_x86_obj "${CMAKE_CURRENT_BINARY_DIR}/rgss_bridge_x86_obj/$<CONFIG>")
        set(_ut_rgss_x86_dll "${_ut_rgss_out_dir}/rgss_bridge_x86.dll")
        set(_ut_rgss_x86_rsp "${CMAKE_CURRENT_BINARY_DIR}/rgss_bridge_x86_$<CONFIG>.rsp")
        file(GENERATE OUTPUT "${_ut_rgss_x86_rsp}" CONTENT
"/O2 /MT /EHsc /LD /std:c++20 /DUNICODE /D_UNICODE /D_WIN32_WINNT=0x0A00 /DWIN32_LEAN_AND_MEAN /DNOMINMAX\n\"/I${CMAKE_CURRENT_SOURCE_DIR}/third_party/minhook/include\"\n\"/I${CMAKE_CURRENT_SOURCE_DIR}/src/rgss_bridge\"\n\"/I${CMAKE_CURRENT_BINARY_DIR}/generated\"\n\"/Fo${_ut_rgss_x86_obj}/\"\n\"/Fe${_ut_rgss_x86_dll}\"\n\"${CMAKE_CURRENT_SOURCE_DIR}/src/rgss_bridge/rgss_bridge_x86.cpp\"\n\"${CMAKE_CURRENT_SOURCE_DIR}/src/rgss_bridge/rgss_bridge_batch.cpp\"\n\"${CMAKE_CURRENT_SOURCE_DIR}/third_party/minhook/src/buffer.c\"\n\"${CMAKE_CURRENT_SOURCE_DIR}/third_party/minhook/src/hook.c\"\n\"${CMAKE_CURRENT_SOURCE_DIR}/third_party/minhook/src/trampoline.c\"\n\"${CMAKE_CURRENT_SOURCE_DIR}/third_party/minhook/src/hde/hde32.c\"\n/link /DLL \"/DEF:${CMAKE_CURRENT_SOURCE_DIR}/src/rgss_bridge/rgss_bridge_x86.def\" kernel32.lib user32.lib winhttp.lib\n")
        add_custom_target(rgss_bridge_x86 ALL
            COMMAND ${CMAKE_COMMAND} -E make_directory "${_ut_rgss_out_dir}" "${_ut_rgss_x86_obj}"
            COMMAND cmd.exe /c call "${CMAKE_CURRENT_SOURCE_DIR}/cmake/build_x86_msvc.cmd" "${MSVC_VCVARS_X86}" "${_ut_rgss_x86_rsp}"
            DEPENDS
                embed_rgss_hook_rb
                "${RGSS_HOOK_RB_HEADER}"
                "${CMAKE_CURRENT_SOURCE_DIR}/src/rgss_bridge/rgss_bridge_x86.cpp"
                "${CMAKE_CURRENT_SOURCE_DIR}/src/rgss_bridge/rgss_bridge_batch.cpp"
                "${CMAKE_CURRENT_SOURCE_DIR}/src/rgss_bridge/rgss_bridge_internal.h"
                "${CMAKE_CURRENT_SOURCE_DIR}/src/rgss_bridge/rgss_bridge_shared.h"
                "${CMAKE_CURRENT_SOURCE_DIR}/src/rgss_bridge/rgss_bridge_x86.def"
                "${CMAKE_CURRENT_SOURCE_DIR}/third_party/minhook/src/buffer.c"
                "${CMAKE_CURRENT_SOURCE_DIR}/third_party/minhook/src/hook.c"
                "${CMAKE_CURRENT_SOURCE_DIR}/third_party/minhook/src/trampoline.c"
                "${CMAKE_CURRENT_SOURCE_DIR}/third_party/minhook/src/hde/hde32.c"
                "${CMAKE_CURRENT_SOURCE_DIR}/cmake/build_x86_msvc.cmd"
            COMMENT "Building 32-bit rgss_bridge_x86.dll"
        )
        # 32 位通用原位 Win32 文本钩子 DLL（纯 Win32 GDI/DirectWrite + MinHook + WinHTTP，零外挂浮窗）
        set(_ut_ntext_x86_obj "${CMAKE_CURRENT_BINARY_DIR}/native_text_bridge_x86_obj/$<CONFIG>")
        set(_ut_ntext_x86_dll "${_ut_ntext_out_dir}/native_text_bridge_x86.dll")
        set(_ut_ntext_x86_rsp "${CMAKE_CURRENT_BINARY_DIR}/native_text_bridge_x86_$<CONFIG>.rsp")
        file(GENERATE OUTPUT "${_ut_ntext_x86_rsp}" CONTENT
"/O2 /MT /EHsc /LD /std:c++20 /DUNICODE /D_UNICODE /D_WIN32_WINNT=0x0A00 /DWIN32_LEAN_AND_MEAN /DNOMINMAX\n\"/I${CMAKE_CURRENT_SOURCE_DIR}/third_party/minhook/include\"\n\"/I${CMAKE_CURRENT_SOURCE_DIR}/src/native_text_bridge\"\n\"/Fo${_ut_ntext_x86_obj}/\"\n\"/Fe${_ut_ntext_x86_dll}\"\n\"${CMAKE_CURRENT_SOURCE_DIR}/src/native_text_bridge/native_text_dll.cpp\"\n\"${CMAKE_CURRENT_SOURCE_DIR}/src/native_text_bridge/native_text_batch.cpp\"\n\"${CMAKE_CURRENT_SOURCE_DIR}/src/native_text_bridge/native_text_hooks.cpp\"\n\"${CMAKE_CURRENT_SOURCE_DIR}/third_party/minhook/src/buffer.c\"\n\"${CMAKE_CURRENT_SOURCE_DIR}/third_party/minhook/src/hook.c\"\n\"${CMAKE_CURRENT_SOURCE_DIR}/third_party/minhook/src/trampoline.c\"\n\"${CMAKE_CURRENT_SOURCE_DIR}/third_party/minhook/src/hde/hde32.c\"\n/link /DLL kernel32.lib user32.lib gdi32.lib winhttp.lib\n")
        add_custom_target(native_text_bridge_x86 ALL
            COMMAND ${CMAKE_COMMAND} -E make_directory "${_ut_ntext_out_dir}" "${_ut_ntext_x86_obj}"
            COMMAND cmd.exe /c call "${CMAKE_CURRENT_SOURCE_DIR}/cmake/build_x86_msvc.cmd" "${MSVC_VCVARS_X86}" "${_ut_ntext_x86_rsp}"
            DEPENDS
                "${CMAKE_CURRENT_SOURCE_DIR}/src/native_text_bridge/native_text_dll.cpp"
                "${CMAKE_CURRENT_SOURCE_DIR}/src/native_text_bridge/native_text_batch.cpp"
                "${CMAKE_CURRENT_SOURCE_DIR}/src/native_text_bridge/native_text_hooks.cpp"
                "${CMAKE_CURRENT_SOURCE_DIR}/src/native_text_bridge/native_text_internal.h"
                "${CMAKE_CURRENT_SOURCE_DIR}/src/native_text_bridge/native_text_shared.h"
                "${CMAKE_CURRENT_SOURCE_DIR}/third_party/minhook/src/buffer.c"
                "${CMAKE_CURRENT_SOURCE_DIR}/third_party/minhook/src/hook.c"
                "${CMAKE_CURRENT_SOURCE_DIR}/third_party/minhook/src/trampoline.c"
                "${CMAKE_CURRENT_SOURCE_DIR}/third_party/minhook/src/hde/hde32.c"
                "${CMAKE_CURRENT_SOURCE_DIR}/cmake/build_x86_msvc.cmd"
            COMMENT "Building 32-bit native_text_bridge_x86.dll"
        )
        add_dependencies(anonGameTools speedhack_x86 speedhack_inject_x86 rgss_bridge_x86 native_text_bridge_x86)
    else()
        message(STATUS "x86 MSVC toolchain (vcvarsamd64_x86.bat) not found; skipping speedhack_x86.dll, speedhack_inject_x86.exe, rgss_bridge_x86.dll, and native_text_bridge_x86.dll")
    endif()
endif()
configure_file(${CMAKE_CURRENT_SOURCE_DIR}/src/UpdateHelper.ps1 ${CMAKE_CURRENT_BINARY_DIR}/UpdateHelper.ps1 COPYONLY)

# ==========================================
# UnityToolsBridge (C# BepInEx plugin, csc single-file build)
# ==========================================
include(cmake/bridge_sources.cmake)
set(GAME_MANAGED "" CACHE PATH "Unity 游戏 Managed 目录（UnityEngine.CoreModule.dll 所在）")
find_program(CSC_EXE csc.exe
    PATHS "C:/Program Files/Microsoft Visual Studio/18/Community/MSBuild/Current/Bin/Roslyn"
          "C:/Program Files/Microsoft Visual Studio/2022/Community/MSBuild/Current/Bin/Roslyn")
if(CSC_EXE AND EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/bridge/refs/BepInEx.dll" AND EXISTS "${GAME_MANAGED}/UnityEngine.dll")
    add_custom_target(bridge ALL
        COMMAND ${CMAKE_COMMAND} -E make_directory ${CMAKE_CURRENT_BINARY_DIR}/bridge
        COMMAND ${CSC_EXE} -nologo -target:library -out:${CMAKE_CURRENT_BINARY_DIR}/bridge/UnityToolsBridge.dll
                -r:${CMAKE_CURRENT_SOURCE_DIR}/bridge/refs/BepInEx.dll
                -r:${CMAKE_CURRENT_SOURCE_DIR}/bridge/refs/0Harmony.dll
                -r:${CMAKE_CURRENT_SOURCE_DIR}/bridge/refs/Mono.Cecil.dll
                -r:${GAME_MANAGED}/UnityEngine.dll
                $<$<NOT:$<STREQUAL:"${GAME_MANAGED}","">>:-r:${GAME_MANAGED}/UnityEngine.CoreModule.dll>
                ${BRIDGE_MONO_SOURCES}
        DEPENDS ${BRIDGE_MONO_SOURCES}
        SOURCES ${BRIDGE_MONO_SOURCES}
        COMMENT "Building UnityToolsBridge.dll")
    add_dependencies(anonGameTools bridge)
else()
    message(WARNING "csc.exe、bridge/refs/BepInEx.dll 或 GAME_MANAGED/UnityEngine.dll 缺失（需 -DGAME_MANAGED=<游戏>/<游戏>_Data/Managed），UnityToolsBridge 将不构建（作弊面板将显示桥接未加载）")
endif()

# ==========================================
# UnityToolsTranslate (XUAT 外部端点插件：真并发，双目标编译)
# ==========================================
set(IL2CPP_INTEROP "" CACHE PATH "IL2CPP 游戏 BepInEx/interop 目录（UnityEngine.CoreModule.dll interop 版）")
if(CSC_EXE AND EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/bridge/refs/XUnity.AutoTranslator.Plugin.Core.dll" AND EXISTS "${GAME_MANAGED}/UnityEngine.dll")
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
    message(WARNING "csc.exe、bridge/refs/XUnity.AutoTranslator.Plugin.Core.dll 或 GAME_MANAGED/UnityEngine.dll 缺失（需 -DGAME_MANAGED=<游戏>/<游戏>_Data/Managed），UnityToolsTranslate (Mono) 将不构建")
endif()

find_program(DOTNET_EXE dotnet PATHS "C:/Program Files/dotnet")
get_filename_component(IL2CPP_BEPINEX "${IL2CPP_INTEROP}" DIRECTORY)
set(IL2CPP_CORE "${IL2CPP_BEPINEX}/core" CACHE PATH "BepInEx 6 IL2CPP core directory")
if(DOTNET_EXE AND EXISTS "${IL2CPP_CORE}/BepInEx.Unity.IL2CPP.dll" AND EXISTS "${IL2CPP_INTEROP}/UnityEngine.CoreModule.dll")
    add_custom_target(unityToolsBridgeIl2cpp ALL
        COMMAND ${DOTNET_EXE} build ${CMAKE_CURRENT_SOURCE_DIR}/bridge/UnityToolsBridge.IL2CPP.csproj -c Release -o ${CMAKE_CURRENT_BINARY_DIR}/bridge -p:BaseIntermediateOutputPath=${CMAKE_CURRENT_BINARY_DIR}/bridge/obj/ -p:IL2CPP_INTEROP=${IL2CPP_INTEROP} -p:IL2CPP_CORE=${IL2CPP_CORE}
        DEPENDS ${BRIDGE_IL2CPP_SOURCES}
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

# ==========================================
# Unit & Integration Tests (QtTest + Python runtime suites)
# ==========================================
if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/tests")  # tests/ 不进公开仓库：缺失时跳过测试目标
    include(cmake/tests.cmake)
endif()

# 更新 helper 必须与主可执行文件同目录（UpdateChecker 从 applicationDirPath 定位）
add_custom_command(TARGET anonGameTools POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
            ${CMAKE_CURRENT_SOURCE_DIR}/src/UpdateHelper.ps1
            $<TARGET_FILE_DIR:anonGameTools>/UpdateHelper.ps1)
