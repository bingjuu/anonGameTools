// Copyright 2026 anonGameTools contributors
// SPDX-License-Identifier: Apache-2.0

#include "llm/EndpointPolicy.h"

#include <QFileInfo>
#include <QHostAddress>
#include <QUrl>

namespace agt::llm_policy {

const QList<BuiltInModel> &builtInModels()
{
    static const QList<BuiltInModel> kModels = {
        {
            "Sakura-4B",
            "Galtransl-v4-4B-2601-Q5_K_S.gguf",
            "galtransl-v4-4b",
            "https://huggingface.co/SakuraLLM/GalTransl-v4-4B-2601/resolve/d56c8770a37d93b2bd408a13ddd24d55c53f8578/Galtransl-v4-4B-2601-Q5_K_S.gguf",
            "SakuraLLM（2026-02）· 日译中专精（Galgame / 轻小说 / 二次元对话）· 约 2.6 GB，建议 4G+ 显存",
            "SakuraLLM (2026-02) · Japanese-to-Chinese specialist (visual novels / light novels) · ~2.6 GB, 4 GB+ VRAM recommended",
            nullptr,
            nullptr,
            "2458cd336abc86d91f37df1a4375d59b96d32012fe6382c8265e640e84cea204",
            nullptr
        },
        {
            "HY-MT3-1.8B",
            "Hy-MT3-1.8B-Q8_0.gguf",
            "hy-mt3-1.8b",
            "https://huggingface.co/tencent/Hy-MT3-1.8B-GGUF/resolve/02969629feae5b30a9c084179517a5de188f8862/Hy-MT3-1.8B-Q8_0.gguf",
            "腾讯混元（2026-11）· 英 / 日 / 韩等 102 语种通用，游戏文本与占位符优化 · 约 1.8 GB，轻量快速",
            "Tencent Hunyuan (2026-11) · 102 languages (EN/JA/KO/ZH), optimized for game text & placeholders · ~1.8 GB, fast & lightweight",
            nullptr,
            nullptr,
            "03e246991a57d31fe01ac203331e032eabd327ffd0098e570411b811f6119af8",
            nullptr
        },
        {
            "Index-Translate-2B",
            "Index-Translate-2B.Q6_K.gguf",
            "index-translate-2b",
            "https://huggingface.co/IndexTeam/Index-Translate-2B-GGUF/resolve/3a0eca6ce931d88d00614d427ab3ed8ff0743902/Index-Translate-2B.Q6_K.gguf",
            "Bilibili IndexTeam（2026-10）· 英 / 日 / 韩等 150 语种通用，术语与格式保持稳定 · 约 1.5 GB，轻量省资源",
            "Bilibili IndexTeam (2026-10) · 150 languages (EN/JA/KO/ZH), strong glossary & formatting fidelity · ~1.5 GB, lightweight",
            nullptr,
            nullptr,
            "3ec6fa4e5a5efa25620f17ecfce8daec1ec8fb35a53c82b419a6707581a505b9",
            nullptr
        },
        {
            "TranslateGemma-4B",
            "translategemma-4b-it-Q4_K_M.gguf",
            "translategemma-4b",
            "https://huggingface.co/bullerwins/translategemma-4b-it-GGUF/resolve/7c938465a870d8624bcfa98a8e4a3510053c19a8/translategemma-4b-it-Q4_K_M.gguf",
            "Google（2026-01）· 英 / 日 / 韩等 55 语种通用，欧美游戏英译中自然 · 约 2.3 GB，建议 4G+ 显存",
            "Google (2026-01) · 55 languages (EN/JA/KO/ZH), natural general/Western game translation · ~2.3 GB, 4 GB+ VRAM recommended",
            nullptr,
            nullptr,
            "7f7357c14abd9da4eb200b38b05da502cd6e10d7e1d403fbc9f78c19f3209b72",
            nullptr
        }
    };
    return kModels;
}

const QList<BuiltInModel> &builtInVlmModels()
{
    static const QList<BuiltInModel> kVlmModels = {
        {
            "PaddleOCR-VL-1.5 (0.9B)",
            "PaddleOCR-VL-1.5.gguf",
            "paddleocr-vl-1.5",
            "https://huggingface.co/PaddlePaddle/PaddleOCR-VL-1.5-GGUF/resolve/cc977c16989848c264d813ec1705cb181b7a21ee/PaddleOCR-VL-1.5.gguf",
            "PaddlePaddle（Apache-2.0）· 0.9B 文档/UI 面板专精 VLM OCR（日/英/中多语种版面与坐标识别）· 约 1.7 GB",
            "PaddlePaddle (Apache-2.0) · 0.9B document/UI VLM OCR specialist (JA/EN/ZH layout & bbox recognition) · ~1.7 GB",
            "PaddleOCR-VL-1.5-mmproj.gguf",
            "https://huggingface.co/PaddlePaddle/PaddleOCR-VL-1.5-GGUF/resolve/cc977c16989848c264d813ec1705cb181b7a21ee/PaddleOCR-VL-1.5-mmproj.gguf",
            "299051d54faa065abc505cc39b8383ea338fd3020c775ea3e0ba514a7022328c",
            "e7f1a72400fba517046f90d964e2fa0f4dac7781ee3b1bc5d2022f5f8cecbd87"
        },
        {
            "Qwen3-VL-2B-Instruct",
            "Qwen3VL-2B-Instruct-Q4_K_M.gguf",
            "qwen3-vl-2b",
            "https://huggingface.co/Qwen/Qwen3-VL-2B-Instruct-GGUF/resolve/52d6c8ffea26cc873ac5ad116f8631268d7eb503/Qwen3VL-2B-Instruct-Q4_K_M.gguf",
            "通义千问（Apache-2.0）· 2B 全能图文理解与高精度日/英/中 OCR + 坐标定位 · 约 1.5 GB",
            "Qwen (Apache-2.0) · 2B general vision-language & high-accuracy JA/EN/ZH OCR + bbox grounding · ~1.5 GB",
            "mmproj-Qwen3VL-2B-Instruct-Q8_0.gguf",
            "https://huggingface.co/Qwen/Qwen3-VL-2B-Instruct-GGUF/resolve/52d6c8ffea26cc873ac5ad116f8631268d7eb503/mmproj-Qwen3VL-2B-Instruct-Q8_0.gguf",
            "089d75c52f4b7ffc56ba998ffc50aae89fcafc755f9e7208aacca281dca6c2ae",
            "f9a68fabba69c3b81e153367b2c7521030b0fa8bb0de400c9599c8e6725f9c82"
        }
    };
    return kVlmModels;
}

const BuiltInModel *findBuiltInModel(const QString &fileName)
{
    const QString trimmed = fileName.trimmed();
    if (trimmed.isEmpty())
        return nullptr;
    for (const BuiltInModel &m : builtInModels()) {
        if (trimmed.compare(QLatin1String(m.fileName), Qt::CaseInsensitive) == 0)
            return &m;
    }
    return nullptr;
}

const BuiltInModel *findBuiltInVlmModel(const QString &fileName)
{
    const QString trimmed = fileName.trimmed();
    if (trimmed.isEmpty())
        return nullptr;
    for (const BuiltInModel &m : builtInVlmModels()) {
        if (trimmed.compare(QLatin1String(m.fileName), Qt::CaseInsensitive) == 0)
            return &m;
    }
    return nullptr;
}

const BuiltInModel *findAnyBuiltInModel(const QString &fileName)
{
    if (const BuiltInModel *text = findBuiltInModel(fileName))
        return text;
    return findBuiltInVlmModel(fileName);
}

QString normalizeModelFileName(const QString &raw)
{
    const QString trimmed = raw.trimmed();
    if (trimmed.isEmpty())
        return QString::fromLatin1(kDefaultModelFileName);

    QString normalized = trimmed;
    normalized.replace(QLatin1Char('\\'), QLatin1Char('/'));
    const QString base = QFileInfo(normalized).fileName().trimmed();
    if (base.isEmpty() || base == QLatin1String(".") || base == QLatin1String("..")
        || base.contains(QLatin1Char('/')) || base.contains(QLatin1Char('\\'))
        || base.contains(QLatin1Char(':'))) {
        return QString::fromLatin1(kDefaultModelFileName);
    }
    if (const BuiltInModel *preset = findAnyBuiltInModel(base))
        return QString::fromLatin1(preset->fileName);
    return base;
}

QString normalizeVlmModelFileName(const QString &raw)
{
    const QString fallback = QString::fromLatin1(builtInVlmModels().first().fileName);
    const QString trimmed = raw.trimmed();
    if (trimmed.isEmpty())
        return fallback;

    QString normalized = trimmed;
    normalized.replace(QLatin1Char('\\'), QLatin1Char('/'));
    const QString base = QFileInfo(normalized).fileName().trimmed();
    if (base.isEmpty() || base == QLatin1String(".") || base == QLatin1String("..")
        || base.contains(QLatin1Char('/')) || base.contains(QLatin1Char('\\'))
        || base.contains(QLatin1Char(':'))) {
        return fallback;
    }
    if (const BuiltInModel *preset = findBuiltInVlmModel(base))
        return QString::fromLatin1(preset->fileName);
    return base;
}

int defaultVlmPort(const AppConfig &cfg)
{
    return (cfg.local_model_port > 0 && cfg.local_model_port < 65535)
               ? (cfg.local_model_port + 1)
               : 8081;
}

QString localModelAlias(const AppConfig &cfg)
{
    const QString fileName = normalizeModelFileName(cfg.local_model_path);
    if (const auto *preset = findAnyBuiltInModel(fileName))
        return QString::fromUtf8(preset->alias);
    const QString base = QFileInfo(fileName).completeBaseName();
    return base.isEmpty() ? QStringLiteral("local-model") : base;
}

bool isLoopbackHostUrl(const QString &url)
{
    const QString trimmed = url.trimmed();
    if (trimmed.isEmpty())
        return false;
    const QUrl parsed = QUrl::fromUserInput(trimmed);
    if (!parsed.isValid())
        return false;
    QString host = parsed.host().trimmed();
    if (host.startsWith(QLatin1Char('[')) && host.endsWith(QLatin1Char(']')) && host.size() > 2)
        host = host.mid(1, host.size() - 2);
    if (host.isEmpty())
        return false;
    if (host.compare(QStringLiteral("localhost"), Qt::CaseInsensitive) == 0)
        return true;
    const QHostAddress addr(host);
    return !addr.isNull() && addr.isLoopback();
}

EffectiveEndpoint effectiveEndpoint(const AppConfig &cfg)
{
    if (cfg.translation_source.trimmed().compare(QStringLiteral("local"), Qt::CaseInsensitive) == 0) {
        return {
            QStringLiteral("http://127.0.0.1:%1").arg(cfg.local_model_port),
            llm::ApiFormat::Chat,
            localModelAlias(cfg),
            true,
            true
        };
    }
    return {
        cfg.api_address,
        llm::formatFromKey(cfg.api_format),
        cfg.model_name,
        isLoopbackHostUrl(cfg.api_address),
        false
    };
}

} // namespace agt::llm_policy
