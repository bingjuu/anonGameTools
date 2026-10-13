#pragma once
#include <QString>

// 模型 API 地址统一规范化：所有模型请求（翻译 / Unity Agent / 拉取模型 / 测试配置）共用。
// 规则：路径中没有版本段（v1/v2/v1beta…，不区分大小写）就自动补 defaultVersion（按接口格式：/v1，Gemini 为 /v1beta）；
// 已有版本段或已是完整 chat/completions 地址则原样保留，绝不重复拼接。
inline QString apiUrlEnsureVersion(const QString &raw, const QString &defaultVersion = "/v1")
{
    QString url = raw.trimmed();
    while (url.endsWith('/'))
        url.chop(1);
    if (url.isEmpty())
        return url;
    const QString lower = url.toLower();
    if (lower.endsWith("/chat/completions"))
        return url; // 用户已填完整端点，不改写
    // 路径段（跳过 scheme 与主机）里任意一段形如 v1 / v2 / v4beta（v + 数字开头）即视为已带版本
    const int scheme = lower.indexOf("://");
    const int pathStart = lower.indexOf('/', scheme < 0 ? 0 : scheme + 3);
    if (pathStart >= 0) {
        for (const QString &seg : lower.mid(pathStart + 1).split('/'))
            if (seg.size() >= 2 && seg[0] == 'v' && seg[1].isDigit())
                return url;
    }
    return url + defaultVersion;
}

inline QString chatCompletionsUrl(const QString &raw)
{
    QString url = apiUrlEnsureVersion(raw);
    if (url.isEmpty())
        return url;
    if (!url.toLower().endsWith("/chat/completions"))
        url += "/chat/completions";
    return url;
}

inline QString modelsUrl(const QString &raw, const QString &defaultVersion = "/v1")
{
    const QString url = apiUrlEnsureVersion(raw, defaultVersion);
    return url.isEmpty() ? url : url + "/models";
}
