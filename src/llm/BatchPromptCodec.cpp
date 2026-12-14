// Copyright 2026 anonGameTools contributors
// SPDX-License-Identifier: Apache-2.0

#include "llm/BatchPromptCodec.h"
#include "json.hpp"

#include <QJsonObject>
#include <QRegularExpression>

#include <string>
#include <vector>

using json = nlohmann::json;

namespace agt::llm_batch {

namespace {

QString stripCodeFences(const QString &raw)
{
    const QString s = raw.trimmed();
    if (!s.startsWith(QLatin1String("```")))
        return s;
    const qsizetype firstNewline = s.indexOf(QLatin1Char('\n'));
    if (firstNewline < 0) {
        if (s.size() >= 6 && s.endsWith(QLatin1String("```")))
            return s.mid(3, s.size() - 6).trimmed();
        return s;
    }
    const QString trimmedInner = s.mid(firstNewline + 1).trimmed();
    if (trimmedInner.endsWith(QLatin1String("```"))) {
        const qsizetype lastNl = trimmedInner.lastIndexOf(QLatin1Char('\n'));
        if (lastNl < 0 || trimmedInner.mid(lastNl + 1).trimmed() == QLatin1String("```")) {
            QString out = trimmedInner;
            out.chop(3);
            return out.trimmed();
        }
    }
    return s;
}

std::string stripTrailingCommasOutsideStrings(const std::string &s)
{
    std::string out;
    out.reserve(s.size());
    bool inString = false;
    bool escaped = false;
    for (size_t i = 0; i < s.size(); ++i) {
        const char ch = s[i];
        if (inString) {
            out.push_back(ch);
            if (escaped) {
                escaped = false;
            } else if (ch == '\\') {
                escaped = true;
            } else if (ch == '"') {
                inString = false;
            }
            continue;
        }
        if (ch == '"') {
            inString = true;
            out.push_back(ch);
            continue;
        }
        if (ch == ',') {
            size_t j = i + 1;
            while (j < s.size() && (s[j] == ' ' || s[j] == '\t' || s[j] == '\r' || s[j] == '\n')) {
                ++j;
            }
            if (j < s.size() && (s[j] == ']' || s[j] == '}')) {
                continue;
            }
        }
        out.push_back(ch);
    }
    return out;
}

bool extractStringArray(const json &values, int batchCount, QStringList *out, bool *sawValidJsonArray)
{
    if (!values.is_array())
        return false;
    if (sawValidJsonArray)
        *sawValidJsonArray = true;
    if (values.size() != size_t(batchCount))
        return false;
    QStringList parsed;
    parsed.reserve(batchCount);
    for (const auto &value : values) {
        if (!value.is_string())
            return false;
        parsed.append(QString::fromStdString(value.get_ref<const std::string &>()));
    }
    *out = std::move(parsed);
    return true;
}

bool tryParseJsonStringArray(const std::string &utf8, int batchCount, QStringList *out, bool *sawValidJsonArray)
{
    auto parsed = json::parse(utf8, nullptr, false);
    if (parsed.is_discarded()) {
        const std::string sanitized = stripTrailingCommasOutsideStrings(utf8);
        if (sanitized != utf8) {
            parsed = json::parse(sanitized, nullptr, false);
        }
    }
    if (parsed.is_array()) {
        return extractStringArray(parsed, batchCount, out, sawValidJsonArray);
    }
    if (parsed.is_object()) {
        const json *arrayField = nullptr;
        size_t arrayFieldCount = 0;
        for (auto it = parsed.begin(); it != parsed.end(); ++it) {
            if (it.value().is_array()) {
                arrayField = &it.value();
                ++arrayFieldCount;
            }
        }
        if (arrayFieldCount == 1 && arrayField) {
            return extractStringArray(*arrayField, batchCount, out, sawValidJsonArray);
        }
    }
    return false;
}

std::vector<std::string> extractOutermostArraySpans(const std::string &s)
{
    std::vector<std::string> spans;
    int depth = 0;
    size_t start = 0;
    bool inString = false;
    bool escaped = false;
    for (size_t i = 0; i < s.size(); ++i) {
        const char ch = s[i];
        if (depth == 0) {
            if (ch == '[') {
                depth = 1;
                start = i;
                inString = false;
                escaped = false;
            }
            continue;
        }
        if (inString) {
            if (escaped) {
                escaped = false;
            } else if (ch == '\\') {
                escaped = true;
            } else if (ch == '"') {
                inString = false;
            }
            continue;
        }
        if (ch == '"') {
            inString = true;
        } else if (ch == '[') {
            ++depth;
        } else if (ch == ']') {
            --depth;
            if (depth == 0)
                spans.push_back(s.substr(start, i - start + 1));
        }
    }
    return spans;
}

bool isJsonSyntaxFragment(const QString &raw)
{
    const QString t = raw.trimmed();
    if (t == QLatin1String("[") || t == QLatin1String("]")
        || t == QLatin1String("{") || t == QLatin1String("}")
        || t == QLatin1String("],") || t == QLatin1String("},")
        || t == QLatin1String(",")
        || t.startsWith(QLatin1String("[\""))
        || t.endsWith(QLatin1String("\"]"))
        || t.endsWith(QLatin1String("\","))) {
        return true;
    }
    if (t.startsWith(QLatin1Char('['))) {
        qsizetype i = 1;
        while (i < t.size() && t[i].isSpace()) ++i;
        if (i < t.size() && (t[i] == QLatin1Char('"') || t[i] == QLatin1Char('{'))) {
            return true;
        }
    }
    if (t.endsWith(QLatin1Char(']'))) {
        qsizetype i = t.size() - 2;
        while (i >= 0 && t[i].isSpace()) --i;
        if (i >= 0 && (t[i] == QLatin1Char('"') || t[i] == QLatin1Char('}'))) {
            return true;
        }
    }
    if (t.startsWith(QLatin1Char('{'))) {
        qsizetype i = 1;
        while (i < t.size() && t[i].isSpace()) ++i;
        if (i < t.size() && (t[i] == QLatin1Char('"') || t[i] == QLatin1Char('}') || t[i] == QLatin1Char('['))) {
            return true;
        }
    }
    static const QRegularExpression kJsonKeyColon(QStringLiteral(R"(^"[^"]+"\s*:)"));
    return kJsonKeyColon.match(t).hasMatch();
}

bool parseBatchJsonStructure(const QString &cleaned, int batchCount, QStringList *out, bool *sawHardMismatch)
{
    if (cleaned.isEmpty())
        return false;

    const std::string utf8 = cleaned.toStdString();
    bool sawValidJsonArray = false;
    if (tryParseJsonStringArray(utf8, batchCount, out, &sawValidJsonArray))
        return true;
    if (sawValidJsonArray) {
        if (sawHardMismatch) *sawHardMismatch = true;
        return false;
    }

    const std::vector<std::string> spans = extractOutermostArraySpans(utf8);
    std::vector<std::string> validArraySpans;
    for (const std::string &span : spans) {
        const std::string sanitized = stripTrailingCommasOutsideStrings(span);
        const auto parsed = json::parse(sanitized, nullptr, false);
        if (parsed.is_array())
            validArraySpans.push_back(sanitized);
    }
    if (validArraySpans.size() == 1) {
        if (tryParseJsonStringArray(validArraySpans.front(), batchCount, out, nullptr))
            return true;
        if (sawHardMismatch) *sawHardMismatch = true;
        return false;
    }
    if (validArraySpans.size() > 1) {
        if (sawHardMismatch) *sawHardMismatch = true;
        return false;
    }
    return false;
}

bool parseBatchCleaned(const QString &cleaned, int batchCount, QStringList *out, bool allowLineFallback)
{
    if (cleaned.isEmpty())
        return false;

    bool sawHardMismatch = false;
    if (parseBatchJsonStructure(cleaned, batchCount, out, &sawHardMismatch))
        return true;
    if (sawHardMismatch)
        return false;

    const std::string utf8 = cleaned.toStdString();
    if (batchCount == 1) {
        if (isJsonSyntaxFragment(cleaned))
            return false;
        const auto scalar = json::parse(utf8, nullptr, false);
        if (!scalar.is_discarded() && !scalar.is_string())
            return false;
        out->clear();
        if (scalar.is_string()) {
            out->append(QString::fromStdString(scalar.get_ref<const std::string &>()));
        } else {
            out->append(cleaned);
        }
        return true;
    }

    if (allowLineFallback) {
        QString normalized = cleaned;
        normalized.replace(QStringLiteral("\r\n"), QStringLiteral("\n"));
        normalized.replace(QLatin1Char('\r'), QLatin1Char('\n'));
        QStringList lines;
        for (const QString &rawLine : normalized.split(QLatin1Char('\n'))) {
            const QString line = rawLine.trimmed();
            if (line.isEmpty())
                continue;
            if (isJsonSyntaxFragment(line))
                return false;
            lines.append(line);
        }
        if (lines.size() == batchCount) {
            *out = std::move(lines);
            return true;
        }
    }

    return false;
}

} // namespace

bool isPunctuationOnlyText(const QString &text)
{
    static const QRegularExpression only(R"(\A[\p{P}\p{S}\s]+\z)");
    return !text.trimmed().isEmpty() && only.match(text).hasMatch();
}

QJsonArray buildTranslationMessages(const AppConfig &cfg,
                                    const QString &text,
                                    const QList<QPair<QString, QString>> &history,
                                    const QString &glossaryBlock,
                                    QString *system)
{
    const QString source = cfg.hijack_from_lang.compare("auto", Qt::CaseInsensitive) == 0
                               ? QString::fromUtf8("源语言：自动识别。")
                               : QString::fromUtf8("源语言：%1。").arg(cfg.hijack_from_lang);
    QString prompt = cfg.system_prompt
                   + QString::fromUtf8("\n\n【Language】:\n") + source
                   + QString::fromUtf8("目标语言：%1。").arg(cfg.hijack_to_lang) + "\n";

    prompt += "\n\n[Output rules]\n"
              "1. When rules compete, keeping markup, {{X}} variables and Z-codes intact comes first, then grammar, then style.\n"
              "2. Answer with the translation itself and nothing else: no commentary, notes, Markdown or code fences.\n"
              "3. Line breaks: keep every real newline of the source, same count, same order, same place.\n"
              "4. Copy verbatim: placeholders written as {{A}}, {{B}} and so on, including the letters between the braces.\n"
              "5. Wrapped text: in Z-codes (Z + two capital letters + Z, e.g. ZABZ...ZABZ) and in tags such as <tag>text</tag>, "
              "reproduce the markers exactly and translate only what sits between them.\n"
              "6. Punctuation: localise it in visible text only; nothing inside a tag changes, and spacing around tags stays as given.\n"
              "7. Every input item is a standalone UI fragment.\n"
              "8. Add nothing the source lacks: no new <size>, <color>, <b>, <i>, [size=...]-style brackets, Z-codes or speaker names; "
              "do not repair or close tags, keep them exactly as they appear.\n"
              "9. Self-check before replying: tags match the source, every {{X}} is still there, no Z-code was introduced.\n";

    if (!glossaryBlock.isEmpty())
        prompt += "\n" + glossaryBlock;
    prompt += "\nBatch output: return ONLY a JSON array of strings in input order. "
              "This JSON array format overrides any earlier plain-text or line-by-line output instruction: "
              "even for a single item, wrap every translated item as a JSON string inside [\"...\"], "
              "preserving newlines inside elements, with no XML wrappers or extra prose.";
    if (system)
        *system = prompt;

    QJsonArray messages;
    for (const auto &turn : history) {
        messages.append(QJsonObject{{"role", "user"}, {"content", turn.first}});
        messages.append(QJsonObject{{"role", "assistant"}, {"content", turn.second}});
    }
    messages.append(QJsonObject{{"role", "user"}, {"content", text}});
    return messages;
}

bool parseTranslationBatch(const llm::Result &r, int batchCount, QStringList *out, bool allowLineFallback)
{
    if (batchCount <= 0 || !out)
        return false;

    const QString cleaned = stripCodeFences(r.text);
    bool sawHardMismatch = false;
    if (parseBatchJsonStructure(cleaned, batchCount, out, &sawHardMismatch))
        return true;

    if (r.reasoning.isEmpty()) {
        static const QRegularExpression kClosingThink(QStringLiteral(R"(</think(?:ing)?>)"),
                                                      QRegularExpression::CaseInsensitiveOption);
        QRegularExpressionMatch match;
        if (cleaned.lastIndexOf(kClosingThink, -1, &match) >= 0) {
            const QString afterThink = stripCodeFences(cleaned.mid(match.capturedEnd()));
            if (afterThink.isEmpty())
                return false;
            return parseBatchCleaned(afterThink, batchCount, out, allowLineFallback);
        }
    }

    if (sawHardMismatch)
        return false;
    return parseBatchCleaned(cleaned, batchCount, out, allowLineFallback);
}

} // namespace agt::llm_batch
