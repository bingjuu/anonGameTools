// anonGameTools 入口。
// 带 --install-font 时只做一件事：设置页「管理员安装」经 UAC 提权拉起本进程装字体，装完即退出，不建窗口。

#include <QApplication>
#include <QDir>
#include <QLocale>
#include <cstring>
#include "deployment/Deployment.h"
#include "app_ui/MainWindow.h"
#include "bridges/BuiltinBridges.h"
#include "image_translate/ImageTextRenderer.h"

int main(int argCount, char **args)
{
    QApplication application(argCount, args);
    // 工作目录固定为程序目录：config.ini、run_log.txt 等相对路径都跟着 exe 走，而不是落到启动时的当前目录
    QDir::setCurrent(QCoreApplication::applicationDirPath());
    QApplication::setStyle(QStringLiteral("Fusion"));
    // 全局改用 C locale：中文 locale 会把 30/1000 这类数字画成苏州码子（〣〇/〡〇〇〇），
    // 在源头设好后，之后创建的控件都不用再逐个 setLocale
    QLocale::setDefault(QLocale::c());

    if (argCount > 1 && std::strcmp(args[1], "--install-font") == 0) {
        deployment::installFontMachineWide();
        return 0;
    }

    agt::bridges::registerBuiltinBridges();
    imgtr::ImageTextRenderer::warmupFonts();

    MainWindow window;
    window.show();
    return application.exec();
}
