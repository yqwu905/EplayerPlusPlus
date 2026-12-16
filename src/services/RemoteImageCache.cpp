#include "RemoteImageCache.h"

#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QSaveFile>
#include <QRegularExpression>
#include <QStandardPaths>

RemoteImageCache::RemoteImageCache(QString directory)
    : m_directory(directory)
{
    if (m_directory.isEmpty()) {
        const auto base = QStandardPaths::writableLocation(QStandardPaths::CacheLocation);
        if (!base.isEmpty())
            m_directory = QDir(base).filePath(QStringLiteral("ssh-originals"));
    }
}

void RemoteImageCache::setLimit(qint64 bytes)
{
    if (m_limit.exchange(bytes) != bytes)
        ++m_generation;
}

QString RemoteImageCache::pathFor(const QByteArray &identity) const
{
    if (m_limit <= 0 || m_directory.isEmpty())
        return {};
    const auto hash = QCryptographicHash::hash(identity, QCryptographicHash::Sha256);
    return QDir(m_directory).filePath(QString::fromLatin1(hash.toHex()) + QStringLiteral(".original"));
}

QByteArray RemoteImageCache::load(const QString &path, quint64 size, const QDateTime &modified)
{
    if (!modified.isValid() || !size || size > 256ULL * 1024 * 1024)
        return {};
    QMutexLocker lock(&m_mutex);
    QFile file(path);
    const auto header = QByteArray::number(modified.toMSecsSinceEpoch()) + '\n';
    if (m_limit <= 0 || !file.open(QIODevice::ReadWrite | QIODevice::ExistingOnly) ||
        file.size() != header.size() + 32 + qint64(size) || file.read(header.size()) != header)
        return {};
    const auto digest = file.read(32);
    const auto bytes = file.read(qint64(size));
    if (bytes.size() != qint64(size) || QCryptographicHash::hash(bytes, QCryptographicHash::Sha256) != digest)
        return {};
    file.setFileTime(QDateTime::currentDateTimeUtc(), QFileDevice::FileModificationTime);
    return bytes;
}

void RemoteImageCache::store(const QString &path, const QByteArray &bytes,
                             const QDateTime &modified, quint64 generation)
{
    if (path.isEmpty() || !modified.isValid() || bytes.isEmpty())
        return;
    QMutexLocker lock(&m_mutex);
    const auto header = QByteArray::number(modified.toMSecsSinceEpoch()) + '\n';
    const qint64 cost = header.size() + 32 + bytes.size();
    const qint64 limit = m_limit.load();
    if (generation != m_generation || cost > limit || !QDir().mkpath(m_directory))
        return;
    // Amortize directory enumeration over many writes, leaving 10% headroom.
    if (m_used < 0 || m_used + cost > limit)
        trim(qMin(limit - cost, limit * 9 / 10));
    const qint64 previous = QFileInfo(path).size();
    if (m_used - previous + cost > limit)
        return;
    QSaveFile file(path);
    if (file.open(QIODevice::WriteOnly) &&
        file.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner) &&
        file.write(header) == header.size() &&
        file.write(QCryptographicHash::hash(bytes, QCryptographicHash::Sha256)) == 32 &&
        file.write(bytes) == bytes.size() && file.commit())
        m_used += cost - previous;
}

RemoteImageCache::Result RemoteImageCache::trim(qint64 target)
{
    Result result;
    if (m_directory.isEmpty())
        return result;
    auto files = QDir(m_directory).entryInfoList({QStringLiteral("*.original")},
        QDir::Files | QDir::NoSymLinks, QDir::Time | QDir::Reversed);
    static const QRegularExpression owned(QStringLiteral("^[0-9a-f]{64}[.]original$"));
    files.removeIf([](const QFileInfo &file) { return !owned.match(file.fileName()).hasMatch(); });
    m_used = 0;
    for (const auto &file : files)
        m_used += file.size();
    for (const auto &file : files) {
        if (target > 0 && m_used <= target)
            break;
        if (QFile::remove(file.filePath())) {
            m_used -= file.size();
            result.bytesRemoved += file.size();
        } else {
            ++result.filesNotRemoved;
        }
    }
    return result;
}

RemoteImageCache::Result RemoteImageCache::clear()
{
    QMutexLocker lock(&m_mutex);
    ++m_generation;
    return trim(0);
}
