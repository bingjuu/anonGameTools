#pragma once

#include <QHash>
#include <QSet>
#include <QObject>
#include <QString>

class TranslationServer;

// 共享翻译服务的会话 owner 计数：任一会话开启翻译即拉起服务，最后一个开启的 owner 离开才停服
class GameSessionCoordinator : public QObject {
    Q_OBJECT
public:
    explicit GameSessionCoordinator(TranslationServer *server, QObject *parent = nullptr);
    void translationSessionStarted(const QString &id, const QString &token, bool enabled);
    void translationPreferenceChanged(bool enabled, const QString &sessionId);
    void translationOffConfirmed(const QString &sessionId); // 桥已确认关闭：此时才关代理准入（仍为关闭偏好时）
    void gameSessionEnded(const QString &id);
    void gameFinished();
    bool hasEnabledOwner() const;
signals:
    void startServerRequested();
    void stopServerRequested();
    void translationSetReady(const QString &sessionId, bool enabled); // 可以向该会话的桥发 /translation/set 了（开启 = 代理已监听）
    void translationStartFailed(const QString &sessionId);            // 等待中的开启因代理没起来而撤销
private:
    TranslationServer *m_server = nullptr;
    QHash<QString, bool> m_owners;
    QSet<QString> m_waitingForProxy; // 已开启、等代理监听后才通知桥的会话
};
