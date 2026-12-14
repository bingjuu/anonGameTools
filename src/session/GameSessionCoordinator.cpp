#include "session/GameSessionCoordinator.h"
#include "translation/TranslationServer.h"
#include <algorithm>

GameSessionCoordinator::GameSessionCoordinator(TranslationServer *server, QObject *parent)
    : QObject(parent), m_server(server)
{
    connect(m_server, &TranslationServer::serverStarted, this, [this] {
        for (const auto &id : std::exchange(m_waitingForProxy, {}))
            if (m_owners.value(id)) emit translationSetReady(id, true); // 等待期间又关掉的不补发
    });
    connect(m_server, &TranslationServer::startFailed, this, [this] { // 代理没起来：撤销等待中的开启，界面退回关闭
        for (const auto &id : std::exchange(m_waitingForProxy, {})) {
            if (!m_owners.value(id)) continue;
            m_owners.insert(id, false);
            m_server->setTranslationAdmission(id, false);
            emit translationStartFailed(id);
        }
    });
}

void GameSessionCoordinator::translationSessionStarted(const QString &id, const QString &token, bool enabled)
{
    m_owners.insert(id, enabled);
    m_server->registerTranslationSession(id, token, enabled); // 代理侧同会话准入（独立翻译令牌），与游戏内闸门一致
    if (enabled && !m_server->isRunning() && !m_server->isStopping()) emit startServerRequested();
}

void GameSessionCoordinator::translationPreferenceChanged(bool enabled, const QString &sessionId)
{
    // 开关计入共享服务 owner。关闭：先让桥关闸，桥确认后（translationOffConfirmed）才关代理准入——空档里的批次不吃 409
    m_owners.insert(sessionId, enabled);
    if (!enabled) { emit translationSetReady(sessionId, false); return; }
    m_server->setTranslationAdmission(sessionId, true);
    if (m_server->isRunning()) { emit translationSetReady(sessionId, true); return; }
    m_waitingForProxy.insert(sessionId); // 开启：代理监听后桥才开闸并重挂可见文本
    if (!m_server->isStopping() && !m_server->isStarting()) emit startServerRequested();
}

void GameSessionCoordinator::translationOffConfirmed(const QString &sessionId)
{
    if (!m_owners.value(sessionId)) m_server->setTranslationAdmission(sessionId, false); // 期间又开启则保持准入
}

void GameSessionCoordinator::gameSessionEnded(const QString &id)
{
    m_owners.remove(id);
    m_server->removeTranslationSession(id); // 注销代理侧会话（含令牌），不跨启动累积
    gameFinished();
}

void GameSessionCoordinator::gameFinished()
{
    if (!hasEnabledOwner()) emit stopServerRequested();
}

bool GameSessionCoordinator::hasEnabledOwner() const
{
    return std::find(m_owners.cbegin(), m_owners.cend(), true) != m_owners.cend();
}
