// Copyright 2026 anonGameTools contributors
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include <QString>
#include <utility>

namespace agt {

template <typename T>
struct Result {
    bool ok = false;
    QString code;
    QString msgZh;
    QString msgEn;
    bool retryable = false;
    T value{};

    static Result success(T val)
    {
        Result r;
        r.ok = true;
        r.value = std::move(val);
        return r;
    }

    static Result failure(QString errCode, QString zh, QString en, bool isRetryable = false)
    {
        Result r;
        r.ok = false;
        r.code = std::move(errCode);
        r.msgZh = std::move(zh);
        r.msgEn = std::move(en);
        r.retryable = isRetryable;
        return r;
    }

    QString message(int lang) const
    {
        return lang == 0 ? msgEn : msgZh;
    }

    explicit operator bool() const noexcept { return ok; }
};

template <>
struct Result<void> {
    bool ok = false;
    QString code;
    QString msgZh;
    QString msgEn;
    bool retryable = false;

    static Result success()
    {
        Result r;
        r.ok = true;
        return r;
    }

    static Result failure(QString errCode, QString zh, QString en, bool isRetryable = false)
    {
        Result r;
        r.ok = false;
        r.code = std::move(errCode);
        r.msgZh = std::move(zh);
        r.msgEn = std::move(en);
        r.retryable = isRetryable;
        return r;
    }

    QString message(int lang) const
    {
        return lang == 0 ? msgEn : msgZh;
    }

    explicit operator bool() const noexcept { return ok; }
};

} // namespace agt
