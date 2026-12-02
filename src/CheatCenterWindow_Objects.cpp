#include "CheatCenterWindow.h"
#include "CheatCenterWindowInternal.h"

#include "ConsolePresentation.h"
#include "LogManager.h"
#include "ThemeOverlays.h"
#include "UnityValue.h"

#include <QCheckBox>
#include <QComboBox>
#include <QJsonArray>
#include <QJsonDocument>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QSignalBlocker>
#include <QTableWidget>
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
    if (m_client && m_client->isConnected() && (!oldObject.isEmpty() || !oldSnapshot.isEmpty()))
        m_client->releaseResources(oldObject.isEmpty() ? QStringList{} : QStringList{oldObject}, oldSnapshot.isEmpty() ? QStringList{} : QStringList{oldSnapshot});
    m_members->setRowCount(0);
    m_member->clear();
    m_value->clear();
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
    const auto id = m_client->request(path, path == "/capabilities" || path == "/translation/state" ? "GET" : "POST", args);
    if (!id.isEmpty()) m_pending.insert(id, {m_selection, m_readSerial, stage, args});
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

void CheatCenterWindow::handle(const QString &id, const QString &, const QJsonObject &envelope)
{
    if (!m_pending.contains(id)) return;
    const auto pending = m_pending.take(id);
    if (pending.stage != "capabilities" && pending.stage != "translation" && pending.selection != m_selection) return;
    if ((pending.stage == "read" || pending.stage == "verify" || pending.stage == "reconcile") && pending.readSerial != m_readSerial) {
        const auto snapshot = envelope.value("result").toObject().value("snapshotId").toString();
        if (!snapshot.isEmpty()) m_client->releaseResources({}, {snapshot});
        return;
    }
    const auto result = envelope["result"].toObject();
    const auto executionState = envelope.value("state").toString();
    if (pending.stage == "write" && (executionState == "unknown" || executionState == "executed-unverified")) {
        m_uncertainMutation = id;
        m_mutationArguments = pending.arguments;
        m_writeEvidence["state"] = executionState;
        renderEvidence(m_writeEvidence);
        send("/requests/status", "status", {{"requestId", id}});
        return;
    }
    const auto error = envelope["error"].toString(result["error"].toString());
    if (!error.isEmpty() || envelope["state"] == "not-executed") {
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
        m_evidence->setText(consoleui::error(error, m_lang));
        updateObjectControls();
        return;
    }
    if (pending.stage == "capabilities") {
        setCapabilities(result);
        return;
    }
    if (pending.stage == "translation" || pending.stage == "translationSet") {
        renderTranslationState(result);
        if (pending.stage == "translationSet" && result.value("actual").toString() == "off")
            emit translationOffConfirmed(m_client->session().sessionId);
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
        const auto writable = [this](bool yes) { // 末列「可写」单元格：右对齐，同表头
            auto *cell = new QTableWidgetItem(yes ? consoleui::text(m_lang, "是", "yes") : consoleui::text(m_lang, "否", "no"));
            cell->setTextAlignment(Qt::AlignRight | Qt::AlignVCenter);
            return cell;
        };
        for (const auto &item : result["members"].toArray()) {
            const auto member = item.toObject();
            const int row = m_members->rowCount();
            m_members->insertRow(row);
            m_members->setItem(row, 0, new QTableWidgetItem(member["name"].toString()));
            m_members->setItem(row, 1, new QTableWidgetItem(member["type"].toString()));
            m_members->setItem(row, 2, writable(member["writable"].toBool()));
        }
        for (const auto &item : result["entries"].toArray()) {
            const auto entry = item.toObject();
            const int row = m_members->rowCount();
            m_members->insertRow(row);
            const auto step = entry.contains("key") ? QJsonObject{{"key", entry["key"]}} : QJsonObject{{"index", entry["index"]}};
            m_members->setItem(row, 0, new QTableWidgetItem(QString::fromUtf8(QJsonDocument(QJsonArray{step}).toJson(QJsonDocument::Compact))));
            m_members->setItem(row, 1, new QTableWidgetItem(entry["value"].toObject()["type"].toString()));
            m_members->setItem(row, 2, writable(true));
        }
        if (m_members->rowCount() == 1) m_member->setText(m_members->item(0, 0)->text());
        updateObjectControls();
        return;
    }
    if (pending.stage == "read") {
        if (!m_snapshotId.isEmpty()) m_client->releaseResources({}, {m_snapshotId});
        m_snapshotId = result["snapshotId"].toString();
        m_lastRead = result;
        m_value->setText(result["text"].toString());
        if (result.contains("objectId"))
            m_evidence->setText(consoleui::text(m_lang, "对象引用：%1（可在路径中继续读取）", "Object reference: %1 (extend the path to read further)").arg(result["objectId"].toString()));
        else
            m_evidence->setText(consoleui::text(m_lang, "读取前值：%1", "Value before: %1").arg(result["text"].toString()));
        updateObjectControls();
        return;
    }
    if (pending.stage == "status") {
        if (result.value("executing").toBool()) {
            QTimer::singleShot(250, this, [this, selection = m_selection] {
                if (selection == m_selection && m_client->isConnected() && !m_uncertainMutation.isEmpty())
                    send("/requests/status", "status", {{"requestId", m_uncertainMutation}});
            });
            return;
        }
        const auto outcome = result.value("outcome").toObject();
        const auto outcomeResult = outcome.value("result").toObject();
        if (!m_uncertainMutation.isEmpty()) m_client->acknowledge(m_uncertainMutation);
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
        m_writeEvidence["state"] = envelope["state"];
        renderEvidence(m_writeEvidence);
        if (envelope["state"] == "verified" || result["state"] == "verified") {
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
    m_evidence->setText(consoleui::evidenceSummary(value, m_lang));
}

void CheatCenterWindow::updateObjectControls()
{
    const bool connected = m_client->isConnected();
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
    m_status->setText(QString("PID %1 · %2 · %3").arg(m_client->session().pid).arg(m_client->session().runtime, consoleui::text(m_lang, "控制已连接", "Control connected")));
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
    send("/translation/set", "translationSet", {{"enabled", enabled}});
}

void CheatCenterWindow::rejectTranslationOn()
{
    setTranslationPreference(false);
    setTranslationWord(Off);
    showToast(this, consoleui::text(m_lang, "翻译服务启动失败，请检查端口", "The translation service didn't start; check the port"), true);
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
