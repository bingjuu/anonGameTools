#include "GlossaryStore.h"
#include "GlossarySeeds.h"
#include "Deployment.h"

#include <QDir>
#include <QFile>
#include <QJsonDocument>
#include <QJsonObject>
#include <QReadWriteLock>
#include <QSet>
#include <QStandardPaths>
#include <QTextStream>

namespace glossarystore {

QString storeDir()
{
    return QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation)
           + "/glossary";
}

QString globalFile()
{
    return storeDir() + "/global.json";
}

QJsonObject load(SeedType)
{
    QFile f(globalFile());
    if (!f.open(QIODevice::ReadOnly)) return {};
    return QJsonDocument::fromJson(f.readAll()).object();
}

int compileToXuat(SeedType seed, const QString &gameDir, QString *err, bool enabled, const QString &dictionaryPath)
{
    // 编译区标记：其上为用户条目，其下为本工具每次重写的编译条目（XUAT 忽略 // 行）
    static const QString kCompiledMarker = "// ---- anonGameTools compiled entries below (regenerated at launch; put your own entries above) ----";
    const auto readText = [](const QString &file) {
        QFile f(file);
        return f.open(QIODevice::ReadOnly) ? QString::fromUtf8(f.readAll()) : QString();
    };
    // 词典文件按 _Substitutions.txt 的行规则解析：去空行/注释，只收含 '=' 的行
    const auto parseLines = [](const QString &text) {
        QStringList lines;
        for (const QString &line : text.split('\n')) {
            const QString trimmed = line.trimmed();
            if (!trimmed.isEmpty() && !trimmed.startsWith("//") && trimmed.contains('='))
                lines << trimmed;
        }
        return lines;
    };

    // 无标记的旧文件兜底：本工具编译过的行 = 三套内置词典 ∪ 全局表 ∪ 导入词典；其余才是用户条目
    QSet<QString> builtIn;
    for (const QStringList &pairs : {glossaryseeds::adult(), glossaryseeds::standard(), glossaryseeds::galgame()})
        for (const QString &pair : pairs) builtIn.insert(pair);
    const QJsonObject global = load();
    const QStringList imported = parseLines(readText(dictionaryPath));
    QSet<QString> compiled = builtIn;
    for (auto it = global.begin(); it != global.end(); ++it)
        compiled.insert(it.key() + "=" + it.value().toString());
    for (const QString &pair : imported) compiled.insert(pair);

    // 开关开：所选内置词典，叠加全局表（跳过旧版落盘的种子行，换种子才生效），再叠加导入词典
    QJsonObject terms;
    if (enabled) {
        const QStringList pairs = seed == SeedType::Adult ? glossaryseeds::adult()
                                : seed == SeedType::Standard ? glossaryseeds::standard()
                                : seed == SeedType::Galgame ? glossaryseeds::galgame()
                                : QStringList();
        for (const QString &pair : pairs)
            terms.insert(pair.section('=', 0, 0), pair.section('=', 1));
        for (auto it = global.begin(); it != global.end(); ++it)
            if (!builtIn.contains(it.key() + "=" + it.value().toString()))
                terms.insert(it.key(), it.value());
        for (const QString &pair : imported)
            terms.insert(pair.section('=', 0, 0), pair.section('=', 1));
    }

    const QString path = gameDir
        + "/BepInEx/plugins/XUnity.AutoTranslator/Translation/_Substitutions.txt";
    if (!deployment::backupPaths(gameDir, {path}, err)) return -1; // 改写前备份（首次）
    QDir().mkpath(gameDir + "/BepInEx/plugins/XUnity.AutoTranslator/Translation");

    // 读取用户既有条目（保留，不清空）：有标记取标记以上；无标记按集合剔除上次编译进去的行
    const QString existing = readText(path);
    const int marker = existing.indexOf(kCompiledMarker);
    QStringList userLines;
    for (const QString &line : parseLines(marker >= 0 ? existing.left(marker) : existing))
        if (marker >= 0 || !compiled.contains(line)) userLines << line;

    // 术语 → 条目（跳过用户词典已有的原文，不重复）
    QStringList out;
    QSet<QString> seenSources;
    for (const QString &l : userLines) {
        out << l;
        seenSources.insert(l.section('=', 0, 0));
    }
    out << kCompiledMarker;
    int added = 0;
    for (auto it = terms.begin(); it != terms.end(); ++it) {
        if (seenSources.contains(it.key())) continue;
        out << it.key() + "=" + it.value().toString();
        ++added;
    }

    QFile f(path);
    if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        if (err) *err = f.errorString();
        return -1;
    }
    f.write(("// anonGameTools glossary (auto-compiled; user entries preserved)\n"
             + out.join('\n')).toUtf8());
    f.close();
    return added;
}

namespace {
struct PromptTermTable {
    QReadWriteLock guard;
    QMap<QString, QString> imported, builtin;
};

PromptTermTable &promptTable()
{
    static PromptTermTable table;
    return table;
}
} // namespace

void setPromptTerms(const QString &importedFile, const QMap<QString, QString> &builtin)
{
    // 导入文件：每行第一个 '=' 分隔原文与译文，两侧去空白后均非空才收录，后出现的同名行覆盖前者
    QMap<QString, QString> imported;
    QFile file(importedFile);
    if (!importedFile.isEmpty() && file.open(QIODevice::ReadOnly | QIODevice::Text)) {
        QTextStream lines(&file);
        lines.setEncoding(QStringConverter::Utf8);
        QString line;
        while (lines.readLineInto(&line)) {
            const int split = line.indexOf('=');
            if (split <= 0) continue;
            const QString source = line.left(split).trimmed(), target = line.mid(split + 1).trimmed();
            if (!source.isEmpty() && !target.isEmpty()) imported.insert(source, target);
        }
    }
    auto &table = promptTable();
    QWriteLocker hold(&table.guard);
    table.imported = std::move(imported);
    table.builtin = builtin;
}

QString promptTermsFor(const QString &text)
{
    auto &table = promptTable();
    QReadLocker hold(&table.guard);
    QStringList hits;
    QSet<QString> taken; // 已收录原文（小写）：导入文件给出译法后，内置种子同名词不再重复
    for (auto it = table.imported.cbegin(); it != table.imported.cend(); ++it) {
        if (!text.contains(it.key(), Qt::CaseInsensitive)) continue;
        hits << it.key() + " = " + it.value();
        taken.insert(it.key().toLower());
    }
    for (auto it = table.builtin.cbegin(); it != table.builtin.cend(); ++it) {
        if (taken.contains(it.key().toLower()) || !text.contains(it.key(), Qt::CaseInsensitive)) continue;
        hits << it.key() + " = " + it.value();
        taken.insert(it.key().toLower());
    }
    return hits.isEmpty() ? QString() : "【术语对照 / Glossary】\n" + hits.join('\n') + '\n';
}

} // namespace glossarystore
