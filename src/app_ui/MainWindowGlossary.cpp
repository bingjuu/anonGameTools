// MainWindow 术语表：路径历史的右键菜单、切换后推给服务、编辑对话框
#include "app_ui/MainWindow.h"
#include "app_ui/SettingsPage.h"
#include "foundation/LogManager.h"
#include "foundation/SafeFs.h"
#include "ui_kit/DialogKit.h"
#include "ui_kit/GlossaryHighlighter.h"

#include <QComboBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QFile>
#include <QFileInfo>
#include <QMenu>
#include <QMessageBox>
#include <QPlainTextEdit>
#include <QVBoxLayout>

void MainWindow::showGlossaryMenu(const QPoint &pos, QWidget *source)
{
    if (!source || !m_settingsPage) return;
    auto *glossaryCombo = m_settingsPage->glossaryCombo();
    QMenu menu(this);
    QAction *forget = menu.addAction(t("从历史中移除此路径", "Forget this path"));
    QAction *forgetAll = menu.addAction(t("清空全部历史", "Clear all history"));
    forget->setEnabled(!glossaryCombo->currentText().isEmpty());
    QAction *chosen = menu.exec(source->mapToGlobal(pos));
    if (chosen == forget) {
        const int index = glossaryCombo->currentIndex();
        if (index >= 0) {
            glossaryCombo->removeItem(index);
            server->injectLog(t("🧽 已从历史中移除该术语表路径", "🧽 Glossary path removed from history"));
        }
        if (index < 0 || glossaryCombo->count() == 0) glossaryCombo->setEditText(QString());
    } else if (chosen == forgetAll) {
        glossaryCombo->clear();
        glossaryCombo->setEditText(QString());
        server->injectLog(t("🗑️ 术语表历史已清空", "🗑️ Glossary history cleared"));
    }
}

void MainWindow::useChosenGlossary()
{
    if (!m_isServerRunning) return;
    const AppConfig config = getUiConfig();
    server->updateConfig(config);
    LogManager::instance().addLog(t("🔄 术语表改为：%1", "🔄 Glossary changed to: %1").arg(config.glossary_path));
}

void MainWindow::openFileEditor(QComboBox *pathCombo, const char *nounZh, const char *nounEn)
{
    const QString noun = t(nounZh, nounEn);
    const QString path = pathCombo->currentText();
    QFile file(path);
    if (path.isEmpty() || !file.open(QIODevice::ReadOnly | QIODevice::Text)) {
        QMessageBox::information(this, t("打不开%1", "Cannot open the %1").arg(noun),
                                 t("请先选择一个存在的%1文件。", "Choose an existing %1 file first.").arg(noun));
        return;
    }
    QDialog dialog(this);
    agt::uikit::configureDialog(&dialog, QStringLiteral("fileEditorDialog"), QSize(480, 600));
    dialog.setWindowTitle(t("编辑%1 · %2", "Edit %1 · %2").arg(noun, QFileInfo(path).fileName()));
    auto *layout = new QVBoxLayout(&dialog);
    auto *editor = new QPlainTextEdit(QString::fromUtf8(file.readAll()), &dialog);
    file.close();
    (new GlossaryHighlighter(editor->document()))->setTheme(m_isDarkTheme);
    auto *buttons = agt::uikit::createButtonBox(
        &dialog,
        QDialogButtonBox::Save | QDialogButtonBox::Cancel,
        QDialogButtonBox::Save,
        m_currentLang);
    layout->addWidget(editor);
    layout->addWidget(buttons);
    if (dialog.exec() != QDialog::Accepted) return;

    QString err;
    if (!agt::fs::writeAtomic(path, editor->toPlainText().toUtf8(), &err)) {
        LogManager::instance().addLog(t("❌ %1保存失败：%2", "❌ Could not save the %1: %2").arg(noun, err.toHtmlEscaped()));
        return;
    }
    LogManager::instance().addLog(t("✅ %1已保存", "✅ Saved the %1").arg(noun));
    if (m_isServerRunning) server->updateConfig(getUiConfig());
}
