#include "app_ui/GameLauncherWidget.h"
#include "detail/GameLauncherWidgetInternal.h"

#include "deployment/Deployment.h"
#include "detect/EngineDescriptor.h"
#include "ui_kit/Theme.h"
#include "ui_kit/ThemeOverlays.h"
#include "offline_workshop/OfflineCodecs.h"

#include <QCheckBox>
#include <QDesktopServices>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QFrame>
#include <QFutureWatcher>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QHash>
#include <QJsonArray>
#include <QLabel>
#include <QPushButton>
#include <QUrl>
#include <QVBoxLayout>
#include <QtConcurrent>

using namespace gamelauncher_detail;

void GameLauncherWidget::updateFamilyOptionsUi()
{
    static const char *const kUnityNames[4][2] = {
        {"BepInEx 框架（插件运行环境，必装）", "BepInEx framework (plugin runtime, required)"},
        {"XUAT 实时翻译插件（连接设置页的翻译接口）", "XUAT live translation (uses the endpoint in Settings)"},
        {"去马赛克插件", "Demosaic plugin"},
        {"作弊支持（AnonAgent 桥接）", "Cheat support (AnonAgent bridge)"}};

    if (m_exePath.isEmpty()) {
        for (int i = 0; i < 4; ++i) {
            m_deployName[i]->setText(t(kUnityNames[i][0], kUnityNames[i][1]));
        }
        m_optTitle->setVisible(false);
        m_optGroup->setVisible(false);
        m_startBtn->setVisible(false);
        m_note->setVisible(false);
        if (m_mtoolRow) m_mtoolRow->setVisible(false);
        m_engineLabel->setVisible(false);
        m_warningLabel->setVisible(false);
        m_saveTitle->setVisible(false);
        m_saveGroup->setVisible(false);
        m_status->setVisible(false);
        return;
    }
    if (!m_engineProfile.isValid()) {
        m_optTitle->setVisible(false);
        m_optGroup->setVisible(false);
        m_startBtn->setVisible(false);
        m_note->setVisible(false);
        if (m_mtoolRow) m_mtoolRow->setVisible(false);
        m_saveTitle->setVisible(false);
        m_saveGroup->setVisible(false);
        return;
    }

    m_startBtn->setVisible(true);
    m_note->setVisible(true);
    m_saveTitle->setVisible(true);
    m_saveGroup->setVisible(true);
    if (!m_statusText[m_lang].isEmpty()) {
        m_status->setVisible(true);
    }

    const engine::RuntimeFamily uiFamily = m_engineProfile.family;
    const QString gameDir = effectiveGameDir();
    const bool hasBackup = !gameDir.isEmpty() && QFile::exists(deployment::backupDir(gameDir) + "/manifest.json");

    if (uiFamily == engine::RuntimeFamily::Unity) {
        for (int i = 0; i < 4; ++i) {
            m_deployName[i]->setText(t(kUnityNames[i][0], kUnityNames[i][1]));
            m_deployRow[i]->setVisible(true);
        }
        for (QFrame *sep : m_deploySep) sep->setVisible(true);
        if (m_cheatOptions) {
            m_cheatOptions->setVisible(true);
            m_cheatOptions->setEnabled(m_chkCheat->isChecked());
        }
        m_restoreRow->setVisible(true);
        m_optGroup->setVisible(true);
        m_optTitle->setVisible(true);
        if (m_mtoolRow) m_mtoolRow->setVisible(true);
        refreshMToolRowText();
        m_note->setText(t("勾选的组件会在启动时自动部署", "Checked components are installed when the game launches"));
        return;
    }

    if (uiFamily == engine::RuntimeFamily::WebCdp || uiFamily == engine::RuntimeFamily::RenPy) {
        const bool isWeb = (uiFamily == engine::RuntimeFamily::WebCdp);
        m_deployRow[0]->setVisible(false);
        m_deployRow[1]->setVisible(true);
        m_deployRow[2]->setVisible(true);
        m_deployRow[3]->setVisible(false);
        m_deploySep[0]->setVisible(false);
        m_deploySep[1]->setVisible(true);
        m_deploySep[2]->setVisible(false);
        m_deployName[1]->setText(isWeb ? t("实时翻译（Web CDP 桥接，连接设置页的翻译接口）",
                                           "Live translation (Web CDP bridge, uses Settings endpoint)")
                                       : t("实时翻译（Ren'Py 桥接，连接设置页的翻译接口）",
                                           "Live translation (Ren'Py bridge, uses Settings endpoint)"));
        m_deployName[2]->setText(isWeb ? t("无损去马赛克（隐藏独立遮罩层 / 滤镜）",
                                           "Lossless demosaic (hide overlay layers / filters)")
                                       : t("无损去马赛克（隐藏独立遮罩图层）",
                                           "Lossless demosaic (hide independent mosaic layers)"));
        for (int i = 0; i < 4; ++i) setLabelText(m_deployState[i], QString());
        for (QWidget *p : m_prompt) p->setVisible(false);
        m_demosaicModules->setVisible(false);
        if (m_cheatOptions) m_cheatOptions->setVisible(false);
        m_restoreRow->setVisible(hasBackup);
        m_optGroup->setVisible(true);
        m_optTitle->setVisible(true);
        if (m_mtoolRow) m_mtoolRow->setVisible(true);
        refreshMToolRowText();
        m_note->setText(isWeb ? t("启动时自动连接 Web CDP 桥接（支持实时翻译、数值修改与无损图层去码）",
                                  "Web CDP bridge attaches on launch (live translation, value cheats, lossless overlay demosaic)")
                              : t("启动时临时部署 .rpy 桥接脚本，游戏退出自动清理零残留",
                                  "Deploys a temporary .rpy bridge on launch and cleans it up automatically on exit"));
        return;
    }

    const auto *desc = agt::detect::findEngineDescriptor(m_engineProfile.kind);
    const QLatin1String bridgeKey(desc && desc->bridgeKey ? desc->bridgeKey : "");
    // NativeMemory: clean launch-and-attach mode with live translation hook toggle
    const bool showLiveTr = m_engineProfile.isValid() && m_engineProfile.supportsTranslation;
    for (int i = 0; i < 4; ++i) {
        m_deployRow[i]->setVisible(i == 1 && showLiveTr);
        setLabelText(m_deployState[i], QString());
    }
    if (showLiveTr) {
        if (bridgeKey == QLatin1String("rgss")) {
            m_deployName[1]->setText(t("实时翻译（RGSS 钩子，连接设置页的翻译接口）",
                                       "Live translation (RGSS hook, uses Settings endpoint)"));
        } else if (bridgeKey == QLatin1String("ue4ss")) {
            m_deployName[1]->setText(t("实时翻译（UE4SS 协作桥 / 原位文本钩子）",
                                       "Live translation (UE4SS bridge / in-place text hook)"));
        } else {
            m_deployName[1]->setText(t("实时翻译（原位文本钩子，连接设置页的翻译接口）",
                                       "Live translation (in-place text hook, uses Settings endpoint)"));
        }
    }
    for (QFrame *sep : m_deploySep) sep->setVisible(false);
    for (QWidget *p : m_prompt) p->setVisible(false);
    m_demosaicModules->setVisible(false);
    if (m_cheatOptions) m_cheatOptions->setVisible(false);
    m_restoreRow->setVisible(hasBackup);
    m_optGroup->setVisible(hasBackup || showLiveTr);
    m_optTitle->setVisible(hasBackup || showLiveTr);
    const bool hasOfflineCodec = m_engineProfile.isValid() && workshop::OfflineCodecRegistry::findCodec(m_engineProfile) != nullptr;
    if (m_mtoolRow) m_mtoolRow->setVisible(showLiveTr || hasOfflineCodec);
    refreshMToolRowText();
    if (showLiveTr && bridgeKey == QLatin1String("rgss")) {
        m_note->setText(t("启动时按需挂载 RGSS 32 位实时翻译钩子（零改盘、退出自动卸载），同时支持原生调速与 AnonAgent",
                          "Attaches the 32-bit RGSS live translation hook on launch (zero disk writes, clean detach) with Speedhack and AnonAgent"));
    } else if (showLiveTr) {
        m_note->setText(t("启动时按需启用原位实时翻译（零外挂浮窗、退出自动卸载），同时支持离线工坊、原生调速与 AnonAgent",
                          "Enables in-place live translation on launch (zero floating overlay, clean detach) with Offline Workshop, Speedhack and AnonAgent"));
    } else {
        m_note->setText(t("直接启动并跟踪进程，可在 Agent 中使用原生内存扫描与修改",
                          "Launches directly and tracks the process for native memory scanning and patching in Agent"));
    }
}

void GameLauncherWidget::updateEngineLabel(const QString &exePath)
{
    ++m_scanCount;
    m_engineProfile = engine::detect(exePath);
    m_monoArch.clear();
    if (m_engineProfile.isValid()) {
        const auto *desc = agt::detect::findEngineDescriptor(m_engineProfile.kind);
        const QLatin1String kindId(desc && desc->kindId ? desc->kindId : "");
        if (kindId == QLatin1String("unity-mono")) {
            const quint16 machine = deployment::readPEMachineType(exePath);
            m_monoArch = (machine == 0x014C) ? QStringLiteral("x86") : QStringLiteral("x64");
        }
    }
    refreshEngineLabelText();
    updateFamilyOptionsUi();
    if (m_engineProfile.isValid()) {
        updateSavePanel(exePath);
    }
    emit engineDetected(m_engineProfile);
}

void GameLauncherWidget::refreshEngineLabelText()
{
    if (!m_engineProfile.isValid()) {
        setLabelText(m_engineLabel, t("✘ 无效的游戏文件", "✘ Invalid game file"), "danger");
        setLabelText(m_warningLabel, QString());
        return;
    }

    const auto *desc = agt::detect::findEngineDescriptor(m_engineProfile.kind);
    const QLatin1String kindId(desc && desc->kindId ? desc->kindId : "");
    QString badge;
    if (kindId == QLatin1String("unity-il2cpp")) {
        badge = QStringLiteral("✔ Unity IL2CPP");
        if (!m_engineProfile.engineVersion.isEmpty()) badge += QLatin1Char(' ') + m_engineProfile.engineVersion;
        if (m_engineProfile.il2cppMetadataVersion > 0) badge += QStringLiteral(" (v%1)").arg(m_engineProfile.il2cppMetadataVersion);
        if (m_engineProfile.encryptedIl2CppMetadata) {
            badge += t(" · 加密元数据", " · Encrypted metadata");
        } else {
            badge += t(" · 首次启动将自动生成注入组件并重启",
                       " · the first launch builds the injection files, then restarts");
        }
    } else if (kindId == QLatin1String("unity-mono")) {
        const QString arch = m_monoArch.isEmpty() ? QStringLiteral("x64") : m_monoArch;
        badge = QStringLiteral("✔ Unity Mono");
        if (!m_engineProfile.engineVersion.isEmpty()) badge += QLatin1Char(' ') + m_engineProfile.engineVersion;
        badge += QStringLiteral(" · %1").arg(arch);
    } else if (m_engineProfile.family == engine::RuntimeFamily::RenPy) {
        badge = QStringLiteral("✔ %1").arg(m_engineProfile.displayName.isEmpty()
                                               ? agt::detect::descriptorDisplayName(m_engineProfile.kind, m_lang)
                                               : m_engineProfile.displayName);
    } else {
        badge = QStringLiteral("✔ %1 (%2)").arg(m_engineProfile.displayName.isEmpty()
                                                    ? agt::detect::descriptorDisplayName(m_engineProfile.kind, m_lang)
                                                    : m_engineProfile.displayName,
                                                engine::familyDisplayName(m_engineProfile.family, m_lang));
    }

    const bool hasWarn = m_engineProfile.encryptedIl2CppMetadata || m_engineProfile.hasAntiCheat || !m_engineProfile.warning.isEmpty();
    setLabelText(m_engineLabel, badge, hasWarn ? "warning" : "success");

    QStringList warns;
    if (m_engineProfile.encryptedIl2CppMetadata) {
        const QString hexMagic = QStringLiteral("0x%1").arg(
            QString::number(m_engineProfile.metadataMagic, 16).toUpper().rightJustified(8, QLatin1Char('0')));
        warns << t("⚠ 检测到加密/自定义 IL2CPP 元数据魔数 (%1)，BepInEx 注入可能失败",
                   "⚠ Encrypted/custom IL2CPP metadata magic (%1) detected; BepInEx interop may fail").arg(hexMagic);
    }
    if (m_engineProfile.hasAntiCheat) {
        warns << t("⚠ 检测到反作弊组件 (%1)，注入与内存访问可能被拦截",
                   "⚠ Anti-cheat detected (%1); injection and memory access may be blocked").arg(m_engineProfile.antiCheatName);
    }
    if (warns.isEmpty() && !m_engineProfile.warning.isEmpty()) {
        warns << QStringLiteral("⚠ ") + m_engineProfile.warning;
    }
    setLabelText(m_warningLabel, warns.join(QLatin1Char('\n')), "warning");
}

void GameLauncherWidget::updateSavePanel(const QString &exePath)
{
    m_savePanelState = SavePanelState::Scanning;
    rebuildSavePanelFromCache();
    // 扫描放线程池：LocalLow 目录多时避免冻结 UI（点不动 Tab 的根因）
    const QString gameDir = QFileInfo(exePath).absolutePath();
    auto *watcher = new QFutureWatcher<QStringList>(this);
    m_bgWatchers.append(watcher);
    connect(watcher, &QFutureWatcher<QStringList>::finished, this, [this, watcher](){
        m_bgWatchers.removeAll(watcher);
        watcher->deleteLater();
        renderSavePanel(watcher->result());
    });
    watcher->setFuture(QtConcurrent::run([gameDir, exePath]() {
        return deployment::locateSaveDirs(gameDir, exePath);
    }));
}

void GameLauncherWidget::renderSavePanel(const QStringList &dirs)
{
    m_saveDirs.clear();
    for (const QString &dir : dirs) {
        const int files = QDir(dir).entryList(QDir::Files | QDir::Dirs | QDir::NoDotAndDotDot | QDir::Hidden | QDir::System).size();
        m_saveDirs.append({dir, files});
    }
    m_savePanelState = SavePanelState::Ready;
    rebuildSavePanelFromCache();
}

void GameLauncherWidget::rebuildSavePanelFromCache()
{
    clearRows(m_saveListLayout);
    if (m_savePanelState == SavePanelState::Scanning) {
        auto *scanning = new QLabel(t("正在扫描存档位置...", "Looking for save folders..."), m_saveGroup);
        Theme::setTone(scanning, "secondary");
        scanning->setContentsMargins(0, 12, 0, 12);
        m_saveListLayout->addWidget(scanning);
        return;
    }
    if (m_saveDirs.isEmpty()) {
        auto *none = new QLabel(t("未找到常见存档目录", "No save folder found in the usual places"), m_saveGroup);
        Theme::setTone(none, "secondary");
        none->setContentsMargins(0, 12, 0, 12);
        m_saveListLayout->addWidget(none);
        return;
    }
    for (int i = 0; i < m_saveDirs.size(); ++i) {
        const QString &dir = m_saveDirs[i].first;
        const int files = m_saveDirs[i].second;
        if (i > 0) {
            auto *separator = new QFrame(m_saveGroup);
            separator->setObjectName("rowSeparator");
            separator->setFixedHeight(1);
            m_saveListLayout->addWidget(separator);
        }
        auto *row = new QWidget(m_saveGroup);
        row->setMinimumHeight(40);
        auto *rowLayout = new QHBoxLayout(row);
        rowLayout->setContentsMargins(0, 0, 0, 0);
        auto *lbl = new QLabel(t("%1 项 · %2", "Items: %1 · %2").arg(files).arg(breakablePath(QDir::toNativeSeparators(dir))), row);
        lbl->setWordWrap(true);
        lbl->setContentsMargins(0, 6, 0, 6);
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

// 拖入/选择游戏：只做检测与状态展示，不启动（启动只由「启动游戏」按钮触发）
void GameLauncherWidget::prepareGame(const QString &exePath)
{
    releasePolling();
    if (m_busy) return;
    m_exePath = QDir::toNativeSeparators(exePath);
    refreshDropLabel();
    updateEngineLabel(m_exePath); // 内部含引擎检测、控件适配与存档面板刷新
    updateDeployStatus();
    if (m_engineProfile.isValid()) {
        if (m_engineProfile.family == engine::RuntimeFamily::NativeMemory)
            showStatus("检测完成，点击「启动游戏」直接启动并跟踪进程",
                       "Check done. Press Launch game to start and track the process");
        else
            showStatus("检测完成，确认部署选项后点击「启动游戏」",
                       "Check done. Review the components, then press Launch game");
    } else {
        showStatus(QString(), QString()); // 拖放区下方已有「✘ 无效的游戏文件」，状态行不留上一款游戏的文案
        showToast(this, t("无效的游戏文件", "Invalid game file"), true);
    }
}

void GameLauncherWidget::syncRepairButtons()
{
    const QString gameDir = effectiveGameDir();
    const QString exeDir = m_exePath.isEmpty() ? QString() : QFileInfo(m_exePath).absolutePath();
    const bool idle = m_startBtn->isEnabled() && !isGameDirRunning(gameDir) && !isGameDirRunning(exeDir); // 该目录的游戏在运行：文件被占用
    for (QPushButton *clean : m_cleanBtn) clean->setEnabled(idle);
    m_restoreBtn->setEnabled(idle && !gameDir.isEmpty() && QFile::exists(deployment::backupDir(gameDir) + "/manifest.json"));
}

// 依据当前游戏目录刷新各部署项 ✓/✗（判定与 ensure* 的幂等短路一致）、不兼容提示与「还原」行
void GameLauncherWidget::updateDeployStatus()
{
    const QString gameDir = effectiveGameDir();
    const bool validUnity = !m_exePath.isEmpty() && m_engineProfile.family == engine::RuntimeFamily::Unity;
    const bool deployed[4] = {validUnity && deployment::isBepInExDeployed(gameDir),
                              validUnity && deployment::isXuatDeployed(gameDir),
                              validUnity && deployment::isDemosaicDeployed(gameDir),
                              validUnity && deployment::isCheatDeployed(gameDir)};
    QString versions[2];
    const bool incompatible[2] = {validUnity && deployment::bepinexInstall(gameDir, &versions[0]) == deployment::Install::Incompatible,
                                  validUnity && deployment::xuatInstall(gameDir, &versions[1]) == deployment::Install::Incompatible};
    for (int i = 0; i < 4; ++i) {
        // 未部署不必额外说明：卡片下方脚注已写明勾选项启动时自动部署
        const bool bad = i < 2 && incompatible[i];
        setLabelText(m_deployState[i], !validUnity ? QString() : bad ? t("✘ 不兼容", "✘ Incompatible")
                                       : deployed[i] ? t("✔ 已部署", "✔ Deployed") : t("✘ 未部署", "✘ Not deployed"),
                     bad ? "danger" : deployed[i] ? "success" : "secondary");
    }
    for (int i = 0; i < 2; ++i) { // BepInEx 不兼容时只提示它（清理会连同其中的 XUAT 一起移除）
        const bool show = incompatible[i] && (i == 0 || !incompatible[0]);
        if (show) m_promptText[i]->setText(incompatiblePrompt(i == 0, versions[i], m_lang));
        m_prompt[i]->setVisible(show);
    }
    if (!validUnity && !gameDir.isEmpty() && m_engineProfile.isValid()) {
        const bool hasBackup = QFile::exists(deployment::backupDir(gameDir) + QStringLiteral("/manifest.json"));
        m_restoreRow->setVisible(hasBackup);
        if (m_engineProfile.family == engine::RuntimeFamily::NativeMemory) {
            const bool showOpt = hasBackup || m_engineProfile.supportsTranslation;
            m_optGroup->setVisible(showOpt);
            m_optTitle->setVisible(showOpt);
        }
    }
    syncRepairButtons();

    // 模块行：只列当前 Unity 运行时可选模块；勾选按游戏记忆（缺键 = 运行时默认），改动即写回
    qDeleteAll(m_demosaicModules->findChildren<QCheckBox *>());
    m_demosaicModules->setVisible(validUnity);
    if (!validUnity) return;
    const auto *desc = agt::detect::findEngineDescriptor(m_engineProfile.kind);
    const bool il2cpp = (desc && QLatin1String(desc->kindId) == QLatin1String("unity-il2cpp"))
                        || deployment::isIl2CppGame(gameDir);
    const QHash<QString, QString> tips {
        {"DumbRenderer", il2cpp ? t("安全只读版（IL2CPP）：按名称禁用独立马赛克对象，不克隆材质", "Safe read-only build (IL2CPP): disables separate mosaic objects without cloning materials.")
                                : t("首选：禁用独立的马赛克对象，适用面最广", "First pick: disables separate mosaic objects; widest compatibility.")},
        {"CombinedMesh", t("马赛克并入身体网格时用，按材质隐藏", "For mosaics merged into the body mesh; hides by material.")},
        {"MaterialReplace", t("更智能的替换，部分 Live2D 游戏可用", "Smarter replacement; helps some Live2D games.")},
        {"ShaderReplace", t("马赛克是着色器时用，需填替换着色器名", "For shader-based mosaics; set a replacement shader.")},
        {"DumbType", t("禁用疑似马赛克的代码方法，很少有效", "Disables suspected mosaic methods; rarely works.")},
        {"CubismModel", t("Live2D(Cubism)专用（README 名 CubismRendererDisableDemosaic），通常首选已够",
                          "For Live2D (Cubism) games (README: CubismRendererDisableDemosaic); the first pick is usually enough.")},
        {"Eikanya", t("按名称智能替换，支持 IL2CPP", "Name-based smart replacement; supports IL2CPP.")},
    };
    const QStringList selected = ConfigManager::loadDemosaicModulesForGame(gameDir, deployment::defaultDemosaicModules(gameDir, il2cpp));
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
    const bool profileMatches = !m_exePath.isEmpty()
        && !m_engineProfile.targetPath.isEmpty()
        && QDir::cleanPath(m_engineProfile.targetPath)
               .compare(QDir::cleanPath(QFileInfo(m_exePath).absoluteFilePath()), Qt::CaseInsensitive) == 0;
    const engine::EngineProfile profile = m_exePath.isEmpty()
                                              ? engine::EngineProfile{}
                                              : (profileMatches ? m_engineProfile : engine::detect(m_exePath));
    const QString gameDir = (profile.isValid() && !profile.gameDir.isEmpty())
                                ? profile.gameDir
                                : (m_exePath.isEmpty() ? QString() : QFileInfo(m_exePath).absolutePath());
    const bool validTarget = !m_exePath.isEmpty() && profile.isValid();
    const bool validUnity = validTarget && profile.family == engine::RuntimeFamily::Unity;
    const auto *desc = agt::detect::findEngineDescriptor(profile.kind);
    const bool il2cpp = validUnity
                        && ((desc && QLatin1String(desc->kindId) == QLatin1String("unity-il2cpp"))
                            || deployment::isIl2CppGame(gameDir));
    const QJsonObject options{{"bepinex", m_chkBepInEx->isChecked()}, {"xuat", m_chkXUAT->isChecked()},
                              {"demosaic", m_chkDemosaic->isChecked()}, {"cheat", m_chkCheat->isChecked()}};
    const QJsonObject deployed{{"bepinex", validUnity && deployment::isBepInExDeployed(gameDir)},
                               {"xuat", validUnity && deployment::isXuatDeployed(gameDir)},
                               {"demosaic", validUnity && deployment::isDemosaicDeployed(gameDir)},
                               {"cheat", validUnity && deployment::isCheatDeployed(gameDir)}};
    // 只读标志：已装不兼容版本 / 有可还原的备份（一键清理、还原只由用户在启动页点按钮）
    const QJsonObject incompatible{{"bepinex", validUnity && deployment::bepinexInstall(gameDir) == deployment::Install::Incompatible},
                                   {"xuat", validUnity && deployment::xuatInstall(gameDir) == deployment::Install::Incompatible}};
    const QString engineStr = !validTarget ? QString()
                                           : (validUnity ? QStringLiteral("Unity") : profile.displayName);
    const QString runtimeStr = !validTarget ? QString()
                                            : (validUnity ? (il2cpp ? QStringLiteral("il2cpp") : QStringLiteral("mono")) : profile.kindId);
    return {{"options", options}, {"deployed", deployed}, {"incompatible", incompatible},
            {"backup", validTarget && QFile::exists(deployment::backupDir(gameDir) + "/manifest.json")},
            {"restorePoints", validTarget ? int(deployment::restorePoints(gameDir).size()) : 0},
            {"demosaicModules", QJsonObject{{"current", QJsonArray::fromStringList(selectedDemosaicModules())},
                                            {"available", QJsonArray::fromStringList(validUnity ? deployment::demosaicModules(il2cpp) : QStringList{})}}},
            {"cheatRue", m_chkRue && m_chkRue->isChecked()},
            {"engine", engineStr},
            {"runtime", runtimeStr},
            {"engineKind", validTarget ? profile.kindId : QString()},
            {"runtimeFamily", validTarget ? engine::familyKey(profile.family) : QString()},
            {"engineVersion", validTarget ? profile.engineVersion : QString()},
            {"il2cppMetadataVersion", validTarget ? profile.il2cppMetadataVersion : 0},
            {"encryptedIl2CppMetadata", validTarget && profile.encryptedIl2CppMetadata},
            {"hasAntiCheat", validTarget && profile.hasAntiCheat},
            {"warning", validTarget ? profile.warning : QString()}};
}

void GameLauncherWidget::setDeployOption(const QString &component, bool on)
{
    const QHash<QString, QCheckBox *> switches{
        {"bepinex", m_chkBepInEx}, {"xuat", m_chkXUAT}, {"demosaic", m_chkDemosaic}, {"cheat", m_chkCheat}, {"rue", m_chkRue}};
    if (QCheckBox *box = switches.value(component)) box->setChecked(on);
}
