// MainWindow 术语表：路径历史的右键菜单、切换后推给服务、编辑对话框
#include "MainWindow.h"
#include "GlossaryHighlighter.h"
#include "LogManager.h"
#include <QDialog>
#include <QDialogButtonBox>
#include <QFile>
#include <QFileInfo>
#include <QMenu>
#include <QMessageBox>
#include <QPlainTextEdit>
#include <QVBoxLayout>

// 路径框与「选择…」按钮共用：移除当前这条历史，或清空全部
void MainWindow::showGlossaryMenu(const QPoint &pos)
{
    auto *source = qobject_cast<QWidget *>(sender()); // 菜单弹在被右键的那个控件旁
    if (!source) return;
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

// 从历史里换了术语表：服务在跑就立即改用
void MainWindow::useChosenGlossary()
{
    if (!m_isServerRunning) return;
    const AppConfig config = getUiConfig();
    server->updateConfig(config);
    LogManager::instance().addLog(t("🔄 术语表改为：%1", "🔄 Glossary changed to: %1").arg(config.glossary_path));
}

// 普通模态对话框编辑路径框里的术语表 / 词典文件（同为「原文=译文」行格式，原样读写）：保存写盘并让服务重新读取，取消什么都不改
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
    dialog.setWindowTitle(t("编辑%1 · %2", "Edit %1 · %2").arg(noun, QFileInfo(path).fileName()));
    dialog.resize(480, 600);
    auto *layout = new QVBoxLayout(&dialog);
    auto *editor = new QPlainTextEdit(QString::fromUtf8(file.readAll()), &dialog);
    file.close();
    (new GlossaryHighlighter(editor->document()))->setTheme(m_isDarkTheme); // 原文 / 译文 / 注释分色
    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Save | QDialogButtonBox::Cancel, &dialog);
    QPushButton *save = buttons->button(QDialogButtonBox::Save);
    save->setText(t("保存", "Save"));
    save->setProperty("variant", "primary");
    save->style()->polish(save); // 按钮框加按钮时已算过尺寸（随之完成样式），属性后改需重新套用样式表
    buttons->button(QDialogButtonBox::Cancel)->setText(t("取消", "Cancel"));
    connect(buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    layout->addWidget(editor);
    layout->addWidget(buttons);
    if (dialog.exec() != QDialog::Accepted) return;

    if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        LogManager::instance().addLog(t("❌ %1保存失败：%2", "❌ Could not save the %1: %2").arg(noun, file.errorString().toHtmlEscaped()));
        return;
    }
    file.write(editor->toPlainText().toUtf8());
    file.close();
    LogManager::instance().addLog(t("✅ %1已保存", "✅ Saved the %1").arg(noun));
    if (m_isServerRunning) server->updateConfig(getUiConfig()); // 服务据此重新读取术语表
}
