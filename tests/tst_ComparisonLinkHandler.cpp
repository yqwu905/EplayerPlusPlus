#include <QTest>
#include <QFileOpenEvent>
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
        QCoreApplication::sendEvent(qApp, &unrelated);
        QFileOpenEvent event(url);
        QCoreApplication::sendEvent(qApp, &event);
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
        ComparisonLinkHandler second;
        QVERIFY(second.forwardOrListen({url}));
        QTRY_COMPARE(spy.count(), 1);
        QCOMPARE(spy.first().first().toUrl(), QUrl(url));
    }
};

QTEST_MAIN(tst_ComparisonLinkHandler)
#include "tst_ComparisonLinkHandler.moc"
