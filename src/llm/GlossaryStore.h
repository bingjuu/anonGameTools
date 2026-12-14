#pragma once
#include <QString>
#include <QStringList>
#include <QJsonObject>
#include <QMap>
#include <cstdint>

// ==========================================
// GlossaryStore：术语表全局持久层（纯逻辑，无网络无 UI，可单测）
// - 全局表：%LOCALAPPDATA%/anonGameTools/glossary/global.json（{"术语":"译名"}），只读（旧版遗留数据，本工具不再写入）
// - 编译器：所选内置词典(seed，None=无)+全局表+导入词典写入游戏目录 XUAT 原生词典 _Substitutions.txt；
//   编译条目写在标记行之下、用户条目在其上；每次重编译只保留标记以上的用户条目（无标记的旧文件按
//   三套内置词典/全局表/导入词典逐行剔除）；enabled=false 时只留用户条目
// ==========================================
namespace glossarystore {

QString storeDir();
QString globalFile();                                 // 全局术语表 global.json（跨游戏共享）

// JSON 读取（格式 {"术语":"译名",...}；损坏文件视为空表）
enum class SeedType { None, Adult, Galgame, Standard };
QJsonObject load(SeedType seed = SeedType::Galgame); // 只读 global.json，缺失/损坏=空表，从不写盘（seed 参数保留未用）

// 合并写入游戏目录 XUAT 词典；返回本次写入的术语条数（不含用户条目），失败 -1
int compileToXuat(SeedType seed, const QString &gameDir, QString *err, bool enabled = true, const QString &dictionaryPath = QString()); // 开关开：种子表(seed)+全局表+导入词典(dictionaryPath) → 游戏词典

// 提示词术语（进程内一份，翻译线程并发只读）：导入文件 source=target 行优先于内置种子词条
void setPromptTerms(const QString &importedFile, const QMap<QString, QString> &builtin);
QString promptTermsFor(const QString &text); // 原文中出现的术语拼成 system 段落；无命中返回空串
QString promptTermsForWithStats(const QString &text,
                                uint64_t *transitionsOut = nullptr,
                                uint64_t *seenInitOpsOut = nullptr);

} // namespace glossarystore
