#include "image_translate/ImageLogoFilter.h"

#include <QFileInfo>
#include <QStringList>
#include <algorithm>
#include <cmath>

namespace imgtr {

namespace {

bool isUiPanelFileName(const QString &baseName)
{
    static const char *const kUiWords[] = {
        "help", "tutorial", "guide", "manual", "intro", "menu", "panel",
        "setting", "config", "status", "info", "credit", "howto", "rule",
        "key", "control", "dialog", "window", "frame", "ui"
    };
    for (const char *w : kUiWords) {
        if (baseName.contains(QLatin1String(w), Qt::CaseInsensitive))
            return true;
    }
    return false;
}

bool isCjkOrKanaCodepoint(ushort u)
{
    return (u >= 0x2E80 && u <= 0x9FFF)
           || (u >= 0xAC00 && u <= 0xD7AF)
           || (u >= 0xF900 && u <= 0xFAFF)
           || (u >= 0xFF00 && u <= 0xFFEF);
}

double estimateBlockLineHeight(const OcrTextBlock &b)
{
    const double bw = double(b.bbox.width());
    const double bh = double(b.bbox.height());
    const QString trimmed = b.text.trimmed();
    const int charCount = trimmed.size();
    const bool isVertical = b.vertical || (bh > bw * 1.6 && charCount >= 2);
    if (isVertical)
        return bw;

    const QStringList explicitParts = trimmed.split(QLatin1Char('\n'), Qt::SkipEmptyParts);
    const int explicitLines = std::max(1, static_cast<int>(explicitParts.size()));

    int estWrappedLines = 1;
    if (charCount >= 12) {
        double effChars = 0.0;
        for (const QChar ch : trimmed) {
            if (ch.isSpace())
                effChars += 0.35;
            else if (isCjkOrKanaCodepoint(ch.unicode()))
                effChars += 1.0;
            else
                effChars += 0.55;
        }
        const double areaLines = std::sqrt(std::max(1.0, effChars * bh / std::max(1.0, bw)));
        estWrappedLines = std::max(1, static_cast<int>(std::floor(areaLines)));
    }
    const int estLines = std::max(explicitLines, estWrappedLines);
    return bh / double(estLines);
}

bool isTinyArtFragmentText(const QString &text)
{
    const QString trimmed = text.trimmed();
    int cjkCount = 0;
    int alnumCount = 0;
    for (const QChar ch : trimmed) {
        if (ch.isSpace())
            continue;
        if (isCjkOrKanaCodepoint(ch.unicode()))
            ++cjkCount;
        else if (ch.isLetterOrNumber())
            ++alnumCount;
    }
    if (cjkCount > 0)
        return cjkCount <= 1 && alnumCount == 0;
    return alnumCount <= 3;
}

} // namespace

bool ImageLogoFilter::hasTranslatableText(const QString &text)
{
    for (const QChar ch : text) {
        if (ch.isLetter())
            return true;
    }
    return false;
}

LogoFilterDecision ImageLogoFilter::checkPathHint(const QString &relPath)
{
    if (relPath.trimmed().isEmpty())
        return {};

    QString norm = relPath.trimmed();
    norm.replace(QLatin1Char('\\'), QLatin1Char('/'));
    const QString lower = norm.toLower();

    const QStringList segments = lower.split(QLatin1Char('/'), Qt::SkipEmptyParts);
    for (int i = 0; i + 1 < segments.size(); ++i) {
        const QString &seg = segments.at(i);
        if (seg == QLatin1String("titles1") || seg == QLatin1String("titles2")
            || seg == QLatin1String("logo") || seg == QLatin1String("logos")
            || seg == QLatin1String("splash")) {
            return {
                true,
                QStringLiteral("SkippedLogoPath"),
                QStringLiteral("Skipped title/logo directory: %1").arg(relPath)
            };
        }
    }

    const QString base = QFileInfo(lower).completeBaseName();
    if (!base.isEmpty() && !isUiPanelFileName(base)) {
        if (base == QLatin1String("logo")
            || base.startsWith(QLatin1String("logo_"))
            || base.startsWith(QLatin1String("logo-"))
            || base.endsWith(QLatin1String("_logo"))
            || base.endsWith(QLatin1String("-logo"))
            || base == QLatin1String("title")
            || base == QLatin1String("title_logo")
            || base.startsWith(QLatin1String("title_"))
            || base.startsWith(QLatin1String("title-"))) {
            return {
                true,
                QStringLiteral("SkippedLogoPath"),
                QStringLiteral("Skipped title/logo file name: %1").arg(relPath)
            };
        }
    }

    return {};
}

LogoFilterDecision ImageLogoFilter::evaluateLayout(const QSize &imageSize,
                                                   const QVector<OcrTextBlock> &blocks,
                                                   const QString &relPath)
{
    if (const LogoFilterDecision pathDecision = checkPathHint(relPath); pathDecision.isSkipped)
        return pathDecision;

    if (!imageSize.isValid() || imageSize.width() <= 0 || imageSize.height() <= 0) {
        return {
            true,
            QStringLiteral("NoTranslatableText"),
            QStringLiteral("Invalid image dimensions")
        };
    }

    QVector<OcrTextBlock> validBlocks;
    validBlocks.reserve(blocks.size());
    for (const OcrTextBlock &b : blocks) {
        if (!b.bbox.isValid() || b.bbox.height() < 8 || b.bbox.width() < 4)
            continue;
        if (!hasTranslatableText(b.text))
            continue;
        validBlocks.append(b);
    }

    if (validBlocks.isEmpty()) {
        return {
            true,
            QStringLiteral("NoTranslatableText"),
            QStringLiteral("No readable text blocks (>= 8px height) found")
        };
    }

    const double imgW = double(imageSize.width());
    const double imgH = double(imageSize.height());
    const double imgArea = imgW * imgH;

    if (validBlocks.size() <= 2) {
        double totalTextArea = 0.0;
        bool allShortFragments = true;
        for (const OcrTextBlock &b : validBlocks) {
            const double bh = double(b.bbox.height());
            const double bw = double(b.bbox.width());
            const double areaRatio = (bw * bh) / imgArea;
            totalTextArea += bw * bh;

            const double estLineH = estimateBlockLineHeight(b);
            if (estLineH >= 48.0
                && (estLineH > 0.22 * imgH || (areaRatio > 0.18 && estLineH > 0.16 * imgH))) {
                return {
                    true,
                    QStringLiteral("SkippedGiantArtText"),
                    QStringLiteral("Oversized decorative/logo text block (%1x%2 on %3x%4)")
                        .arg(b.bbox.width()).arg(b.bbox.height())
                        .arg(imageSize.width()).arg(imageSize.height())
                };
            }

            if (!isTinyArtFragmentText(b.text))
                allShortFragments = false;
        }

        if (allShortFragments && imageSize.width() >= 360 && imageSize.height() >= 280
            && (totalTextArea / imgArea) < 0.03) {
            bool alignedDialogOrMenu = false;
            if (validBlocks.size() == 2) {
                const QRect &r0 = validBlocks[0].bbox;
                const QRect &r1 = validBlocks[1].bbox;
                const int lineH = std::max(r0.height(), r1.height());
                const int gapY = (r1.top() >= r0.top()) ? (r1.top() - r0.bottom()) : (r0.top() - r1.bottom());
                const bool sameCol = (std::abs(r0.left() - r1.left()) <= 16
                                      || std::abs(r0.center().x() - r1.center().x()) <= 24)
                                     && std::abs(gapY) <= lineH * 3;
                const bool sameRow = std::abs(r0.center().y() - r1.center().y()) <= lineH;
                alignedDialogOrMenu = sameCol || sameRow;
            }
            if (!alignedDialogOrMenu) {
                return {
                    true,
                    QStringLiteral("SkippedArtFragment"),
                    QStringLiteral("Sparse short art/SFX fragment(s) on large illustration")
                };
            }
        }
    }

    return {};
}

} // namespace imgtr
