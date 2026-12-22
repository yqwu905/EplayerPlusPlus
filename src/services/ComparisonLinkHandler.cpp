#include "ComparisonLinkHandler.h"

#include <QCoreApplication>
#include <QDir>
#include <QFileOpenEvent>
#include <QFileInfo>
#include <QLocalSocket>
#include <QProcess>
#include <QSaveFile>
#include <QSettings>
#include <QStandardPaths>
#include <QTimer>

namespace
{
constexpr int maxMessageSize = 128 * 1024;

QString endpoint()
{
    const auto profile = QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation);
    const auto name = QStringLiteral("imagecompare-links-%1").arg(qHash(profile, 0));
#ifdef Q_OS_WIN
    return name;
#else
    const auto runtime = QStandardPaths::writableLocation(QStandardPaths::RuntimeLocation);
    return runtime.isEmpty() ? QString() : QDir(runtime).filePath(name);
#endif
}
} // namespace

ComparisonLinkHandler::ComparisonLinkHandler()
{
    QCoreApplication::instance()->installEventFilter(this);
    m_server.setSocketOptions(QLocalServer::UserAccessOption);
    connect(&m_server, &QLocalServer::newConnection, this, [this] {
        auto *client = m_server.nextPendingConnection();
        client->setReadBufferSize(maxMessageSize);
        QTimer::singleShot(5000, client, &QObject::deleteLater);
        connect(client, &QLocalSocket::disconnected, client, &QObject::deleteLater);
        auto receive = [this, client] {
            if (client->canReadLine()) {
                const auto url = QUrl::fromEncoded(client->readLine().trimmed(), QUrl::StrictMode);
                // Acknowledge a complete URL before the launcher exits.
                client->write("1", 1);
                client->flush();
                emit openRequested(url);
            }
        };
        connect(client, &QLocalSocket::readyRead, this, receive);
        receive();
    });
}

bool ComparisonLinkHandler::forwardOrListen(const QStringList &arguments)
{
    QString link;
    for (const QString &arg : arguments) {
        if (arg.startsWith(QStringLiteral("imagecompare:"), Qt::CaseInsensitive)) {
            link = arg;
            break;
        }
    }

    const QString name = endpoint();
    if (!name.isEmpty()) {
        QLocalSocket client;
        client.connectToServer(name);
        if (client.waitForConnected(500)) {
            if (!link.isEmpty()) {
                const QByteArray data = QUrl(link, QUrl::StrictMode).toEncoded() + '\n';
                if (data.size() <= maxMessageSize && client.write(data) == data.size()) {
                    client.flush();
                    if ((client.bytesAvailable() || client.waitForReadyRead(3000)) &&
                        client.read(1) == "1") {
                        return true;
                    }
                }
            }
        } else {
            // A crash can leave a stale socket in the user's runtime directory.
            if (client.error() == QLocalSocket::ConnectionRefusedError) {
                QLocalServer::removeServer(name);
            }
            m_server.listen(name);
        }
    }
    if (!link.isEmpty()) {
        QTimer::singleShot(0, this, [this, link] {
            emit openRequested(QUrl(link, QUrl::StrictMode));
        });
    }
    return false;
}

bool ComparisonLinkHandler::eventFilter(QObject *object, QEvent *event)
{
    if (object == QCoreApplication::instance() && event->type() == QEvent::FileOpen) {
        const auto url = static_cast<QFileOpenEvent *>(event)->url();
        if (url.scheme() == QStringLiteral("imagecompare")) {
            QTimer::singleShot(0, this, [this, url] { emit openRequested(url); });
            return true;
        }
    }
    return QObject::eventFilter(object, event);
}

#ifdef Q_OS_WIN
bool ComparisonLinkHandler::registerForCurrentUser()
{
    QSettings protocol(QStringLiteral("HKEY_CURRENT_USER\\Software\\Classes\\imagecompare"),
                       QSettings::NativeFormat);
    const QString exe = QDir::toNativeSeparators(QCoreApplication::applicationFilePath());
    protocol.setValue(QStringLiteral("."), QStringLiteral("URL:ImageCompare"));
    protocol.setValue(QStringLiteral("URL Protocol"), QString());
    protocol.setValue(QStringLiteral("shell/open/command/."),
                      QStringLiteral("\"") + exe + QStringLiteral("\" \"%1\""));
    protocol.sync();
    return protocol.status() == QSettings::NoError;
}
#elif defined(Q_OS_LINUX)
bool ComparisonLinkHandler::registerForCurrentUser()
{
    // AppImage mounts are transient. The tarball also needs its Qt launcher.
    QString exe = qEnvironmentVariable("APPIMAGE");
    if (exe.isEmpty()) {
        exe = qEnvironmentVariable("IMAGECOMPARE_LAUNCHER", QCoreApplication::applicationFilePath());
    }
    if (!QDir::isAbsolutePath(exe) || !QFileInfo(exe).isExecutable() ||
        exe.contains('\n') || exe.contains('\r')) {
        return false;
    }
    // Desktop entries unescape the value once before parsing the Exec field.
    exe.replace("\\", "\\\\\\\\").replace("\"", "\\\\\"").replace("$", "\\\\$")
       .replace("`", "\\\\`").replace("%", "%%");
    const QString applications = QStandardPaths::writableLocation(QStandardPaths::ApplicationsLocation);
    if (applications.isEmpty() || !QDir().mkpath(applications)) {
        return false;
    }
    const QString name = QStringLiteral("imagecompare-links.desktop");
    const QByteArray entry = QByteArrayLiteral(
        "[Desktop Entry]\nType=Application\nName=ImageCompare\nNoDisplay=true\n"
        "MimeType=x-scheme-handler/imagecompare;\nExec=\"") + exe.toUtf8() + "\" %u\n";
    QSaveFile file(QDir(applications).filePath(name));
    if (!file.open(QIODevice::WriteOnly) || file.write(entry) != entry.size() || !file.commit()) {
        return false;
    }
    QProcess::execute(QStringLiteral("update-desktop-database"), {applications});
    return QProcess::execute(QStringLiteral("xdg-mime"),
                             {QStringLiteral("default"), name,
                              QStringLiteral("x-scheme-handler/imagecompare")}) == 0;
}
#endif
