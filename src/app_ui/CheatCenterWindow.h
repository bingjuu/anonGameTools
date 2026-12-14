#pragma once
#include <QWidget>
#include <QJsonObject>
#include <QHash>
#include <memory>
#include "bridge_spi/IGameBridge.h"
#include "deployment/Deployment.h"
#include "detect/EngineDetector.h"
class QLabel;
class QFrame;
class QLineEdit;
class QPushButton;
class QComboBox;
class QEvent;
class QTableView;
class QWidget;
class QCheckBox;
class QTimer;
class QSlider;

namespace cheatcenter_detail {
class ObjectMembersTableModel;
}

class CheatCenterWindow : public QWidget
{
    Q_OBJECT
public:
    explicit CheatCenterWindow(QWidget *parent = nullptr);
    void openSession(const GameSession &session);
    void openUniversalSession(const engine::EngineProfile &profile,
                              qint64 pid,
                              bool translationSupported,
                              bool bridgeConnected);
    void closeSession(const QString &reason);
    void setCapabilities(const QJsonObject &capabilities);
    bool isSessionConnected() const;
    agt::spi::IGameBridge *bridge() const { return m_bridge.get(); }
    void updateLanguage(int lang);
    void setTranslationPreference(bool enabled, bool deployed = true); // deployed=false：本次启动没启用 XUAT → 本会话开关停用（「未部署翻译插件」）
    void setTranslationLive(bool enabled); // 同拨动控制台的翻译开关（不屏蔽信号：走开关自己的 toggled 处理）
    void sendTranslationSet(bool enabled); // 向桥发 /translation/set；由主窗口在代理就绪后调用（开关本身只发 translationPreferenceChanged）
    void rejectTranslationOn(const QString &reason = QString()); // 代理没起来：开关退回关闭（不发信号）、状态「已关闭」、失败提示
    QJsonObject translationState() const { return m_lastTranslationState; } // 运行时上次确认的翻译状态（未确认为空）
    void setGameDirectory(const QString &gameDir); // 去马赛克状态行读取该游戏的 BepInEx 日志；切换即重置扫描
    void stepSpeed(int direction); // +1 上一档预设，-1 下一档，0 恢复 1×（Ctrl+Alt 热键）
    void syncSpeedDisplay(double multiplier); // 静默同步滑块与标签显示（不回发调速请求）

    // 统一 4 阵营控制面板状态接口
    enum class NativeLiveHookKind : uint8_t { None = 0, Rgss, Ue4ss, NativeText };
    void setNativeLiveHookKind(NativeLiveHookKind kind);
    void updateUniversalPid(qint64 pid);
    void setUniversalTranslationState(bool enabled, bool active);
    void setUniversalBridgeConnected(bool connected);
    void setSpeedModeInfo(const QString &zhBadge, const QString &enBadge,
                          bool speedEnabled = true, const char *tone = "secondary");
    void setMToolStatus(int fileCount, quint64 entryCount, quint64 recordedCount, bool recordingEnabled);
    void setGameDataSummary(const QString &summary);
    bool isUniversalSession() const { return m_universalMode; }
    engine::RuntimeFamily activeRuntimeFamily() const { return m_activeProfile.family; }
    qint64 universalPid() const { return m_universalPid; }

signals:
    void translationPreferenceChanged(bool enabled, const QString &sessionId);
    void translationOffConfirmed(const QString &sessionId); // 桥对 /translation/set 回报 actual=off
    void speedControlChanged(bool available); // 能力到达：timeScale 是否可用（主窗口据此注册热键）
    void capabilitiesChanged(const QJsonObject &capabilities); // setCapabilities 末尾发出：主窗口据此把 Agent 绑到本客户端

    // 全阵营统一控制信号（由 MainWindow 路由到原生桥 / NativeSpeedhack / MToolTranslationStore / AgentPage）
    void universalSpeedRequested(double multiplier);
    void universalTranslationToggled(bool enabled);
    void mtoolImportRequested(const QString &gameDir);
    void mtoolRecordingToggled(const QString &gameDir, bool enabled);
    void mtoolExportRequested(const QString &gameDir);
    void mtoolClearRequested(const QString &gameDir);
    void offlineWorkshopRequested(const engine::EngineProfile &profile);
    void openAgentRequested(const QString &prefillPrompt);
    void rpgGoldChangeRequested(qint64 gold);
    void rpgNoclipToggled(bool enabled);

protected:
    void changeEvent(QEvent *event) override;

private:
    enum class EvidenceKind : uint8_t { None = 0, WriteEvidence, ReadValue, ObjectRef, RpcError };
    struct Pending { quint64 selection = 0; quint64 readSerial = 0; quint64 translationSerial = 0; QString stage; QJsonObject arguments; };
    enum TranslationWord { NotConnected, Checking, On, Off, Unknown, NotDeployed }; // 翻译行状态短词（文案表 kTranslationWords 同序）
    void setTranslationWord(TranslationWord word); // 记下当前短词并按界面语言显示；清掉悬停说明
    void updateObjectControls();
    void clearObjectView();
    void clearSelection();
    void selectObject(int index);
    void send(const QString &path, const QString &stage, const QJsonObject &args = {});
    void handle(const QString &id, const QString &path, const agt::spi::BridgeRpcEnvelope &envelope);
    agt::spi::IGameBridge *ensureUnityBridge();
    QJsonObject memberArguments() const;
    void renderEvidence(const QJsonObject &evidence);
    void refreshEvidenceText();
    void renderTranslationState(const QJsonObject &state);
    void refreshDemosaicStatus();
    void refreshUniversalHeader();
    QString nativeLiveHookReadyText() const;
    void refreshMToolLabel();
    void refreshSpeedModeLabel();
    void applyCardMode(bool universalNonUnity);
    void setSpeed(int hundredths, bool post); // 更新滑块/标签/当前预设；post=true 时发送倍率
    void setRowVisible(QWidget *row, bool visible); // 卡片行连同其上方的 rowSeparator 一起显隐

    std::unique_ptr<agt::spi::IGameBridge> m_bridge;
    QLabel *m_status = nullptr;
    QLabel *m_capabilityStatus = nullptr;
    QLabel *m_translationStatus = nullptr;
    QLabel *m_translationTitle = nullptr;
    QWidget *m_translationRowWidget = nullptr;
    QWidget *m_mtoolRow = nullptr;
    QLabel *m_mtoolTitle = nullptr;
    QLabel *m_mtoolStatus = nullptr;
    QPushButton *m_mtoolImportBtn = nullptr;
    QCheckBox *m_mtoolRecordCheck = nullptr;
    QPushButton *m_mtoolExportBtn = nullptr;
    QPushButton *m_mtoolClearBtn = nullptr;
    QPushButton *m_offlineWorkshopBtn = nullptr;
    int m_mtoolFileCount = 0;
    quint64 m_mtoolEntryCount = 0;
    quint64 m_mtoolRecordedCount = 0;
    bool m_mtoolRecordingEnabled = false;
    QWidget *m_demosaicRow = nullptr;
    QLabel *m_demosaicTitle = nullptr;
    QLabel *m_demosaicStatus = nullptr;
    QPushButton *m_demosaicAgentBtn = nullptr;
    QLabel *m_hooksStatus = nullptr;   // 「已拦截 N 个方法」，N=0 隐藏；悬停列出方法
    QTimer *m_demosaicTimer = nullptr;
    QWidget *m_speedRow = nullptr;
    QLabel *m_speedTitle = nullptr;
    QSlider *m_speedSlider = nullptr;
    QLabel *m_speedValue = nullptr;
    QLabel *m_speedModeBadge = nullptr;
    QString m_speedBadgeZh;
    QString m_speedBadgeEn;
    const char *m_speedBadgeTone = "secondary";
    bool m_speedEnabled = true;
    QList<QPushButton *> m_speedPresets;
    QWidget *m_gameDataRow = nullptr;
    QLabel *m_gameDataTitle = nullptr;
    QLabel *m_gameDataStatus = nullptr;
    QString m_gameDataSummary;
    QString m_gameDir;
    deployment::DemosaicScan m_demosaicScan;
    QLabel *m_candidatesLabel = nullptr;
    QLabel *m_gameTitle = nullptr;     // 「游戏」卡外小标题
    QLabel *m_valuesTitle = nullptr;   // 「数值修改」/「快捷操作」卡外小标题
    QLabel *m_memberLabel = nullptr;
    QLabel *m_valueLabel = nullptr;
    QHash<QWidget *, QFrame *> m_rowSeparators; // 「游戏」卡：行 → 其上方细线
    QList<QWidget *> m_unityValuesWidgets; // Card 1 中 Unity 专属控件与分隔线
    QWidget *m_quickActionsWidget = nullptr;
    QWidget *m_rpgQuickWidget = nullptr;
    QLabel *m_rpgGoldLabel = nullptr;
    QLineEdit *m_rpgGoldEdit = nullptr;
    QPushButton *m_rpgGoldApplyBtn = nullptr;
    QLabel *m_rpgNoclipLabel = nullptr;
    QCheckBox *m_rpgNoclipSwitch = nullptr;
    QLabel *m_agentQuickHint = nullptr;
    QPushButton *m_goAgentBtn = nullptr;
    QLineEdit *m_type = nullptr;
    QLineEdit *m_member = nullptr;
    QLineEdit *m_value = nullptr;
    QPushButton *m_find = nullptr;
    QPushButton *m_read = nullptr;
    QPushButton *m_write = nullptr;
    QComboBox *m_candidates = nullptr;
    QComboBox *m_operation = nullptr;
    QTableView *m_members = nullptr;
    cheatcenter_detail::ObjectMembersTableModel *m_membersModel = nullptr;
    QLabel *m_evidence = nullptr;
    EvidenceKind m_evidenceKind = EvidenceKind::None;
    QString m_evidenceParam;
    bool m_evidenceUnknownPrefix = false;
    QStringList m_hookNames;
    QCheckBox *m_translationPreference = nullptr;
    QJsonObject m_lastTranslationState;
    TranslationWord m_translationWord = NotConnected;
    bool m_translationNotDeployed = false; // 本会话翻译插件未部署：开关关闭并停用，短词保持「未部署翻译插件」到换会话
    bool m_translationRecheck = false; // 翻译状态请求出错：下次 3 s 轮询时再读实际状态
    QString m_translationError;        // 上次记进运行日志的出错原因（同一原因只记一次）
    bool m_universalMode = false;
    bool m_universalTranslationSupported = false;
    bool m_universalBridgeConnected = false;
    NativeLiveHookKind m_nativeLiveHookKind = NativeLiveHookKind::None;
    qint64 m_universalPid = 0;
    engine::EngineProfile m_activeProfile;
    QJsonObject m_capabilities;
    QJsonObject m_inspection;
    QHash<QString, Pending> m_pending;
    quint64 m_selection = 0;
    quint64 m_readSerial = 0;
    quint64 m_translationSerial = 0;
    bool m_mutationPending = false;
    QString m_uncertainMutation;
    QJsonObject m_mutationArguments;
    QString m_selectedObject;
    QString m_snapshotId;
    QJsonObject m_lastRead;
    QJsonObject m_writeEvidence;
    int m_lang = 1;
};
