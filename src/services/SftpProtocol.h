#ifndef SFTPPROTOCOL_H
#define SFTPPROTOCOL_H

#include "utils/SshTypes.h"

#include <QByteArray>
#include <QDateTime>
#include <QIODevice>
#include <QString>
#include <QVector>

#include <atomic>
#include <functional>
#include <memory>

/**
 * @brief Lightweight SFTP v3 binary protocol client over an arbitrary QIODevice.
 *
 * Designed to talk to OpenSSH's `ssh -T -s <host> sftp` stdin/stdout stream,
 * as well as in-memory paired QIODevices for deterministic unit tests.
 * All operations are synchronous on the caller's thread and check cancelToken
 * periodically so cancellation stays responsive.
 */
class SftpClient
{
public:
    struct Attributes
    {
        bool hasSize = false;
        quint64 size = 0;
        bool hasPermissions = false;
        quint32 permissions = 0;
        bool hasModTime = false;
        QDateTime modifiedUtc;

        bool isDir() const;
        bool isFile() const;
        bool isSymlink() const;
    };

    static constexpr quint64 kDefaultMaxFileBytes = 256ULL * 1024ULL * 1024ULL;
    static constexpr int kDefaultTimeoutMs = 20000;

    explicit SftpClient(QIODevice *device, int timeoutMs = kDefaultTimeoutMs);

    void setAbortFlag(std::shared_ptr<std::atomic_bool> abortFlag)
    {
        m_abortFlag = std::move(abortFlag);
    }

    bool init(QString *error = nullptr,
              const std::shared_ptr<std::atomic_bool> &cancelToken = {});

    bool isInitialized() const { return m_initialized; }
    quint32 serverVersion() const { return m_serverVersion; }
    bool isTransportBroken() const { return m_transportBroken; }

    QString realPath(const QString &remotePath,
                     QString *error = nullptr,
                     const std::shared_ptr<std::atomic_bool> &cancelToken = {});

    bool stat(const QString &remotePath,
              Attributes *attrsOut,
              QString *error = nullptr,
              const std::shared_ptr<std::atomic_bool> &cancelToken = {});

    bool lstat(const QString &remotePath,
               Attributes *attrsOut,
               QString *error = nullptr,
               const std::shared_ptr<std::atomic_bool> &cancelToken = {});

    bool listDirectory(const QString &remotePath,
                       QVector<SftpEntry> *entriesOut,
                       bool resolveSymlinks = true,
                       QString *error = nullptr,
                       const std::shared_ptr<std::atomic_bool> &cancelToken = {},
                       const std::function<void(const SftpEntry &)> &onEntry = {});

    bool readFile(const QString &remotePath,
                  QByteArray *dataOut,
                  quint64 maxBytes = kDefaultMaxFileBytes,
                  QString *error = nullptr,
                  const std::shared_ptr<std::atomic_bool> &cancelToken = {},
                  SftpEntry *metadata = nullptr);

    static QString statusCodeMessage(quint32 statusCode, const QString &serverMessage);

private:
    bool sendPacket(quint8 type,
                    const QByteArray &payload,
                    QString *error,
                    const std::shared_ptr<std::atomic_bool> &cancelToken);
    bool readPacket(quint8 *typeOut,
                    QByteArray *payloadOut,
                    QString *error,
                    const std::shared_ptr<std::atomic_bool> &cancelToken);
    bool readExact(char *buffer,
                   qint64 length,
                   QString *error,
                   const std::shared_ptr<std::atomic_bool> &cancelToken);
    bool statInternal(quint8 packetType,
                      const QString &remotePath,
                      Attributes *attrsOut,
                      QString *error,
                      const std::shared_ptr<std::atomic_bool> &cancelToken);
    bool fstatHandle(const QByteArray &handle,
                     Attributes *attrsOut,
                     QString *error,
                     const std::shared_ptr<std::atomic_bool> &cancelToken);
    void closeHandleBestEffort(const QByteArray &handle);
    quint32 nextRequestId();
    bool isCancelled(const std::shared_ptr<std::atomic_bool> &cancelToken) const;

    QIODevice *m_device = nullptr;
    int m_timeoutMs = kDefaultTimeoutMs;
    quint32 m_nextId = 1;
    quint32 m_serverVersion = 0;
    bool m_initialized = false;
    bool m_transportBroken = false;
    std::shared_ptr<std::atomic_bool> m_abortFlag;
};

#endif // SFTPPROTOCOL_H
