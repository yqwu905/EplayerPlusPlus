#ifndef SSHSERVICE_H
#define SSHSERVICE_H

#include "utils/FileUtils.h"
#include "utils/SshTypes.h"

#include "RemoteImageCache.h"
#include <QCache>
#include <QByteArray>
#include <QHash>
#include <QList>
#include <QMutex>
#include <QObject>
#include <QString>
#include <QStringList>
#include <QVector>

#include <atomic>
#include <functional>
#include <memory>

class QIODevice;
class SettingsManager;

/**
 * @brief Thread-safe SSH/SFTP execution backend shared by UI and worker threads.
 *
 * Held via std::shared_ptr so background workers in FolderModel, ImageListModel,
 * ImageLoader, ComparePanel, and VlmAnnotationService can safely outlive Qt
 * widgets during shutdown without dangling pointers.
 *
 * Each server maintains a small pool of dedicated worker QThreads, each owning
 * its own persistent `ssh -T -s <host> sftp` QProcess and SftpClient so QProcess
 * thread affinity is strictly preserved while allowing concurrent image fetches.
 */
class SshBackend
{
public:
    struct CustomTransport
    {
        std::unique_ptr<QIODevice> device;
        std::function<QString()> readErrorOutput;
        std::function<void()> close;
    };

    using TransportFactory = std::function<CustomTransport(const SshServerConfig &config,
                                                           const QString &password,
                                                           QString *error)>;
    using PasswordPromptHandler = std::function<bool(const SshServerConfig &config,
                                                     QString *passwordOut)>;

    SshBackend();
    ~SshBackend();

    SshBackend(const SshBackend &) = delete;
    SshBackend &operator=(const SshBackend &) = delete;

    // ---- Server registry (thread-safe) ----
    void setServers(const QList<SshServerConfig> &servers);
    void upsertServer(const SshServerConfig &server);
    void removeServer(const QString &serverId);
    QList<SshServerConfig> servers() const;
    bool findServer(const QString &serverId, SshServerConfig *out) const;
    bool findServerByNameOrHost(const QString &nameOrHost, SshServerConfig *out) const;
    QString serverDisplayName(const QString &serverId) const;

    // ---- Ephemeral per-session passwords (RAM only) ----
    void setSessionPassword(const QString &serverId, const QString &password);
    void clearSessionPassword(const QString &serverId);
    void setPasswordPromptHandler(PasswordPromptHandler handler);

    // ---- Configuration / testing hooks ----
    void setSshExecutable(const QString &executablePath);
    QString sshExecutable() const;
    void setTransportFactory(TransportFactory factory);
    void setOperationTimeoutMs(int timeoutMs);

    static QString findDefaultSshExecutable();
    static QStringList buildSshArguments(const SshServerConfig &config,
                                         bool hasSecret);
    static QString formatSshError(const QString &rawError,
                                  const QString &stderrOutput,
                                  bool secondAttemptRejected = false);

    // ---- High-level SFTP operations (safe to call from any worker thread) ----

    bool testConnection(const SshServerConfig &config,
                        QString *resolvedInitialPathOut = nullptr,
                        QString *error = nullptr,
                        const std::shared_ptr<std::atomic_bool> &cancelToken = {});

    QStringList listSubdirectories(const QString &sshDirPath,
                                   QString *resolvedDirPathOut = nullptr,
                                   QString *error = nullptr,
                                   const std::shared_ptr<std::atomic_bool> &cancelToken = {},
                                   int *imageCount = nullptr);

    bool listEntries(const QString &sshDirPath,
                     QVector<SftpEntry> *entriesOut,
                     QString *resolvedDirPathOut = nullptr,
                     bool resolveSymlinks = true,
                     QString *error = nullptr,
                     const std::shared_ptr<std::atomic_bool> &cancelToken = {},
                     const std::function<void(const SftpEntry &)> &onEntry = {});

    bool statPath(const QString &sshPath,
                  SftpEntry *entryOut,
                  QString *error = nullptr,
                  const std::shared_ptr<std::atomic_bool> &cancelToken = {});

    bool readFileBytes(const QString &sshFilePath,
                       QByteArray *bytesOut,
                       quint64 maxBytes = 256ULL * 1024ULL * 1024ULL,
                       QString *error = nullptr,
                       const std::shared_ptr<std::atomic_bool> &cancelToken = {},
                       SftpEntry *metadata = nullptr);

    RemoteImageCache &originalCache() { return m_originalCache; }
    QByteArray imageHeader(const QString &path);
    void rememberImageHeader(const QString &path, const QByteArray &bytes);
    bool readImageBytes(const QString &sshFilePath, QByteArray *bytesOut,
                        const std::shared_ptr<std::atomic_bool> &consumerCancelled);
    void cancelUnusedImageReads();

    void scanImagesBatched(
        const QString &sshDirPath,
        const FileUtils::ScanOptions &options,
        const std::function<void(const QVector<FileUtils::ScannedImage> &batch,
                                 bool initialBatch)> &onBatch,
        const std::function<void(const FileUtils::ScanProgress &progress)> &onProgress = {},
        const std::shared_ptr<FileUtils::ScanCancelToken> &cancelToken = {},
        QString *error = nullptr);

    void disconnectServer(const QString &serverId);
    void disconnectAll();

private:
    class ServerPool;

    std::shared_ptr<ServerPool> poolForServer(const SshServerConfig &config,
                                              const QString &secret);
    bool resolveConfigAndSecret(const QString &serverId,
                                SshServerConfig *configOut,
                                QString *secretOut,
                                QString *error);
    bool executeOnServer(const SshServerConfig &config,
                         const QString &secret,
                         const std::function<bool(class SftpClient &,
                                                  QString &cachedHomeDir,
                                                  QString *error)> &op,
                         QString *error,
                         const std::shared_ptr<std::atomic_bool> &cancelToken);

    RemoteImageCache m_originalCache;
    QCache<QString, QByteArray> m_headers{16 * 1024 * 1024};
    struct ImageRead;
    QMutex m_imageReadsMutex;
    QHash<QString, std::shared_ptr<ImageRead>> m_imageReads;

    mutable QMutex m_mutex;
    QList<SshServerConfig> m_servers;
    QHash<QString, QString> m_sessionPasswords;
    QHash<QString, std::shared_ptr<ServerPool>> m_pools;
    QString m_sshExecutable;
    TransportFactory m_transportFactory;
    PasswordPromptHandler m_passwordPromptHandler;
    int m_timeoutMs = 20000;
    std::atomic<bool> m_shuttingDown{false};
};

/**
 * @brief Application-level QObject owning the shared SshBackend and syncing
 * configured SSH servers with SettingsManager.
 */
class SshService : public QObject
{
    Q_OBJECT

public:
    explicit SshService(SettingsManager *settingsManager = nullptr,
                        QObject *parent = nullptr);
    ~SshService() override;

    std::shared_ptr<SshBackend> backend() const { return m_backend; }

    QList<SshServerConfig> servers() const;
    bool findServer(const QString &serverId, SshServerConfig *out) const;
    bool findServerByNameOrHost(const QString &nameOrHost, SshServerConfig *out) const;
    QString serverDisplayName(const QString &serverId) const;

    SshServerConfig addServer(SshServerConfig config);
    QList<SshServerConfig> addServers(const QList<SshServerConfig> &configs);
    bool updateServer(SshServerConfig config);
    bool removeServer(const QString &serverId);
    void clearServers();

    void setSessionPassword(const QString &serverId, const QString &password);
    void disconnectServer(const QString &serverId);
    void disconnectAll();

    void setPasswordPromptHandler(SshBackend::PasswordPromptHandler handler);

signals:
    void serversChanged();
    void serverAdded(const SshServerConfig &config);
    void serverUpdated(const SshServerConfig &config);
    void serverRemoved(const QString &serverId);

private:
    void loadFromSettings();
    void persistToSettings();

    SettingsManager *m_settingsManager = nullptr;
    std::shared_ptr<SshBackend> m_backend;
};

#endif // SSHSERVICE_H
