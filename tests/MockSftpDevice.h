#ifndef MOCKSFTPDEVICE_H
#define MOCKSFTPDEVICE_H

#include <QByteArray>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QIODevice>
#include <QString>
#include <QtEndian>

#include <algorithm>
#include <functional>
#include <utility>

/**
 * @brief In-memory binary SFTP v3 server exposed as a QIODevice for unit tests.
 *
 * Maps SFTP operations to a real local root directory (e.g. a QTemporaryDir),
 * optionally simulating short reads and custom home directories so SftpClient
 * and SshBackend can be tested deterministically across Windows/macOS/Linux.
 */
class MockSftpDevice final : public QIODevice
{
public:
    explicit MockSftpDevice(const QString &localRootDir,
                            const QString &virtualHome = QStringLiteral("/home/testuser"),
                            QObject *parent = nullptr)
        : QIODevice(parent)
        , m_rootDir(QDir::cleanPath(localRootDir))
        , m_virtualHome(virtualHome)
    {
        open(QIODevice::ReadWrite);
    }

    void setMaxReadChunk(quint32 maxBytes) { m_maxReadChunk = maxBytes; }
    void setFailNextOperation(bool fail) { m_failNextOp = fail; }
    void setForceBrokenTransport(bool broken) { m_forceBroken = broken; }
    void setPacketObserver(std::function<void(quint8)> observer) { m_packetObserver = std::move(observer); }
    int openDirCount() const { return m_openDirCount; }
    int readFileCount() const { return m_readFileCount; }

    bool isSequential() const override { return true; }
    qint64 bytesAvailable() const override { return m_outBuffer.size() + QIODevice::bytesAvailable(); }
    bool waitForReadyRead(int /*msecs*/) override { return !m_outBuffer.isEmpty(); }
    bool waitForBytesWritten(int /*msecs*/) override { return true; }

protected:
    qint64 readData(char *data, qint64 maxlen) override
    {
        if (m_outBuffer.isEmpty()) {
            return 0;
        }
        const qint64 count = qMin<qint64>(maxlen, m_outBuffer.size());
        std::copy_n(m_outBuffer.constData(), static_cast<qsizetype>(count), data);
        m_outBuffer.remove(0, static_cast<qsizetype>(count));
        return count;
    }

    qint64 writeData(const char *data, qint64 len) override
    {
        if (m_forceBroken) {
            return -1;
        }
        m_inBuffer.append(data, static_cast<qsizetype>(len));
        processPackets();
        return len;
    }

private:
    static void putU32(QByteArray &out, quint32 v)
    {
        char b[4];
        qToBigEndian(v, b);
        out.append(b, 4);
    }

    static void putU64(QByteArray &out, quint64 v)
    {
        char b[8];
        qToBigEndian(v, b);
        out.append(b, 8);
    }

    static void putBytes(QByteArray &out, const QByteArray &bytes)
    {
        putU32(out, static_cast<quint32>(bytes.size()));
        out.append(bytes);
    }

    static void putString(QByteArray &out, const QString &str)
    {
        putBytes(out, str.toUtf8());
    }

    static bool getU32(const QByteArray &in, qsizetype &pos, quint32 &out)
    {
        if (pos + 4 > in.size()) return false;
        out = qFromBigEndian<quint32>(in.constData() + pos);
        pos += 4;
        return true;
    }

    static bool getU64(const QByteArray &in, qsizetype &pos, quint64 &out)
    {
        if (pos + 8 > in.size()) return false;
        out = qFromBigEndian<quint64>(in.constData() + pos);
        pos += 8;
        return true;
    }

    static bool getBytes(const QByteArray &in, qsizetype &pos, QByteArray &out)
    {
        quint32 len = 0;
        if (!getU32(in, pos, len) || pos + static_cast<qsizetype>(len) > in.size()) return false;
        out = in.mid(pos, static_cast<qsizetype>(len));
        pos += static_cast<qsizetype>(len);
        return true;
    }

    static bool getString(const QByteArray &in, qsizetype &pos, QString &out)
    {
        QByteArray bytes;
        if (!getBytes(in, pos, bytes)) return false;
        out = QString::fromUtf8(bytes);
        return true;
    }

    void emitPacket(quint8 type, const QByteArray &payload)
    {
        putU32(m_outBuffer, static_cast<quint32>(1 + payload.size()));
        m_outBuffer.append(static_cast<char>(type));
        m_outBuffer.append(payload);
    }

    void emitStatus(quint32 id, quint32 code, const QString &message = QString())
    {
        QByteArray p;
        putU32(p, id);
        putU32(p, code);
        putString(p, message);
        putString(p, QStringLiteral("en"));
        emitPacket(101, p);
    }

    QString mapToLocal(const QString &remotePath) const
    {
        QString rel = remotePath;
        if (rel == QStringLiteral(".") || rel == QStringLiteral("~")) {
            rel = m_virtualHome;
        }
        if (rel.startsWith(m_virtualHome)) {
            rel = rel.mid(m_virtualHome.size());
        }
        while (rel.startsWith(QLatin1Char('/'))) {
            rel.remove(0, 1);
        }
        return rel.isEmpty() ? m_rootDir : QDir(m_rootDir).filePath(rel);
    }

    static void appendAttrs(QByteArray &out, const QFileInfo &fi, bool followSymlink = true)
    {
        // flags: SIZE | PERMISSIONS | ACMODTIME
        putU32(out, 0x00000001 | 0x00000004 | 0x00000008);
        putU64(out, static_cast<quint64>(qMax<qint64>(0, fi.size())));
        quint32 mode = 0100644;
        if (!followSymlink && fi.isSymLink()) {
            mode = 0120777;
        } else if (fi.isDir()) {
            mode = 0040755;
        }
        putU32(out, mode);
        const quint32 mtime = static_cast<quint32>(
            qMax<qint64>(0, fi.lastModified().toUTC().toSecsSinceEpoch()));
        putU32(out, mtime);
        putU32(out, mtime);
    }

    void processPackets()
    {
        while (m_inBuffer.size() >= 4) {
            const quint32 len = qFromBigEndian<quint32>(m_inBuffer.constData());
            if (m_inBuffer.size() < static_cast<qsizetype>(4 + len)) {
                break;
            }
            const quint8 type = static_cast<quint8>(m_inBuffer.at(4));
            const QByteArray payload = m_inBuffer.mid(5, static_cast<qsizetype>(len - 1));
            m_inBuffer.remove(0, static_cast<qsizetype>(4 + len));
            handlePacket(type, payload);
        }
    }

    void handlePacket(quint8 type, const QByteArray &payload)
    {
        qsizetype pos = 0;
        if (type == 1) {  // SSH_FXP_INIT
            QByteArray resp;
            putU32(resp, 3);
            emitPacket(2, resp);
            return;
        }

        quint32 id = 0;
        if (!getU32(payload, pos, id)) {
            return;
        }

        if (m_failNextOp) {
            m_failNextOp = false;
            emitStatus(id, 3, QStringLiteral("Simulated permission denied"));
            return;
        }

        switch (type) {
        case 16: {  // SSH_FXP_REALPATH
            QString reqPath;
            getString(payload, pos, reqPath);
            QString resolved = reqPath;
            if (resolved.isEmpty() || resolved == QStringLiteral(".")) {
                resolved = m_virtualHome;
            }
            QByteArray resp;
            putU32(resp, id);
            putU32(resp, 1);
            putString(resp, resolved);
            putString(resp, resolved);
            putU32(resp, 0);
            emitPacket(104, resp);
            break;
        }
        case 7:   // SSH_FXP_LSTAT
        case 17:  // SSH_FXP_STAT
        {
            QString reqPath;
            getString(payload, pos, reqPath);
            const QFileInfo fi(mapToLocal(reqPath));
            if (!fi.exists()) {
                emitStatus(id, 2, QStringLiteral("No such file"));
                break;
            }
            QByteArray resp;
            putU32(resp, id);
            appendAttrs(resp, fi, type == 17);
            emitPacket(105, resp);
            break;
        }
        case 11: {  // SSH_FXP_OPENDIR
            ++m_openDirCount;
            QString reqPath;
            getString(payload, pos, reqPath);
            const QString localPath = mapToLocal(reqPath);
            const QFileInfo fi(localPath);
            if (!fi.exists() || !fi.isDir()) {
                emitStatus(id, 2, QStringLiteral("No such directory"));
                break;
            }
            const QByteArray handle = QByteArray("dir-") + QByteArray::number(++m_handleSeq);
            const QFileInfoList list = QDir(localPath).entryInfoList(
                QDir::AllEntries | QDir::Hidden | QDir::System, QDir::Name);
            m_dirHandles.insert(handle, {list, 0});
            QByteArray resp;
            putU32(resp, id);
            putBytes(resp, handle);
            emitPacket(102, resp);
            break;
        }
        case 12: {  // SSH_FXP_READDIR
            if (m_packetObserver) m_packetObserver(12);
            QByteArray handle;
            getBytes(payload, pos, handle);
            auto it = m_dirHandles.find(handle);
            if (it == m_dirHandles.end()) {
                emitStatus(id, 4, QStringLiteral("Invalid handle"));
                break;
            }
            if (it->offset >= it->entries.size()) {
                emitStatus(id, 1, QStringLiteral("EOF"));
                break;
            }
            const int end = qMin(it->offset + 4, it->entries.size());
            QByteArray resp;
            putU32(resp, id);
            putU32(resp, static_cast<quint32>(end - it->offset));
            for (int i = it->offset; i < end; ++i) {
                const QFileInfo &fi = it->entries.at(i);
                putString(resp, fi.fileName());
                putString(resp, fi.fileName());
                appendAttrs(resp, fi, false);
            }
            it->offset = end;
            emitPacket(104, resp);
            break;
        }
        case 3: {  // SSH_FXP_OPEN
            if (m_packetObserver) m_packetObserver(3);
            ++m_readFileCount;
            QString reqPath;
            getString(payload, pos, reqPath);
            const QString localPath = mapToLocal(reqPath);
            QFile file(localPath);
            if (!file.exists() || !file.open(QIODevice::ReadOnly)) {
                emitStatus(id, 2, QStringLiteral("Cannot open file"));
                break;
            }
            const QByteArray handle = QByteArray("file-") + QByteArray::number(++m_handleSeq);
            m_fileHandles.insert(handle, {file.readAll(), QFileInfo(localPath)});
            QByteArray resp;
            putU32(resp, id);
            putBytes(resp, handle);
            emitPacket(102, resp);
            break;
        }
        case 8: {  // SSH_FXP_FSTAT
            QByteArray handle;
            getBytes(payload, pos, handle);
            auto it = m_fileHandles.constFind(handle);
            if (it == m_fileHandles.constEnd()) {
                emitStatus(id, 4, QStringLiteral("Invalid file handle"));
                break;
            }
            QByteArray resp;
            putU32(resp, id);
            appendAttrs(resp, it->info, true);
            emitPacket(105, resp);
            break;
        }
        case 5: {  // SSH_FXP_READ
            QByteArray handle;
            quint64 offset = 0;
            quint32 reqLen = 0;
            getBytes(payload, pos, handle);
            getU64(payload, pos, offset);
            getU32(payload, pos, reqLen);
            auto it = m_fileHandles.constFind(handle);
            if (it == m_fileHandles.constEnd()) {
                emitStatus(id, 4, QStringLiteral("Invalid file handle"));
                break;
            }
            if (offset >= static_cast<quint64>(it->data.size())) {
                emitStatus(id, 1, QStringLiteral("EOF"));
                break;
            }
            quint32 actualLen = static_cast<quint32>(
                qMin<quint64>(reqLen, static_cast<quint64>(it->data.size()) - offset));
            if (m_maxReadChunk > 0) {
                actualLen = qMin(actualLen, m_maxReadChunk);
            }
            QByteArray resp;
            putU32(resp, id);
            putBytes(resp, it->data.mid(static_cast<qsizetype>(offset),
                                        static_cast<qsizetype>(actualLen)));
            emitPacket(103, resp);
            break;
        }
        case 4: {  // SSH_FXP_CLOSE
            QByteArray handle;
            getBytes(payload, pos, handle);
            m_dirHandles.remove(handle);
            m_fileHandles.remove(handle);
            emitStatus(id, 0);
            break;
        }
        default:
            emitStatus(id, 8, QStringLiteral("Unsupported"));
            break;
        }
    }

    struct DirState
    {
        QFileInfoList entries;
        int offset = 0;
    };

    struct FileState
    {
        QByteArray data;
        QFileInfo info;
    };

    QString m_rootDir;
    QString m_virtualHome;
    QByteArray m_inBuffer;
    QByteArray m_outBuffer;
    std::function<void(quint8)> m_packetObserver;
    quint32 m_maxReadChunk = 0;
    bool m_failNextOp = false;
    bool m_forceBroken = false;
    int m_handleSeq = 0;
    int m_openDirCount = 0;
    int m_readFileCount = 0;
    QHash<QByteArray, DirState> m_dirHandles;
    QHash<QByteArray, FileState> m_fileHandles;
};

#endif // MOCKSFTPDEVICE_H
