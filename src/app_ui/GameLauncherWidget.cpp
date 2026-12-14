#include "app_ui/GameLauncherWidget.h"
#include "detail/GameLauncherWidgetInternal.h"

#include "ui_kit/CardGroup.h"
#include "ui_kit/ConsolePresentation.h"
#include "ui_kit/DialogKit.h"
#include "ui_kit/I18nManager.h"
#include "ui_kit/PageScaffold.h"
#include "deployment/Deployment.h"
#include "foundation/LogManager.h"
#include "ui_kit/SwitchCheckBox.h"
#include "ui_kit/Theme.h"
#include "ui_kit/ThemeOverlays.h"
#include "offline_workshop/OfflineCodecs.h"

#include <QCheckBox>
#include <QDateTime>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDragEnterEvent>
#include <QDropEvent>
#include <QEvent>
#include <QFileDialog>
#include <QFileInfo>
#include <QFrame>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QJsonArray>
#include <QLabel>
#include <QListWidget>
#include <QMimeData>
#include <QMouseEvent>
#include <QPushButton>
#include <QStyle>
#include <QUrl>
#include <QVBoxLayout>
#include <utility>

using namespace gamelauncher_detail;

GameLauncherWidget::GameLauncherWidget(QWidget *parent) : QWidget(parent)
{
    setAcceptDrops(true);
    agt::uikit::applyStyledBackground(this);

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
    m_engineLabel->setWordWrap(true);
    setLabelText(m_engineLabel, QString());
    layout->addWidget(m_engineLabel);

    m_warningLabel = new QLabel(this);
    m_warningLabel->setObjectName("engineWarning");
    m_warningLabel->setAlignment(Qt::AlignCenter);
    m_warningLabel->setWordWrap(true);
    setLabelText(m_warningLabel, QString());
    layout->addWidget(m_warningLabel);

    auto *optBlock = new QVBoxLayout;
    optBlock->setSpacing(6);
    auto *optGroup = cards::addGroup(optBlock, m_optTitle, {}, this);
    m_optGroup = optGroup;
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
    // 作弊支持子选项行：紧跟总开关（同属一项，不加分隔线）；可选部署 RuntimeUnityEditor (F12)，默认关闭
    m_cheatOptions = new QWidget(optGroup);
    m_cheatOptions->setObjectName("cheatOptions");
    auto *cheatOptLayout = new QHBoxLayout(m_cheatOptions);
    cheatOptLayout->setContentsMargins(0, 0, 0, 12);
    cheatOptLayout->setSpacing(12);
    m_chkRue = new QCheckBox(m_cheatOptions);
    m_chkRue->setObjectName("cheatRue");
    m_chkRue->setChecked(false);
    cheatOptLayout->addWidget(m_chkRue);
    cheatOptLayout->addStretch();
    // 每项一行：名称（可折行，窄窗口时让位）| 状态（短，不折不省略）| 开关；点整行任意处都翻转开关
    QCheckBox **switches[] = {&m_chkBepInEx, &m_chkXUAT, &m_chkDemosaic, &m_chkCheat};
    for (int i = 0; i < 4; ++i) {
        if (i > 0) {
            auto *separator = new QFrame(optGroup);
            separator->setObjectName("rowSeparator");
            separator->setFixedHeight(1);
            m_deploySep[i - 1] = separator;
            optLayout->addWidget(separator);
        }
        auto *row = new QWidget(optGroup);
        m_deployRow[i] = row;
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
        if (i == 3) optLayout->addWidget(m_cheatOptions);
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
        const QString gameDir = effectiveGameDir();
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
        agt::uikit::configureDialog(&dialog, QStringLiteral("restoreGameDialog"), QSize(480, 400));
        dialog.setWindowTitle(t("还原游戏", "Restore game"));
        auto *layout = new QVBoxLayout(&dialog);
        auto *list = new QListWidget(&dialog);
        list->setObjectName("restorePoints");
        for (int i = int(points.size()) - 1; i >= 1; --i) list->addItem(time(i) + "  " + label(i));
        list->addItem(t("最初状态（任何改动之前）", "Original state (before any changes)"));
        list->setCurrentRow(list->count() - 1);
        auto *confirm = new QLabel(&dialog);
        confirm->setObjectName("restoreConfirm");
        confirm->setWordWrap(true);
        auto *buttons = agt::uikit::createButtonBox(
            &dialog, QDialogButtonBox::Ok | QDialogButtonBox::Cancel,
            QDialogButtonBox::Ok, m_lang);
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
    connect(m_chkCheat, &QCheckBox::toggled, m_cheatOptions, &QWidget::setEnabled);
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

    // MTool JSON 词典快捷绑定行（非卡片，不影响启动页 2 张主卡片与按钮间距不变量）
    m_mtoolRow = new QWidget(this);
    m_mtoolRow->setObjectName("launcherMToolRow");
    auto *mtoolLayout = new QHBoxLayout(m_mtoolRow);
    mtoolLayout->setContentsMargins(16, 0, 16, 0);
    mtoolLayout->setSpacing(12);
    m_mtoolStatus = new QLabel(m_mtoolRow);
    m_mtoolStatus->setObjectName("launcherMToolStatus");
    m_mtoolStatus->setWordWrap(true);
    Theme::setTone(m_mtoolStatus, "secondary");
    m_mtoolImportBtn = new QPushButton(m_mtoolRow);
    m_mtoolImportBtn->setObjectName("launcherMToolImport");
    m_mtoolImportBtn->setProperty("variant", "plain");
    m_mtoolImportBtn->setAutoDefault(false);
    m_mtoolClearBtn = new QPushButton(m_mtoolRow);
    m_mtoolClearBtn->setObjectName("launcherMToolClear");
    m_mtoolClearBtn->setProperty("variant", "plain");
    m_mtoolClearBtn->setAutoDefault(false);
    m_mtoolClearBtn->hide();
    m_offlineWorkshopBtn = new QPushButton(m_mtoolRow);
    m_offlineWorkshopBtn->setObjectName("launcherOfflineWorkshopBtn");
    m_offlineWorkshopBtn->setProperty("variant", "plain");
    m_offlineWorkshopBtn->setProperty("flushRight", true);
    m_offlineWorkshopBtn->setAutoDefault(false);
    m_offlineWorkshopBtn->hide();
    mtoolLayout->addWidget(m_mtoolStatus, 1);
    mtoolLayout->addWidget(m_mtoolImportBtn);
    mtoolLayout->addWidget(m_mtoolClearBtn);
    mtoolLayout->addWidget(m_offlineWorkshopBtn);
    layout->addWidget(m_mtoolRow);
    connect(m_mtoolImportBtn, &QPushButton::clicked, this, [this] {
        const QString gameDir = m_engineProfile.gameDir.isEmpty()
            ? (m_exePath.isEmpty() ? QString() : QFileInfo(m_exePath).absolutePath())
            : m_engineProfile.gameDir;
        emit mtoolImportRequested(gameDir);
    });
    connect(m_mtoolClearBtn, &QPushButton::clicked, this, [this] {
        const QString gameDir = m_engineProfile.gameDir.isEmpty()
            ? (m_exePath.isEmpty() ? QString() : QFileInfo(m_exePath).absolutePath())
            : m_engineProfile.gameDir;
        emit mtoolClearRequested(gameDir);
    });
    connect(m_offlineWorkshopBtn, &QPushButton::clicked, this, [this] {
        if (m_engineProfile.isValid()) emit offlineWorkshopRequested(m_engineProfile);
    });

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
    setLanguage(agt::uikit::I18nManager::instance().language());
}

void GameLauncherWidget::changeEvent(QEvent *event)
{
    if (event && event->type() == QEvent::LanguageChange) {
        const int target = agt::uikit::I18nManager::instance().language();
        if (m_lang != target) {
            setLanguage(target);
        }
    }
    QWidget::changeEvent(event);
}

GameLauncherWidget::~GameLauncherWidget()
{
    ++m_launchGen;
    m_pollTimer.stop();
    m_handshakeTimer.stop();
    const auto watchers = std::exchange(m_bgWatchers, {});
    for (const auto &w : watchers) {
        if (!w) continue;
        w->disconnect(this);
        if (w->isRunning()) {
            w->waitForFinished();
        }
        w->deleteLater();
    }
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
    const bool empty = m_exePath.isEmpty();
    m_dropLabel->setText(empty
        ? t("拖放游戏 .exe 到此处，或点击选择游戏文件\n\n支持 Unity · Unreal · RPG Maker · Ren'Py · Godot 等全引擎\n导入后自动识别引擎，显示对应部署、翻译、去码与作弊项",
            "Drop a game .exe here, or click to select\n\nSupports Unity · Unreal · RPG Maker · Ren'Py · Godot · Native PC\nEngine & deployment options appear once a game is loaded")
        : breakablePath(m_exePath));
    if (m_dropLabel->property("emptyState").toBool() != empty) {
        m_dropLabel->setProperty("emptyState", empty);
        m_dropLabel->style()->unpolish(m_dropLabel);
        m_dropLabel->style()->polish(m_dropLabel);
    }
    m_dropLabel->setMinimumHeight(empty ? 280 : 0);
    if (auto *v = qobject_cast<QVBoxLayout *>(layout())) {
        v->setStretchFactor(m_dropLabel, empty ? 1 : 0);
        if (v->count() > 0) v->setStretch(v->count() - 1, empty ? 0 : 1);
    }
}

void GameLauncherWidget::setMToolStatus(int fileCount, quint64 entryCount)
{
    m_mtoolFileCount = fileCount;
    m_mtoolEntryCount = entryCount;
    refreshMToolRowText();
}

bool GameLauncherWidget::isGameDirRunning(const QString &gameDir) const
{
    const QString key = normalizedDirKey(gameDir);
    return !key.isEmpty() && m_runningDirs.contains(key);
}

QString GameLauncherWidget::effectiveGameDir() const
{
    if (m_exePath.isEmpty()) return QString();
    const QFileInfo fi(m_exePath);
    if (m_engineProfile.isValid()
        && !m_engineProfile.gameDir.isEmpty()
        && !m_engineProfile.targetPath.isEmpty()
        && QDir::cleanPath(m_engineProfile.targetPath)
               .compare(QDir::cleanPath(fi.absoluteFilePath()), Qt::CaseInsensitive) == 0) {
        return m_engineProfile.gameDir;
    }
    return fi.absolutePath();
}

void GameLauncherWidget::refreshMToolRowText()
{
    if (!m_mtoolStatus || !m_mtoolImportBtn || !m_mtoolClearBtn) return;
    m_mtoolImportBtn->setText(t("导入 MTool JSON", "Import MTool JSON"));
    m_mtoolClearBtn->setText(t("清空", "Clear"));
    if (m_offlineWorkshopBtn) {
        const bool hasCodec = m_engineProfile.isValid() && workshop::OfflineCodecRegistry::findCodec(m_engineProfile) != nullptr;
        m_offlineWorkshopBtn->setText(hasCodec
            ? t("离线翻译…", "Offline…")
            : t("离线工坊…", "Workshop…"));
        m_offlineWorkshopBtn->setVisible(m_engineProfile.isValid());
    }
    if (m_mtoolEntryCount > 0) {
        m_mtoolStatus->setText(t("MTool JSON：已加载 %1 条（%2 个文件）", "MTool JSON: %1 entries (%2 file(s))")
                                   .arg(m_mtoolEntryCount)
                                   .arg(m_mtoolFileCount));
        Theme::setTone(m_mtoolStatus, "success");
        m_mtoolClearBtn->setVisible(true);
    } else if (m_mtoolFileCount > 0) {
        m_mtoolStatus->setText(t("MTool JSON：已绑定 %1 个文件", "MTool JSON: %1 file(s) bound").arg(m_mtoolFileCount));
        Theme::setTone(m_mtoolStatus, "secondary");
        m_mtoolClearBtn->setVisible(true);
    } else {
        m_mtoolStatus->setText(t("MTool JSON：未导入（启动前可预先绑定翻译词典）",
                                 "MTool JSON: none (pre-bind translation JSON before launch)"));
        Theme::setTone(m_mtoolStatus, "secondary");
        m_mtoolClearBtn->setVisible(false);
    }
    const bool hasGame = !m_exePath.isEmpty() && m_engineProfile.isValid();
    m_mtoolImportBtn->setEnabled(hasGame);
}

void GameLauncherWidget::setLanguage(int language)
{
    m_lang = language;
    deployment::setLanguage(language); // 部署失败时 "Install failed: …" 的细节同语言
    m_optTitle->setText(t("部署选项", "Components"));
    m_saveTitle->setText(t("存档位置", "Save folders"));
    m_moduleTitle->setText(t("模块", "Modules"));
    if (m_chkRue) {
        m_chkRue->setText(t("RuntimeUnityEditor (F12)", "RuntimeUnityEditor (F12)"));
        m_chkRue->setToolTip(t("可选游戏内调试面板（F12），默认关闭以避免其每帧开销",
                               "Optional in-game inspector (F12); off by default to avoid per-frame overhead"));
    }
    for (QPushButton *clean : m_cleanBtn) clean->setText(t("一键清理", "Clean up"));
    m_restoreName->setText(t("还原游戏（移除本工具安装的文件，放回原文件）", "Restore the game (remove what this tool installed, put the originals back)"));
    m_restoreBtn->setText(t("还原", "Restore"));
    m_startBtn->setText(t("启动游戏", "Launch game"));
    if (m_saveHint)
        m_saveHint->setText(t("选择游戏后此处列出检测到的存档目录；可打开目录查看结构或导入存档。",
                              "Pick a game to list the save folders found for it; open one to look inside or copy saves in."));
    refreshDropLabel();
    refreshMToolRowText();
    updateFamilyOptionsUi();
    if (!m_engineLabel->isHidden()) refreshEngineLabelText();
    if (m_savePanelState != SavePanelState::Hint) rebuildSavePanelFromCache();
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

bool GameLauncherWidget::validateGameTarget(const QString &targetPath)
{
    return engine::detect(targetPath).isValid();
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
        const QString target = QFileDialog::getOpenFileName(
            this,
            t("选择游戏文件", "Pick the game file"),
            QString(),
            t("游戏文件 (*.exe *.html *.htm)", "Game files (*.exe *.html *.htm)"));
        if (target.isEmpty()) return;
        launchGame(target);
        return;
    }
    launchGame(m_exePath);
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
    const bool supportedExt = path.endsWith(".exe", Qt::CaseInsensitive)
                           || path.endsWith(".html", Qt::CaseInsensitive)
                           || path.endsWith(".htm", Qt::CaseInsensitive);
    if (!supportedExt) {
        showStatus("请拖入 .exe 或 .html 文件", "Please drop an .exe or .html file", "danger");
        return;
    }
    prepareGame(path); // 拖入仅检测；点「启动游戏」才部署并启动
}

void GameLauncherWidget::formatInjectionFailure(const deployment::InjectionFailure &failure, QString *zhOut, QString *enOut)
{
    gamelauncher_detail::formatInjectionFailure(failure, zhOut, enOut);
}
