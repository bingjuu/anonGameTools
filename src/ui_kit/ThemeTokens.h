// Copyright 2026 anonGameTools contributors
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include <QColor>
#include <QMargins>

namespace agt::uikit {

struct ThemeMetrics {
    static constexpr int kPageMargin = 20;
    static constexpr int kScrollRightMargin = 14; // 14 + 6px permanent scrollbar = 20
    static constexpr int kCardPad = 16;
    static constexpr int kRowMinHeight = 44;
    static constexpr int kRowSpacing = 12;
    static constexpr int kGroupTitleGap = 6;
    static constexpr int kEmbeddedTableMinHeight = 240;
    static constexpr int kCardRadius = 12;
    static constexpr int kControlRadius = 8;
    static constexpr int kCheckRadius = 4;
};

struct PaletteTokens {
    const char *window = nullptr;
    const char *base = nullptr;
    const char *button = nullptr;
    const char *text = nullptr;
    const char *placeholder = nullptr;
    const char *mid = nullptr;
    const char *accent = nullptr;
    const char *light = nullptr;
    const char *midlight = nullptr;
    const char *link = nullptr;
    const char *dark = nullptr;
    const char *highlightedText = nullptr;
};

inline constexpr PaletteTokens kLightPaletteTokens{
    "#F5F5F7", "#FFFFFF", "#E8E8ED", "#1D1D1F", "#6E6E73", "#D2D2D7",
    "#0071E3", "#FFFFFF", "#DEDEE3", "#0068D1", "#005EBD", "#FFFFFF",
};

inline constexpr PaletteTokens kDarkPaletteTokens{
    "#000000", "#1D1D1F", "#2C2C2E", "#F5F5F7", "#A1A1A6", "#38383A",
    "#2997FF", "#636366", "#323234", "#1A8CF5", "#0B7FE6", "#FFFFFF",
};

inline constexpr const char *kToneSuccessHex = "#34C759";
inline constexpr const char *kToneWarningHex = "#FF9500";
inline constexpr const char *kToneDangerHex = "#FF3B30";

inline constexpr const char *kSyntaxLightSourceHex = "#C93400";
inline constexpr const char *kSyntaxDarkSourceHex = "#FF9F0A";
inline constexpr const char *kSyntaxEqualsHex = "#8E8E93";
inline constexpr const char *kSyntaxLightTargetHex = "#0068D1";
inline constexpr const char *kSyntaxDarkTargetHex = "#0A84FF";
inline constexpr const char *kSyntaxLightCommentHex = "#248A3D";
inline constexpr const char *kSyntaxDarkCommentHex = "#30D158";

struct SyntaxTokens {
    QColor source;
    QColor equals;
    QColor target;
    QColor comment;
};

inline const PaletteTokens &paletteTokens(bool dark)
{
    return dark ? kDarkPaletteTokens : kLightPaletteTokens;
}

inline SyntaxTokens syntaxTokens(bool dark)
{
    return SyntaxTokens{
        QColor(QLatin1String(dark ? kSyntaxDarkSourceHex : kSyntaxLightSourceHex)),
        QColor(QLatin1String(kSyntaxEqualsHex)),
        QColor(QLatin1String(dark ? kSyntaxDarkTargetHex : kSyntaxLightTargetHex)),
        QColor(QLatin1String(dark ? kSyntaxDarkCommentHex : kSyntaxLightCommentHex)),
    };
}

} // namespace agt::uikit
