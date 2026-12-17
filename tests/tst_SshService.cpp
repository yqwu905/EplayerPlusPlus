#include <QtTest>
#include <QDir>
#include <QFileInfo>
#include <QImage>
#include <QLocalSocket>
#include <QProcess>
#include <QSettings>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QSemaphore>
#include <QtConcurrent>

#include "MockSftpDevice.h"
#include "models/FolderModel.h"
#include "models/ImageListModel.h"
#include "services/ImageLoader.h"
#include "services/ImageMarkManager.h"
#include "services/SettingsManager.h"
#include "services/SftpProtocol.h"
#include "services/SshAskPass.h"
#include "services/SshService.h"

class tst_SshService : public QObject
{
    Q_OBJECT

private slots:
    void init();
    void cleanup();
    void buildSshArguments_coversAllAuthAndConfigModes();
    void formatSshError_translatesCommonFailures();
    void askPassServer_enforcesTokenAndSingleAttempt();
    void settingsPersistence_roundTripsServersAndPasswordPolicy();
    void authFailure_clearsSessionPasswordAndReprompts();
    void endToEnd_browseScanLoadAndMarkRemoteImages();
    void remoteScanDeliversFirstBatchBeforeEndOfDirectory();
    void concurrentImageReadsShareTheTransfer();
    void originalCacheEvictionAndClear();
    void realOpenSshSftpServer_ifAvailable();
};

void tst_SshService::init()
{
    QCoreApplication::setOrganizationName(QStringLiteral("ImageCompareTests"));
    QCoreApplication::setApplicationName(QStringLiteral("tst_SshService"));
    QSettings().clear();
}

void tst_SshService::cleanup()
{
    QSettings().clear();
}

void tst_SshService::buildSshArguments_coversAllAuthAndConfigModes()
{
    // 1. Manual Auto mode
    SshServerConfig manual;
    manual.host = QStringLiteral("10.0.0.5");
    manual.port = 2222;
    manual.username = QStringLiteral("alice");
    manual.authType = SshServerConfig::AuthType::Auto;
    const QStringList autoArgs = SshBackend::buildSshArguments(manual, false);
    QVERIFY(autoArgs.contains(QStringLiteral("-T")));
    QVERIFY(autoArgs.contains(QStringLiteral("StrictHostKeyChecking=accept-new")));
    QVERIFY(autoArgs.contains(QStringLiteral("BatchMode=yes")));
    QVERIFY(autoArgs.contains(QStringLiteral("2222")));
    QVERIFY(autoArgs.contains(QStringLiteral("alice")));
    QCOMPARE(autoArgs.mid(autoArgs.size() - 4),
             QStringList({QStringLiteral("-s"), QStringLiteral("--"),
                          QStringLiteral("10.0.0.5"), QStringLiteral("sftp")}));

    // 2. Manual Password mode
    SshServerConfig pw = manual;
    pw.authType = SshServerConfig::AuthType::Password;
    const QStringList pwArgs = SshBackend::buildSshArguments(pw, true);
    QVERIFY(!pwArgs.contains(QStringLiteral("BatchMode=yes")));
    QVERIFY(pwArgs.contains(QStringLiteral("NumberOfPasswordPrompts=1")));
    QVERIFY(pwArgs.contains(QStringLiteral("PubkeyAuthentication=no")));

    // 3. KeyFile mode
    SshServerConfig key = manual;
    key.authType = SshServerConfig::AuthType::KeyFile;
    key.identityFile = QStringLiteral("/tmp/my_key");
    const QStringList keyArgs = SshBackend::buildSshArguments(key, false);
    QVERIFY(keyArgs.contains(QStringLiteral("-i")));
    QVERIFY(keyArgs.contains(QStringLiteral("/tmp/my_key")));
    QVERIFY(keyArgs.contains(QStringLiteral("IdentitiesOnly=yes")));
    QVERIFY(keyArgs.contains(QStringLiteral("BatchMode=yes")));

    // 4. Imported SSH config host with custom config file & ProxyJump
    SshServerConfig cfg;
    cfg.configHost = QStringLiteral("gpu-alias");
    cfg.configFilePath = QStringLiteral("/tmp/custom_ssh_config");
    cfg.host = QStringLiteral("10.9.8.7");
    cfg.proxyJump = QStringLiteral("bastion");
    cfg.port = 22;
    const QStringList cfgArgs = SshBackend::buildSshArguments(cfg, false);
    QVERIFY(cfgArgs.contains(QStringLiteral("-F")));
    QVERIFY(cfgArgs.contains(QStringLiteral("/tmp/custom_ssh_config")));
    QVERIFY(cfgArgs.contains(QStringLiteral("-J")));
    QVERIFY(cfgArgs.contains(QStringLiteral("bastion")));
    QVERIFY(cfgArgs.contains(QStringLiteral("HostName=10.9.8.7")));
    QCOMPARE(cfgArgs.mid(cfgArgs.size() - 2),
             QStringList({QStringLiteral("gpu-alias"), QStringLiteral("sftp")}));
}

void tst_SshService::formatSshError_translatesCommonFailures()
{
    QVERIFY(SshBackend::formatSshError(QString(), QString(), true)
                .contains(QStringLiteral("认证失败")));
    QVERIFY(SshBackend::formatSshError(QString(), QStringLiteral("Permission denied (publickey)."))
                .contains(QStringLiteral("认证失败")));
    QVERIFY(SshBackend::formatSshError(QString(), QStringLiteral("ssh: connect to host x port 22: Connection refused"))
                .contains(QStringLiteral("连接被拒绝")));
    QVERIFY(SshBackend::formatSshError(QString(), QStringLiteral("Could not resolve hostname nope"))
                .contains(QStringLiteral("无法解析主机名")));
    QVERIFY(SshBackend::formatSshError(QString(), QStringLiteral("Host key verification failed."))
                .contains(QStringLiteral("主机密钥校验失败")));
}

void tst_SshService::askPassServer_enforcesTokenAndSingleAttempt()
{
    SshAskPassServer server(QStringLiteral("top-secret-pw"));
    QVERIFY(server.start());

    auto query = [&](const QString &token, const QString &prompt) -> QByteArray {
        QLocalSocket sock;
        sock.connectToServer(server.socketName());
        if (!sock.waitForConnected(2000)) {
            return {};
        }
        const QByteArray req = (token + QLatin1Char('\n') + prompt + QLatin1Char('\n')).toUtf8();
        sock.write(req);
        sock.waitForBytesWritten(2000);
        QByteArray resp;
        while (sock.bytesAvailable() > 0 || sock.waitForReadyRead(2000)) {
            resp.append(sock.readAll());
        }
        return resp;
    };

    // Wrong token rejected
    QCOMPARE(query(QStringLiteral("wrong-token"), QStringLiteral("Password:")), QByteArray("DENY\n"));
    // Host key confirmation rejected
    QCOMPARE(query(server.token(), QStringLiteral("Are you sure you want to continue connecting (yes/no)?")),
             QByteArray("DENY\n"));
    // Valid token first password prompt succeeds
    QCOMPARE(query(server.token(), QStringLiteral("alice@host's password:")),
             QByteArray("OK\ntop-secret-pw\n"));
    QVERIFY(server.passwordWasRequested());
    QVERIFY(!server.secondAttemptRejected());
    // Second password prompt rejected immediately (prevents infinite retry / lockout)
    QCOMPARE(query(server.token(), QStringLiteral("alice@host's password:")),
             QByteArray("DENY\n"));
    QVERIFY(server.secondAttemptRejected());

    server.stop();
}

void tst_SshService::settingsPersistence_roundTripsServersAndPasswordPolicy()
{
    SettingsManager settings;
    SshService service(&settings);

    SshServerConfig s1;
    s1.name = QStringLiteral("Server One");
    s1.host = QStringLiteral("10.1.2.3");
    s1.port = 2201;
    s1.username = QStringLiteral("u1");
    s1.authType = SshServerConfig::AuthType::Password;
    s1.password = QStringLiteral("ephemeral-pw");
    s1.rememberPassword = false;
    s1.initialPath = QStringLiteral("/data/a");

    SshServerConfig s2;
    s2.name = QStringLiteral("Server Two");
    s2.host = QStringLiteral("10.1.2.4");
    s2.port = 22;
    s2.username = QStringLiteral("u2");
    s2.authType = SshServerConfig::AuthType::Password;
    s2.password = QStringLiteral("saved-pw");
    s2.rememberPassword = true;
    s2.initialPath = QStringLiteral("~");

    const QList<SshServerConfig> added = service.addServers({s1, s2});
    QCOMPARE(added.size(), 2);

    // Reload from QSettings in a fresh SshService instance
    SshService reloaded(&settings);
    const QList<SshServerConfig> loaded = reloaded.servers();
    QCOMPARE(loaded.size(), 2);
    QCOMPARE(loaded[0].name, QStringLiteral("Server One"));
    QCOMPARE(loaded[0].password, QString());  // Not persisted!
    QCOMPARE(loaded[1].name, QStringLiteral("Server Two"));
    QCOMPARE(loaded[1].password, QStringLiteral("saved-pw"));  // Persisted!

    // Update and remove
    SshServerConfig updated = loaded[0];
    updated.initialPath = QStringLiteral("/srv/images");
    QVERIFY(reloaded.updateServer(updated));
    SshServerConfig fetched;
    QVERIFY(reloaded.findServer(updated.id, &fetched));
    QCOMPARE(fetched.initialPath, QStringLiteral("/srv/images"));

    QVERIFY(reloaded.removeServer(loaded[1].id));
    QCOMPARE(reloaded.servers().size(), 1);
}

void tst_SshService::authFailure_clearsSessionPasswordAndReprompts()
{
    QTemporaryDir remoteRoot;
    QVERIFY(remoteRoot.isValid());
    QVERIFY(QDir(remoteRoot.path()).mkpath(QStringLiteral("ok_dir")));

    SshBackend backend;
    const QString rootPath = remoteRoot.path();
    backend.setTransportFactory(
        [rootPath](const SshServerConfig & /*cfg*/, const QString &pw, QString * /*err*/) {
            SshBackend::CustomTransport transport;
            auto dev = std::make_unique<MockSftpDevice>(rootPath, QStringLiteral("/home/alice"));
            if (pw != QStringLiteral("good-pw")) {
                dev->setForceBrokenTransport(true);
                transport.readErrorOutput = []() {
                    return QStringLiteral("Permission denied, please try again.");
                };
            }
            transport.device = std::move(dev);
            return transport;
        });

    int promptCount = 0;
    backend.setPasswordPromptHandler([&promptCount](const SshServerConfig &, QString *pwOut) {
        ++promptCount;
        *pwOut = (promptCount == 1) ? QStringLiteral("wrong-pw") : QStringLiteral("good-pw");
        return true;
    });

    SshServerConfig srv;
    srv.id = QStringLiteral("pw-srv");
    srv.name = QStringLiteral("PW Server");
    srv.host = QStringLiteral("pw.local");
    srv.username = QStringLiteral("alice");
    srv.authType = SshServerConfig::AuthType::Password;
    srv.rememberPassword = false;
    backend.upsertServer(srv);

    const QString uri = SshPath::make(srv.id, QStringLiteral("/home/alice"));
    QString err;
    // First attempt supplies wrong-pw -> fails and clears cached session password.
    QVERIFY(backend.listSubdirectories(uri, nullptr, &err).isEmpty());
    QVERIFY(err.contains(QStringLiteral("认证失败")));
    QCOMPARE(promptCount, 1);

    // Second attempt re-prompts, gets good-pw, and succeeds.
    err.clear();
    const QStringList dirs = backend.listSubdirectories(uri, nullptr, &err);
    QVERIFY2(err.isEmpty(), qPrintable(err));
    QCOMPARE(promptCount, 2);
    QCOMPARE(dirs.size(), 1);
    QCOMPARE(SshPath::fileName(dirs.first()), QStringLiteral("ok_dir"));
}

void tst_SshService::endToEnd_browseScanLoadAndMarkRemoteImages()
{
    QTemporaryDir remoteRoot;
    QVERIFY(remoteRoot.isValid());

    QDir rootDir(remoteRoot.path());
    QVERIFY(rootDir.mkpath(QStringLiteral("dataset/sub_a")));
    QVERIFY(rootDir.mkpath(QStringLiteral("dataset/sub_b")));
    QVERIFY(rootDir.mkpath(QStringLiteral(".hidden_dir")));

    auto writePng = [](const QString &path, const QColor &color) {
        QImage img(64, 48, QImage::Format_ARGB32);
        img.fill(color);
        return img.save(path, "PNG");
    };
    QVERIFY(writePng(remoteRoot.filePath(QStringLiteral("dataset/img_01.png")), Qt::red));
    QVERIFY(writePng(remoteRoot.filePath(QStringLiteral("dataset/img_02.PNG")), Qt::blue));
    QFile txt(remoteRoot.filePath(QStringLiteral("dataset/notes.txt")));
    QVERIFY(txt.open(QIODevice::WriteOnly));
    txt.write("ignored");
    txt.close();

    SettingsManager settings;
    SshService sshService(&settings);
    const QString rootPath = remoteRoot.path();
    sshService.backend()->setTransportFactory(
        [rootPath](const SshServerConfig & /*cfg*/, const QString & /*pw*/, QString * /*err*/) {
            SshBackend::CustomTransport transport;
            transport.device = std::make_unique<MockSftpDevice>(
                rootPath, QStringLiteral("/home/alice"));
            return transport;
        });

    SshServerConfig srv;
    srv.name = QStringLiteral("Mock GPU");
    srv.host = QStringLiteral("mock.local");
    srv.username = QStringLiteral("alice");
    srv.initialPath = QStringLiteral("~");
    srv = sshService.addServer(srv);

    // 1. Test connection resolves '~' -> '/home/alice'
    QString resolvedInitial;
    QString err;
    QVERIFY2(sshService.backend()->testConnection(srv, &resolvedInitial, &err), qPrintable(err));
    QCOMPARE(resolvedInitial, QStringLiteral("/home/alice"));

    // 2. FolderModel lazily expands SSH server root and its child directory
    FolderModel folderModel;
    folderModel.setSshService(&sshService);
    QVERIFY(folderModel.addSshServer(srv));
    QCOMPARE(folderModel.rowCount(), 1);
    const QModelIndex srvIdx = folderModel.index(0, 0);
    QVERIFY(folderModel.isSshServerRoot(srvIdx));

    QSignalSpy fetchSpy(&folderModel, &FolderModel::fetchFinished);
    folderModel.fetchMore(srvIdx);
    QVERIFY(fetchSpy.wait(5000));
    QCOMPARE(folderModel.filePath(srvIdx), SshPath::make(srv.id, QStringLiteral("/home/alice")));
    // Only "dataset" and the root's own image count.
    QCOMPARE(folderModel.rowCount(srvIdx), 2);
    QCOMPARE(folderModel.index(1, 0, srvIdx).data(FolderModel::ImageCountRole), QVariant(0));

    const QModelIndex datasetIdx = folderModel.index(0, 0, srvIdx);
    const QString datasetUri = folderModel.filePath(datasetIdx);
    QCOMPARE(datasetUri, SshPath::make(srv.id, QStringLiteral("/home/alice/dataset")));

    fetchSpy.clear();
    folderModel.fetchMore(datasetIdx);
    QVERIFY(fetchSpy.wait(5000));
    QCOMPARE(folderModel.rowCount(datasetIdx), 3);  // sub_a, sub_b, summary
    QCOMPARE(folderModel.index(2, 0, datasetIdx).data(FolderModel::ImageCountRole), QVariant(2));

    // 3. ImageListModel + ImageLoader scan and load thumbnails & full images over SFTP
    ImageLoader loader;
    loader.setSshService(&sshService);
    ImageMarkManager markManager;

    ImageListModel listModel;
    listModel.setSshService(&sshService);
    listModel.setImageLoader(&loader);
    listModel.setImageMarkManager(&markManager);

    QSignalSpy readySpy(&listModel, &ImageListModel::folderReady);
    listModel.setFolder(datasetUri);
    QVERIFY(readySpy.wait(5000));
    QCOMPARE(listModel.imageCount(), 2);
    QCOMPARE(listModel.fileNameAt(0), QStringLiteral("img_01.png"));
    QCOMPARE(listModel.fileNameAt(1), QStringLiteral("img_02.PNG"));

    const QString img0Uri = listModel.imagePathAt(0);
    QSignalSpy thumbSpy(&loader, &ImageLoader::thumbnailReady);
    loader.requestThumbnail(img0Uri, QSize(32, 32));
    QVERIFY(thumbSpy.wait(5000));
    const QImage thumb = thumbSpy.first().at(1).value<QImage>();
    QVERIFY(!thumb.isNull());
    QCOMPARE(thumb.pixelColor(5, 5).red(), 255);

    QSignalSpy fullSpy(&loader, &ImageLoader::imageReady);
    loader.requestImage(img0Uri);
    QVERIFY(fullSpy.wait(5000));
    const QImage fullImg = fullSpy.first().at(1).value<QImage>();
    QCOMPARE(fullImg.size(), QSize(64, 48));
    QCOMPARE(fullImg.pixelColor(10, 10).red(), 255);

    const QString next = listModel.imagePathAt(1);
    loader.prefetchImages({next});
    QTRY_VERIFY_WITH_TIMEOUT(!loader.getCachedImage(next).isNull(), 5000);
    QCOMPARE(fullSpy.count(), 1);
    QVERIFY(sshService.backend()->imageHeader(next).startsWith("\x89PNG"));

    // 4. ImageMarkManager marks SSH image locally without touching remote sidecar
    QVERIFY(listModel.setMarkAt(0, QStringLiteral("A")));
    QCOMPARE(listModel.markAt(0), QStringLiteral("A"));
    QCOMPARE(markManager.markForImage(datasetUri, img0Uri), QStringLiteral("A"));
}

void tst_SshService::remoteScanDeliversFirstBatchBeforeEndOfDirectory()
{
    QTemporaryDir root;
    QVERIFY(root.isValid());
    for (int i = 0; i < 10; ++i) {
        QFile file(root.filePath(QString::number(i) + QStringLiteral(".jpg")));
        QVERIFY(file.open(QIODevice::WriteOnly));
    }

    int readDirRequests = 0;
    SshBackend backend;
    backend.setTransportFactory([&](const auto &, const auto &, auto *) {
        SshBackend::CustomTransport transport;
        auto device = std::make_unique<MockSftpDevice>(root.path());
        device->setPacketObserver([&](quint8 type) {
            if (type == 12) {
                ++readDirRequests;
            }
        });
        transport.device = std::move(device);
        return transport;
    });
    SshServerConfig server;
    server.id = QStringLiteral("scan-test");
    server.host = QStringLiteral("test.invalid");
    server.username = QStringLiteral("test");
    backend.upsertServer(server);

    FileUtils::ScanOptions options;
    options.initialBatchSize = 3;
    options.batchSize = 4;
    int requestsAtFirstBatch = 0;
    int received = 0;
    QString error;
    backend.scanImagesBatched(SshPath::make(server.id, QStringLiteral("~/")), options,
        [&](const auto &batch, bool initial) {
            if (initial) {
                requestsAtFirstBatch = readDirRequests;
            }
            received += batch.size();
        }, {}, {}, &error);

    QVERIFY2(error.isEmpty(), qPrintable(error));
    QCOMPARE(received, 10);
    QVERIFY(requestsAtFirstBatch > 0);
    QVERIFY(readDirRequests > requestsAtFirstBatch);
}

void tst_SshService::concurrentImageReadsShareTheTransfer()
{
    QTemporaryDir root;
    QVERIFY(root.isValid());
    const QByteArray source(64 * 1024, 'a');
    QFile file(root.filePath(QStringLiteral("photo.jpg")));
    QVERIFY(file.open(QIODevice::WriteOnly));
    QCOMPARE(file.write(source), source.size());
    file.close();

    QSemaphore fileOpened;
    QSemaphore finishOpen;
    std::atomic<int> openCount{0};
    SshBackend backend;
    backend.setTransportFactory([&](const auto &, const auto &, auto *) {
        SshBackend::CustomTransport transport;
        auto device = std::make_unique<MockSftpDevice>(root.path());
        device->setPacketObserver([&](quint8 type) {
            if (type == 3 && openCount.fetch_add(1) == 0) {
                fileOpened.release();
                finishOpen.tryAcquire(1, 5000);
            }
        });
        transport.device = std::move(device);
        return transport;
    });
    SshServerConfig server;
    server.id = QStringLiteral("read-test");
    server.host = QStringLiteral("test.invalid");
    server.username = QStringLiteral("test");
    backend.upsertServer(server);
    const auto path = SshPath::make(server.id, QStringLiteral("~/photo.jpg"));
    backend.originalCache().setLimit(1024 * 1024);
    backend.originalCache().clear();
    QSemaphore secondStarting;
    QThreadPool clients;
    clients.setMaxThreadCount(2);
    const auto read = [&] {
        const auto cancelled = std::make_shared<std::atomic_bool>(false);
        QByteArray bytes;
        backend.readImageBytes(path, &bytes, cancelled);
        return bytes;
    };

    const auto first = QtConcurrent::run(&clients, read);
    QVERIFY(fileOpened.tryAcquire(1, 5000));
    auto second = QtConcurrent::run(&clients, [&] {
        secondStarting.release();
        return read();
    });
    QVERIFY(secondStarting.tryAcquire(1, 5000));
    QTest::qWait(100);
    finishOpen.release();
    QCOMPARE(first.result(), source);
    QCOMPARE(second.result(), source);
    QCOMPARE(openCount.load(), 1);

    // A later click revalidates with STAT and reuses the compressed original.
    QCOMPARE(read(), source);
    QCOMPARE(openCount.load(), 1);
    backend.rememberImageHeader(path, source);
    QCOMPARE(backend.imageHeader(path), source);
    QCOMPARE(openCount.load(), 1);
    QVERIFY(file.open(QIODevice::Append));
    file.write("!");
    file.close();
    QCOMPARE(read(), source + "!");
    QCOMPARE(openCount.load(), 2);
    QVERIFY(backend.originalCache().clear().bytesRemoved > 0);
    QCOMPARE(read(), source + "!");
    QCOMPARE(openCount.load(), 3);
    backend.originalCache().setLimit(0);
    QCOMPARE(read(), source + "!");
    QCOMPARE(openCount.load(), 4);
    backend.originalCache().clear();
}

void tst_SshService::originalCacheEvictionAndClear()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    RemoteImageCache cache(dir.path());
    cache.setLimit(2000);
    const auto a = cache.pathFor("host-a/path");
    const auto b = cache.pathFor("host-b/path");
    QVERIFY(a != b);
    const auto stamp = QDateTime::currentDateTimeUtc();
    const auto generation = cache.generation();
    const QByteArray original(1200, 'b');
    cache.store(a, original, stamp, generation);
    QCOMPARE(cache.load(a, original.size(), stamp), original);
    QVERIFY(cache.load(a, original.size(), stamp.addSecs(1)).isEmpty());
    cache.store(b, original, stamp, generation);
    QVERIFY(!QFile::exists(a));
    QCOMPARE(cache.load(b, original.size(), stamp), original);
    QFile corrupt(b);
    QVERIFY(corrupt.open(QIODevice::ReadWrite));
    QVERIFY(corrupt.seek(corrupt.size() - 1));
    QCOMPARE(corrupt.write("!"), 1);
    corrupt.close();
    QVERIFY(cache.load(b, original.size(), stamp).isEmpty());
    QVERIFY(cache.clear().bytesRemoved > 0);
    cache.store(b, original, stamp, generation);
    QVERIFY(!QFile::exists(b));
    cache.setLimit(0);
    QVERIFY(cache.pathFor("host-a/path").isEmpty());
}

void tst_SshService::realOpenSshSftpServer_ifAvailable()
{
    const QString sftpServerExe = QStringLiteral("/usr/lib/openssh/sftp-server");
    if (!QFileInfo::exists(sftpServerExe)) {
        QSKIP("OpenSSH sftp-server binary not installed on this host");
    }

    QTemporaryDir tempDir;
    QVERIFY(tempDir.isValid());
    QVERIFY(QDir(tempDir.path()).mkpath(QStringLiteral("alpha")));
    QVERIFY(QDir(tempDir.path()).mkpath(QStringLiteral("beta")));

    QImage sample(40, 30, QImage::Format_ARGB32);
    sample.fill(Qt::green);
    const QString samplePath = tempDir.filePath(QStringLiteral("green.png"));
    QVERIFY(sample.save(samplePath, "PNG"));

    SshBackend backend;
    backend.setTransportFactory(
        [sftpServerExe](const SshServerConfig &, const QString &, QString *error) {
            SshBackend::CustomTransport transport;
            auto proc = std::make_unique<QProcess>();
            proc->start(sftpServerExe, {}, QIODevice::ReadWrite);
            if (!proc->waitForStarted(5000)) {
                if (error) {
                    *error = proc->errorString();
                }
                return transport;
            }
            QProcess *rawProc = proc.get();
            transport.readErrorOutput = [rawProc]() {
                return QString::fromLocal8Bit(rawProc->readAllStandardError());
            };
            transport.close = [rawProc]() {
                if (rawProc->state() != QProcess::NotRunning) {
                    rawProc->closeWriteChannel();
                    if (!rawProc->waitForFinished(1000)) {
                        rawProc->kill();
                        rawProc->waitForFinished(1000);
                    }
                }
            };
            transport.device = std::move(proc);
            return transport;
        });

    SshServerConfig srv;
    srv.id = QStringLiteral("real-sftp");
    srv.name = QStringLiteral("Local SFTP");
    srv.host = QStringLiteral("localhost");
    srv.initialPath = tempDir.path();
    backend.upsertServer(srv);

    QString err;
    const QString dirUri = SshPath::make(srv.id, tempDir.path());
    const QStringList subdirs = backend.listSubdirectories(dirUri, nullptr, &err);
    QVERIFY2(err.isEmpty(), qPrintable(err));
    QCOMPARE(subdirs.size(), 2);
    QCOMPARE(SshPath::fileName(subdirs[0]), QStringLiteral("alpha"));
    QCOMPARE(SshPath::fileName(subdirs[1]), QStringLiteral("beta"));

    QByteArray downloaded;
    QVERIFY2(backend.readFileBytes(SshPath::make(srv.id, samplePath), &downloaded,
                                   SftpClient::kDefaultMaxFileBytes, &err),
             qPrintable(err));
    const QImage decoded = QImage::fromData(downloaded);
    QCOMPARE(decoded.size(), QSize(40, 30));
    QCOMPARE(decoded.pixelColor(5, 5).green(), 255);
}

QTEST_MAIN(tst_SshService)
#include "tst_SshService.moc"
