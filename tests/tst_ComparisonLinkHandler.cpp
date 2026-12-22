#include <QTest>
#include <QFileOpenEvent>
#include <QProcess>
#include <QSignalSpy>
#include <QStandardPaths>
#include "services/ComparisonLinkHandler.h"

class tst_ComparisonLinkHandler : public QObject
{
    Q_OBJECT

private slots:
    void initTestCase()
    {
        QCoreApplication::setApplicationName(QStringLiteral("tst_Links_%1")
                                              .arg(QCoreApplication::applicationPid()));
    }

    void commandLine()
    {
        ComparisonLinkHandler links;
        QSignalSpy spy(&links, &ComparisonLinkHandler::openRequested);
        const QString url = QStringLiteral("imagecompare://compare?dir=/images&image=a%20b.png");
        QVERIFY(!links.forwardOrListen({QStringLiteral("other"), url}));
        QTRY_COMPARE(spy.count(), 1);
        QCOMPARE(spy.first().first().toUrl(), QUrl(url));
    }

    void nativeUrlEvent()
    {
        ComparisonLinkHandler links;
        QSignalSpy spy(&links, &ComparisonLinkHandler::openRequested);
        const QUrl url(QStringLiteral("imagecompare://compare?dir=ssh://box/x&image=y.png"));
        QFileOpenEvent unrelated(QUrl(QStringLiteral("file:///tmp/file")));
        QCoreApplication::sendEvent(QCoreApplication::instance(), &unrelated);
        QFileOpenEvent event(url);
        QCoreApplication::sendEvent(QCoreApplication::instance(), &event);
        QTRY_COMPARE(spy.count(), 1);
        QCOMPARE(spy.first().first().toUrl(), url);
    }

    void forwardToOpenWindow()
    {
#ifndef Q_OS_WIN
        if (QStandardPaths::writableLocation(QStandardPaths::RuntimeLocation).isEmpty()) {
            QSKIP("No local socket directory on this platform");
        }
#endif
        ComparisonLinkHandler first;
        QSignalSpy spy(&first, &ComparisonLinkHandler::openRequested);
        QVERIFY(!first.forwardOrListen({}));
        const QString url = QStringLiteral("imagecompare://compare?dir=ssh://gpu/a&image=%23%26%2B.png");
        // Keep the receiver's event loop running while the sender waits for
        // the named pipe on Windows, just as a second desktop launch does.
        QProcess second;
        second.start(QCoreApplication::applicationFilePath(),
                     {"--forward", QCoreApplication::applicationName(), url});
        QVERIFY(second.waitForStarted());
        QTRY_COMPARE_WITH_TIMEOUT(second.state(), QProcess::NotRunning, 10000);
        QCOMPARE(second.exitStatus(), QProcess::NormalExit);
        QCOMPARE(second.exitCode(), 0);
        QTRY_COMPARE(spy.count(), 1);
        QCOMPARE(spy.first().first().toUrl(), QUrl(url));
    }
};

int main(int argc, char **argv)
{
    QCoreApplication app(argc, argv);
    const auto args = app.arguments();
    if (args.size() == 4 && args[1] == QStringLiteral("--forward")) {
        app.setApplicationName(args[2]);
        ComparisonLinkHandler links;
        return links.forwardOrListen({args[3]}) ? 0 : 1;
    }
    tst_ComparisonLinkHandler test;
    return QTest::qExec(&test, argc, argv);
}

#include "tst_ComparisonLinkHandler.moc"
