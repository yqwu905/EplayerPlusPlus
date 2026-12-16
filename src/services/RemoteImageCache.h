#pragma once

#include <QDateTime>
#include <QMutex>
#include <QString>
#include <atomic>

// Stores compressed originals only. Network validation is performed by SshBackend.
class RemoteImageCache
{
public:
    struct Result {
        qint64 bytesRemoved = 0;
        int filesNotRemoved = 0;
    };
    explicit RemoteImageCache(QString directory = {});
    void setLimit(qint64 bytes);
    quint64 generation() const { return m_generation.load(); }
    QString pathFor(const QByteArray &identity) const;
    QByteArray load(const QString &path, quint64 size, const QDateTime &modified);
    void store(const QString &path, const QByteArray &bytes, const QDateTime &modified,
               quint64 generation);
    Result clear();

private:
    Result trim(qint64 target);
    QString m_directory;
    QMutex m_mutex;
    std::atomic<quint64> m_generation{0};
    std::atomic<qint64> m_limit{0};
    qint64 m_used = -1;
};
