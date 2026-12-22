#include <QTest>
#include <QTemporaryDir>
#include "utils/ComparisonLink.h"

class tst_ComparisonLink : public QObject
{
    Q_OBJECT

private slots:
    void roundTrip();
    void sharedFileAndSshAliases();
    void invalidLinks();
};

void tst_ComparisonLink::roundTrip()
{
    QTemporaryDir root;
    QVERIFY(root.isValid());
    const QString local = root.filePath(QStringLiteral("图 & 100%#+="));
    QVERIFY(QDir().mkdir(local));
    SshServerConfig server;
    server.id = QStringLiteral("internal-id");
    server.name = QStringLiteral("训练机 A");
    server.host = QStringLiteral("example.invalid");
    server.password = QStringLiteral("secret");
    server.rememberPassword = true;
    const QList<ComparisonLink::Column> input{
        {local, QStringLiteral("a + #%26&=.png")},
        {QStringLiteral("ssh://internal-id/~/目录 A&b"), QStringLiteral("对比+2.JPG")},
        {local, {}}
    };
    const QString link = ComparisonLink::create(input, {server});
    QVERIFY(!link.contains(server.id));
    QVERIFY(!link.contains(server.password));
    QVERIFY(link.contains(QStringLiteral("%2526")));
    QVERIFY(link.contains(QStringLiteral("%2B")));
    QVERIFY(link.contains(QStringLiteral("%23")));
    QString error;
    const auto parsed = ComparisonLink::parse(QUrl(link, QUrl::StrictMode), {server}, &error);
    QVERIFY2(error.isEmpty(), qPrintable(error));
    QCOMPARE(parsed.size(), input.size());
    for (int i = 0; i < parsed.size(); ++i) {
        QCOMPARE(parsed[i].folderPath, input[i].folderPath);
        QCOMPARE(parsed[i].fileName, input[i].fileName);
    }
}

void tst_ComparisonLink::sharedFileAndSshAliases()
{
    SshServerConfig server;
    server.id = QStringLiteral("saved-id");
    server.name = QStringLiteral("gpu");
    server.configHost = QStringLiteral("mybox");
    server.host = QStringLiteral("gpu.example");
    server.username = QStringLiteral("user");
    server.port = 2222;
    const QUrl url(QStringLiteral("imagecompare://compare/?dir=ssh://GPU/data&dir=ssh://mybox/~/runs"
                                  "&dir=ssh://gpu.example/results&dir=ssh://saved-id/x"
                                  "&dir=ssh://user@gpu.example:2222/test&image=frame.png"));
    QString error;
    const auto columns = ComparisonLink::parse(url, {server}, &error);
    QCOMPARE(columns.size(), 5);
    QCOMPARE(columns[1].folderPath, QStringLiteral("ssh://saved-id/~/runs"));
    for (const auto &col : columns) {
        QCOMPARE(SshPath::serverId(col.folderPath), server.id);
        QCOMPARE(col.fileName, QStringLiteral("frame.png"));
    }
    QCOMPARE(ComparisonLink::create(columns, {server}).count(QStringLiteral("image=")), 1);
    auto other = server;
    other.id = QStringLiteral("other-id");
    QVERIFY(ComparisonLink::parse(url, {server, other}, &error).isEmpty());
    const auto unique = ComparisonLink::create(columns, {server, other});
    QVERIFY(unique.contains(QStringLiteral("ssh://saved-id/")));
    QCOMPARE(ComparisonLink::parse(QUrl(unique), {server, other}, &error).size(), 5);
}

void tst_ComparisonLink::invalidLinks()
{
    SshServerConfig server;
    server.id = QStringLiteral("srv");
    server.host = QStringLiteral("gpu");
    const QStringList links{
        "https://compare?dir=ssh://srv/x", "imagecompare://other?dir=ssh://srv/x",
        "imagecompare://compare?image=a.png", "imagecompare://compare?dir=relative",
        "imagecompare://compare?dir=ssh://unknown/folder",
        "imagecompare://compare?dir=ssh://user:password@gpu/folder",
        "imagecompare://compare?dir=ssh://srv/x&image=..%2Fbad.png",
        "imagecompare://compare?dir=ssh://srv/x&image=a%5Cb.png",
        "imagecompare://compare?dir=ssh://srv/x&image=a.png&image=b.png",
        "imagecompare://compare?dir=ssh://srv/x&image=a%00b.png",
        "imagecompare://compare?dir=ssh://srv/x&image=file.txt",
        "imagecompare://compare?dir=ssh://srv/x&password=x",
        "imagecompare://compare?dir=ssh://srv/x&image=a#b.png"
    };
    for (const auto &link : links) {
        QString error;
        QVERIFY2(ComparisonLink::parse(QUrl(link), {server}, &error).isEmpty(), qPrintable(link));
        QVERIFY(!error.isEmpty());
    }
}

QTEST_GUILESS_MAIN(tst_ComparisonLink)
#include "tst_ComparisonLink.moc"
