// Copyright 2026 anonGameTools contributors
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include "bridge_spi/BridgeCapabilities.h"
#include "bridge_spi/BridgeRpcEnvelope.h"
#include "bridge_spi/BridgeTypes.h"
#include "detect/EngineDetector.h"
#include "foundation/ConfigManager.h"

#include <QByteArray>
#include <QJsonObject>
#include <QObject>
#include <QString>
#include <QStringList>
#include <QVariantMap>

#include <functional>

namespace agt::spi {

inline constexpr const char *kTransportWebCdp = "web-cdp";
inline constexpr const char *kTransportNwjsPlugin = "nwjs-plugin";

struct BridgeLaunchParams {
    engine::EngineProfile profile;
    AppConfig config;
    QString sessionId;
    QString sessionToken;
    QString translationToken;
    quint16 serverPort = 6800;
    bool translationEnabled = false;
    bool demosaicEnabled = false;
    bool muteAudio = false;
};

struct BridgeAttachParams {
    GameSession session;
    engine::EngineProfile profile;
    AppConfig config;
    QString handshakePath;
    QString targetLang;
    QString translationToken;
    quint16 serverPort = 6800;
    bool translationEnabled = false;
    bool demosaicEnabled = false;
    bool hasAntiCheat = false;
    int timeoutMs = 15000;
};

struct BridgeLaunchResult {
    bool ok = false;
    qint64 pid = 0;
    QString errorZh;
    QString errorEn;
};

class IGameBridge : public QObject
{
    Q_OBJECT
public:
    explicit IGameBridge(QObject *parent = nullptr);
    ~IGameBridge() override = default;

    virtual QString bridgeKey() const = 0;
    virtual EngineCapabilities capabilities() const = 0;
    virtual BridgeState state() const = 0;
    virtual GameSession session() const = 0;

    virtual bool isConnected() const { return state() == BridgeState::Connected; }
    virtual bool isAttaching() const { return state() == BridgeState::Attaching; }
    virtual bool isAttached(qint64 pid = 0) const;

    virtual BridgeLaunchResult launchAndAttach(const BridgeLaunchParams &params);
    virtual void attachExisting(const BridgeAttachParams &params,
                                std::function<void(bool ok, const QString &error)> onDone = {});
    virtual bool attachSync(const BridgeAttachParams &params, QString *errorOut = nullptr);

    virtual void detach(qint64 pid = 0) = 0;
    virtual void detachAsync(qint64 pid = 0);
    virtual void redirectPid(qint64 newPid);

    virtual bool setTranslationEnabled(bool enabled,
                                       QString *errorOut = nullptr,
                                       std::function<void(bool ok, const QString &error)> onDone = {});
    virtual bool isTranslationEnabled() const { return false; }
    virtual bool isHooksReady() const { return isConnected(); }
    virtual void updateTranslationEndpoint(const QString &baseUrl,
                                           const QString &sessionId,
                                           const QString &token,
                                           const QString &targetLang = {});
    virtual bool setDemosaicEnabled(bool enabled, QString *errorOut = nullptr);

    virtual bool setSpeedMultiplier(double multiplier,
                                    QString *errorOut = nullptr,
                                    std::function<void(bool ok, const QString &error)> onDone = {});
    virtual bool restoreSpeedSync(int timeoutMs = 1500);
    virtual double currentSpeed(qint64 pid = 0) const;
    virtual bool isSpeedInjected(qint64 pid = 0) const;

    virtual QString invoke(const QString &route,
                           const QByteArray &method,
                           const QJsonObject &args = {},
                           int timeoutMs = 15000);
    virtual QString invoke(const QString &route,
                           const QByteArray &method,
                           const QJsonObject &args,
                           std::function<void(const BridgeRpcEnvelope &)> onDone,
                           int timeoutMs = 15000);
    virtual void cancelRequest(const QString &requestId);
    virtual void cancelSession();

    virtual void releaseResources(const QStringList &objects, const QStringList &snapshots);
    virtual void acknowledge(const QString &requestId);
    virtual bool acceptResponse(const CheatResponse &response) const;

    virtual QString transportTag() const { return bridgeKey(); }
    virtual QVariantMap diagnostics() const { return {}; }

signals:
    void stateChanged(agt::spi::BridgeState state);
    void connectedChanged(bool connected);
    void sessionChanged();
    void capabilitiesChanged(const agt::spi::EngineCapabilities &capabilities);
    void hooksReadyChanged(qint64 pid, bool ready);
    void speedChanged(qint64 pid, double multiplier, bool injected);
    void pidRedirected(qint64 oldPid, qint64 newPid);
    void degraded(qint64 pid, const QString &reason);
    void rpcCompleted(const QString &requestId, const QString &route, const agt::spi::BridgeRpcEnvelope &envelope);
    void rpcFailed(const QString &requestId, const QString &route, const QString &error);
    void bridgeLog(const QString &message);
};

} // namespace agt::spi
