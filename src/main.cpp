#include <QApplication>
#include <QIcon>
#include "services/ComparisonLinkHandler.h"
#include "app/MainWindow.h"
#include "services/SettingsManager.h"
#include "services/SshAskPass.h"
#include "styles/FluentStyle.h"

int main(int argc, char *argv[])
{
    if (SshAskPass::isAskPassInvocation()) {
        return SshAskPass::runAskPassHelper(argc, argv);
    }

    QApplication app(argc, argv);

    // Application metadata
    QApplication::setApplicationName("ImageCompare");
    QApplication::setApplicationVersion(QStringLiteral(IMAGECOMPARE_VERSION));
    QApplication::setOrganizationName("ImageCompare");

    ComparisonLinkHandler links;
    if (links.forwardOrListen(app.arguments().mid(1))) {
        return 0;
    }

    // Application icon
    app.setWindowIcon(QIcon(":/icons/app_icon.png"));

    FluentStyle::applyGlobalStyle(&app, SettingsManager().darkAppearance());

    MainWindow mainWindow;
    QObject::connect(&links, &ComparisonLinkHandler::openRequested,
                     &mainWindow, &MainWindow::openComparisonUrl);
    mainWindow.show();
    mainWindow.startAutomaticUpdates();

    return app.exec();
}
