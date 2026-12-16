#include <QtTest>
#include <QDir>
#include <QFile>
#include <QTemporaryDir>

#include "MockSftpDevice.h"
#include "services/SftpProtocol.h"

class tst_SftpProtocol : public QObject
{
    Q_OBJECT

private slots:
    void initAndRealPath();
    void listDirectory_dirsFilesUnicodeAndErrors();
    void readFile_pipelinedWithShortReads();
    void readFile_cancellationAbortsPromptly();
};

void tst_SftpProtocol::initAndRealPath()
{
    QTemporaryDir tempDir;
    QVERIFY(tempDir.isValid());

    MockSftpDevice device(tempDir.path(), QStringLiteral("/home/alice"));
    SftpClient client(&device);

    QString err;
    QVERIFY2(client.init(&err), qPrintable(err));
    QVERIFY(client.isInitialized());
    QCOMPARE(client.serverVersion(), 3U);

    const QString home = client.realPath(QStringLiteral("."), &err);
    QVERIFY2(err.isEmpty(), qPrintable(err));
    QCOMPARE(home, QStringLiteral("/home/alice"));
}

void tst_SftpProtocol::listDirectory_dirsFilesUnicodeAndErrors()
{
    QTemporaryDir tempDir;
    QVERIFY(tempDir.isValid());

    QDir root(tempDir.path());
    QVERIFY(root.mkpath(QStringLiteral("exp_a/nested")));
    QVERIFY(root.mkpath(QStringLiteral("测试目录 with space")));

    QFile imgFile(tempDir.filePath(QStringLiteral("样本 01.png")));
    QVERIFY(imgFile.open(QIODevice::WriteOnly));
    imgFile.write("fake-png-data");
    imgFile.close();

    MockSftpDevice device(tempDir.path(), QStringLiteral("/home/alice"));
    SftpClient client(&device);
    QVERIFY(client.init());

    QVector<SftpEntry> entries;
    QString err;
    QVERIFY2(client.listDirectory(QStringLiteral("/home/alice"), &entries, true, &err),
             qPrintable(err));

    bool foundExpA = false;
    bool foundUnicodeDir = false;
    bool foundUnicodeFile = false;
    for (const SftpEntry &e : entries) {
        if (e.name == QStringLiteral("exp_a")) {
            foundExpA = e.isDir;
            QCOMPARE(e.fullRemotePath, QStringLiteral("/home/alice/exp_a"));
        } else if (e.name == QStringLiteral("测试目录 with space")) {
            foundUnicodeDir = e.isDir;
        } else if (e.name == QStringLiteral("样本 01.png")) {
            foundUnicodeFile = e.isFile && e.size == 13;
        }
    }
    QVERIFY(foundExpA);
    QVERIFY(foundUnicodeDir);
    QVERIFY(foundUnicodeFile);

    // Missing directory returns error without breaking the transport
    QVector<SftpEntry> missing;
    QVERIFY(!client.listDirectory(QStringLiteral("/home/alice/does_not_exist"),
                                  &missing, true, &err));
    QVERIFY(!err.isEmpty());
    QVERIFY(!client.isTransportBroken());
}

void tst_SftpProtocol::readFile_pipelinedWithShortReads()
{
    QTemporaryDir tempDir;
    QVERIFY(tempDir.isValid());

    // Build a deterministic 4 MB payload spanning multiple pipelined 32 KB chunks.
    QByteArray payload(4 * 1024 * 1024 + 37, Qt::Uninitialized);
    for (int i = 0; i < payload.size(); ++i) {
        payload[i] = static_cast<char>((i * 31 + 17) & 0xFF);
    }

    QFile f(tempDir.filePath(QStringLiteral("big.bin")));
    QVERIFY(f.open(QIODevice::WriteOnly));
    QCOMPARE(f.write(payload), payload.size());
    f.close();

    MockSftpDevice device(tempDir.path(), QStringLiteral("/home/alice"));
    // Force short reads (7777 bytes per 32 KB request) to verify gap re-issuing.
    device.setMaxReadChunk(7777);
    qint64 peakQueuedBytes = 0;
    device.setPacketObserver([&](quint8 type) {
        if (type == 8) // Emulate a high latency FSTAT.
            QThread::msleep(50);
        if (type == 5)
            peakQueuedBytes = qMax(peakQueuedBytes, device.bytesAvailable());
    });

    SftpClient client(&device);
    QVERIFY(client.init());

    QByteArray downloaded;
    QString err;
    QVERIFY2(client.readFile(QStringLiteral("/home/alice/big.bin"),
                             &downloaded,
                             SftpClient::kDefaultMaxFileBytes,
                             &err),
             qPrintable(err));
    QCOMPARE(downloaded.size(), payload.size());
    QCOMPARE(downloaded, payload);
    QVERIFY(peakQueuedBytes > 8 * 7800);
    QVERIFY(peakQueuedBytes < 65 * 7800);
}

void tst_SftpProtocol::readFile_cancellationAbortsPromptly()
{
    QTemporaryDir tempDir;
    QVERIFY(tempDir.isValid());

    QFile f(tempDir.filePath(QStringLiteral("sample.bin")));
    QVERIFY(f.open(QIODevice::WriteOnly));
    f.write(QByteArray(4096, 'x'));
    f.close();

    MockSftpDevice device(tempDir.path(), QStringLiteral("/home/alice"));
    SftpClient client(&device);
    QVERIFY(client.init());

    auto cancel = std::make_shared<std::atomic_bool>(true);
    QByteArray out;
    QString err;
    QVERIFY(!client.readFile(QStringLiteral("/home/alice/sample.bin"),
                             &out,
                             SftpClient::kDefaultMaxFileBytes,
                             &err,
                             cancel));
    QVERIFY(!err.isEmpty());
}

QTEST_MAIN(tst_SftpProtocol)
#include "tst_SftpProtocol.moc"
