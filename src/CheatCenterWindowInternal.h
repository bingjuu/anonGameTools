#pragma once

namespace cheatcenter_detail {

inline constexpr int kSpeedPresets[] = {25, 50, 100, 200, 400}; // 倍率 ×0.01

// 翻译行状态只用短词 [中文, English]，下标即 CheatCenterWindow::TranslationWord
inline constexpr const char *kTranslationWords[][2] = {
    {"未连接", "Not connected"},
    {"确认中…", "Checking…"},
    {"已开启", "On"},
    {"已关闭", "Off"},
    {"状态未知", "Unknown"},
    {"未部署翻译插件", "Not deployed"}
};

} // namespace cheatcenter_detail
