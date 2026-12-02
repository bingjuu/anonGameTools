# Core library source list included by CMakeLists.txt
set(UNITYTOOLS_CORE_SOURCES
    "${WEB_BRIDGE_RUNTIME_HEADER}"
    "${NWJS_PLUGIN_SHELL_HEADER}"
    "${RENPY_BRIDGE_RPY_HEADER}"
    "${RGSS_HOOK_RB_HEADER}"
    "${UE4SS_TRANSLATE_LUA_HEADER}"
    src/MainWindow.h src/MainWindowInternal.h
    src/MainWindow.cpp src/MainWindowGlossary.cpp src/MainWindowSettings.cpp
    src/MainWindow_Sessions.cpp src/MainWindow_Bridges.cpp src/MainWindow_LaunchNonUnity.cpp
    src/MainWindow_SettingsActions.cpp src/MainWindow_Models.cpp src/MainWindow_Agent.cpp
    src/TranslationServer.h src/TranslationServerInternal.h
    src/TranslationServer.cpp src/TranslationServer_Model.cpp src/ConfigManager.cpp src/ConfigManager.h
    src/MToolTranslationStore.h src/MToolTranslationStoreInternal.h
    src/MToolTranslationStore.cpp src/MToolTranslationStore_Export.cpp
    src/LocalModelServer.h src/LocalModelServerInternal.h
    src/LocalModelServer.cpp src/LocalModelServer_Download.cpp src/LocalModelServer_Process.cpp
    src/GameSessionCoordinator.h src/GameSessionCoordinator.cpp
    src/ThemeOverlays.h src/GlossaryHighlighter.h src/ClassicPresetDialog.h
    src/LoadingOverlay.h src/LogManager.h src/httplib.h src/json.hpp
    src/Deployment.h src/DeploymentInternal.h
    src/Deployment.cpp src/Deployment_Archive.cpp src/Deployment_Backup.cpp
    src/Deployment_BepInEx.cpp src/Deployment_Xuat.cpp
    src/EngineDetector.h src/EngineDetector.cpp
    src/WebCdpBridge.h src/WebCdpBridgeInternal.h
    src/WebCdpBridge.cpp src/WebCdpBridge_Transport.cpp src/LocalWebSocketClient.cpp
    src/NwjsPluginBridge.h src/NwjsPluginBridgeInternal.h
    src/NwjsPluginBridge.cpp src/NwjsPluginBridge_Mount.cpp
    src/RenPyBridge.h src/RenPyBridge.cpp
    src/GameLauncherWidget.h src/GameLauncherWidgetInternal.h
    src/GameLauncherWidget.cpp src/GameLauncherWidget_Deploy.cpp src/GameLauncherWidget_Launch.cpp
    src/SwitchCheckBox.h src/SegmentedTabBar.h src/CardGroup.h
    src/GlossaryStore.h src/GlossaryStore.cpp
    src/CheatCenterWindow.h src/CheatCenterWindowInternal.h
    src/CheatCenterWindow.cpp src/CheatCenterWindow_Sessions.cpp src/CheatCenterWindow_Objects.cpp
    src/AgentPage.h src/AgentPage.cpp
    src/ChatView.h src/ChatView.cpp
    src/CheatBridgeClient.h src/CheatBridgeClient.cpp
    src/UnityAgentController.h src/UnityAgentControllerInternal.h
    src/UnityAgentController.cpp src/UnityAgentController_Prompts.cpp src/UnityAgentController_Streaming.cpp
    src/UnityAgentController_Tools.cpp src/UnityAgentController_MemoryTools.cpp src/UnityAgentController_AppTools.cpp
    src/UnityAgentController_WebBridge.cpp src/UnityAgentController_RenPyBridge.cpp
    src/MemoryCheatEngine.h src/MemoryCheatEngineInternal.h
    src/MemoryCheatEngine.cpp src/MemoryCheatEngine_Process.cpp src/MemoryCheatEngine_Scan.cpp
    src/MemoryCheatEngine_Locate.cpp src/MemoryCheatEngine_Freeze.cpp src/MemoryCheatEngine_Aob.cpp
    src/MemoryCodePatcher.h src/MemoryCodePatcherInternal.h
    src/MemoryCodePatcher.cpp src/MemoryCodePatcher_Watch.cpp
    src/NativeSpeedhack.h src/NativeSpeedhack.cpp
    src/NativeTextBridge.h src/NativeTextBridge.cpp
    src/RgssLiveBridge.h src/RgssLiveBridge.cpp
    src/Ue4ssLiveBridge.h src/Ue4ssLiveBridgeInternal.h
    src/Ue4ssLiveBridge.cpp src/Ue4ssLiveBridge_IpcPump.cpp
    src/rgss_bridge/rgss_bridge_shared.h
    src/native_text_bridge/native_text_shared.h
    src/GameDataIndex.h src/GameDataIndexInternal.h
    src/GameDataIndex.cpp src/GameDataIndex_RpgMaker.cpp src/GameDataIndex_RubyWolf.cpp
    src/GameDataIndex_WebTxt.cpp src/GameDataIndex_Query.cpp
    src/parsers/RubyMarshal.h src/parsers/RubyMarshalInternal.h src/parsers/RubyMarshalReader.cpp src/parsers/RubyMarshalWriter.cpp
    src/parsers/RgssArchive.h src/parsers/RgssArchive.cpp
    src/parsers/WolfDatParser.h src/parsers/WolfDatInternal.h src/parsers/WolfDatParser.cpp src/parsers/WolfDatSpans.cpp
    src/parsers/DxArchive.h src/parsers/DxArchiveInternal.h src/parsers/DxArchiveCipher.cpp src/parsers/DxArchive.cpp
    src/parsers/UnrealPakLocres.h src/parsers/UnrealPakLocresInternal.h src/parsers/UnrealPak.cpp src/parsers/UnrealLocres.cpp
    src/parsers/GodotPck.h src/parsers/GodotPck.cpp
    src/parsers/GameMakerDataWin.h src/parsers/GameMakerDataWin.cpp
    src/offline_workshop/IOfflineTextCodec.h
    src/offline_workshop/OfflineCodecs.h
    src/offline_workshop/OfflineCodecHelpers.h src/offline_workshop/OfflineCodecHelpers.cpp
    src/offline_workshop/OfflineSimpleZip.h src/offline_workshop/OfflineSimpleZip.cpp
    src/offline_workshop/OfflineCodecMvMz.cpp
    src/offline_workshop/OfflineCodecRgss.cpp
    src/offline_workshop/OfflineCodecTwine.cpp
    src/offline_workshop/OfflineCodecTyrano.cpp
    src/offline_workshop/OfflineCodecWolf.cpp
    src/offline_workshop/OfflineCodecPgmmv.cpp
    src/offline_workshop/OfflineCodecUnreal.cpp
    src/offline_workshop/OfflineCodecGodotGameMaker.cpp
    src/offline_workshop/OfflineCodecJavaArtemis.cpp
    src/offline_workshop/OfflineCodecLove2d.cpp
    src/offline_workshop/OfflineCodecRegistry.cpp
    src/offline_workshop/OfflineBatchTranslator.h src/offline_workshop/OfflineBatchTranslator.cpp
    src/offline_workshop/OfflineWorkshopDialog.h src/offline_workshop/OfflineWorkshopDialog.cpp
    src/image_translate/ImageTranslateTypes.h
    src/image_translate/OrtDynamicLoader.h src/image_translate/OrtDynamicLoader.cpp
    src/image_translate/ImageLogoFilter.h src/image_translate/ImageLogoFilter.cpp
    src/image_translate/ImageOcrEngine.h src/image_translate/ImageOcrEngineInternal.h
    src/image_translate/ImageOcrEngine.cpp src/image_translate/ImageOcrEngine_WinRt.cpp
    src/image_translate/ImageOcrEngine_Onnx.cpp src/image_translate/ImageOcrEngine_Vlm.cpp
    src/image_translate/ImageInpainter.h src/image_translate/ImageInpainterInternal.h
    src/image_translate/ImageInpainter.cpp src/image_translate/ImageInpainter_Lama.cpp
    src/image_translate/ImageInpainter_Style.cpp
    src/image_translate/ImageTextRenderer.h src/image_translate/ImageTextRenderer.cpp
    src/image_translate/RpgMakerCrypto.h src/image_translate/RpgMakerCrypto.cpp
    src/image_translate/GameImageScanner.h src/image_translate/GameImageScanner.cpp
    src/image_translate/ImageBatchTranslator.h src/image_translate/ImageBatchTranslatorInternal.h
    src/image_translate/ImageBatchTranslator.cpp src/image_translate/ImageBatchTranslator_Llm.cpp
    src/image_translate/ImageBatchTranslator_Single.cpp src/image_translate/ImageBatchTranslator_Apply.cpp
    src/image_translate/ImageTranslateTab.h
    src/image_translate/ImageTranslateTab.cpp src/image_translate/ImageTranslateTab_Actions.cpp
    src/GameHostInspector.h src/GameHostInspector.cpp
    src/GameWindowCapture.h src/GameWindowCapture.cpp
    src/AppVersion.h
    src/LlmApi.h src/LlmApi.cpp
    src/AgentContext.h src/AgentContext.cpp
    src/Theme.h src/Theme.cpp
    src/UpdateChecker.h src/UpdateChecker.cpp
    src/UpdateApplyHelper.h src/UpdateApplyHelper.cpp
)
