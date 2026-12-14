#include "app_ui/CheatCenterWindow.h"
#include "detail/CheatCenterWindowInternal.h"

#include "ui_kit/ConsolePresentation.h"
#include "foundation/LogManager.h"
#include "ui_kit/ThemeOverlays.h"
#include "bridge_spi/UnityValue.h"

#include <QCheckBox>
#include <QComboBox>
#include <QJsonArray>
#include <QJsonDocument>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QSignalBlocker>
#include <QTableView>
#include <QTimer>
#include <utility>

using namespace cheatcenter_detail;

void CheatCenterWindow::clearSelection()
{
    const auto oldObject = m_selectedObject;
    const auto oldSnapshot = m_snapshotId;
    ++m_selection;
    ++m_readSerial;
    m_mutationPending = false;
    m_uncertainMutation.clear();
    m_mutationArguments = {};
    m_selectedObject.clear();
    m_snapshotId.clear();
    m_lastRead = {};
    m_inspection = {};
    if (m_bridge && m_bridge->isConnected() && (!oldObject.isEmpty() || !oldSnapshot.isEmpty()))
        m_bridge->releaseResources(oldObject.isEmpty() ? QStringList{} : QStringList{oldObject}, oldSnapshot.isEmpty() ? QStringList{} : QStringList{oldSnapshot});
    if (m_membersModel) m_membersModel->clear();
    m_member->clear();
    m_value->clear();
    m_evidenceKind = EvidenceKind::None;
    m_evidenceParam.clear();
    m_evidenceUnknownPrefix = false;
    m_evidence->clear();
    updateObjectControls();
}

void CheatCenterWindow::clearObjectView()
{
    clearSelection();
    QSignalBlocker blocker(m_candidates);
    m_candidates->clear();
    m_candidates->setEnabled(false);
    m_pending.clear();
}

void CheatCenterWindow::send(const QString &path, const QString &stage, const QJsonObject &args)
{
    if (stage == "read" || stage == "verify" || stage == "reconcile") ++m_readSerial;
    if (stage == "write") {
        m_mutationPending = true;
        m_mutationArguments = args;
        ++m_readSerial;
        updateObjectControls();
    }
    const auto id = m_bridge ? m_bridge->invoke(path, path == "/capabilities" || path == "/translation/state" ? "GET" : "POST", args) : QString();
    if (!id.isEmpty()) m_pending.insert(id, {m_selection, m_readSerial, m_translationSerial, stage, args});
}

QJsonObject CheatCenterWindow::memberArguments() const
{
    QJsonObject args{{"objectId", m_selectedObject}};
    if (m_member->text().trimmed().startsWith('[')) {
        const auto path = QJsonDocument::fromJson(m_member->text().toUtf8());
        if (path.isArray()) args["path"] = path.array();
    } else {
        args["member"] = m_member->text();
    }
    return args;
}

void CheatCenterWindow::selectObject(int index)
{
    if (index < 0) return;
    const auto id = m_candidates->itemData(index).toString();
    clearSelection();
    m_selectedObject = id;
    send("/objects/inspect", "inspect", {{"objectId", id}});
}

void CheatCenterWindow::handle(const QString &id, const QString &, const agt::spi::BridgeRpcEnvelope &envelope)
{
    if (!m_pending.contains(id)) return;
    const auto pending = m_pending.take(id);
    if (pending.stage != "capabilities" && pending.stage != "translation" && pending.selection != m_selection) return;
    if ((pending.stage == "read" || pending.stage == "verify" || pending.stage == "reconcile") && pending.readSerial != m_readSerial) {
        const auto snapshot = envelope.result.value("snapshotId").toString();
        if (!snapshot.isEmpty() && m_bridge) m_bridge->releaseResources({}, {snapshot});
        return;
    }
    const auto result = envelope.result;
    const auto executionState = envelope.state;
    if (pending.stage == "write" && (executionState == "unknown" || executionState == "executed-unverified")) {
        m_uncertainMutation = id;
        m_mutationArguments = pending.arguments;
        m_writeEvidence["state"] = executionState;
        renderEvidence(m_writeEvidence);
        send("/requests/status", "status", {{"requestId", id}});
        return;
    }
    const auto error = !envelope.error.isEmpty() ? envelope.error : result["error"].toString();
    if (!error.isEmpty() || executionState == "not-executed") {
        if (pending.stage == "translation" || pending.stage == "translationSet") {
            if (!m_translationNotDeployed) { // 未部署而停用时保持「未部署翻译插件」到换会话
                setTranslationWord(Unknown);
                m_translationStatus->setToolTip(consoleui::error(error, m_lang)); // 原因只放悬停说明，行内只留短词
            }
            if (std::exchange(m_translationError, error) != error)
                LogManager::instance().addLog(consoleui::text(m_lang, "翻译状态请求失败：%1", "Translation state request failed: %1").arg(error.toHtmlEscaped()));
            m_translationRecheck = true; // 回退到实际状态（开关不被 desired 卡住）：等下次轮询再读，出错的桥不被连续请求
            return;
        }
        if (pending.stage == "write" && error == "null-for-value-type") // 目标值留空 = 写 null，桥拒绝不能为空的字段
            showToast(this, consoleui::text(m_lang, "该字段不能为空", "This field can't be empty"), true);
        m_mutationPending = false;
        m_snapshotId.clear();
        m_evidenceKind = EvidenceKind::RpcError;
        m_evidenceParam = error;
        m_evidenceUnknownPrefix = false;
        refreshEvidenceText();
        updateObjectControls();
        return;
    }
    if (pending.stage == "capabilities") {
        setCapabilities(result);
        return;
    }
    if (pending.stage == "translation" || pending.stage == "translationSet") {
        // 丢弃已被用户新操作/本地模型等待覆盖的旧 GET /translation/state，避免把开关拨回旧值
        if (pending.stage == "translation"
            && pending.translationSerial != m_translationSerial
            && result.value("deployed").toBool(true)) {
            return;
        }
        renderTranslationState(result);
        if (pending.stage == "translationSet" && result.value("actual").toString() == "off" && m_bridge)
            emit translationOffConfirmed(m_bridge->session().sessionId);
        return;
    }
    if (pending.stage == "find") {
        QSignalBlocker blocker(m_candidates);
        m_candidates->clear();
        const auto rows = result["candidates"].toArray();
        for (const auto &item : rows) {
            const auto row = item.toObject();
            m_candidates->addItem(row["type"].toString() + " · " + row["path"].toString() + " · " + row["name"].toString(), row["objectId"].toString());
        }
        m_candidates->setEnabled(!rows.isEmpty());
        if (rows.size() == 1) selectObject(0);
        else m_candidates->setCurrentIndex(-1);
        return;
    }
    if (pending.stage == "inspect") {
        m_inspection = result;
        QVector<ObjectMemberRow> rows;
        const auto members = result["members"].toArray();
        const auto entries = result["entries"].toArray();
        rows.reserve(members.size() + entries.size());
        for (const auto &item : members) {
            const auto member = item.toObject();
            rows.push_back({member["name"].toString(), member["type"].toString(), member["writable"].toBool()});
        }
        for (const auto &item : entries) {
            const auto entry = item.toObject();
            const auto step = entry.contains("key") ? QJsonObject{{"key", entry["key"]}} : QJsonObject{{"index", entry["index"]}};
            rows.push_back({QString::fromUtf8(QJsonDocument(QJsonArray{step}).toJson(QJsonDocument::Compact)),
                            entry["value"].toObject()["type"].toString(),
                            true});
        }
        if (m_membersModel) m_membersModel->setRows(std::move(rows));
        if (m_membersModel && m_membersModel->rowCount() == 1) m_member->setText(m_membersModel->nameAt(0));
        updateObjectControls();
        return;
    }
    if (pending.stage == "read") {
        if (!m_snapshotId.isEmpty() && m_bridge) m_bridge->releaseResources({}, {m_snapshotId});
        m_snapshotId = result["snapshotId"].toString();
        m_lastRead = result;
        m_value->setText(result["text"].toString());
        if (result.contains("objectId")) {
            m_evidenceKind = EvidenceKind::ObjectRef;
            m_evidenceParam = result["objectId"].toString();
        } else {
            m_evidenceKind = EvidenceKind::ReadValue;
            m_evidenceParam = result["text"].toString();
        }
        m_evidenceUnknownPrefix = false;
        refreshEvidenceText();
        updateObjectControls();
        return;
    }
    if (pending.stage == "status") {
        if (result.value("executing").toBool()) {
            QTimer::singleShot(250, this, [this, selection = m_selection] {
                if (selection == m_selection && m_bridge && m_bridge->isConnected() && !m_uncertainMutation.isEmpty())
                    send("/requests/status", "status", {{"requestId", m_uncertainMutation}});
            });
            return;
        }
        const auto outcome = result.value("outcome").toObject();
        const auto outcomeResult = outcome.value("result").toObject();
        if (!m_uncertainMutation.isEmpty() && m_bridge) m_bridge->acknowledge(m_uncertainMutation);
        if (outcomeResult.contains("target")) m_writeEvidence["target"] = outcomeResult.value("target");
        m_writeEvidence["state"] = outcome.value("state").toString("unknown");
        QJsonObject args{{"objectId", m_mutationArguments.value("objectId")}};
        if (m_mutationArguments.contains("path")) args["path"] = m_mutationArguments.value("path");
        else args["member"] = m_mutationArguments.value("member");
        send("/objects/read", outcome.value("state") == "verified" ? "verify" : "reconcile", args);
        return;
    }
    if (pending.stage == "reconcile") {
        m_writeEvidence["after"] = result;
        m_writeEvidence["state"] = "unknown";
        m_mutationPending = false;
        renderEvidence(m_writeEvidence);
        updateObjectControls();
        return;
    }
    if (pending.stage == "write") {
        m_writeEvidence["target"] = result["target"];
        m_writeEvidence["after"] = result["after"];
        m_writeEvidence["state"] = executionState;
        renderEvidence(m_writeEvidence);
        if (executionState == "verified" || result["state"] == "verified") {
            QJsonObject args{{"objectId", pending.arguments["objectId"]}};
            if (pending.arguments.contains("path")) args["path"] = pending.arguments["path"];
            else args["member"] = pending.arguments["member"];
            send("/objects/read", "verify", args);
        }
        return;
    }
    if (pending.stage == "verify") {
        m_writeEvidence["after"] = result;
        m_writeEvidence["state"] = sameTypedUnityValue(m_writeEvidence["target"].toObject(), result) ? "verified" : "executed-unverified";
        m_mutationPending = false;
        m_snapshotId = result["snapshotId"].toString();
        renderEvidence(m_writeEvidence);
        updateObjectControls();
        return;
    }
}

void CheatCenterWindow::renderEvidence(const QJsonObject &value)
{
    m_writeEvidence = value;
    m_evidenceKind = EvidenceKind::WriteEvidence;
    m_evidenceParam.clear();
    m_evidenceUnknownPrefix = false;
    refreshEvidenceText();
}

void CheatCenterWindow::refreshEvidenceText()
{
    if (!m_evidence) return;
    switch (m_evidenceKind) {
    case EvidenceKind::None:
        break; // Preserve existing text untouched on language change.
    case EvidenceKind::WriteEvidence:
        m_evidence->setText(consoleui::evidenceSummary(m_writeEvidence, m_lang));
        break;
    case EvidenceKind::ReadValue:
        m_evidence->setText(consoleui::text(m_lang, "读取前值：%1", "Value before: %1").arg(m_evidenceParam));
        break;
    case EvidenceKind::ObjectRef:
        m_evidence->setText(consoleui::text(m_lang, "对象引用：%1（可在路径中继续读取）",
                                            "Object reference: %1 (extend the path to read further)")
                                .arg(m_evidenceParam));
        break;
    case EvidenceKind::RpcError:
        m_evidence->setText((m_evidenceUnknownPrefix
                                 ? consoleui::state("unknown", m_lang) + consoleui::text(m_lang, "。", ". ")
                                 : QString())
                            + consoleui::error(m_evidenceParam, m_lang));
        break;
    }
}

void CheatCenterWindow::updateObjectControls()
{
    const bool connected = m_bridge && m_bridge->isConnected();
    const bool selected = connected && !m_selectedObject.isEmpty();
    m_find->setEnabled(connected && m_capabilities["objects"].toObject()["status"] == "available");
    m_read->setEnabled(selected && !m_member->text().isEmpty());
    m_write->setEnabled(selected && !m_snapshotId.isEmpty() && !m_mutationPending && m_capabilities.value("members.write").toObject().value("status") == "available");
}

void CheatCenterWindow::setCapabilities(const QJsonObject &capabilities)
{
    m_capabilities = capabilities;
    QStringList lines;
    for (auto it = capabilities.begin(); it != capabilities.end(); ++it)
        if (it.value().isObject()) lines << it.key() + ": " + it.value().toObject()["status"].toString() + " " + it.value().toObject()["reason"].toString();
    m_capabilityStatus->setText(consoleui::capabilitySummary(capabilities, m_lang));
    m_capabilityStatus->setToolTip(lines.join("\n"));
    setRowVisible(m_speedRow, capabilities.value("timeScale").toObject().value("status") == "available");
    emit speedControlChanged(!m_speedRow->isHidden());
    const auto sess = m_bridge ? m_bridge->session() : GameSession{};
    m_status->setText(QString("PID %1 · %2 · %3").arg(sess.pid).arg(sess.runtime, consoleui::text(m_lang, "控制已连接", "Control connected")));
    updateObjectControls();
    emit capabilitiesChanged(capabilities);
}

void CheatCenterWindow::setTranslationPreference(bool enabled, bool deployed)
{
    if (!deployed) return renderTranslationState({{"deployed", false}});
    QSignalBlocker blocker(m_translationPreference);
    m_translationPreference->setChecked(enabled);
}

void CheatCenterWindow::setTranslationLive(bool enabled)
{
    m_translationPreference->setChecked(enabled);
}

void CheatCenterWindow::sendTranslationSet(bool enabled)
{
    ++m_translationSerial;
    send("/translation/set", "translationSet", {{"enabled", enabled}});
}

void CheatCenterWindow::rejectTranslationOn(const QString &reason)
{
    ++m_translationSerial;
    setTranslationPreference(false);
    setTranslationWord(Off);
    const QString msg = reason.isEmpty()
        ? consoleui::text(m_lang, "翻译服务启动失败，请检查端口", "The translation service didn't start; check the port")
        : reason;
    showToast(this, msg, true);
}

void CheatCenterWindow::setTranslationWord(TranslationWord word)
{
    m_translationWord = word;
    m_translationStatus->setText(consoleui::text(m_lang, kTranslationWords[word][0], kTranslationWords[word][1]));
    m_translationStatus->setToolTip(QString());
}

void CheatCenterWindow::renderTranslationState(const QJsonObject &state)
{
    // 未部署（桥报 deployed:false，或本次启动没启用 XUAT 而已停用）：关闭并停用到换会话，Agent 状态读作 not-deployed
    if (m_translationNotDeployed || !state.value("deployed").toBool(true)) {
        m_translationNotDeployed = true;
        {
            QSignalBlocker blocker(m_translationPreference);
            m_translationPreference->setChecked(false);
        }
        m_translationPreference->setEnabled(false);
        m_lastTranslationState = {{"actual", "not-deployed"}};
        setTranslationWord(NotDeployed);
        return;
    }
    const auto actual = state.value("actual").toString();
    if (actual.isEmpty()) {
        setTranslationWord(Unknown);
        return;
    }
    m_lastTranslationState = state;
    m_translationError.clear(); // 读到了实际状态：之后再出同一错误算新的一次，再记进运行日志
    const bool on = actual == "on";
    {
        QSignalBlocker blocker(m_translationPreference);
        m_translationPreference->setChecked(on);
    }
    setTranslationWord(on ? On : Off);
    m_translationStatus->setToolTip(state.value("warning").toString()); // 如 XUAT 版本不支持即时切换：原因只放悬停说明
}
