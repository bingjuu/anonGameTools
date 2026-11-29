#include "GameLauncherWidget.h"
#include "Deployment.h"
#include "CardGroup.h"
#include "LogManager.h"
#include "ThemeOverlays.h"
#include <memory>

#include <QCheckBox>
#include "SwitchCheckBox.h"
#include <QDesktopServices>
#include <QtConcurrent>
#include <QMetaObject>
#include <QDragEnterEvent>
#include <QDropEvent>
#include <QMouseEvent>
#include <QFileDialog>
#include <QFrame>
#include <QLabel>
#include <QHBoxLayout>
#include <QGridLayout>
#include <QHash>
#include <QJsonArray>
#include <QDateTime>
#include <QDialog>
#include <QDialogButtonBox>
#include <QListWidget>
#include <QMimeData>
#include <QProcess>
#include <QProcessEnvironment>
#include <QPushButton>
#include <QUrl>
#include <QVBoxLayout>
#include <QApplication>
#include <QStandardPaths>
#include <QSignalBlocker>
#include <QFile>
#include <QUuid>
#include "Theme.h"
#include "ConsolePresentation.h"
#include <windows.h>

// 文本为空时隐藏，避免拖放区/脚注下方留空白；tone 缺省为 secondary
static void setLabelText(QLabel *label, const QString &text, const char *tone = "secondary")
{
    label->setText(text);
    Theme::setTone(label, tone);
    label->setVisible(!text.isEmpty());
}

// 路径里没有空格时折行标签无处可断，最小宽度 = 整条路径宽，窄窗口会被撑出横向滚动；
// 在每个分隔符后插零宽空格，给折行留断点（只影响显示）
static QString breakablePath(const QString &path)
{
    return QString(path).replace(QLatin1Char('\\'), QString(QLatin1Char('\\')) + QChar(0x200B)); // U+200B 零宽空格
}

// 清空存档面板旧行：先隐藏再 deleteLater（下载期间的嵌套事件循环会推迟删除，未隐藏的旧行会与新行重叠）；
// 行可能是嵌套布局（标签 + 打开按钮），其控件挂在卡片上，需递归处理
static void clearRows(QLayout *layout)
{
    while (QLayoutItem *item = layout->takeAt(0)) {
        if (QWidget *w = item->widget()) { w->hide(); w->deleteLater(); }
        if (QLayout *child = item->layout()) clearRows(child);
        delete item;
    }
}

GameLauncherWidget::GameLauncherWidget(QWidget *parent) : QWidget(parent)
{
    setAcceptDrops(true);
    setAttribute(Qt::WA_StyledBackground, true); // 让样式表背景真正生效（底色由 MainWindow::applyTheme 随主题应用）

    auto *layout = new QVBoxLayout(this);
    layout->setSpacing(20);
    layout->setContentsMargins(20, 20, 14, 20); // 右 14 + launcherScroll 常驻 6px 滚动条 = 20

    m_dropLabel = new QLabel(this);
    m_dropLabel->setAlignment(Qt::AlignCenter);
    m_dropLabel->setWordWrap(true);
    m_dropLabel->setCursor(Qt::PointingHandCursor);
    m_dropLabel->setObjectName("dropZone");
    connect(m_dropLabel, &QLabel::linkActivated, this, [this](){});
    m_dropLabel->installEventFilter(this);
    layout->addWidget(m_dropLabel);

    m_engineLabel = new QLabel(this);
    m_engineLabel->setAlignment(Qt::AlignCenter);
    setLabelText(m_engineLabel, QString());
    layout->addWidget(m_engineLabel);

    auto *optBlock = new QVBoxLayout;
    optBlock->setSpacing(6);
    auto *optGroup = cards::addGroup(optBlock, m_optTitle, {}, this);
    auto *optLayout = static_cast<QVBoxLayout *>(optGroup->layout());
    optLayout->setContentsMargins(16, 4, 16, 4); // 部署行自带 8px 上下留白，卡片再留 4
    // 去马赛克「模块」行：紧跟总开关（同属一项，不加分隔线）；选游戏后按运行时重建勾选框
    m_demosaicModules = new QWidget(optGroup);
    m_demosaicModules->setObjectName("demosaicModules");
    m_demosaicGrid = new QGridLayout(m_demosaicModules);
    m_demosaicGrid->setContentsMargins(0, 0, 0, 12);
    m_demosaicGrid->setHorizontalSpacing(16);
    m_moduleTitle = new QLabel(m_demosaicModules);
    Theme::setTone(m_moduleTitle, "secondary");
    m_demosaicGrid->addWidget(m_moduleTitle, 0, 0);
    m_demosaicGrid->setColumnStretch(3, 1);
    m_demosaicModules->hide();
    // 每项一行：名称（可折行，窄窗口时让位）| 状态（短，不折不省略）| 开关；点整行任意处都翻转开关
    QCheckBox **switches[] = {&m_chkBepInEx, &m_chkXUAT, &m_chkDemosaic, &m_chkCheat};
    for (int i = 0; i < 4; ++i) {
        if (i > 0) {
            auto *separator = new QFrame(optGroup);
            separator->setObjectName("rowSeparator");
            separator->setFixedHeight(1);
            optLayout->addWidget(separator);
        }
        auto *row = new QWidget(optGroup);
        row->setMinimumHeight(40);
        row->setProperty("deployRow", true);
        row->installEventFilter(this);
        auto *rowLayout = new QHBoxLayout(row);
        rowLayout->setContentsMargins(0, 8, 0, 8);
        rowLayout->setSpacing(0); // 开关自带文字区左侧 12px 空白，状态与轨道间不再加间距
        m_deployName[i] = new QLabel(row);
        m_deployName[i]->setObjectName("deployName");
        m_deployName[i]->setWordWrap(true);
        m_deployState[i] = new QLabel(row);
        m_deployState[i]->setObjectName("deployState");
        m_deployState[i]->hide();
        *switches[i] = new SwitchCheckBox(row);
        (*switches[i])->setChecked(true);
        rowLayout->addWidget(m_deployName[i], 1);
        rowLayout->addSpacing(12);
        rowLayout->addWidget(m_deployState[i]);
        rowLayout->addWidget(*switches[i]);
        optLayout->addWidget(row);
        if (i == 2) optLayout->addWidget(m_demosaicModules);
        if (i < 2) { // 已装不兼容版本：紧跟该项（同属一项，不加分隔线）——提示（折行）| 一键清理（行尾与开关对齐）
            m_prompt[i] = new QWidget(optGroup);
            auto *promptLayout = new QHBoxLayout(m_prompt[i]);
            promptLayout->setContentsMargins(0, 0, 0, 12);
            promptLayout->setSpacing(12);
            m_promptText[i] = new QLabel(m_prompt[i]);
            m_promptText[i]->setObjectName(i == 0 ? "bepinexPrompt" : "xuatPrompt");
            m_promptText[i]->setWordWrap(true);
            Theme::setTone(m_promptText[i], "danger");
            m_cleanBtn[i] = new QPushButton(m_prompt[i]);
            m_cleanBtn[i]->setObjectName(i == 0 ? "cleanBepInEx" : "cleanXuat");
            m_cleanBtn[i]->setProperty("variant", "plain");
            m_cleanBtn[i]->setProperty("flushRight", true);
            promptLayout->addWidget(m_promptText[i], 1);
            promptLayout->addWidget(m_cleanBtn[i]);
            m_prompt[i]->hide();
            optLayout->addWidget(m_prompt[i]);
            connect(m_cleanBtn[i], &QPushButton::clicked, this, [this, i] {
                QString err;
                const QString gameDir = QFileInfo(m_exePath).absolutePath();
                const bool ok = deployment::cleanIncompatible(gameDir, i == 0, &err);
                deployment::finishRestorePoint(gameDir, i == 0 ? QStringLiteral("清理不兼容的 BepInEx") : QStringLiteral("清理不兼容的 XUAT"),
                                               i == 0 ? QStringLiteral("Clean up incompatible BepInEx") : QStringLiteral("Clean up incompatible XUAT"));
                LogManager::instance().addLog((ok ? "🧹 " : "❌ ") + (ok ? t("已备份并清理不兼容的 %1", "Backed up and removed the incompatible %1").arg(i == 0 ? "BepInEx" : "XUAT") : err));
                showToast(this, ok ? t("已清理（已备份），启动游戏时部署本工具的版本", "Cleaned up (backed up); launching installs ours")
                                   : t("清理失败：%1", "Clean-up failed: %1").arg(err), !ok);
                updateDeployStatus();
            });
        }
    }
    // 「还原」行：删掉本工具装进该游戏的一切，放回被改动/删除的原文件（备份在程序目录 backups/）
    auto *restoreSeparator = new QFrame(optGroup);
    restoreSeparator->setObjectName("rowSeparator");
    restoreSeparator->setFixedHeight(1);
    m_restoreRow = new QWidget(optGroup);
    auto *restoreBlock = new QVBoxLayout(m_restoreRow);
    restoreBlock->setContentsMargins(0, 0, 0, 0);
    restoreBlock->setSpacing(0);
    restoreBlock->addWidget(restoreSeparator);
    auto *restoreLine = new QHBoxLayout;
    restoreLine->setContentsMargins(0, 8, 0, 8);
    restoreLine->setSpacing(12);
    m_restoreName = new QLabel(m_restoreRow);
    m_restoreName->setObjectName("deployName");
    m_restoreName->setWordWrap(true);
    m_restoreBtn = new QPushButton(m_restoreRow);
    m_restoreBtn->setObjectName("restoreGame");
    m_restoreBtn->setProperty("variant", "plain");
    m_restoreBtn->setProperty("flushRight", true);
    restoreLine->addWidget(m_restoreName, 1);
    restoreLine->addWidget(m_restoreBtn);
    restoreBlock->addLayout(restoreLine);
    m_restoreRow->setMinimumHeight(41);
    optLayout->addWidget(m_restoreRow);
    connect(m_restoreBtn, &QPushButton::clicked, this, [this] {
        const QString gameDir = QFileInfo(m_exePath).absolutePath();
        QString damaged;
        const QJsonArray points = deployment::restorePoints(gameDir, &damaged);
        if (!damaged.isEmpty()) { showToast(this, t("还原失败：%1", "Restore failed: %1").arg(damaged), true); return; } // 清单损坏：直接说明，不列空的还原点
        const auto label = [&](int i) { // 进行中（部署被中断）的点没有标签
            const QJsonValue pair = points[i]["label"];
            return pair.isArray() ? pair[m_lang == 1 ? 0 : 1].toString() : t("部署（未完成）", "Install (unfinished)");
        };
        const auto time = [&](int i) { return QDateTime::fromString(points[i]["time"].toString(), Qt::ISODate).toString("yyyy-MM-dd HH:mm:ss"); };
        // 选点：新→旧，选中某一次 = 回到它之前（撤销它及之后的改动）；最底下「注入前」为默认。
        // 最旧的一次之前就是注入前：不重复列出
        QDialog dialog(this);
        dialog.setWindowTitle(t("还原游戏", "Restore game"));
        dialog.resize(480, 400);
        auto *layout = new QVBoxLayout(&dialog);
        auto *list = new QListWidget(&dialog);
        list->setObjectName("restorePoints");
        for (int i = int(points.size()) - 1; i >= 1; --i) list->addItem(time(i) + "  " + label(i));
        list->addItem(t("最初状态（任何改动之前）", "Original state (before any changes)"));
        list->setCurrentRow(list->count() - 1);
        auto *confirm = new QLabel(&dialog);
        confirm->setObjectName("restoreConfirm");
        confirm->setWordWrap(true);
        auto *buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dialog);
        buttons->button(QDialogButtonBox::Ok)->setText(t("确定", "OK"));
        buttons->button(QDialogButtonBox::Cancel)->setText(t("取消", "Cancel"));
        connect(buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
        connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
        layout->addWidget(new QLabel(t("还原到哪一步之前：", "Restore to the state before:"), &dialog));
        layout->addWidget(list, 1);
        layout->addWidget(confirm);
        layout->addWidget(buttons);
        int point = 0;
        const auto describe = [&](int row) {
            point = qMax(0, int(points.size()) - 1 - row); // 最旧的一次之前 = 注入前
            QString text = point == 0
                ? t("删除本工具安装到该游戏的全部文件，并放回被改动或删除的原文件？\n"
                    "AutoTranslatorConfig.ini、BepInEx.cfg、_Substitutions.txt 整个文件回到注入前，之后对它们的修改也会撤销。\n"
                    "本工具新建的文件夹（如 BepInEx）会整个删除。",
                    "Remove everything this tool installed in this game and put back the original files it changed or deleted?\n"
                    "AutoTranslatorConfig.ini, BepInEx.cfg and _Substitutions.txt go back to their pre-injection copies; later edits to them are undone.\n"
                    "Folders this tool created (such as BepInEx) are deleted entirely.")
                : t("撤销「%1」（%2）及之后的全部改动？那之后本工具装的文件会删除，改动或删除的文件放回那时的版本。\n"
                    "AutoTranslatorConfig.ini、BepInEx.cfg、_Substitutions.txt 整个文件回到那时，之后对它们的修改也会撤销。\n"
                    "那之后新建的文件夹会整个删除。",
                    "Undo “%1” (%2) and every change after it? Files this tool installed since then are removed, and files it changed or deleted go back to that time.\n"
                    "AutoTranslatorConfig.ini, BepInEx.cfg and _Substitutions.txt go back to their copies from then; later edits to them are undone.\n"
                    "Folders created since then are deleted entirely.").arg(label(point), time(point));
            if (const int added = deployment::filesAddedSinceInjection(gameDir, point); added > 0)
                text += m_lang == 1 ? QStringLiteral("另有 %1 个之后添加的文件（如插件、翻译缓存）将一并删除。").arg(added)
                                    : QStringLiteral(" %1 other %2 added later (such as plugins or translation caches) will also be deleted.")
                                          .arg(added).arg(added == 1 ? "file" : "files");
            confirm->setText(text);
        };
        connect(list, &QListWidget::currentRowChanged, &dialog, describe);
        describe(list->currentRow());
        if (dialog.exec() != QDialog::Accepted) return;
        QString err;
        bool earlier = false;
        const bool ok = deployment::restoreBackup(gameDir, &err, &earlier, point);
        LogManager::instance().addLog((ok ? "↩ " : "❌ ") + (ok ? t("已还原游戏：%1", "Game restored: %1").arg(m_exePath) : err));
        showToast(this, !ok ? t("还原失败：%1", "Restore failed: %1").arg(err)
                            : point > 0 ? t("已还原到「%1」之前", "Restored to before “%1”").arg(label(point))
                            : earlier ? t("已还原本版本记录的改动", "Restored the changes this version recorded") // 更早版本的注入没有记录
                                      : t("已还原到注入前的状态", "Restored to the state before injection"), !ok);
        updateDeployStatus();
    });
    connect(m_chkDemosaic, &QCheckBox::toggled, m_demosaicModules, &QWidget::setEnabled);
    m_startBtn = new QPushButton(this);
    m_startBtn->setObjectName("startGame");
    m_startBtn->setProperty("variant", "primary");
    m_startBtn->setMinimumHeight(40);
    m_startBtn->setCursor(Qt::PointingHandCursor);
    m_startBtn->installEventFilter(this); // 可点状态变化 → 同步一键清理 / 还原
    auto *startRow = new QHBoxLayout;
    startRow->addStretch();
    startRow->addWidget(m_startBtn);
    startRow->addStretch();
    optBlock->addLayout(startRow);
    m_note = new QLabel(this);
    m_note->setObjectName("footnote");
    m_note->setAlignment(Qt::AlignCenter);
    m_note->setWordWrap(true);
    optBlock->addWidget(m_note);
    layout->addLayout(optBlock);

    m_status = new QLabel(this);
    m_status->setAlignment(Qt::AlignCenter);
    m_status->setWordWrap(true);
    setLabelText(m_status, QString());
    layout->addWidget(m_status);

    m_saveGroup = cards::addGroup(layout, m_saveTitle, {}, this); // 行自带 44px 高度，行间 1px 分隔线
    m_saveListLayout = static_cast<QVBoxLayout *>(m_saveGroup->layout());
    m_saveHint = new QLabel(m_saveGroup);
    m_saveHint->setWordWrap(true);
    Theme::setTone(m_saveHint, "secondary");
    m_saveHint->setContentsMargins(0, 12, 0, 12); // 卡片布局无纵向内边距，单行提示自带上下留白
    m_saveListLayout->addWidget(m_saveHint);

    layout->addStretch();
    m_handshakeTimer.setInterval(250);
    connect(&m_handshakeTimer, &QTimer::timeout, this, &GameLauncherWidget::checkBridgeHandshake);

    connect(m_startBtn, &QPushButton::clicked, this, [this](){ startClicked(); });
    setLanguage(m_lang);
}

QString GameLauncherWidget::t(const char *chinese, const char *english) const
{
    return consoleui::text(m_lang, chinese, english);
}

void GameLauncherWidget::showStatus(const QString &chinese, const QString &english, const char *tone)
{
    m_statusText[0] = english;
    m_statusText[1] = chinese;
    m_statusTone = tone;
    setLabelText(m_status, m_statusText[m_lang], tone);
}

void GameLauncherWidget::reportFailure(const QString &chinese, const QString &english)
{
    showStatus(chinese, english, "danger");
    LogManager::instance().addLog("❌ " + m_statusText[m_lang]);
    emit launchFailed(m_statusText[m_lang]);
}

void GameLauncherWidget::refreshDropLabel()
{
    m_dropLabel->setText(m_exePath.isEmpty() ? t("将游戏 exe 拖入此处\n或点击此处选择游戏主程序", "Drop the game's .exe here\nor click to pick it")
                                             : breakablePath(m_exePath));
}

void GameLauncherWidget::setLanguage(int language)
{
    m_lang = language;
    deployment::setLanguage(language); // 部署失败时 "Install failed: …" 的细节同语言
    static const char *const names[4][2] = {
        {"BepInEx 框架（插件运行环境，必装）", "BepInEx framework (plugin runtime, required)"},
        {"XUAT 实时翻译插件（连接设置页的翻译接口）", "XUAT live translation (uses the endpoint in Settings)"},
        {"去马赛克插件", "Demosaic plugin"},
        {"作弊支持（BepInEx 控制台 + RuntimeUnityEditor）", "Cheat support (BepInEx console + RuntimeUnityEditor)"}};
    for (int i = 0; i < 4; ++i) m_deployName[i]->setText(t(names[i][0], names[i][1]));
    m_optTitle->setText(t("部署选项", "Components"));
    m_saveTitle->setText(t("存档位置", "Save folders"));
    m_moduleTitle->setText(t("模块", "Modules"));
    for (QPushButton *clean : m_cleanBtn) clean->setText(t("一键清理", "Clean up"));
    m_restoreName->setText(t("还原游戏（移除本工具安装的文件，放回原文件）", "Restore the game (remove what this tool installed, put the originals back)"));
    m_restoreBtn->setText(t("还原", "Restore"));
    m_startBtn->setText(t("启动游戏", "Launch game"));
    m_note->setText(t("勾选的组件会在启动时自动部署", "Checked components are installed when the game launches"));
    if (m_saveHint)
        m_saveHint->setText(t("选择游戏后此处列出检测到的存档目录；可打开目录查看结构或导入存档。",
                              "Pick a game to list the save folders found for it; open one to look inside or copy saves in."));
    refreshDropLabel();
    if (!m_engineLabel->isHidden()) updateEngineLabel(m_exePath); // 同时重扫存档面板，按新语言重排
    updateDeployStatus();
    if (!m_status->isHidden()) setLabelText(m_status, m_statusText[m_lang], m_statusTone);
}

bool GameLauncherWidget::eventFilter(QObject *watched, QEvent *event)
{
    if (watched == m_startBtn && event->type() == QEvent::EnabledChange) syncRepairButtons();
    if (event->type() == QEvent::MouseButtonRelease) {
        // 点击拖放区 = 弹文件选择（拖放区自己就是入口，不需要额外按钮）
        if (watched == m_dropLabel && !m_busy) startClicked();
        // 部署项行：名称/状态处的点击冒泡到行，翻转该行开关（开关本身的点击由开关自己处理，不会冒泡）
        if (watched->property("deployRow").toBool() && static_cast<QMouseEvent *>(event)->button() == Qt::LeftButton)
            watched->findChild<QCheckBox *>()->toggle();
    }
    return QWidget::eventFilter(watched, event);
}

bool GameLauncherWidget::validateGameExe(const QString &exePath)
{
    const QFileInfo fi(exePath);
    if (!fi.isFile()) return false; // 目录改名 .exe 的假游戏（审查 m2）
    const QDir dir(fi.absolutePath());
    return !dir.entryList(QStringList() << "*_Data", QDir::Dirs).isEmpty();
}

void GameLauncherWidget::startClicked()
{
    // 未选游戏 → 弹文件选择（选择即表达启动意图，选完直接启动）；
    // 已拖入过 → 直接启动当前游戏（拖入阶段已完成检测）
    if (m_exePath.isEmpty()) {
        const QString exe = QFileDialog::getOpenFileName(this, t("选择游戏主程序 exe", "Pick the game's .exe"), QString(),
                                                         t("游戏主程序 (*.exe)", "Game executable (*.exe)"));
        if (exe.isEmpty()) return;
        launchGame(exe);
        return;
    }
    launchGame(m_exePath);
}

// 进程判活：OpenProcess 成功不代表活着（终止后的进程对象在有句柄引用期间仍可打开），
// 必须查退出码；打不开时 ERROR_INVALID_PARAMETER=pid 不存在（已退出），其它错误按活着处理
static bool isProcessAlive(qint64 pid)
{
    if (pid <= 0) return false;
    const HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, static_cast<DWORD>(pid));
    if (!h) return GetLastError() != ERROR_INVALID_PARAMETER;
    DWORD code = 0;
    const BOOL ok = GetExitCodeProcess(h, &code);
    CloseHandle(h);
    if (!ok) return true;
    return code == STILL_ACTIVE;
}

void GameLauncherWidget::updateEngineLabel(const QString &exePath)
{
    const QString gameDir = QFileInfo(exePath).absolutePath();
    if (!validateGameExe(exePath)) {
        setLabelText(m_engineLabel, t("✘ 不是 Unity 游戏", "✘ Not a Unity game"), "danger");
        return;
    }
    if (deployment::isIl2CppGame(gameDir)) {
        setLabelText(m_engineLabel, t("✔ Unity (IL2CPP) · 首次启动将自动生成注入组件并重启",
                                      "✔ Unity (IL2CPP) · the first launch builds the injection files, then restarts"), "success");
        updateSavePanel(exePath);
        return;
    }
    const quint16 machine = deployment::readPEMachineType(exePath);
    const QString arch = (machine == 0x014C) ? "x86" : "x64";
    setLabelText(m_engineLabel, QStringLiteral("✔ Unity (Mono) · %1").arg(arch), "success");
    updateSavePanel(exePath);
}

bool GameLauncherWidget::startGameProcess(const QString &program, const QString &workDir, qint64 *pid)
{
    QFile::remove(m_handshakePath);
    QDir().mkpath(QFileInfo(m_handshakePath).absolutePath());
    QProcessEnvironment environment = QProcessEnvironment::systemEnvironment();
    environment.insert("UNITYTOOLS_SESSION_ID", m_session.sessionId);
    environment.insert("UNITYTOOLS_TOKEN", m_session.token);
    environment.insert("UNITYTOOLS_HANDSHAKE", m_handshakePath);
    environment.insert("UNITYTOOLS_PORT", "0");
    environment.insert("UNITYTOOLS_TRANSLATION_TOKEN", m_translationToken); // 独立于 UNITYTOOLS_TOKEN 的翻译身份
    // 当前会话翻译初始状态：Bridge/端点据此初始化实时闸门（默认启动翻译偏好）
    environment.insert("UNITYTOOLS_TRANSLATION_DEFAULT", m_launchTranslationEnabled ? "1" : "0");
    deployment::applyProxyEnvironment(environment, m_launchConfig);
    QProcess process;
    process.setProgram(program);
    // 独占全屏失焦必定最小化：全屏改用无边框窗口（Unity 命令行参数，仅全屏时生效，窗口化不受影响）
    process.setArguments({QStringLiteral("-window-mode"), QStringLiteral("borderless")});
    process.setWorkingDirectory(workDir);
    process.setProcessEnvironment(environment);
    process.setStandardInputFile(QProcess::nullDevice());
    process.setStandardOutputFile(QProcess::nullDevice());
    process.setStandardErrorFile(QProcess::nullDevice());
    return process.startDetached(pid);
}

void GameLauncherWidget::newControlIdentity(bool il2cpp)
{
    m_session = {QUuid::createUuid().toString(QUuid::WithoutBraces), 0, il2cpp ? "il2cpp" : "mono", 0,
        QUuid::createUuid().toString(QUuid::WithoutBraces) + QUuid::createUuid().toString(QUuid::WithoutBraces)};
    m_translationToken = QUuid::createUuid().toString(QUuid::WithoutBraces) + QUuid::createUuid().toString(QUuid::WithoutBraces);
    m_handshakePath = QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation)
        + "/runtime/" + m_session.sessionId + ".json";
}

void GameLauncherWidget::trackPlayingSession()
{
    const auto session = m_session;
    const auto handshake = m_handshakePath;
    const QString runningDir = QDir::cleanPath(QFileInfo(m_exePath).absolutePath()).toLower(); // 运行期间该目录不可「还原」
    ++m_runningDirs[runningDir];
    syncRepairButtons();
    emit translationSessionStarted(session.sessionId, session.pid, m_launchTranslationEnabled, m_launchXuat);
    auto *timer = new QTimer(this);
    auto processHandle = std::shared_ptr<void>(OpenProcess(SYNCHRONIZE | PROCESS_QUERY_LIMITED_INFORMATION, FALSE, static_cast<DWORD>(session.pid)),
        [](void *handle) { if (handle) CloseHandle(handle); });
    timer->setInterval(500);
    connect(timer, &QTimer::timeout, this, [this, timer, session, handshake, processHandle, runningDir] {
        const bool alive = processHandle ? WaitForSingleObject(processHandle.get(), 0) == WAIT_TIMEOUT : isProcessAlive(session.pid);
        if (alive) return;
        timer->stop();
        if (--m_runningDirs[runningDir] <= 0) m_runningDirs.remove(runningDir);
        syncRepairButtons();
        emit gameSessionEnded(session.sessionId, session.pid);
        QFile::remove(handshake);
        timer->deleteLater();
    });
    timer->start();
}

void GameLauncherWidget::checkBridgeHandshake()
{
    if (m_phase != Phase::Playing || m_handshakePath.isEmpty() || !isProcessAlive(m_pid)) return;
    QFile file(m_handshakePath);
    if (!file.open(QIODevice::ReadOnly)) return;
    const auto document = QJsonDocument::fromJson(file.readAll());
    if (!document.isObject()) return;
    const auto object = document.object();
    const auto sessionId = object["sessionId"].toString();
    const auto runtime = object["runtime"].toString();
    const auto handshakePid = object["pid"].toInteger();
    const auto port = object["port"].toInteger();
    if (object["protocolVersion"].toString() != "1" || sessionId != m_session.sessionId || runtime != m_session.runtime || handshakePid != m_pid || port <= 0 || port > 65535) return;
    m_session.port = static_cast<quint16>(port);
    m_handshakeTimer.stop();
    emit bridgeSessionReady(m_session);
}

void GameLauncherWidget::updateSavePanel(const QString &exePath)
{
    clearRows(m_saveListLayout);
    QLabel *scanning = new QLabel(t("正在扫描存档位置...", "Looking for save folders..."), m_saveGroup);
    Theme::setTone(scanning, "secondary");
    scanning->setContentsMargins(0, 12, 0, 12);
    m_saveListLayout->addWidget(scanning);
    // 扫描放线程池：LocalLow 目录多时避免冻结 UI（点不动 Tab 的根因）
    const QString gameDir = QFileInfo(exePath).absolutePath();
    auto *watcher = new QFutureWatcher<QStringList>(this);
    connect(watcher, &QFutureWatcher<QStringList>::finished, this, [this, watcher](){
        watcher->deleteLater();
        renderSavePanel(watcher->result());
    });
    watcher->setFuture(QtConcurrent::run([gameDir, exePath]() {
        return deployment::locateSaveDirs(gameDir, exePath);
    }));
}

void GameLauncherWidget::renderSavePanel(const QStringList &dirs)
{
    clearRows(m_saveListLayout);
    m_saveDirs.clear();
    if (dirs.isEmpty()) {
        QLabel *none = new QLabel(t("未找到常见存档目录", "No save folder found in the usual places"), m_saveGroup);
        Theme::setTone(none, "secondary");
        none->setContentsMargins(0, 12, 0, 12);
        m_saveListLayout->addWidget(none);
        return;
    }
    for (const QString &dir : dirs) {
        const int files = QDir(dir).entryList(QDir::Files | QDir::Dirs | QDir::NoDotAndDotDot | QDir::Hidden | QDir::System).size();
        m_saveDirs.append({dir, files});
        if (m_saveDirs.size() > 1) {
            auto *separator = new QFrame(m_saveGroup);
            separator->setObjectName("rowSeparator");
            separator->setFixedHeight(1);
            m_saveListLayout->addWidget(separator);
        }
        auto *row = new QWidget(m_saveGroup);
        row->setMinimumHeight(40); // 与部署行同高
        auto *rowLayout = new QHBoxLayout(row);
        rowLayout->setContentsMargins(0, 0, 0, 0);
        auto *lbl = new QLabel(t("%1 项 · %2", "Items: %1 · %2").arg(files).arg(breakablePath(QDir::toNativeSeparators(dir))), row);
        lbl->setWordWrap(true);
        lbl->setContentsMargins(0, 6, 0, 6); // 折行（窄窗口）时文字不贴分隔线；单行仍 ≤ 40px 行高
        auto *openBtn = new QPushButton(t("打开", "Open"), row);
        openBtn->setProperty("variant", "plain");
        openBtn->setProperty("flushRight", true);
        connect(openBtn, &QPushButton::clicked, this, [dir](){
            QDesktopServices::openUrl(QUrl::fromLocalFile(dir));
        });
        rowLayout->addWidget(lbl, 1);
        rowLayout->addWidget(openBtn);
        m_saveListLayout->addWidget(row);
    }
}

// Playing 阶段允许放弃旧轮询切换新游戏（游戏是 detached 的，会继续独立运行到退出）
void GameLauncherWidget::releasePolling()
{
    if (m_busy && m_phase == Phase::Playing) {
        m_pollTimer.stop();
        m_handshakeTimer.stop();
        emit controlSessionDetached();
        m_session = {};
        m_busy = false;
        m_startBtn->setEnabled(true);
    }
}

// 拖入/选择游戏：只做检测与状态展示，不启动（启动只由「启动游戏」按钮触发）
void GameLauncherWidget::prepareGame(const QString &exePath)
{
    releasePolling();
    if (m_busy) return;
    m_exePath = QDir::toNativeSeparators(exePath);
    refreshDropLabel();
    updateEngineLabel(m_exePath); // 内部含 validate 提示与存档面板刷新
    updateDeployStatus();
    if (validateGameExe(m_exePath))
        showStatus("检测完成，确认部署选项后点击「启动游戏」", "Check done. Review the components, then press Launch game");
    else {
        showStatus(QString(), QString()); // 拖放区下方已有「✘ 不是 Unity 游戏」，状态行不留上一款游戏的文案
        showToast(this, t("不是 Unity 游戏", "Not a Unity game"), true);
    }
}

void GameLauncherWidget::syncRepairButtons()
{
    const QString gameDir = QFileInfo(m_exePath).absolutePath();
    const bool idle = m_startBtn->isEnabled() && !m_runningDirs.contains(QDir::cleanPath(gameDir).toLower()); // 该目录的游戏在运行：文件被占用
    for (QPushButton *clean : m_cleanBtn) clean->setEnabled(idle);
    m_restoreBtn->setEnabled(idle && !m_exePath.isEmpty() && QFile::exists(deployment::backupDir(gameDir) + "/manifest.json"));
}

// 已装不兼容版本的提示（D1/D2）：lang 1 = 中文；版本读不到时写「未知」
static QString incompatiblePrompt(bool bepinex, QString version, int lang)
{
    const QString name = bepinex ? QStringLiteral("BepInEx") : QStringLiteral("XUAT");
    if (version.isEmpty()) version = lang == 1 ? QStringLiteral("未知") : QStringLiteral("unknown");
    return lang == 1 ? QStringLiteral("该游戏已安装不兼容的 %1（版本 %2），请先移除").arg(name, version)
                     : QStringLiteral("This game has an incompatible %1 (version %2) installed; remove it first").arg(name, version);
}

// 依据当前游戏目录刷新各部署项 ✓/✗（判定与 ensure* 的幂等短路一致）、不兼容提示与「还原」行
void GameLauncherWidget::updateDeployStatus()
{
    const QString gameDir = QFileInfo(m_exePath).absolutePath();
    const bool valid = !m_exePath.isEmpty() && validateGameExe(m_exePath);
    const bool deployed[4] = {deployment::isBepInExDeployed(gameDir), deployment::isXuatDeployed(gameDir),
                              deployment::isDemosaicDeployed(gameDir), deployment::isCheatDeployed(gameDir)};
    QString versions[2];
    const bool incompatible[2] = {valid && deployment::bepinexInstall(gameDir, &versions[0]) == deployment::Install::Incompatible,
                                  valid && deployment::xuatInstall(gameDir, &versions[1]) == deployment::Install::Incompatible};
    for (int i = 0; i < 4; ++i) {
        // 未部署不必额外说明：卡片下方脚注已写明勾选项启动时自动部署
        const bool bad = i < 2 && incompatible[i];
        setLabelText(m_deployState[i], !valid ? QString() : bad ? t("✘ 不兼容", "✘ Incompatible")
                                       : deployed[i] ? t("✔ 已部署", "✔ Deployed") : t("✘ 未部署", "✘ Not deployed"),
                     bad ? "danger" : deployed[i] ? "success" : "secondary");
    }
    for (int i = 0; i < 2; ++i) { // BepInEx 不兼容时只提示它（清理会连同其中的 XUAT 一起移除）
        const bool show = incompatible[i] && (i == 0 || !incompatible[0]);
        if (show) m_promptText[i]->setText(incompatiblePrompt(i == 0, versions[i], m_lang));
        m_prompt[i]->setVisible(show);
    }
    syncRepairButtons();

    // 模块行：只列当前运行时可选模块；勾选按游戏记忆（缺键 = 运行时默认），改动即写回
    qDeleteAll(m_demosaicModules->findChildren<QCheckBox *>());
    m_demosaicModules->setVisible(valid);
    if (!valid) return;
    const bool il2cpp = deployment::isIl2CppGame(gameDir);
    const QHash<QString, QString> tips {
        {"DumbRenderer", il2cpp ? t("IL2CPP 游戏用的首选版本，需 BepInEx 6", "IL2CPP build of the first pick; needs BepInEx 6.")
                                : t("首选：禁用独立的马赛克对象，适用面最广", "First pick: disables separate mosaic objects; widest compatibility.")},
        {"CombinedMesh", t("马赛克并入身体网格时用，按材质隐藏", "For mosaics merged into the body mesh; hides by material.")},
        {"MaterialReplace", t("更智能的替换，部分 Live2D 游戏可用", "Smarter replacement; helps some Live2D games.")},
        {"ShaderReplace", t("马赛克是着色器时用，需填替换着色器名", "For shader-based mosaics; set a replacement shader.")},
        {"DumbType", t("禁用疑似马赛克的代码方法，很少有效", "Disables suspected mosaic methods; rarely works.")},
        {"CubismModel", t("Live2D(Cubism)专用（README 名 CubismRendererDisableDemosaic），通常首选已够",
                          "For Live2D (Cubism) games (README: CubismRendererDisableDemosaic); the first pick is usually enough.")},
        {"Eikanya", t("按名称智能替换，支持 IL2CPP", "Name-based smart replacement; supports IL2CPP.")},
    };
    const QStringList selected = ConfigManager::loadDemosaicModulesForGame(gameDir, deployment::defaultDemosaicModules(il2cpp));
    const QStringList modules = deployment::demosaicModules(il2cpp);
    for (int i = 0; i < modules.size(); ++i) {
        auto *box = new QCheckBox(modules[i], m_demosaicModules);
        box->setChecked(selected.contains(modules[i]));
        box->setToolTip(tips.value(modules[i]));
        connect(box, &QCheckBox::toggled, this, [this, gameDir] {
            ConfigManager::saveDemosaicModulesForGame(gameDir, selectedDemosaicModules());
        });
        m_demosaicGrid->addWidget(box, i / 2, 1 + i % 2); // 两列：500px 宽也不撑出横向滚动
    }
}

QStringList GameLauncherWidget::selectedDemosaicModules() const
{
    QStringList modules;
    for (const QCheckBox *box : m_demosaicModules->findChildren<QCheckBox *>())
        if (box->isChecked()) modules << box->text();
    return modules;
}

QJsonObject GameLauncherWidget::deployState() const
{
    const QString gameDir = QFileInfo(m_exePath).absolutePath();
    const bool valid = !m_exePath.isEmpty() && validateGameExe(m_exePath);
    const bool il2cpp = valid && deployment::isIl2CppGame(gameDir);
    const QJsonObject options{{"bepinex", m_chkBepInEx->isChecked()}, {"xuat", m_chkXUAT->isChecked()},
                              {"demosaic", m_chkDemosaic->isChecked()}, {"cheat", m_chkCheat->isChecked()}};
    const QJsonObject deployed{{"bepinex", valid && deployment::isBepInExDeployed(gameDir)}, {"xuat", valid && deployment::isXuatDeployed(gameDir)},
                               {"demosaic", valid && deployment::isDemosaicDeployed(gameDir)}, {"cheat", valid && deployment::isCheatDeployed(gameDir)}};
    // 只读标志：已装不兼容版本 / 有可还原的备份（一键清理、还原只由用户在启动页点按钮）
    const QJsonObject incompatible{{"bepinex", valid && deployment::bepinexInstall(gameDir) == deployment::Install::Incompatible},
                                   {"xuat", valid && deployment::xuatInstall(gameDir) == deployment::Install::Incompatible}};
    return {{"options", options}, {"deployed", deployed}, {"incompatible", incompatible},
            {"backup", valid && QFile::exists(deployment::backupDir(gameDir) + "/manifest.json")},
            {"restorePoints", valid ? int(deployment::restorePoints(gameDir).size()) : 0},
            {"demosaicModules", QJsonObject{{"current", QJsonArray::fromStringList(selectedDemosaicModules())},
                                            {"available", QJsonArray::fromStringList(valid ? deployment::demosaicModules(il2cpp) : QStringList{})}}},
            {"engine", valid ? "Unity" : ""}, {"runtime", valid ? (il2cpp ? "il2cpp" : "mono") : ""}};
}

void GameLauncherWidget::setDeployOption(const QString &component, bool on)
{
    const QHash<QString, QCheckBox *> switches{{"bepinex", m_chkBepInEx}, {"xuat", m_chkXUAT}, {"demosaic", m_chkDemosaic}, {"cheat", m_chkCheat}};
    if (QCheckBox *box = switches.value(component)) box->setChecked(on);
}

// 将实时日志失败诊断转为中英文可读提示
static void formatInjectionFailure(const deployment::InjectionFailure &failure, QString *zhOut, QString *enOut)
{
    const QString logName = failure.logFile.isEmpty()
                                ? QStringLiteral("BepInEx/LogOutput.log")
                                : QFileInfo(failure.logFile).fileName();
    const QString suffix = failure.detail.isEmpty() ? QString() : (QStringLiteral("：") + failure.detail);
    const QString enSuffix = failure.detail.isEmpty() ? QString() : (QStringLiteral(": ") + failure.detail);
    switch (failure.kind) {
    case deployment::InjectionFailureKind::MonoPreloaderCrash:
        *zhOut = QStringLiteral("BepInEx Mono 预加载崩溃（可能是游戏裁剪了 mscorlib 或运行时不兼容），详见 %1%2").arg(logName, suffix);
        *enOut = QStringLiteral("BepInEx Mono preloader crashed (likely stripped mscorlib or runtime mismatch); see %1%2").arg(logName, enSuffix);
        break;
    case deployment::InjectionFailureKind::Il2CppUnityLibs404:
        *zhOut = QStringLiteral("IL2CPP Unity 基础库下载失败（404），请检查网络/代理或等待社区发布对应 Unity 版本基础库，详见 %1%2").arg(logName, suffix);
        *enOut = QStringLiteral("IL2CPP Unity libraries download failed (404); check network/proxy or wait for upstream support. See %1%2").arg(logName, enSuffix);
        break;
    case deployment::InjectionFailureKind::Il2CppUnsupportedMetadata:
        *zhOut = QStringLiteral("BepInEx 6 / Cpp2IL 暂不支持该游戏的 IL2CPP Metadata 版本，详见 %1%2").arg(logName, suffix);
        *enOut = QStringLiteral("BepInEx 6 / Cpp2IL does not yet support this game's IL2CPP metadata version. See %1%2").arg(logName, enSuffix);
        break;
    case deployment::InjectionFailureKind::Il2CppInteropFailed:
        *zhOut = QStringLiteral("IL2CPP Interop 注入组件生成失败，详见 %1%2").arg(logName, suffix);
        *enOut = QStringLiteral("IL2CPP interop generation failed. See %1%2").arg(logName, enSuffix);
        break;
    case deployment::InjectionFailureKind::Il2CppChainloaderFatal:
        *zhOut = QStringLiteral("BepInEx IL2CPP 加载器发生致命错误，详见 %1%2").arg(logName, suffix);
        *enOut = QStringLiteral("BepInEx IL2CPP chainloader encountered a fatal error. See %1%2").arg(logName, enSuffix);
        break;
    case deployment::InjectionFailureKind::None:
        break;
    }
}

void GameLauncherWidget::launchGame(const QString &exePath)
{
    releasePolling();
    if (m_busy) return;
    prepareGame(exePath); // 同步路径显示/引擎检测/部署状态（含非法路径提示）

    if (!validateGameExe(m_exePath)) { // 功能必需的最小判定（无 *_Data 则无法定位游戏）
        // 界面上只有拖放区下方那一行「✘ 不是 Unity 游戏」；详细原因进运行日志并报告失败
        const QString reason = t("不是有效的 Unity 游戏主程序（同目录需存在 *_Data 文件夹）",
                                 "Not a Unity game executable (a *_Data folder must sit next to it)");
        LogManager::instance().addLog("❌ " + reason);
        emit launchFailed(reason);
        return;
    }
    const QString gameDir = QFileInfo(m_exePath).absolutePath();
    QString version;
    // D1：不兼容的 BepInEx → 不部署、不启动，等用户一键清理；四项全不勾则游戏原样启动（不碰其中任何文件）
    const bool anyComponent = m_chkBepInEx->isChecked() || m_chkXUAT->isChecked() || m_chkDemosaic->isChecked() || m_chkCheat->isChecked();
    const bool bepinexBlocked = deployment::bepinexInstall(gameDir, &version) == deployment::Install::Incompatible;
    if (bepinexBlocked && anyComponent) {
        reportFailure(incompatiblePrompt(true, version, 1), incompatiblePrompt(true, version, 0));
        return;
    }
    // D2：其它版本 XUAT 原样不动（不解压、不接管 ini），本次不启用翻译
    const bool xuatBlocked = deployment::xuatInstall(gameDir, &version) == deployment::Install::Incompatible;
    if (xuatBlocked) LogManager::instance().addLog("⚠ " + incompatiblePrompt(false, version, m_lang));
    m_launchXuat = m_chkXUAT->isChecked() && !xuatBlocked;
    emit aboutToLaunch(gameDir, m_launchXuat); // 部署前同步：主窗口保存当前 UI 配置（含并发/批行数）

    m_busy = true;
    m_phase = Phase::Deploy;   // 上一局留下的 Playing 不代表本轮：部署 / 启动期间都是 Deploy
    m_startBtn->setEnabled(false);
    if (m_launchXuat && m_launchConfig.translation_enabled && m_beforeLaunchHook) {
        QPointer<GameLauncherWidget> self(this);
        const BeforeLaunchHook hook = m_beforeLaunchHook; // 拷到栈上：嵌套事件循环期间若本控件被销毁，回调捕获物仍有效
        const AppConfig hookConfig = m_launchConfig;
        QString hookErrZh;
        QString hookErrEn;
        const bool ok = hook(hookConfig, &hookErrZh, &hookErrEn, [self](const QString &zh, const QString &en) {
            if (!self) return;
            self->showStatus(zh, en);
            QApplication::processEvents();
        });
        if (!self)
            return;
        if (!ok) {
            m_busy = false;
            m_startBtn->setEnabled(true);
            syncRepairButtons();
            if (!hookErrZh.isEmpty() || !hookErrEn.isEmpty())
                reportFailure(hookErrZh, hookErrEn);
            return;
        }
    }
    QString err;
    QString launchPath = m_exePath;
    QString workDir; // 启动工作目录（goto fail 会跳过初始化，故声明前置）
    bool needInteropRun = false;
    deployment::UnityVersion unityVer;
    int metadataVer = 0;
    int step = 0, total = m_chkBepInEx->isChecked() + m_launchXuat
                        + m_chkDemosaic->isChecked() + m_chkCheat->isChecked();
    auto stepLabel = [&](const char *chinese, const char *english){
        ++step;
        showStatus(QString("[%1/%2] 部署 %3...").arg(step).arg(total).arg(QString::fromUtf8(chinese)),
                   QString("[%1/%2] Installing %3...").arg(step).arg(total).arg(QString::fromUtf8(english)));
        QApplication::processEvents();
    };
    // 本次部署结束（成功或失败）：真改了游戏才留还原点——还没有注入点 =「注入（勾选项）」，之后 =「更新部署」
    const auto finishRestorePoint = [&] {
        bool injected = false;
        for (const QJsonValue &point : deployment::restorePoints(gameDir))
            injected = injected || point["label"][0].toString().startsWith(QStringLiteral("注入"));
        QStringList zh, en;
        for (const auto &[on, chinese, english] : {std::tuple{m_chkBepInEx->isChecked(), "BepInEx", "BepInEx"}, std::tuple{m_launchXuat, "XUAT", "XUAT"},
                                                   std::tuple{m_chkDemosaic->isChecked(), "去马赛克", "demosaic"}, std::tuple{m_chkCheat->isChecked(), "作弊", "cheats"}})
            if (on) { zh << QString::fromUtf8(chinese); en << QString::fromUtf8(english); }
        if (injected || zh.isEmpty()) deployment::finishRestorePoint(gameDir, QStringLiteral("更新部署"), QStringLiteral("Deployment update"));
        else deployment::finishRestorePoint(gameDir, QStringLiteral("注入（%1）").arg(zh.join('/')), QStringLiteral("Injected (%1)").arg(en.join('/'))); // 500 宽对话框里不省略
    };
    const deployment::Injector injector = deployment::detectInjector(gameDir);
    if (m_chkBepInEx->isChecked()) {
        stepLabel("BepInEx", "BepInEx");
        if (injector == deployment::Injector::Mono) {
            if (!deployment::ensureBepInEx(gameDir, m_exePath, &err)) goto fail;
            unityVer = deployment::detectUnityVersion(gameDir);
            deployment::ensureMonoUnstrippedCorlibs(gameDir, unityVer, [](const QString &msg) {
                LogManager::instance().addLog(QStringLiteral("⚠ ") + msg);
            });
            QString compatErr;
            if (!deployment::configureMonoBepInExCompat(gameDir, unityVer, true, &compatErr) && !compatErr.isEmpty())
                LogManager::instance().addLog(QStringLiteral("⚠ ") + compatErr);
        } else {
            if (!deployment::ensureBepInExIl2Cpp(gameDir, m_exePath, &err)) goto fail;
            unityVer = deployment::detectUnityVersion(gameDir);
            metadataVer = deployment::detectIl2CppMetadataVersion(gameDir);
            if (metadataVer >= 107) {
                const QString zh = QStringLiteral("检测到 IL2CPP Metadata v%1（≥ 107），当前 BepInEx 6 / Cpp2IL 可能尚未完全支持此版本；将继续尝试启动，如失败请查看 BepInEx 日志").arg(metadataVer);
                const QString en = QStringLiteral("Detected IL2CPP metadata v%1 (>= 107), which current BepInEx 6 / Cpp2IL may not fully support yet; continuing launch — check the BepInEx log if it fails").arg(metadataVer);
                LogManager::instance().addLog(QStringLiteral("⚠ ") + (m_lang == 1 ? zh : en));
                showStatus(zh, en, "secondary");
                QApplication::processEvents();
            }
            deployment::ensureIl2CppUnityLibs(gameDir, unityVer, [](const QString &msg) {
                LogManager::instance().addLog(QStringLiteral("⚠ ") + msg);
            });
        }
    }
    if (m_launchXuat) {
        stepLabel("XUAT 翻译插件", "XUAT translation");
        if (injector == deployment::Injector::Mono) {
            if (!deployment::ensureXUAT(gameDir, m_launchConfig, &err)) goto fail;
        } else if (!deployment::ensureXUATIl2Cpp(gameDir, m_launchConfig, &err)) goto fail;
    }
    // 去马赛克每次都执行：总开关关 = 全不选（清掉上次装的模块 DLL/cfg）；不兼容的 BepInEx 原样启动时不碰
    if (m_chkDemosaic->isChecked()) stepLabel("去马赛克插件", "demosaic plugin");
    if (!bepinexBlocked && !(injector == deployment::Injector::Mono
            ? deployment::ensureDemosaic(gameDir, m_chkDemosaic->isChecked() ? selectedDemosaicModules() : QStringList{}, &err)
            : deployment::ensureDemosaicIl2Cpp(gameDir, m_chkDemosaic->isChecked() ? selectedDemosaicModules() : QStringList{}, &err))) goto fail;
    if (m_chkCheat->isChecked()) {
        stepLabel("作弊支持", "cheat support");
        if (injector == deployment::Injector::Mono) {
            if (!deployment::ensureCheatSupport(gameDir, &err)) goto fail;
        } else if (!deployment::ensureCheatSupportIl2Cpp(gameDir, &err)) goto fail;
    }

    if ((m_chkXUAT->isChecked() || m_chkCheat->isChecked()) && !deployment::ensureBridge(gameDir, injector == deployment::Injector::Il2Cpp, &err)) goto fail;
    finishRestorePoint();
    updateDeployStatus(); // 部署完成：各项 ✓/✗ 按磁盘重读（含总开关关闭时移除的去马赛克）

    showStatus("启动游戏...", "Starting the game...");
    QApplication::processEvents();
    // 非 ASCII 路径或超长路径（> 160 字符）→ junction 解析成短纯 ASCII 启动路径（原目录不动）
    if (!deployment::isPureAscii(m_exePath) || gameDir.size() > 160) {
        showStatus("启动路径含非 ASCII 字符或路径过长，正在解析短 ASCII 启动路径...",
                   "The path has non-ASCII characters or is very long; finding a short ASCII path to launch from...");
        QApplication::processEvents();
        QString aerr;
        launchPath = deployment::asciiLaunchPath(m_exePath, &aerr);
        if (launchPath.isEmpty()) { err = aerr; goto fail; }
        LogManager::instance().addLog(t("ASCII 启动路径: %1", "ASCII launch path: %1").arg(launchPath));
    }
    // 两阶段启动：Mono / interop 已生成的 IL2CPP 一次启动即玩；
    // interop 未生成的 IL2CPP 先跑一次生成组件（BepInEx 6 Cpp2IL），完成后自动重启
    needInteropRun = (injector == deployment::Injector::Il2Cpp)
                      && !deployment::interopGenerated(gameDir);
    m_phase = needInteropRun ? Phase::InteropFirstRun : Phase::Playing;
    m_ticks = 0;
    if (needInteropRun)
        showStatus("第一次启动：正在生成注入组件（可能需要数分钟，完成后将自动重启游戏）",
                   "First launch: building the injection files (may take a few minutes; the game restarts by itself afterwards)");

    // startDetached：工具退出不影响游戏；PID 轮询维持状态机（审查 B1/M1）
    // 工作目录必须用 QFileInfo 解析：此前用 left(lastIndexOf('/'))，纯 ASCII 路径经
    // toNativeSeparators 变反斜杠后取不到目录（返回整个文件路径），工作目录非法导致启动失败
    workDir = QFileInfo(launchPath).absolutePath();
    m_launchPath = launchPath;
    m_launchTranslationEnabled = m_launchXuat && m_launchConfig.translation_enabled;
    newControlIdentity(injector == deployment::Injector::Il2Cpp);
    m_launchStartedUtc = QDateTime::currentDateTimeUtc();
    m_injectionFailureReported = false;
    m_chainloaderConfirmed = false;
    if (!startGameProcess(launchPath, workDir, &m_pid)) {
        m_busy = false;
        m_startBtn->setEnabled(true);
        reportFailure(QString("游戏启动失败（无法执行 %1）").arg(m_exePath), QString("The game did not start (could not run %1)").arg(m_exePath));
        return;
    }
    LogManager::instance().addLog(t("游戏已启动: %1 (pid %2)", "Game started: %1 (pid %2)").arg(m_exePath).arg(m_pid));
    showStatus(QString("游戏运行中（pid %1）——关闭游戏后此处自动复位；可直接拖入新游戏切换").arg(m_pid),
               QString("Game running (pid %1). This page resets when it closes; drop another game to switch").arg(m_pid));
    m_session.pid = m_pid;
    m_handshakeTimer.start();
    emit gameLaunched();
    if (m_phase == Phase::Playing) trackPlayingSession();

    if (!m_pollConnected) { // 仅连接一次：launchGame 可能被多次调用（重复连接会导致重复拉起）
        m_pollConnected = true;
    connect(&m_pollTimer, &QTimer::timeout, this, [this](){
        const bool alive = isProcessAlive(m_pid);
        const QString gameDir = QFileInfo(m_exePath).absolutePath();

        if (m_phase == Phase::InteropFirstRun) {
            ++m_ticks;
            if (deployment::interopGenerated(gameDir)) {
                // 组件生成完成：结束第一次进程，自动二次启动（注入完整生效）
                showStatus("注入组件生成完成，正在重启游戏...", "Injection files ready; restarting the game...");
                QApplication::processEvents();
                if (alive) {
                    HANDLE k = OpenProcess(PROCESS_TERMINATE, FALSE, static_cast<DWORD>(m_pid));
                    if (k) { TerminateProcess(k, 0); CloseHandle(k); }
                    Sleep(2000);
                }
                QFile::remove(m_handshakePath);
                newControlIdentity(true);
                qint64 newPid = 0;
                const QString dir2 = QFileInfo(m_launchPath).absolutePath();
                m_launchStartedUtc = QDateTime::currentDateTimeUtc();
                m_injectionFailureReported = false;
                m_chainloaderConfirmed = false;
                if (!startGameProcess(m_launchPath, dir2, &newPid)) {
                    m_pollTimer.stop();
                    m_busy = false;
                    m_startBtn->setEnabled(true);
                    reportFailure(QString("注入完成但二次启动失败（无法执行 %1）").arg(m_exePath),
                                  QString("Injection finished but the restart failed (could not run %1)").arg(m_exePath));
                    return;
                }
                m_pid = newPid;
                m_session.pid = m_pid;
                m_phase = Phase::Playing;
                m_handshakeTimer.start();
                trackPlayingSession();
                m_ticks = 0;
                showStatus("注入完成，进入游戏", "Injection done; entering the game");
                LogManager::instance().addLog(t("IL2CPP 注入完成，游戏已重启进入正常游玩", "IL2CPP injection done; the game restarted for normal play"));
            } else if (const deployment::InjectionFailure failure = deployment::inspectInjectionFailure(gameDir, m_launchStartedUtc);
                       failure.kind != deployment::InjectionFailureKind::None) {
                // 实时日志诊断：不强杀游戏进程，仅停止等待并给出明确原因
                m_injectionFailureReported = true;
                m_pollTimer.stop();
                m_handshakeTimer.stop();
                m_busy = false;
                m_startBtn->setEnabled(true);
                refreshDropLabel();
                updateEngineLabel(m_exePath);
                updateDeployStatus();
                QString zh, en;
                formatInjectionFailure(failure, &zh, &en);
                reportFailure(zh, en);
            } else if (!alive) {
                m_pollTimer.stop();
                m_busy = false;
                m_startBtn->setEnabled(true);
                refreshDropLabel();
                updateEngineLabel(m_exePath);
                updateDeployStatus();
                reportFailure("注入组件生成失败：游戏在组件生成前退出，详见游戏目录 BepInEx 日志",
                              "Building the injection files failed: the game quit first. See the BepInEx log in the game folder");
            } else if (m_ticks >= 240) { // 8 分钟超时
                m_pollTimer.stop();
                m_busy = false;
                m_startBtn->setEnabled(true);
                reportFailure("注入组件生成超时（8 分钟），详见游戏目录 BepInEx 日志",
                              "Building the injection files timed out (8 min). See the BepInEx log in the game folder");
            } else {
                showStatus(QString("第一次启动：正在生成注入组件...（%1 秒）").arg(m_ticks * 2),
                           QString("First launch: building the injection files... (%1 s)").arg(m_ticks * 2));
            }
            return;
        }

        // Playing：存活轮询 + 确认注入成功前（最多 60 秒）顺带验证注入状态与实时失败诊断
        if (alive && !m_injectionFailureReported && !m_chainloaderConfirmed && m_ticks <= 30) {
            if (deployment::chainloaderSucceeded(gameDir, m_launchStartedUtc)) {
                m_chainloaderConfirmed = true;
            } else {
                const deployment::InjectionFailure failure = deployment::inspectInjectionFailure(gameDir, m_launchStartedUtc);
                if (failure.kind != deployment::InjectionFailureKind::None) {
                    // 非破坏性诊断：不杀游戏进程，停止等待并展示原因
                    m_injectionFailureReported = true;
                    m_pollTimer.stop();
                    m_handshakeTimer.stop();
                    m_busy = false;
                    m_startBtn->setEnabled(true);
                    refreshDropLabel();
                    updateEngineLabel(m_exePath);
                    updateDeployStatus();
                    QString zh, en;
                    formatInjectionFailure(failure, &zh, &en);
                    reportFailure(zh, en);
                    return;
                }
                ++m_ticks;
                if (m_ticks == 30)
                    LogManager::instance().addLog(t("警告：未能从日志确认注入状态（游戏可能仍可玩），详见 BepInEx 日志",
                                                    "Warning: the log does not confirm the injection (the game may still work). See the BepInEx log"));
                return;
            }
        }
        if (!alive) {
            m_pollTimer.stop();
            m_busy = false;
            m_startBtn->setEnabled(true);
            refreshDropLabel();
            updateEngineLabel(m_exePath);
            updateDeployStatus(); // 游戏退出：按磁盘重读部署状态
            m_handshakeTimer.stop();
            QFile::remove(m_handshakePath);
            m_session = GameSession{};
            const bool confirmed = m_chainloaderConfirmed || deployment::chainloaderSucceeded(gameDir, m_launchStartedUtc);
            const deployment::InjectionFailure failure = (m_injectionFailureReported || confirmed)
                                                             ? deployment::InjectionFailure{}
                                                             : deployment::inspectInjectionFailure(gameDir, m_launchStartedUtc);
            if (failure.kind != deployment::InjectionFailureKind::None) {
                m_injectionFailureReported = true;
                QString zh, en;
                formatInjectionFailure(failure, &zh, &en);
                reportFailure(zh, en);
            } else {
                showStatus("游戏已退出", "The game has closed");
            }
            emit gameFinished(0);
        }
    });
    }
    m_pollTimer.start(2000);
    return;

fail:
    finishRestorePoint(); // 部分步骤可能已完成：已做的改动照样留还原点
    m_busy = false;
    m_startBtn->setEnabled(true);
    updateDeployStatus(); // 部分步骤可能已完成
    reportFailure(QString("部署失败: %1").arg(err), QString("Install failed: %1").arg(err));
    showToast(this, m_statusText[m_lang], true); // 含备份失败（拒绝覆盖无法备份的文件）
}

void GameLauncherWidget::dragEnterEvent(QDragEnterEvent *event)
{
    if (event->mimeData()->hasUrls()) event->acceptProposedAction();
}

void GameLauncherWidget::dropEvent(QDropEvent *event)
{
    if (m_busy && m_phase != Phase::Playing) return;
    const QList<QUrl> urls = event->mimeData()->urls();
    if (urls.isEmpty()) return;
    const QString path = urls.first().toLocalFile();
    if (!path.endsWith(".exe", Qt::CaseInsensitive)) {
        showStatus("请拖入 .exe 文件", "Please drop an .exe file", "danger");
        return;
    }
    prepareGame(path); // 拖入仅检测；点「启动游戏」才部署并启动
}
