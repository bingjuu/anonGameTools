#pragma once
#include <QByteArray>
#include <QJsonArray>
#include <QJsonObject>
#include <QString>

// 上下文压缩的纯函数部分（spec §4，§4.5 去掉 Tier 0 与硬截断）：预算、估算、配对安全的切点、旧工具结果打桩、检查点消息。
// 消息为 LlmApi 的 Chat 形状 {role, content, tool_calls?, tool_call_id?, is_error?, _native?}；摘要请求本身由控制器发起。
namespace agentctx {
struct Budget { int window, trigger, target, retainTokens, minReclaim; };
Budget budget(int window);                                   // trigger 0.8W, target 0.5W, retain 0.25W, minReclaim max(4096, 0.05W)
int heur(const QString &text);                               // ceil(ASCII/4) + 非 ASCII 字符数
int heur(const QJsonObject &message);                        // heur(compact JSON without _image) + 4 (+ 1000 if _image present)
int heur(const QJsonArray &messages);
int estimate(int anchorUsage, int heurAtAnchor, int heurNow);   // anchorUsage < 0 → ceil(heurNow * 1.15)
bool balancedAt(const QJsonArray &messages, int index);      // [0,index) 内未配对的工具调用数为 0
int tailStart(const QJsonArray &messages, int minRounds, int retainTokens);   // 受保护尾部起点（round = 一条 assistant）
QString makeStub(const QJsonObject &assistantCall, const QJsonObject &toolMessage);   // assistantCall = tool_calls 中的一项
int stripExcessImages(QJsonArray &messages, int keepLatest = 2); // 保留最近 keepLatest 张 _image 附件，剥离更早截图，返回回收的 heur
int maskOld(QJsonArray &messages, int protectFrom, int minReclaim);   // 返回回收的 heur；0 = 未改动
int chooseCut(const QJsonArray &messages, int protectFrom, int excess);   // head heur ≥ excess 的最小平衡切点，否则 protectFrom
QString summaryInstruction();
QJsonObject checkpointMessage(const QString &summary);
void replaceHead(QJsonArray &messages, int cut, const QJsonObject &checkpoint);
QByteArray fingerprint(const QJsonArray &messages);          // compact JSON 的 sha1
}
