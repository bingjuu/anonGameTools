#pragma once
#include <QWidget>
#include <QJsonObject>
#include <QHash>
#include "CheatBridgeClient.h"
#include "Deployment.h"
class QLabel;
class QFrame;
class QLineEdit;
class QPushButton;
class QComboBox;
class QTableWidget;
class QWidget;
class QCheckBox;
class QTimer;
class QSlider;

class CheatCenterWindow : public QWidget
{
    Q_OBJECT
public:
    explicit CheatCenterWindow(QWidget *parent = nullptr);
    void openSession(const GameSession &session);
    void closeSession(const QString &reason);
    void setCapabilities(const QJsonObject &capabilities);
    bool isSessionConnected() const;
    CheatBridgeClient *client() const { return m_client; }
    void updateLanguage(int lang);
    void setTranslationPreference(bool enabled, bool deployed = true); // deployed=false：本次启动没启用 XUAT → 本会话开关停用（「未部署翻译插件」）
    void setTranslationLive(bool enabled); // 同拨动控制台的翻译开关（不屏蔽信号：走开关自己的 toggled 处理）
    void sendTranslationSet(bool enabled); // 向桥发 /translation/set；由主窗口在代理就绪后调用（开关本身只发 translationPreferenceChanged）
    void rejectTranslationOn(); // 代理没起来：开关退回关闭（不发信号）、状态「已关闭」、失败提示
    QJsonObject translationState() const { return m_lastTranslationState; } // 运行时上次确认的翻译状态（未确认为空）
    void setGameDirectory(const QString &gameDir); // 去马赛克状态行读取该游戏的 BepInEx 日志；切换即重置扫描
    void stepSpeed(int direction); // +1 上一档预设，-1 下一档，0 恢复 1×（Ctrl+Alt 热键）
signals:
    void translationPreferenceChanged(bool enabled, const QString &sessionId);
    void translationOffConfirmed(const QString &sessionId); // 桥对 /translation/set 回报 actual=off
    void speedControlChanged(bool available); // 能力到达：timeScale 是否可用（主窗口据此注册热键）
    void capabilitiesChanged(const QJsonObject &capabilities); // setCapabilities 末尾发出：主窗口据此把 Agent 绑到本客户端
private:
    struct Pending { quint64 selection = 0; quint64 readSerial = 0; QString stage; QJsonObject arguments; };
    enum TranslationWord { NotConnected, Checking, On, Off, Unknown, NotDeployed }; // 翻译行状态短词（文案表 kTranslationWords 同序）
    void setTranslationWord(TranslationWord word); // 记下当前短词并按界面语言显示；清掉悬停说明
    void updateObjectControls();
    void clearObjectView();
    void clearSelection();
    void selectObject(int index);
    void send(const QString &path, const QString &stage, const QJsonObject &args = {});
    void handle(const QString &id, const QString &path, const QJsonObject &envelope);
    QJsonObject memberArguments() const;
    void renderEvidence(const QJsonObject &evidence);
    void renderTranslationState(const QJsonObject &state);
    void refreshDemosaicStatus();
    void setSpeed(int hundredths, bool post); // 更新滑块/标签/当前预设；post=true 时 POST /time/scale
    void setRowVisible(QWidget *row, bool visible); // 卡片行连同其上方的 rowSeparator 一起显隐

    CheatBridgeClient *m_client = nullptr;
    QLabel *m_status = nullptr;
    QLabel *m_capabilityStatus = nullptr;
    QLabel *m_translationStatus = nullptr;
    QLabel *m_translationTitle = nullptr;
    QLabel *m_demosaicTitle = nullptr;
    QLabel *m_demosaicStatus = nullptr;
    QLabel *m_hooksStatus = nullptr;   // 「已拦截 N 个方法」，N=0 隐藏；悬停列出方法
    QTimer *m_demosaicTimer = nullptr;
    QWidget *m_speedRow = nullptr;
    QLabel *m_speedTitle = nullptr;
    QSlider *m_speedSlider = nullptr;
    QLabel *m_speedValue = nullptr;
    QList<QPushButton *> m_speedPresets;
    QString m_gameDir;
    deployment::DemosaicScan m_demosaicScan;
    QLabel *m_candidatesLabel = nullptr;
    QLabel *m_gameTitle = nullptr;     // 「游戏」卡外小标题
    QLabel *m_valuesTitle = nullptr;   // 「数值修改」卡外小标题
    QLabel *m_memberLabel = nullptr;
    QLabel *m_valueLabel = nullptr;
    QHash<QWidget *, QFrame *> m_rowSeparators; // 「游戏」卡：行 → 其上方细线
    QLineEdit *m_type = nullptr;
    QLineEdit *m_member = nullptr;
    QLineEdit *m_value = nullptr;
    QPushButton *m_find = nullptr;
    QPushButton *m_read = nullptr;
    QPushButton *m_write = nullptr;
    QComboBox *m_candidates = nullptr;
    QComboBox *m_operation = nullptr;
    QTableWidget *m_members = nullptr;
    QLabel *m_evidence = nullptr;
    QCheckBox *m_translationPreference = nullptr;
    QJsonObject m_lastTranslationState;
    TranslationWord m_translationWord = NotConnected;
    bool m_translationNotDeployed = false; // 本会话翻译插件未部署：开关关闭并停用，短词保持「未部署翻译插件」到换会话
    bool m_translationRecheck = false; // 翻译状态请求出错：下次 3 s 轮询时再读实际状态
    QString m_translationError;        // 上次记进运行日志的出错原因（同一原因只记一次）
    QJsonObject m_capabilities;
    QJsonObject m_inspection;
    QHash<QString, Pending> m_pending;
    quint64 m_selection = 0;
    quint64 m_readSerial = 0;
    bool m_mutationPending = false;
    QString m_uncertainMutation;
    QJsonObject m_mutationArguments;
    QString m_selectedObject;
    QString m_snapshotId;
    QJsonObject m_lastRead;
    QJsonObject m_writeEvidence;
    int m_lang = 1;
};
