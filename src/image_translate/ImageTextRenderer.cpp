#include "image_translate/ImageTextRenderer.h"

#include "foundation/AppPaths.h"

#include <QCoreApplication>
#include <QFileInfo>
#include <QFont>
#include <QFontDatabase>
#include <QFontMetricsF>
#include <QGuiApplication>
#include <QHash>
#include <QMetaObject>
#include <QPainter>
#include <QPainterPath>
#include <QPen>
#include <QTextLayout>
#include <QTextOption>
#include <QThread>
#include <algorithm>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <memory>
#include <mutex>

namespace imgtr {

namespace {

std::mutex g_fontMutex;
bool g_fontInitialized = false;
QStringList g_cachedFamilies;
QHash<QString, QString> g_resolvedCache;

struct FontInitWaitState {
    std::mutex m;
    std::condition_variable cv;
    bool done = false;
    QStringList families;
};

struct FontInitNotifyGuard {
    std::shared_ptr<FontInitWaitState> state;
    explicit FontInitNotifyGuard(std::shared_ptr<FontInitWaitState> s)
        : state(std::move(s)) {}
    ~FontInitNotifyGuard()
    {
        if (!state)
            return;
        {
            std::lock_guard<std::mutex> lk(state->m);
            state->done = true;
        }
        state->cv.notify_all();
    }
};

QStringList loadBundledFontAndQueryFamiliesOnGuiThread()
{
    static bool s_registered = false;
    if (!s_registered) {
        s_registered = true;
        if (!QFontDatabase::families().contains(QStringLiteral("Maple Mono NF CN"), Qt::CaseInsensitive)) {
            QString fontPath = agt::paths::findToolFile(QStringLiteral("fonts/MapleMono-NF-CN-Regular.ttf"));
            if (fontPath.isEmpty()) {
                const QString appDir = QCoreApplication::applicationDirPath();
                for (const QString &cand : {
                         appDir + QStringLiteral("/fonts/MapleMono-NF-CN-Regular.ttf"),
                         appDir + QStringLiteral("/MapleMono-NF-CN-Regular.ttf"),
                         QStringLiteral("fonts/MapleMono-NF-CN-Regular.ttf")}) {
                    if (QFileInfo::exists(cand) && QFileInfo(cand).isFile()) {
                        fontPath = cand;
                        break;
                    }
                }
            }
            if (!fontPath.isEmpty())
                QFontDatabase::addApplicationFont(fontPath);
        }
    }
    return QFontDatabase::families();
}

QString resolveFromFamilyList(const QStringList &installed, const QString &preferredFontFamily)
{
    QStringList candidates;
    if (!preferredFontFamily.trimmed().isEmpty())
        candidates.append(preferredFontFamily.trimmed());
    candidates << QStringLiteral("Maple Mono NF CN")
               << QStringLiteral("Microsoft YaHei UI")
               << QStringLiteral("Microsoft YaHei")
               << QStringLiteral("SimHei")
               << QStringLiteral("Noto Sans CJK SC");

    for (const QString &cand : candidates) {
        for (const QString &fam : installed) {
            if (fam.compare(cand, Qt::CaseInsensitive) == 0)
                return fam;
        }
    }
    return QStringLiteral("Microsoft YaHei UI");
}

QString ensureBundledFontAndResolveFamily(const QString &preferredFontFamily)
{
    const QString cacheKey = preferredFontFamily.trimmed().toLower();
    {
        std::lock_guard<std::mutex> lock(g_fontMutex);
        if (g_fontInitialized) {
            const auto it = g_resolvedCache.constFind(cacheKey);
            if (it != g_resolvedCache.constEnd())
                return it.value();
            const QString resolved = resolveFromFamilyList(g_cachedFamilies, preferredFontFamily);
            g_resolvedCache.insert(cacheKey, resolved);
            return resolved;
        }
    }

    QGuiApplication *app = qobject_cast<QGuiApplication *>(QCoreApplication::instance());
    if (!app)
        return QStringLiteral("Microsoft YaHei UI");

    QStringList families;
    if (QThread::currentThread() == app->thread()) {
        families = loadBundledFontAndQueryFamiliesOnGuiThread();
    } else {
        if (QCoreApplication::closingDown())
            return QStringLiteral("Microsoft YaHei UI");

        // Never call QFontDatabase directly from worker threads; marshal asynchronously with bounded wait.
        auto state = std::make_shared<FontInitWaitState>();
        const bool invoked = QMetaObject::invokeMethod(
            app,
            [guard = std::make_shared<FontInitNotifyGuard>(state)]() {
                QStringList fams = loadBundledFontAndQueryFamiliesOnGuiThread();
                {
                    std::lock_guard<std::mutex> lk(guard->state->m);
                    guard->state->families = std::move(fams);
                    guard->state->done = true;
                }
                guard->state->cv.notify_all();
            },
            Qt::QueuedConnection);
        if (!invoked)
            return QStringLiteral("Microsoft YaHei UI");

        std::unique_lock<std::mutex> lk(state->m);
        const bool finished = state->cv.wait_for(
            lk, std::chrono::milliseconds(150), [&] { return state->done; });
        if (!finished || state->families.isEmpty())
            return QStringLiteral("Microsoft YaHei UI");
        families = std::move(state->families);
    }

    std::lock_guard<std::mutex> lock(g_fontMutex);
    if (!g_fontInitialized && !families.isEmpty()) {
        g_cachedFamilies = std::move(families);
        g_fontInitialized = true;
    }
    if (!g_fontInitialized)
        return QStringLiteral("Microsoft YaHei UI");

    const auto it = g_resolvedCache.constFind(cacheKey);
    if (it != g_resolvedCache.constEnd())
        return it.value();
    const QString resolved = resolveFromFamilyList(g_cachedFamilies, preferredFontFamily);
    g_resolvedCache.insert(cacheKey, resolved);
    return resolved;
}

struct HorizontalLayoutPlan {
    int pixelSize = 12;
    int stretch = 100;
    QStringList lines;
    QVector<double> lineWidths;
    double lineHeight = 14.0;
    double ascent = 11.0;
    double maxLineWidth = 0.0;
    double totalHeight = 14.0;
    bool fits = false;
};

HorizontalLayoutPlan layoutHorizontalText(const QString &text,
                                          const QString &fontFamily,
                                          int pixelSize,
                                          bool bold,
                                          double availW,
                                          double availH,
                                          bool tightSpacing = false,
                                          int stretchPercent = 100)
{
    HorizontalLayoutPlan plan;
    plan.pixelSize = pixelSize;
    plan.stretch = stretchPercent;

    QFont font(fontFamily);
    font.setPixelSize(pixelSize);
    font.setBold(bold);
    if (stretchPercent != 100)
        font.setStretch(stretchPercent);
    font.setStyleStrategy(QFont::PreferAntialias);

    const QFontMetricsF fm(font);
    const double leading = tightSpacing ? std::max(0.0, double(pixelSize) * 0.05)
                                        : std::max(1.0, double(pixelSize) * 0.14);
    plan.ascent = fm.ascent();
    if (tightSpacing) {
        plan.lineHeight = std::min(fm.height() + leading,
                                   std::max(double(pixelSize) * 1.05, fm.ascent() + 1.0));
    } else {
        plan.lineHeight = fm.height() + leading;
    }

    QTextOption opt;
    opt.setWrapMode(QTextOption::WrapAtWordBoundaryOrAnywhere);

    const QStringList paragraphs = text.split(QLatin1Char('\n'));
    double maxLineW = 0.0;

    for (const QString &para : paragraphs) {
        if (para.isEmpty()) {
            plan.lines.append(QString());
            plan.lineWidths.append(0.0);
            continue;
        }
        QTextLayout layout(para, font);
        layout.setTextOption(opt);
        layout.beginLayout();
        while (true) {
            QTextLine line = layout.createLine();
            if (!line.isValid())
                break;
            line.setLineWidth(std::max(4.0, availW));
            const QString seg = para.mid(line.textStart(), line.textLength());
            const double w = fm.horizontalAdvance(seg);
            plan.lines.append(seg);
            plan.lineWidths.append(w);
            maxLineW = std::max(maxLineW, w);
        }
        layout.endLayout();
    }

    if (plan.lines.isEmpty()) {
        plan.lines.append(text);
        plan.lineWidths.append(fm.horizontalAdvance(text));
        maxLineW = plan.lineWidths.first();
    }

    plan.maxLineWidth = maxLineW;
    if (tightSpacing) {
        const double lastLineH = std::min(fm.height(),
                                          std::max(double(pixelSize) * 1.05, fm.ascent() + fm.descent() * 0.6));
        plan.totalHeight = (plan.lines.size() > 1)
                               ? (double(plan.lines.size() - 1) * plan.lineHeight + lastLineH)
                               : lastLineH;
    } else {
        plan.totalHeight = double(plan.lines.size()) * plan.lineHeight - leading;
    }
    plan.fits = (maxLineW <= availW + 0.5) && (plan.totalHeight <= availH + 0.5);
    return plan;
}

HorizontalLayoutPlan findBestHorizontalLayout(const QString &text,
                                              const QString &fontFamily,
                                              bool bold,
                                              const QRect &drawRect,
                                              bool multiLineHint)
{
    const double availW = std::max(6.0, double(drawRect.width()));
    const double availH = std::max(6.0, double(drawRect.height()));

    const int minPx = std::min(6, std::max(4, static_cast<int>(std::floor(availH * 0.7))));
    const double heightFactor = multiLineHint ? 0.55 : 0.84;
    const int maxPx = std::clamp(
        static_cast<int>(std::round(availH * heightFactor)),
        minPx,
        std::min(96, std::max(minPx, drawRect.height())));

    auto searchRange = [&](int loInit, int hiInit, bool tight, int stretch) -> HorizontalLayoutPlan {
        int lo = loInit;
        int hi = hiInit;
        HorizontalLayoutPlan best = layoutHorizontalText(text, fontFamily, lo, bold, availW, availH, tight, stretch);
        while (lo <= hi) {
            const int mid = lo + (hi - lo) / 2;
            HorizontalLayoutPlan cand = layoutHorizontalText(text, fontFamily, mid, bold, availW, availH, tight, stretch);
            if (cand.fits) {
                best = std::move(cand);
                lo = mid + 1;
            } else {
                hi = mid - 1;
            }
        }
        return best;
    };

    const int normalLo = std::min(maxPx, 8);
    HorizontalLayoutPlan best = searchRange(normalLo, maxPx, false, 100);
    if (best.fits && best.pixelSize >= 8)
        return best;

    // Descend smoothly down to 6px with tight 1.05 line spacing when 8px normal spacing overflows
    const int tightHi = std::min(maxPx, 9);
    HorizontalLayoutPlan tightBest = searchRange(minPx, std::max(minPx, tightHi), true, 100);
    if (tightBest.fits)
        return tightBest;

    // Prefer compact multi-line stretch before falling back to tighter line-height / gentle fit
    for (const int stretch : {85, 75}) {
        HorizontalLayoutPlan compact = searchRange(minPx, std::min(maxPx, 7), true, stretch);
        if (compact.fits)
            return compact;
        if (compact.totalHeight < tightBest.totalHeight || compact.maxLineWidth < tightBest.maxLineWidth)
            tightBest = std::move(compact);
    }

    if (tightBest.lines.size() > 1 && tightBest.totalHeight > availH + 0.5) {
        const double compactLh = std::max(double(tightBest.pixelSize) * 0.88,
                                          (availH - double(tightBest.pixelSize) * 0.85) / double(tightBest.lines.size() - 1));
        if (compactLh < tightBest.lineHeight) {
            tightBest.lineHeight = compactLh;
            tightBest.totalHeight = double(tightBest.lines.size() - 1) * compactLh + double(tightBest.pixelSize) * 0.9;
            tightBest.fits = (tightBest.maxLineWidth <= availW + 0.5) && (tightBest.totalHeight <= availH + 0.5);
        }
    }
    return tightBest;
}

struct VerticalLayoutPlan {
    int pixelSize = 12;
    QVector<QString> columns; // right-to-left
    double colStep = 14.0;
    double rowStep = 14.0;
    double neededW = 14.0;
    double neededH = 14.0;
    bool fits = false;
};

VerticalLayoutPlan layoutVerticalText(const QString &text,
                                      int pixelSize,
                                      double availW,
                                      double availH,
                                      bool tightSpacing = false)
{
    VerticalLayoutPlan plan;
    plan.pixelSize = pixelSize;
    plan.rowStep = double(pixelSize) * (tightSpacing ? 1.02 : 1.06);
    plan.colStep = double(pixelSize) * (tightSpacing ? 1.06 : 1.15);

    const int charsPerCol = std::max(1, static_cast<int>(std::floor((availH + 0.5) / plan.rowStep)));
    const QStringList explicitCols = text.split(QLatin1Char('\n'));

    for (const QString &colStr : explicitCols) {
        if (colStr.isEmpty())
            continue;
        for (int pos = 0; pos < colStr.size(); pos += charsPerCol)
            plan.columns.append(colStr.mid(pos, charsPerCol));
    }
    if (plan.columns.isEmpty())
        plan.columns.append(text);

    plan.neededW = double(plan.columns.size()) * plan.colStep;
    int maxChars = 0;
    for (const QString &c : plan.columns)
        maxChars = std::max(maxChars, static_cast<int>(c.size()));
    plan.neededH = double(maxChars) * plan.rowStep;
    plan.fits = (plan.neededW <= availW + 0.5) && (plan.neededH <= availH + 0.5);
    return plan;
}

VerticalLayoutPlan findBestVerticalLayout(const QString &text, const QRect &drawRect)
{
    const double availW = std::max(6.0, double(drawRect.width()));
    const double availH = std::max(6.0, double(drawRect.height()));

    const int minPx = std::min(6, std::max(4, static_cast<int>(std::floor(availW * 0.6))));
    const int maxPx = std::clamp(
        static_cast<int>(std::round(availW * 0.84)),
        minPx,
        std::min(96, std::max(minPx, drawRect.width())));

    auto searchRange = [&](int loInit, int hiInit, bool tight) -> VerticalLayoutPlan {
        int lo = loInit;
        int hi = hiInit;
        VerticalLayoutPlan best = layoutVerticalText(text, lo, availW, availH, tight);
        while (lo <= hi) {
            const int mid = lo + (hi - lo) / 2;
            VerticalLayoutPlan cand = layoutVerticalText(text, mid, availW, availH, tight);
            if (cand.fits) {
                best = std::move(cand);
                lo = mid + 1;
            } else {
                hi = mid - 1;
            }
        }
        return best;
    };

    VerticalLayoutPlan best = searchRange(std::min(maxPx, 8), maxPx, false);
    if (best.fits && best.pixelSize >= 8)
        return best;

    VerticalLayoutPlan tightBest = searchRange(minPx, std::max(minPx, std::min(maxPx, 9)), true);
    return tightBest.fits ? tightBest : best;
}

bool needsRotateInVertical(QChar ch)
{
    const ushort u = ch.unicode();
    return u == u'(' || u == u')' || u == u'[' || u == u']' || u == u'{' || u == u'}'
           || u == 0x300C || u == 0x300D || u == 0x300E || u == 0x300F
           || u == 0x3010 || u == 0x3011 || u == 0xFF08 || u == 0xFF09
           || u == 0x2014 || u == 0x2026 || u == u'-' || u == 0xFF5E;
}

void drawTextIntoScratch(QImage &scratchPremul,
                         const QRect &regionRect,
                         const OcrTextBlock &block,
                         const TextStyleSample &style,
                         const QString &fontFamily)
{
    const QRect targetBase = block.bbox.intersected(regionRect);
    const int padMargin = style.needsOutline ? 2 : 1;
    QRect baseRect = targetBase;
    if (baseRect.width() <= 0 || baseRect.height() <= 0)
        baseRect = regionRect;

    const QRect safeBounds = regionRect.adjusted(padMargin, padMargin, -padMargin, -padMargin);
    if (safeBounds.isValid()) {
        const QRect clippedBase = baseRect.intersected(safeBounds);
        baseRect = clippedBase.isValid() ? clippedBase : safeBounds;
    } else {
        baseRect = regionRect;
    }

    const QRect baseLocal = baseRect.translated(-regionRect.topLeft());
    const QRect fullLocal(QPoint(0, 0), regionRect.size());
    const bool isVertical = block.vertical
                            || (block.bbox.height() > block.bbox.width() * 1.6 && block.translatedText.size() >= 2);

    QPainter p(&scratchPremul);
    p.setRenderHint(QPainter::Antialiasing, true);
    p.setRenderHint(QPainter::TextAntialiasing, true);
    p.setClipRect(scratchPremul.rect());

    QColor fg = style.textColor.isValid() ? style.textColor : QColor(255, 255, 255);
    fg.setAlpha(255);
    QColor outline = style.outlineColor.isValid() ? style.outlineColor : QColor(16, 16, 22);
    outline.setAlpha(235);

    if (isVertical) {
        QRect localRect = baseLocal;
        VerticalLayoutPlan vplan = findBestVerticalLayout(block.translatedText, localRect);
        if ((!vplan.fits || vplan.pixelSize < 10) && fullLocal != localRect) {
            const VerticalLayoutPlan expandedPlan = findBestVerticalLayout(block.translatedText, fullLocal);
            if ((expandedPlan.fits && (!vplan.fits || expandedPlan.pixelSize > vplan.pixelSize))
                || !vplan.fits) {
                localRect = fullLocal;
                vplan = expandedPlan;
            }
        }

        const bool bold = style.transparentBgSprite || (vplan.pixelSize >= 26);
        QFont font(fontFamily);
        font.setPixelSize(vplan.pixelSize);
        font.setBold(bold);
        font.setStyleStrategy(QFont::PreferAntialias);
        const QFontMetricsF fm(font);

        const double totalColsW = double(vplan.columns.size()) * vplan.colStep;
        const double startRightX = double(localRect.right()) + 1.0
                                   - std::max(0.0, (double(localRect.width()) - totalColsW) * 0.5);
        const double strokeW = std::clamp(double(vplan.pixelSize) * 0.14, 1.0, 4.0);

        if (!vplan.fits) {
            const double sx = std::min(1.0, double(localRect.width()) / std::max(1.0, vplan.neededW));
            const double sy = std::min(1.0, double(localRect.height()) / std::max(1.0, vplan.neededH));
            if (sx < 0.99 || sy < 0.99) {
                p.translate(localRect.topRight() + QPointF(1.0, 0.0));
                p.scale(sx, sy);
                p.translate(-(localRect.topRight() + QPointF(1.0, 0.0)));
            }
        }

        QPainterPath path;
        for (int c = 0; c < vplan.columns.size(); ++c) {
            const double colCenterX = startRightX - (double(c) + 0.5) * vplan.colStep;
            const QString &colStr = vplan.columns.at(c);
            for (int r = 0; r < colStr.size(); ++r) {
                const QString chStr = colStr.mid(r, 1);
                const double cellCenterY = double(localRect.top()) + (double(r) + 0.5) * vplan.rowStep;
                const double cw = fm.horizontalAdvance(chStr);
                const double baseOffset = (fm.ascent() - fm.descent()) * 0.5;

                if (needsRotateInVertical(chStr.at(0))) {
                    QPainterPath chPath;
                    chPath.addText(-cw * 0.5, baseOffset, font, chStr);
                    QTransform xf;
                    xf.translate(colCenterX, cellCenterY);
                    xf.rotate(90.0);
                    path.addPath(xf.map(chPath));
                } else {
                    path.addText(colCenterX - cw * 0.5, cellCenterY + baseOffset, font, chStr);
                }
            }
        }

        if (style.needsOutline) {
            p.strokePath(path, QPen(outline, strokeW, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
            p.fillPath(path, fg);
        } else {
            p.fillPath(path, fg);
        }
        return;
    }

    QRect localRect = baseLocal;
    bool multiLineHint = block.text.contains(QLatin1Char('\n')) || localRect.height() >= 60;
    HorizontalLayoutPlan prelimPlan = findBestHorizontalLayout(
        block.translatedText, fontFamily, style.transparentBgSprite, localRect, multiLineHint);
    if ((!prelimPlan.fits || prelimPlan.pixelSize < 10) && fullLocal != localRect) {
        const bool fullMultiHint = block.text.contains(QLatin1Char('\n')) || fullLocal.height() >= 60;
        const HorizontalLayoutPlan expandedPlan = findBestHorizontalLayout(
            block.translatedText, fontFamily, style.transparentBgSprite, fullLocal, fullMultiHint);
        if ((expandedPlan.fits && (!prelimPlan.fits || expandedPlan.pixelSize > prelimPlan.pixelSize))
            || !prelimPlan.fits) {
            localRect = fullLocal;
            multiLineHint = fullMultiHint;
            prelimPlan = expandedPlan;
        }
    }

    const bool bold = style.transparentBgSprite || (prelimPlan.pixelSize >= 24);
    const HorizontalLayoutPlan hplan = bold
                                           ? findBestHorizontalLayout(block.translatedText, fontFamily, true, localRect, multiLineHint)
                                           : prelimPlan;

    QFont font(fontFamily);
    font.setPixelSize(hplan.pixelSize);
    font.setBold(bold);
    if (hplan.stretch != 100)
        font.setStretch(hplan.stretch);
    font.setStyleStrategy(QFont::PreferAntialias);

    const double topY = double(localRect.top()) + std::max(0.0, (double(localRect.height()) - hplan.totalHeight) * 0.5);
    const bool centerSingleLine = (hplan.lines.size() == 1) && style.transparentBgSprite;
    const double strokeW = std::clamp(double(hplan.pixelSize) * 0.14, 1.0, 4.0);

    if (!hplan.fits) {
        const double sx = std::min(1.0, double(localRect.width()) / std::max(1.0, hplan.maxLineWidth));
        const double sy = std::min(1.0, double(localRect.height()) / std::max(1.0, hplan.totalHeight));
        if (sx < 0.99 || sy < 0.99) {
            p.translate(localRect.topLeft());
            p.scale(sx, sy);
            p.translate(-localRect.topLeft());
        }
    }

    if (style.needsOutline) {
        QPainterPath path;
        for (int i = 0; i < hplan.lines.size(); ++i) {
            const double lw = hplan.lineWidths.at(i);
            const double x = centerSingleLine
                                 ? (double(localRect.left()) + std::max(0.0, (double(localRect.width()) - lw) * 0.5))
                                 : double(localRect.left());
            const double baselineY = topY + double(i) * hplan.lineHeight + hplan.ascent;
            path.addText(x, baselineY, font, hplan.lines.at(i));
        }
        p.strokePath(path, QPen(outline, strokeW, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
        p.fillPath(path, fg);
    } else {
        p.setFont(font);
        p.setPen(fg);
        for (int i = 0; i < hplan.lines.size(); ++i) {
            const double lw = hplan.lineWidths.at(i);
            const double x = centerSingleLine
                                 ? (double(localRect.left()) + std::max(0.0, (double(localRect.width()) - lw) * 0.5))
                                 : double(localRect.left());
            const double baselineY = topY + double(i) * hplan.lineHeight + hplan.ascent;
            p.drawText(QPointF(x, baselineY), hplan.lines.at(i));
        }
    }
}

void compositeScratchIntoRegion(const QImage &origArgb32,
                                QImage &outArgb32,
                                const QImage &scratchPremul,
                                const QRect &regionRect,
                                bool transparentBgSprite)
{
    const QImage scratchArgb32 = scratchPremul.convertToFormat(QImage::Format_ARGB32);
    const int w = regionRect.width();
    const int h = regionRect.height();

    for (int ly = 0; ly < h; ++ly) {
        const int y = regionRect.top() + ly;
        const QRgb *origRow = reinterpret_cast<const QRgb *>(origArgb32.constScanLine(y));
        const QRgb *srcRow = reinterpret_cast<const QRgb *>(scratchArgb32.constScanLine(ly));
        QRgb *dstRow = reinterpret_cast<QRgb *>(outArgb32.scanLine(y));

        for (int lx = 0; lx < w; ++lx) {
            const QRgb sp = srcRow[lx];
            const int sa = qAlpha(sp);
            if (sa == 0)
                continue;

            const int x = regionRect.left() + lx;
            const QRgb dp = dstRow[x];

            if (!transparentBgSprite) {
                // Case 1 panel: blend RGB cleanly and preserve exact original pixel alpha
                const int origAlpha = qAlpha(origRow[x]);
                if (origAlpha == 0)
                    continue;
                const int invA = 255 - sa;
                const int outR = (qRed(sp) * sa + qRed(dp) * invA + 127) / 255;
                const int outG = (qGreen(sp) * sa + qGreen(dp) * invA + 127) / 255;
                const int outB = (qBlue(sp) * sa + qBlue(dp) * invA + 127) / 255;
                dstRow[x] = qRgba(
                    std::clamp(outR, 0, 255),
                    std::clamp(outG, 0, 255),
                    std::clamp(outB, 0, 255),
                    origAlpha);
            } else {
                // Case 2 transparent sprite: Porter-Duff SourceOver in unpremultiplied ARGB32
                const int da = qAlpha(dp);
                if (da == 0 || sa == 255) {
                    dstRow[x] = sp;
                } else {
                    const int outA = sa + ((da * (255 - sa) + 127) / 255);
                    if (outA <= 0) {
                        dstRow[x] = qRgba(0, 0, 0, 0);
                    } else {
                        const int numR = qRed(sp) * sa * 255 + qRed(dp) * da * (255 - sa);
                        const int numG = qGreen(sp) * sa * 255 + qGreen(dp) * da * (255 - sa);
                        const int numB = qBlue(sp) * sa * 255 + qBlue(dp) * da * (255 - sa);
                        const int denom = outA * 255;
                        dstRow[x] = qRgba(
                            std::clamp((numR + denom / 2) / denom, 0, 255),
                            std::clamp((numG + denom / 2) / denom, 0, 255),
                            std::clamp((numB + denom / 2) / denom, 0, 255),
                            std::clamp(outA, 0, 255));
                    }
                }
            }
        }
    }
}

} // namespace

void ImageTextRenderer::warmupFonts()
{
    ensureBundledFontAndResolveFamily(QStringLiteral("Maple Mono NF CN"));
}

QString ImageTextRenderer::resolveFontFamily(const QString &preferredFontFamily)
{
    return ensureBundledFontAndResolveFamily(preferredFontFamily);
}

QImage ImageTextRenderer::renderTranslatedBlocks(const QImage &origArgb32,
                                                 const QImage &inpaintedArgb32,
                                                 const QVector<OcrTextBlock> &blocks,
                                                 const QVector<InpaintedBlockContext> &contexts,
                                                 const QString &preferredFontFamily)
{
    if (origArgb32.isNull())
        return {};

    const QImage orig = (origArgb32.format() == QImage::Format_ARGB32)
                            ? origArgb32
                            : origArgb32.convertToFormat(QImage::Format_ARGB32);

    QImage result;
    if (!inpaintedArgb32.isNull() && inpaintedArgb32.size() == orig.size()) {
        result = (inpaintedArgb32.format() == QImage::Format_ARGB32)
                     ? inpaintedArgb32.copy()
                     : inpaintedArgb32.convertToFormat(QImage::Format_ARGB32);
    } else {
        result = orig.copy();
    }

    const QString fontFamily = resolveFontFamily(preferredFontFamily);
    const int count = std::min(blocks.size(), contexts.size());
    const QRect imgRect = orig.rect();

    for (int i = 0; i < count; ++i) {
        const OcrTextBlock &block = blocks.at(i);
        const InpaintedBlockContext &ctx = contexts.at(i);
        if (block.skipped || block.translatedText.trimmed().isEmpty())
            continue;
        const QRect regionRect = ctx.regionRect.intersected(imgRect);
        if (!regionRect.isValid() || regionRect.width() <= 0 || regionRect.height() <= 0)
            continue;

        QImage scratch(regionRect.size(), QImage::Format_ARGB32_Premultiplied);
        scratch.fill(Qt::transparent);
        drawTextIntoScratch(scratch, regionRect, block, ctx.style, fontFamily);
        compositeScratchIntoRegion(orig, result, scratch, regionRect, ctx.style.transparentBgSprite);
    }

    return result;
}

ImageRenderResult ImageTextRenderer::renderTranslatedImage(const QImage &srcImage,
                                                           const QVector<OcrTextBlock> &blocks,
                                                           const InpaintOptions &inpaintOpts,
                                                           const QString &preferredFontFamily)
{
    const std::atomic<bool> neverCancel{false};
    return renderTranslatedImage(srcImage, blocks, inpaintOpts, preferredFontFamily, neverCancel);
}

ImageRenderResult ImageTextRenderer::renderTranslatedImage(const QImage &srcImage,
                                                           const QVector<OcrTextBlock> &blocks,
                                                           const InpaintOptions &inpaintOpts,
                                                           const QString &preferredFontFamily,
                                                           const std::atomic<bool> &cancelFlag)
{
    ImageRenderResult res;
    if (cancelFlag.load()) {
        res.error = QStringLiteral("Cancelled");
        return res;
    }
    if (srcImage.isNull() || srcImage.width() <= 0 || srcImage.height() <= 0) {
        res.error = QStringLiteral("Invalid or empty source image");
        return res;
    }

    const QImage origArgb32 = (srcImage.format() == QImage::Format_ARGB32)
                                  ? srcImage
                                  : srcImage.convertToFormat(QImage::Format_ARGB32);

    QImage inpainted;
    QVector<InpaintedBlockContext> contexts;
    if (!ImageInpainter::inpaintBlocks(origArgb32, blocks, inpainted, contexts, inpaintOpts, cancelFlag)) {
        res.error = cancelFlag.load()
                        ? QStringLiteral("Cancelled")
                        : QStringLiteral("Image inpainting failed");
        return res;
    }

    if (cancelFlag.load()) {
        res.error = QStringLiteral("Cancelled");
        return res;
    }

    res.image = renderTranslatedBlocks(origArgb32, inpainted, blocks, contexts, preferredFontFamily);
    for (int i = 0; i < std::min(blocks.size(), contexts.size()); ++i) {
        const InpaintedBlockContext &ctx = contexts.at(i);
        if (!ctx.regionRect.isValid() || blocks[i].skipped || blocks[i].translatedText.trimmed().isEmpty())
            continue;
        ++res.renderedBlocks;
        switch (ctx.method) {
        case InpaintMethod::OnnxLama:
            ++res.usedLamaBlocks;
            break;
        case InpaintMethod::FlatGradient:
            ++res.usedFlatBlocks;
            break;
        case InpaintMethod::HarmonicDiffusion:
            ++res.usedDiffusionBlocks;
            break;
        case InpaintMethod::SpriteClear:
        case InpaintMethod::None:
            break;
        }
    }
    return res;
}

} // namespace imgtr
