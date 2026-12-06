#include "window.hpp"
#include "style.hpp"
#include <QApplication>
#include <QDir>
#include <QFileInfo>
#include <QIcon>
#include <QStyleFactory>
#include <iostream>

int main(int argc,char** argv) {
    if(argc==2 && std::string(argv[1])=="--version") {
        std::cout << "JXRConverter " << jxrc::version() << '\n';
        return 0;
    }
#if defined(Q_OS_WIN) && QT_VERSION >= QT_VERSION_CHECK(6, 8, 0)
    // Large Qt Widgets layouts were substantially slower to initialize with DirectWrite.
    // Keep explicit platform selections available through the environment or -platform.
    if(qEnvironmentVariableIsEmpty("QT_QPA_PLATFORM"))
        qputenv("QT_QPA_PLATFORM","windows:fontengine=gdi");
#endif
    QApplication app(argc,argv);app.setOrganizationName("JXRConverter");app.setApplicationName("JXRConverter");app.setApplicationVersion(QString::fromStdString(jxrc::version()));
#ifdef Q_OS_MACOS
    app.setWindowIcon(QIcon(":/icons/jxrconverter-macos.png"));
#else
    app.setWindowIcon(QIcon(":/icons/jxrconverter.png"));
#endif
    jxrc::gui::applyDesktopStyle();
    jxrc::gui::MainWindow window;window.show();
    QStringList paths;for(const auto& arg:app.arguments().mid(1))paths<<QFileInfo(arg).absoluteFilePath();window.addPaths(paths);
    return app.exec();
}
