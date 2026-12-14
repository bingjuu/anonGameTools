#include "detail/ImageOcrEngineInternal.h"

#include <QRect>
#include <QStringList>
#include <QVector>
#include <algorithm>
#include <cmath>
#include <cstring>
#include <string>

#ifdef Q_OS_WIN
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <roapi.h>
#include <robuffer.h>
#include <winstring.h>
#include <wrl/client.h>
#include <wrl/implements.h>
#include <windows.foundation.h>
#include <windows.foundation.collections.h>
#include <windows.globalization.h>
#include <windows.graphics.imaging.h>
#include <windows.media.ocr.h>
#include <windows.storage.streams.h>
#endif

namespace imgtr::ocr_detail {

#ifdef Q_OS_WIN
namespace {

struct RoInitGuard {
    HRESULT hr = S_OK;
    bool shouldUninit = false;

    RoInitGuard()
    {
        hr = RoInitialize(RO_INIT_MULTITHREADED);
        shouldUninit = (hr == S_OK || hr == S_FALSE);
    }
    ~RoInitGuard()
    {
        if (shouldUninit)
            RoUninitialize();
    }
    bool usable() const { return SUCCEEDED(hr) || hr == RPC_E_CHANGED_MODE; }
};

class HStringRef {
public:
    explicit HStringRef(const wchar_t *str)
    {
        const UINT32 len = str ? static_cast<UINT32>(wcslen(str)) : 0;
        m_hr = WindowsCreateStringReference(str ? str : L"", len, &m_header, &m_hstr);
    }
    explicit HStringRef(const std::wstring &str)
    {
        m_hr = WindowsCreateStringReference(str.c_str(), static_cast<UINT32>(str.size()), &m_header, &m_hstr);
    }
    HStringRef(const HStringRef &) = delete;
    HStringRef &operator=(const HStringRef &) = delete;

    bool ok() const { return SUCCEEDED(m_hr); }
    HSTRING get() const { return m_hstr; }

private:
    HSTRING_HEADER m_header{};
    HSTRING m_hstr = nullptr;
    HRESULT m_hr = E_FAIL;
};

QString hstringToQString(HSTRING hstr)
{
    if (!hstr)
        return {};
    UINT32 len = 0;
    const wchar_t *raw = WindowsGetStringRawBuffer(hstr, &len);
    return raw ? QString::fromWCharArray(raw, static_cast<int>(len)) : QString();
}

bool isCjkOrKanaChar(QChar ch)
{
    const ushort u = ch.unicode();
    return (u >= 0x3000 && u <= 0x30FF)
           || (u >= 0x3400 && u <= 0x4DBF)
           || (u >= 0x4E00 && u <= 0x9FFF)
           || (u >= 0xF900 && u <= 0xFAFF)
           || (u >= 0xFF00 && u <= 0xFFEF);
}

using OcrAsyncOp = __FIAsyncOperation_1_Windows__CMedia__COcr__COcrResult;
using OcrCompletedHandler = __FIAsyncOperationCompletedHandler_1_Windows__CMedia__COcr__COcrResult;

class OcrCompletionWaiter final
    : public Microsoft::WRL::RuntimeClass<
          Microsoft::WRL::RuntimeClassFlags<Microsoft::WRL::ClassicCom>,
          OcrCompletedHandler>
{
public:
    OcrCompletionWaiter() : m_event(CreateEventW(nullptr, TRUE, FALSE, nullptr)) {}
    ~OcrCompletionWaiter() override
    {
        if (m_event)
            CloseHandle(m_event);
    }

    HRESULT STDMETHODCALLTYPE Invoke(OcrAsyncOp *, ABI::Windows::Foundation::AsyncStatus status) override
    {
        m_status = status;
        if (m_event)
            SetEvent(m_event);
        return S_OK;
    }

    bool wait(DWORD timeoutMs)
    {
        if (!m_event)
            return false;
        DWORD index = 0;
        const HRESULT hr = CoWaitForMultipleHandles(
            COWAIT_DISPATCH_CALLS | COWAIT_DISPATCH_WINDOW_MESSAGES,
            timeoutMs, 1, &m_event, &index);
        return SUCCEEDED(hr) && m_status == ABI::Windows::Foundation::AsyncStatus::Completed;
    }

private:
    HANDLE m_event = nullptr;
    ABI::Windows::Foundation::AsyncStatus m_status = ABI::Windows::Foundation::AsyncStatus::Started;
};

struct WinRtLangItem {
    QString tag;
    Microsoft::WRL::ComPtr<ABI::Windows::Globalization::ILanguage> lang;
};

QVector<WinRtLangItem> queryWinRtLanguages(ABI::Windows::Media::Ocr::IOcrEngineStatics *statics)
{
    QVector<WinRtLangItem> out;
    if (!statics)
        return out;
    Microsoft::WRL::ComPtr<__FIVectorView_1_Windows__CGlobalization__CLanguage> vec;
    if (FAILED(statics->get_AvailableRecognizerLanguages(&vec)) || !vec)
        return out;
    unsigned int count = 0;
    if (FAILED(vec->get_Size(&count)))
        return out;
    out.reserve(static_cast<int>(count));
    for (unsigned int i = 0; i < count; ++i) {
        Microsoft::WRL::ComPtr<ABI::Windows::Globalization::ILanguage> lang;
        if (FAILED(vec->GetAt(i, &lang)) || !lang)
            continue;
        HSTRING hTag = nullptr;
        if (SUCCEEDED(lang->get_LanguageTag(&hTag))) {
            const QString tag = hstringToQString(hTag);
            WindowsDeleteString(hTag);
            if (!tag.isEmpty())
                out.append({tag, lang});
        }
    }
    return out;
}

const WinRtLangItem *matchWinRtLanguage(const QVector<WinRtLangItem> &langs, const QString &requestedTag)
{
    const QString req = requestedTag.trimmed();
    if (req.isEmpty())
        return nullptr;
    for (const WinRtLangItem &item : langs) {
        if (item.tag.compare(req, Qt::CaseInsensitive) == 0)
            return &item;
    }
    const QString primary = req.section(QLatin1Char('-'), 0, 0).section(QLatin1Char('_'), 0, 0).toLower();
    if (!primary.isEmpty()) {
        for (const WinRtLangItem &item : langs) {
            const QString itemPrimary = item.tag.section(QLatin1Char('-'), 0, 0).toLower();
            if (itemPrimary == primary)
                return &item;
        }
    }
    return nullptr;
}

} // namespace
#endif

QStringList queryWinRtLanguageTags()
{
#ifdef Q_OS_WIN
    RoInitGuard roGuard;
    if (!roGuard.usable())
        return {};
    Microsoft::WRL::ComPtr<ABI::Windows::Media::Ocr::IOcrEngineStatics> statics;
    HStringRef className(RuntimeClass_Windows_Media_Ocr_OcrEngine);
    if (FAILED(RoGetActivationFactory(className.get(), IID_PPV_ARGS(&statics))) || !statics)
        return {};
    const QVector<WinRtLangItem> items = queryWinRtLanguages(statics.Get());
    QStringList tags;
    tags.reserve(items.size());
    for (const auto &item : items)
        tags.append(item.tag);
    return tags;
#else
    return {};
#endif
}

bool recognizeWinRt(const QImage &srcImage,
                    const QString &requestedLangTag,
                    const std::atomic<bool> &cancelFlag,
                    ImageOcrResult &out)
{
    out.usedBackend = OcrBackendKind::WinRtOcr;
#ifndef Q_OS_WIN
    Q_UNUSED(srcImage);
    Q_UNUSED(requestedLangTag);
    Q_UNUSED(cancelFlag);
    out.error = QStringLiteral("WinRT OCR is only available on Windows");
    return false;
#else
    if (cancelFlag.load()) {
        out.error = QStringLiteral("Cancelled");
        return false;
    }

    RoInitGuard roGuard;
    if (!roGuard.usable()) {
        out.error = QStringLiteral("RoInitialize failed (HRESULT=0x%1)")
                        .arg(QString::number(static_cast<quint32>(roGuard.hr), 16));
        return false;
    }

    Microsoft::WRL::ComPtr<ABI::Windows::Media::Ocr::IOcrEngineStatics> ocrStatics;
    {
        HStringRef className(RuntimeClass_Windows_Media_Ocr_OcrEngine);
        const HRESULT hr = RoGetActivationFactory(className.get(), IID_PPV_ARGS(&ocrStatics));
        if (FAILED(hr) || !ocrStatics) {
            out.error = QStringLiteral("Windows.Media.Ocr.OcrEngine unavailable (HRESULT=0x%1)")
                            .arg(QString::number(static_cast<quint32>(hr), 16));
            return false;
        }
    }

    const QVector<WinRtLangItem> langs = queryWinRtLanguages(ocrStatics.Get());
    if (langs.isEmpty()) {
        out.error = QStringLiteral("No Windows OCR language packs installed on this system.");
        return false;
    }

    QStringList installedTags;
    installedTags.reserve(langs.size());
    for (const auto &l : langs)
        installedTags.append(l.tag);

    Microsoft::WRL::ComPtr<ABI::Windows::Media::Ocr::IOcrEngine> engine;
    if (!requestedLangTag.trimmed().isEmpty()) {
        if (const WinRtLangItem *matched = matchWinRtLanguage(langs, requestedLangTag)) {
            ocrStatics->TryCreateFromLanguage(matched->lang.Get(), &engine);
        } else {
            out.warning = QStringLiteral(
                "Windows OCR language pack '%1' is not installed (installed: %2). "
                "Consider switching to Local VLM or installing the Windows OCR language pack / PP-OCRv5. "
                "/ 本机未安装 '%1' Windows OCR 语言包（已装：%2），建议切换本地 VLM 或安装对应 Windows 语言包 / PP-OCRv5。")
                .arg(requestedLangTag.trimmed(), installedTags.join(QStringLiteral(", ")));
        }
    }

    if (!engine)
        ocrStatics->TryCreateFromUserProfileLanguages(&engine);
    if (!engine)
        ocrStatics->TryCreateFromLanguage(langs.first().lang.Get(), &engine);
    if (!engine) {
        out.error = QStringLiteral("Failed to initialize Windows.Media.Ocr engine (installed languages: %1).")
                        .arg(installedTags.join(QStringLiteral(", ")));
        return false;
    }

    UINT32 maxDim = 2600;
    ocrStatics->get_MaxImageDimension(&maxDim);
    if (maxDim < 64)
        maxDim = 2600;

    QImage work = srcImage.convertToFormat(QImage::Format_ARGB32_Premultiplied);
    const double origW = double(srcImage.width());
    const double origH = double(srcImage.height());
    if (work.width() > static_cast<int>(maxDim) || work.height() > static_cast<int>(maxDim)) {
        work = work.scaled(static_cast<int>(maxDim), static_cast<int>(maxDim),
                           Qt::KeepAspectRatio, Qt::SmoothTransformation);
    }
    const double scaleX = origW / double(std::max(1, work.width()));
    const double scaleY = origH / double(std::max(1, work.height()));

    const UINT32 byteCount = static_cast<UINT32>(work.width() * work.height() * 4);
    Microsoft::WRL::ComPtr<ABI::Windows::Storage::Streams::IBufferFactory> bufFactory;
    {
        HStringRef className(RuntimeClass_Windows_Storage_Streams_Buffer);
        const HRESULT hr = RoGetActivationFactory(className.get(), IID_PPV_ARGS(&bufFactory));
        if (FAILED(hr) || !bufFactory) {
            out.error = QStringLiteral("WinRT IBufferFactory unavailable");
            return false;
        }
    }

    Microsoft::WRL::ComPtr<ABI::Windows::Storage::Streams::IBuffer> buffer;
    if (FAILED(bufFactory->Create(byteCount, &buffer)) || !buffer) {
        out.error = QStringLiteral("WinRT IBuffer allocation failed");
        return false;
    }
    buffer->put_Length(byteCount);

    {
        Microsoft::WRL::ComPtr<Windows::Storage::Streams::IBufferByteAccess> byteAccess;
        if (FAILED(buffer.As(&byteAccess)) || !byteAccess) {
            out.error = QStringLiteral("WinRT IBufferByteAccess unavailable");
            return false;
        }
        byte *dst = nullptr;
        if (FAILED(byteAccess->Buffer(&dst)) || !dst) {
            out.error = QStringLiteral("WinRT IBuffer::Buffer failed");
            return false;
        }
        const int rowBytes = work.width() * 4;
        for (int y = 0; y < work.height(); ++y) {
            std::memcpy(dst + y * rowBytes, work.constScanLine(y), static_cast<size_t>(rowBytes));
        }
    }

    Microsoft::WRL::ComPtr<ABI::Windows::Graphics::Imaging::ISoftwareBitmapStatics> bmpStatics;
    {
        HStringRef className(RuntimeClass_Windows_Graphics_Imaging_SoftwareBitmap);
        const HRESULT hr = RoGetActivationFactory(className.get(), IID_PPV_ARGS(&bmpStatics));
        if (FAILED(hr) || !bmpStatics) {
            out.error = QStringLiteral("WinRT ISoftwareBitmapStatics unavailable");
            return false;
        }
    }

    Microsoft::WRL::ComPtr<ABI::Windows::Graphics::Imaging::ISoftwareBitmap> softwareBitmap;
    {
        const HRESULT hr = bmpStatics->CreateCopyWithAlphaFromBuffer(
            buffer.Get(),
            ABI::Windows::Graphics::Imaging::BitmapPixelFormat_Bgra8,
            work.width(),
            work.height(),
            ABI::Windows::Graphics::Imaging::BitmapAlphaMode_Premultiplied,
            &softwareBitmap);
        if (FAILED(hr) || !softwareBitmap) {
            out.error = QStringLiteral("SoftwareBitmap CreateCopyWithAlphaFromBuffer failed (0x%1)")
                            .arg(QString::number(static_cast<quint32>(hr), 16));
            return false;
        }
    }

    auto closeBitmap = [&softwareBitmap]() {
        if (softwareBitmap) {
            Microsoft::WRL::ComPtr<ABI::Windows::Foundation::IClosable> closable;
            if (SUCCEEDED(softwareBitmap.As(&closable)) && closable)
                closable->Close();
            softwareBitmap.Reset();
        }
    };

    Microsoft::WRL::ComPtr<OcrAsyncOp> asyncOp;
    const HRESULT recHr = engine->RecognizeAsync(softwareBitmap.Get(), &asyncOp);
    if (FAILED(recHr) || !asyncOp) {
        closeBitmap();
        out.error = QStringLiteral("WinRT RecognizeAsync failed (0x%1)")
                        .arg(QString::number(static_cast<quint32>(recHr), 16));
        return false;
    }

    auto waiter = Microsoft::WRL::Make<OcrCompletionWaiter>();
    if (FAILED(asyncOp->put_Completed(waiter.Get())) || !waiter->wait(30000)) {
        closeBitmap();
        out.error = QStringLiteral("WinRT OCR timed out or failed");
        return false;
    }

    Microsoft::WRL::ComPtr<ABI::Windows::Media::Ocr::IOcrResult> ocrResult;
    if (FAILED(asyncOp->GetResults(&ocrResult)) || !ocrResult) {
        closeBitmap();
        out.error = QStringLiteral("WinRT OCR GetResults failed");
        return false;
    }

    Microsoft::WRL::ComPtr<__FIVectorView_1_Windows__CMedia__COcr__COcrLine> lines;
    if (FAILED(ocrResult->get_Lines(&lines)) || !lines) {
        closeBitmap();
        out.ok = true;
        return true;
    }

    unsigned int lineCount = 0;
    lines->get_Size(&lineCount);
    const QRect imgRect(0, 0, srcImage.width(), srcImage.height());

    for (unsigned int i = 0; i < lineCount; ++i) {
        if (cancelFlag.load()) {
            closeBitmap();
            out.error = QStringLiteral("Cancelled");
            return false;
        }
        Microsoft::WRL::ComPtr<ABI::Windows::Media::Ocr::IOcrLine> line;
        if (FAILED(lines->GetAt(i, &line)) || !line)
            continue;

        QRect unionRect;
        QString lineText;
        Microsoft::WRL::ComPtr<__FIVectorView_1_Windows__CMedia__COcr__COcrWord> words;
        if (SUCCEEDED(line->get_Words(&words)) && words) {
            unsigned int wordCount = 0;
            words->get_Size(&wordCount);
            for (unsigned int w = 0; w < wordCount; ++w) {
                Microsoft::WRL::ComPtr<ABI::Windows::Media::Ocr::IOcrWord> word;
                if (FAILED(words->GetAt(w, &word)) || !word)
                    continue;
                HSTRING hWordText = nullptr;
                QString wordText;
                if (SUCCEEDED(word->get_Text(&hWordText))) {
                    wordText = hstringToQString(hWordText).trimmed();
                    WindowsDeleteString(hWordText);
                }
                if (!wordText.isEmpty()) {
                    if (!lineText.isEmpty()) {
                        const bool joinTight = isCjkOrKanaChar(lineText.back()) || isCjkOrKanaChar(wordText.front());
                        if (!joinTight)
                            lineText.append(QLatin1Char(' '));
                    }
                    lineText.append(wordText);
                }
                ABI::Windows::Foundation::Rect wr{};
                if (SUCCEEDED(word->get_BoundingRect(&wr))) {
                    const int x = static_cast<int>(std::floor(wr.X * scaleX));
                    const int y = static_cast<int>(std::floor(wr.Y * scaleY));
                    const int rw = std::max(1, static_cast<int>(std::ceil((wr.X + wr.Width) * scaleX)) - x);
                    const int rh = std::max(1, static_cast<int>(std::ceil((wr.Y + wr.Height) * scaleY)) - y);
                    const QRect wordRect = QRect(x, y, rw, rh).intersected(imgRect);
                    if (wordRect.isValid())
                        unionRect = unionRect.isValid() ? unionRect.united(wordRect) : wordRect;
                }
            }
        }

        if (lineText.isEmpty()) {
            HSTRING hLineText = nullptr;
            if (SUCCEEDED(line->get_Text(&hLineText))) {
                lineText = hstringToQString(hLineText).trimmed();
                WindowsDeleteString(hLineText);
            }
        }
        if (lineText.isEmpty() || !unionRect.isValid())
            continue;

        OcrTextBlock block;
        block.bbox = unionRect;
        block.text = lineText;
        block.confidence = 0.85;
        block.vertical = (unionRect.height() > unionRect.width() * 1.6) && (lineText.size() >= 2);
        out.blocks.append(block);
    }

    closeBitmap();
    out.ok = true;
    return true;
#endif
}

} // namespace imgtr::ocr_detail
