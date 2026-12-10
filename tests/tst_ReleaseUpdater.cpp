#include "services/ReleaseUpdater.h"
#include "widgets/UpdateDialog.h"

#include <QFile>
#include <QLabel>
#include <QPushButton>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTest>
#include <QTimer>

#include <cstring>
#include <utility>

namespace
{
const QString releaseRoot = QStringLiteral("https://github.com/yqwu905/EplayerPlusPlus/releases/");
const QString zipName = QStringLiteral("ImageCompare-windows-x64.zip");
const QString installerName = QStringLiteral("ImageCompare-windows-x64-installer.exe");
const QByteArray contents("updater package contents");

UpdateAsset package(const QString &name)
{
    return {name, QUrl(releaseRoot + QStringLiteral("download/v1.10.0/") + name),
            contents.size(), QCryptographicHash::hash(contents, QCryptographicHash::Sha256)};
}

QJsonObject releaseAsset(const UpdateAsset &asset)
{
    return {{QStringLiteral("name"), asset.name},
            {QStringLiteral("size"), asset.size},
            {QStringLiteral("state"), QStringLiteral("uploaded")},
            {QStringLiteral("browser_download_url"), asset.url.toString()},
            {QStringLiteral("digest"), QStringLiteral("sha256:") + QString::fromLatin1(asset.sha256.toHex())}};
}

QByteArray releaseJson(const QJsonArray &assets, bool prerelease = false)
{
    return QJsonDocument(QJsonObject{{QStringLiteral("tag_name"), QStringLiteral("v1.10.0")},
                                    {QStringLiteral("draft"), false},
                                    {QStringLiteral("prerelease"), prerelease},
                                    {QStringLiteral("body"), QStringLiteral("Release notes")},
                                    {QStringLiteral("assets"), assets}}).toJson();
}

struct Response {
    int status = 200;
    QByteArray body;
    QUrl redirect;
    int delayMs = 0;
};

class Reply final : public QNetworkReply
{
public:
    Reply(const QNetworkRequest &request, Response response, QObject *parent)
        : QNetworkReply(parent)
        , m_body(std::move(response.body))
    {
        setRequest(request);
        setUrl(request.url());
        setAttribute(QNetworkRequest::HttpStatusCodeAttribute, response.status);
        if (!response.redirect.isEmpty()) {
            setAttribute(QNetworkRequest::RedirectionTargetAttribute, response.redirect);
        }
        open(QIODevice::ReadOnly | QIODevice::Unbuffered);
        QTimer::singleShot(response.delayMs, this, [this] {
            emit readyRead();
            if (!isFinished()) {
                setFinished(true);
                emit finished();
            }
        });
    }

    void abort() override { setFinished(true); }

    qint64 bytesAvailable() const override
    {
        return m_body.size() - m_offset + QNetworkReply::bytesAvailable();
    }

protected:
    qint64 readData(char *data, qint64 maxSize) override
    {
        const qint64 count = qMin(maxSize, m_body.size() - m_offset);
        if (count == 0) {
            return -1;
        }
        std::memcpy(data, m_body.constData() + m_offset, size_t(count));
        m_offset += count;
        return count;
    }

private:
    QByteArray m_body;
    qint64 m_offset = 0;
};

class Network final : public QNetworkAccessManager
{
public:
    QList<Response> responses;
    QList<QUrl> requests;

protected:
    QNetworkReply *createRequest(Operation, const QNetworkRequest &request, QIODevice *) override
    {
        requests.append(request.url());
        return new Reply(request, responses.isEmpty() ? Response{500, {}, {}} : responses.takeFirst(), this);
    }
};

QByteArray readFile(const QString &path)
{
    QFile file(path);
    return file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray{};
}
}

class TestReleaseUpdater final : public QObject
{
    Q_OBJECT

private slots:
    void choosesPackageAndComparesVersions_data()
    {
        QTest::addColumn<int>("type");
        QTest::addColumn<QString>("current");
        QTest::addColumn<bool>("newer");
        QTest::addColumn<QString>("expected");
        QTest::newRow("installer") << int(UpdatePackage::WindowsInstaller) << QStringLiteral("1.9.0") << true << installerName;
        QTest::newRow("portable") << int(UpdatePackage::WindowsPortable) << QStringLiteral("1.9.0") << true << zipName;
        QTest::newRow("current") << int(UpdatePackage::WindowsPortable) << QStringLiteral("1.10.0") << false << QString{};
        QTest::newRow("future") << int(UpdatePackage::WindowsPortable) << QStringLiteral("2.0.0") << false << QString{};
        QTest::newRow("unsupported") << int(UpdatePackage::Unsupported) << QStringLiteral("1.9.0") << true << QString{};
    }

    void choosesPackageAndComparesVersions()
    {
        QFETCH(int, type);
        QFETCH(QString, current);
        QFETCH(bool, newer);
        QFETCH(QString, expected);
        Network network;
        network.responses = {{200, releaseJson({releaseAsset(package(zipName)), releaseAsset(package(installerName))}), {}}};
        ReleaseUpdater updater(nullptr, &network);
        std::optional<UpdateRelease> result;
        connect(&updater, &ReleaseUpdater::checked, this, [&](const UpdateRelease &release) { result = release; });

        updater.check(current, UpdatePackage(type));

        QTRY_VERIFY(result.has_value());
        QCOMPARE(result->version, QStringLiteral("1.10.0"));
        QCOMPARE(result->notes, QStringLiteral("Release notes"));
        QCOMPARE(result->newer, newer);
        QCOMPARE(result->asset ? result->asset->name : QString{}, expected);
        QCOMPARE(network.requests.at(0), QUrl(QStringLiteral("https://api.github.com/repos/yqwu905/EplayerPlusPlus/releases/latest")));
    }

    void rejectsPrereleasesAndUnverifiedAssets()
    {
        auto asset = releaseAsset(package(zipName));
        asset.remove(QStringLiteral("digest"));
        Network network;
        network.responses = {{200, releaseJson({asset}, true), {}}, {200, releaseJson({asset}), {}}};
        ReleaseUpdater updater(nullptr, &network);
        QSignalSpy failed(&updater, &ReleaseUpdater::failed);
        std::optional<UpdateRelease> result;
        connect(&updater, &ReleaseUpdater::checked, this, [&](const UpdateRelease &release) { result = release; });

        updater.check(QStringLiteral("1.9.0"), UpdatePackage::WindowsPortable);
        QTRY_COMPARE(failed.size(), 1);
        QVERIFY(!result);

        updater.check(QStringLiteral("1.9.0"), UpdatePackage::WindowsPortable);
        QTRY_VERIFY(result.has_value());
        QVERIFY(result->newer);
        QVERIFY(!result->asset);
    }

    void verifiesDownloadBeforeReplacingDestination()
    {
        const auto asset = package(zipName);
        const QUrl githubStorage(QStringLiteral("https://release-assets.githubusercontent.com/path?token=temporary"));
        Network network;
        network.responses = {{302, {}, githubStorage}, {200, contents, {}},
                             {200, QByteArray(contents.size(), 'x'), {}}, {200, contents, {}}};
        ReleaseUpdater updater(nullptr, &network);
        QSignalSpy downloaded(&updater, &ReleaseUpdater::downloaded);
        QSignalSpy failed(&updater, &ReleaseUpdater::failed);
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const auto path = dir.filePath(asset.name);

        updater.download(asset, path);
        QTRY_COMPARE(downloaded.size(), 1);
        QCOMPARE(network.requests, (QList<QUrl>{asset.url, githubStorage}));
        QCOMPARE(readFile(path), contents);
        QVERIFY(ReleaseUpdater::verifyFile(path, asset));

        updater.download(asset, path);
        QTRY_COMPARE(failed.size(), 1);
        QCOMPARE(readFile(path), contents);

        updater.download(asset, path);
        updater.cancel();
        QCoreApplication::processEvents();
        QCOMPARE(downloaded.size(), 1);
        QCOMPARE(failed.size(), 1);
        QCOMPARE(readFile(path), contents);
    }

    void automaticDownloadSurvivesClosingDialog()
    {
        const auto previousVersion = QCoreApplication::applicationVersion();
        QCoreApplication::setApplicationVersion(QStringLiteral("1.9.0"));
        const auto asset = package(installerName);
        Network network;
        network.responses = {{200, releaseJson({releaseAsset(asset)}), {}},
                             {200, contents, {}, 150},
                             {200, releaseJson({releaseAsset(asset)}), {}}};
        UpdateDialog dialog(nullptr, UpdatePackage::WindowsInstaller, &network);
        QString notice;
        connect(&dialog, &UpdateDialog::updateNoticeChanged, this,
                [&](const QString &text) { notice = text; });

        dialog.startAutomaticChecks();
        QTRY_COMPARE_WITH_TIMEOUT(network.requests.size(), 2, 6500);
        QVERIFY(notice.contains(QStringLiteral("正在下载")));
        dialog.open();
        dialog.close();
        QTRY_VERIFY(notice.contains(QStringLiteral("安装更新")));
        QVERIFY(!dialog.isVisible());

        dialog.check();
        QTRY_VERIFY(dialog.findChild<QPushButton *>(QStringLiteral("checkUpdateButton"))->isEnabled());
        QCOMPARE(network.requests.size(), 3);
        QVERIFY(notice.contains(QStringLiteral("安装更新")));
        QCoreApplication::setApplicationVersion(previousVersion);
    }

    void failedBackgroundDownloadCanBeRetried()
    {
        QCoreApplication::setApplicationVersion(QStringLiteral("1.9.0"));
        const auto asset = package(zipName);
        Network network;
        network.responses = {{200, releaseJson({releaseAsset(asset)}), {}},
                             {200, QByteArray(contents.size(), 'x'), {}},
                             {200, contents, {}}};
        UpdateDialog dialog(nullptr, UpdatePackage::WindowsPortable, &network);
        QString notice;
        connect(&dialog, &UpdateDialog::updateNoticeChanged, this,
                [&](const QString &text) { notice = text; });

        dialog.check();
        auto *status = dialog.findChild<QLabel *>(QStringLiteral("updateStatus"));
        QTRY_VERIFY(status->text().contains(QStringLiteral("校验失败")));
        QVERIFY(notice.contains(QStringLiteral("发现更新")));
        dialog.open();
        auto *retry = dialog.findChild<QPushButton *>(QStringLiteral("downloadUpdateButton"));
        QVERIFY(retry && retry->isVisible());
        retry->click();
        QTRY_VERIFY(notice.contains(QStringLiteral("保存更新")));
        QCOMPARE(network.requests.size(), 3);
    }

    void blocksUnexpectedDownloadRedirect()
    {
        Network network;
        network.responses = {{302, {}, QUrl(QStringLiteral("https://example.test/other.zip"))}};
        ReleaseUpdater updater(nullptr, &network);
        QSignalSpy failed(&updater, &ReleaseUpdater::failed);
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const auto path = dir.filePath(zipName);

        updater.download(package(zipName), path);

        QTRY_COMPARE(failed.size(), 1);
        QCOMPARE(network.requests.size(), 1);
        QVERIFY(!QFile::exists(path));
    }
};

QTEST_MAIN(TestReleaseUpdater)
#include "tst_ReleaseUpdater.moc"
