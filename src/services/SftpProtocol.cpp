#include "SftpProtocol.h"

#include <QDeadlineTimer>
#include <QHash>
#include <QElapsedTimer>
#include <QObject>
#include <QProcess>
#include <QScopeGuard>
#include <QtEndian>

#include <algorithm>
#include <limits>
#include <queue>

namespace
{
// SFTP v3 packet types (draft-ietf-secsh-filexfer-02)
constexpr quint8 kSshFxpInit = 1;
constexpr quint8 kSshFxpVersion = 2;
constexpr quint8 kSshFxpOpen = 3;
constexpr quint8 kSshFxpClose = 4;
constexpr quint8 kSshFxpRead = 5;
constexpr quint8 kSshFxpLstat = 7;
constexpr quint8 kSshFxpFstat = 8;
constexpr quint8 kSshFxpOpendir = 11;
constexpr quint8 kSshFxpReaddir = 12;
constexpr quint8 kSshFxpRealpath = 16;
constexpr quint8 kSshFxpStat = 17;
constexpr quint8 kSshFxpStatus = 101;
constexpr quint8 kSshFxpHandle = 102;
constexpr quint8 kSshFxpData = 103;
constexpr quint8 kSshFxpName = 104;
constexpr quint8 kSshFxpAttrs = 105;

// SFTP status codes
constexpr quint32 kSshFxOk = 0;
constexpr quint32 kSshFxEof = 1;
constexpr quint32 kSshFxNoSuchFile = 2;
constexpr quint32 kSshFxPermissionDenied = 3;
constexpr quint32 kSshFxFailure = 4;
constexpr quint32 kSshFxBadMessage = 5;
constexpr quint32 kSshFxNoConnection = 6;
constexpr quint32 kSshFxConnectionLost = 7;
constexpr quint32 kSshFxOpUnsupported = 8;

// Open flags
constexpr quint32 kSshFxfRead = 0x00000001;

// File attribute bitmask
constexpr quint32 kAttrSize = 0x00000001;
constexpr quint32 kAttrUidGid = 0x00000002;
constexpr quint32 kAttrPermissions = 0x00000004;
constexpr quint32 kAttrAcModTime = 0x00000008;
constexpr quint32 kAttrExtended = 0x80000000;

// POSIX st_mode file-type bits
constexpr quint32 kPosixIfmt = 0170000;
constexpr quint32 kPosixIfdir = 0040000;
constexpr quint32 kPosixIfreg = 0100000;
constexpr quint32 kPosixIflnk = 0120000;

constexpr quint32 kMaxPacketLength = 16U * 1024U * 1024U;
constexpr quint32 kReadChunkSize = 32768U;
constexpr int kMaxPipelineDepth = 64;
constexpr int kWaitSliceMs = 200;

void appendUint32(QByteArray &out, quint32 value)
{
    char buf[4];
    qToBigEndian(value, buf);
    out.append(buf, 4);
}

void appendUint64(QByteArray &out, quint64 value)
{
    char buf[8];
    qToBigEndian(value, buf);
    out.append(buf, 8);
}

void appendBytes(QByteArray &out, const QByteArray &data)
{
    appendUint32(out, static_cast<quint32>(data.size()));
    out.append(data);
}

void appendString(QByteArray &out, const QString &str)
{
    appendBytes(out, str.toUtf8());
}

class PacketReader
{
public:
    explicit PacketReader(const QByteArray &data)
        : m_data(data)
    {
    }

    bool readUint32(quint32 *out)
    {
        if (m_pos + 4 > m_data.size()) {
            return false;
        }
        *out = qFromBigEndian<quint32>(m_data.constData() + m_pos);
        m_pos += 4;
        return true;
    }

    bool readUint64(quint64 *out)
    {
        if (m_pos + 8 > m_data.size()) {
            return false;
        }
        *out = qFromBigEndian<quint64>(m_data.constData() + m_pos);
        m_pos += 8;
        return true;
    }

    bool readBytes(QByteArray *out)
    {
        quint32 len = 0;
        if (!readUint32(&len)) {
            return false;
        }
        if (static_cast<qsizetype>(len) > m_data.size() - m_pos) {
            return false;
        }
        *out = m_data.mid(m_pos, static_cast<qsizetype>(len));
        m_pos += static_cast<qsizetype>(len);
        return true;
    }

    bool readString(QString *out)
    {
        QByteArray bytes;
        if (!readBytes(&bytes)) {
            return false;
        }
        *out = QString::fromUtf8(bytes);
        return true;
    }

    bool readAttrs(SftpClient::Attributes *attrs)
    {
        quint32 flags = 0;
        if (!readUint32(&flags)) {
            return false;
        }
        *attrs = SftpClient::Attributes{};
        if (flags & kAttrSize) {
            if (!readUint64(&attrs->size)) {
                return false;
            }
            attrs->hasSize = true;
        }
        if (flags & kAttrUidGid) {
            quint32 uid = 0;
            quint32 gid = 0;
            if (!readUint32(&uid) || !readUint32(&gid)) {
                return false;
            }
        }
        if (flags & kAttrPermissions) {
            if (!readUint32(&attrs->permissions)) {
                return false;
            }
            attrs->hasPermissions = true;
        }
        if (flags & kAttrAcModTime) {
            quint32 atime = 0;
            quint32 mtime = 0;
            if (!readUint32(&atime) || !readUint32(&mtime)) {
                return false;
            }
            attrs->modifiedUtc = QDateTime::fromSecsSinceEpoch(
                static_cast<qint64>(mtime), Qt::UTC);
            attrs->hasModTime = true;
        }
        if (flags & kAttrExtended) {
            quint32 extCount = 0;
            if (!readUint32(&extCount)) {
                return false;
            }
            if (extCount > 1024) {
                return false;
            }
            for (quint32 i = 0; i < extCount; ++i) {
                QByteArray extType;
                QByteArray extData;
                if (!readBytes(&extType) || !readBytes(&extData)) {
                    return false;
                }
            }
        }
        return true;
    }

    bool readStatus(quint32 *codeOut, QString *messageOut)
    {
        if (!readUint32(codeOut)) {
            return false;
        }
        QString msg;
        if (m_pos < m_data.size()) {
            readString(&msg);
        }
        if (messageOut) {
            *messageOut = msg;
        }
        return true;
    }

private:
    const QByteArray &m_data;
    qsizetype m_pos = 0;
};

QString joinPosix(const QString &base, const QString &name)
{
    if (base.isEmpty() || base == QStringLiteral("/")) {
        return QLatin1Char('/') + name;
    }
    if (base.endsWith(QLatin1Char('/'))) {
        return base + name;
    }
    return base + QLatin1Char('/') + name;
}
} // namespace

bool SftpClient::Attributes::isDir() const
{
    return hasPermissions && ((permissions & kPosixIfmt) == kPosixIfdir);
}

bool SftpClient::Attributes::isFile() const
{
    return hasPermissions && ((permissions & kPosixIfmt) == kPosixIfreg);
}

bool SftpClient::Attributes::isSymlink() const
{
    return hasPermissions && ((permissions & kPosixIfmt) == kPosixIflnk);
}

SftpClient::SftpClient(QIODevice *device, int timeoutMs)
    : m_device(device)
    , m_timeoutMs(qMax(1000, timeoutMs))
{
}

bool SftpClient::isCancelled(const std::shared_ptr<std::atomic_bool> &cancelToken) const
{
    return (m_abortFlag && m_abortFlag->load(std::memory_order_acquire)) ||
           (cancelToken && cancelToken->load(std::memory_order_relaxed));
}

QString SftpClient::statusCodeMessage(quint32 statusCode, const QString &serverMessage)
{
    QString base;
    switch (statusCode) {
    case kSshFxOk:
        return QString();
    case kSshFxEof:
        base = QObject::tr("已到达文件末尾");
        break;
    case kSshFxNoSuchFile:
        base = QObject::tr("远程路径不存在");
        break;
    case kSshFxPermissionDenied:
        base = QObject::tr("权限不足");
        break;
    case kSshFxNoConnection:
        base = QObject::tr("SSH 连接未建立");
        break;
    case kSshFxConnectionLost:
        base = QObject::tr("SSH 连接已断开");
        break;
    case kSshFxOpUnsupported:
        base = QObject::tr("服务器不支持该 SFTP 操作");
        break;
    case kSshFxBadMessage:
        base = QObject::tr("SFTP 协议消息格式错误");
        break;
    case kSshFxFailure:
    default:
        base = QObject::tr("SFTP 操作失败");
        break;
    }

    const QString trimmed = serverMessage.trimmed();
    if (!trimmed.isEmpty()) {
        return QStringLiteral("%1（%2）").arg(base, trimmed);
    }
    return base;
}

quint32 SftpClient::nextRequestId()
{
    return m_nextId++;
}

bool SftpClient::sendPacket(quint8 type,
                            const QByteArray &payload,
                            QString *error,
                            const std::shared_ptr<std::atomic_bool> &cancelToken)
{
    if (!m_device || !m_device->isOpen()) {
        m_transportBroken = true;
        if (error) {
            *error = QObject::tr("SFTP 传输通道未打开");
        }
        return false;
    }
    if (isCancelled(cancelToken)) {
        if (error) {
            *error = QObject::tr("操作已取消");
        }
        return false;
    }

    const quint32 totalPayloadLen = static_cast<quint32>(1 + payload.size());
    QByteArray frame;
    frame.reserve(static_cast<qsizetype>(4 + totalPayloadLen));
    appendUint32(frame, totalPayloadLen);
    frame.append(static_cast<char>(type));
    frame.append(payload);

    qint64 writtenTotal = 0;
    QDeadlineTimer deadline(m_timeoutMs);
    while (writtenTotal < frame.size()) {
        if (isCancelled(cancelToken)) {
            if (error) {
                *error = QObject::tr("操作已取消");
            }
            return false;
        }
        const qint64 written = m_device->write(frame.constData() + writtenTotal,
                                               frame.size() - writtenTotal);
        if (written < 0) {
            m_transportBroken = true;
            if (error) {
                *error = QObject::tr("写入 SFTP 数据失败：%1").arg(m_device->errorString());
            }
            return false;
        }
        writtenTotal += written;

        while (m_device->bytesToWrite() > 0) {
            if (isCancelled(cancelToken)) {
                m_transportBroken = true;
                if (error) {
                    *error = QObject::tr("操作已取消");
                }
                return false;
            }
            if (deadline.hasExpired()) {
                m_transportBroken = true;
                if (error) {
                    *error = QObject::tr("写入 SFTP 数据超时");
                }
                return false;
            }
            const int slice = static_cast<int>(
                qMin<qint64>(kWaitSliceMs, qMax<qint64>(1, deadline.remainingTime())));
            if (!m_device->waitForBytesWritten(slice)) {
                if (auto *proc = qobject_cast<QProcess *>(m_device);
                    proc && proc->state() == QProcess::NotRunning) {
                    m_transportBroken = true;
                    if (error) {
                        *error = QObject::tr("SSH 连接已关闭");
                    }
                    return false;
                }
            }
        }
    }
    return true;
}

bool SftpClient::readExact(char *buffer,
                           qint64 length,
                           QString *error,
                           const std::shared_ptr<std::atomic_bool> &cancelToken)
{
    if (!m_device || !m_device->isOpen()) {
        m_transportBroken = true;
        if (error) {
            *error = QObject::tr("SFTP 传输通道未打开");
        }
        return false;
    }

    qint64 received = 0;
    QDeadlineTimer deadline(m_timeoutMs);
    while (received < length) {
        if (isCancelled(cancelToken)) {
            // An interrupted reply leaves the packet stream out of sync.
            m_transportBroken = true;
            if (error) {
                *error = QObject::tr("操作已取消");
            }
            return false;
        }
        const qint64 n = m_device->read(buffer + received, length - received);
        if (n > 0) {
            received += n;
            continue;
        }
        if (n < 0) {
            m_transportBroken = true;
            if (error) {
                *error = QObject::tr("读取 SFTP 数据失败：%1").arg(m_device->errorString());
            }
            return false;
        }

        if (m_device->atEnd()) {
            if (auto *proc = qobject_cast<QProcess *>(m_device)) {
                if (proc->state() == QProcess::NotRunning) {
                    m_transportBroken = true;
                    if (error) {
                        *error = QObject::tr("SSH 连接意外关闭");
                    }
                    return false;
                }
            } else if (!m_device->isSequential()) {
                m_transportBroken = true;
                if (error) {
                    *error = QObject::tr("SFTP 数据流意外结束");
                }
                return false;
            }
        }

        if (deadline.hasExpired()) {
            m_transportBroken = true;
            if (error) {
                *error = QObject::tr("等待 SFTP 服务器响应超时");
            }
            return false;
        }

        const int slice = static_cast<int>(
            qMin<qint64>(kWaitSliceMs, qMax<qint64>(1, deadline.remainingTime())));
        if (!m_device->waitForReadyRead(slice)) {
            if (auto *proc = qobject_cast<QProcess *>(m_device);
                proc && proc->state() == QProcess::NotRunning && proc->bytesAvailable() == 0) {
                m_transportBroken = true;
                if (error) {
                    *error = QObject::tr("SSH 连接已断开");
                }
                return false;
            }
        }
    }
    return true;
}

bool SftpClient::readPacket(quint8 *typeOut,
                            QByteArray *payloadOut,
                            QString *error,
                            const std::shared_ptr<std::atomic_bool> &cancelToken)
{
    char header[4];
    if (!readExact(header, 4, error, cancelToken)) {
        return false;
    }

    const quint32 len = qFromBigEndian<quint32>(header);
    if (len < 1 || len > kMaxPacketLength) {
        m_transportBroken = true;
        if (error) {
            *error = QObject::tr("收到无效的 SFTP 数据包长度（%1 字节）").arg(len);
        }
        return false;
    }

    char typeByte = 0;
    if (!readExact(&typeByte, 1, error, cancelToken)) {
        return false;
    }

    QByteArray payload;
    const qint64 bodyLen = static_cast<qint64>(len - 1);
    if (bodyLen > 0) {
        payload.resize(static_cast<qsizetype>(bodyLen));
        if (!readExact(payload.data(), bodyLen, error, cancelToken)) {
            return false;
        }
    }

    *typeOut = static_cast<quint8>(typeByte);
    *payloadOut = std::move(payload);
    return true;
}

bool SftpClient::init(QString *error,
                      const std::shared_ptr<std::atomic_bool> &cancelToken)
{
    QByteArray payload;
    appendUint32(payload, 3);  // SFTP protocol version 3
    if (!sendPacket(kSshFxpInit, payload, error, cancelToken)) {
        return false;
    }

    quint8 respType = 0;
    QByteArray respPayload;
    if (!readPacket(&respType, &respPayload, error, cancelToken)) {
        return false;
    }

    if (respType != kSshFxpVersion) {
        m_transportBroken = true;
        if (error) {
            *error = QObject::tr("SFTP 握手失败：服务器返回了意外的响应类型 %1").arg(respType);
        }
        return false;
    }

    PacketReader reader(respPayload);
    if (!reader.readUint32(&m_serverVersion)) {
        m_transportBroken = true;
        if (error) {
            *error = QObject::tr("SFTP 握手失败：响应数据损坏");
        }
        return false;
    }

    m_initialized = true;
    return true;
}

QString SftpClient::realPath(const QString &remotePath,
                             QString *error,
                             const std::shared_ptr<std::atomic_bool> &cancelToken)
{
    if (!m_initialized) {
        if (error) {
            *error = QObject::tr("SFTP 会话尚未初始化");
        }
        return QString();
    }

    const quint32 reqId = nextRequestId();
    QByteArray payload;
    appendUint32(payload, reqId);
    appendString(payload, remotePath.isEmpty() ? QStringLiteral(".") : remotePath);
    if (!sendPacket(kSshFxpRealpath, payload, error, cancelToken)) {
        return QString();
    }

    quint8 respType = 0;
    QByteArray respPayload;
    if (!readPacket(&respType, &respPayload, error, cancelToken)) {
        return QString();
    }

    PacketReader reader(respPayload);
    quint32 respId = 0;
    if (!reader.readUint32(&respId) || respId != reqId) {
        m_transportBroken = true;
        if (error) {
            *error = QObject::tr("SFTP 响应序号不匹配");
        }
        return QString();
    }

    if (respType == kSshFxpStatus) {
        quint32 code = 0;
        QString msg;
        reader.readStatus(&code, &msg);
        if (error) {
            *error = statusCodeMessage(code, msg);
        }
        return QString();
    }

    if (respType != kSshFxpName) {
        m_transportBroken = true;
        if (error) {
            *error = QObject::tr("SFTP realpath 返回意外响应类型 %1").arg(respType);
        }
        return QString();
    }

    quint32 count = 0;
    QString resolved;
    if (!reader.readUint32(&count) || count < 1 || !reader.readString(&resolved)) {
        m_transportBroken = true;
        if (error) {
            *error = QObject::tr("无法解析 SFTP realpath 响应");
        }
        return QString();
    }

    return SshPath::normalizeRemotePath(resolved);
}

bool SftpClient::statInternal(quint8 packetType,
                              const QString &remotePath,
                              Attributes *attrsOut,
                              QString *error,
                              const std::shared_ptr<std::atomic_bool> &cancelToken)
{
    if (!m_initialized) {
        if (error) {
            *error = QObject::tr("SFTP 会话尚未初始化");
        }
        return false;
    }

    const quint32 reqId = nextRequestId();
    QByteArray payload;
    appendUint32(payload, reqId);
    appendString(payload, remotePath);
    if (!sendPacket(packetType, payload, error, cancelToken)) {
        return false;
    }

    quint8 respType = 0;
    QByteArray respPayload;
    if (!readPacket(&respType, &respPayload, error, cancelToken)) {
        return false;
    }

    PacketReader reader(respPayload);
    quint32 respId = 0;
    if (!reader.readUint32(&respId) || respId != reqId) {
        m_transportBroken = true;
        if (error) {
            *error = QObject::tr("SFTP 响应序号不匹配");
        }
        return false;
    }

    if (respType == kSshFxpStatus) {
        quint32 code = 0;
        QString msg;
        reader.readStatus(&code, &msg);
        if (error) {
            *error = statusCodeMessage(code, msg);
        }
        return false;
    }

    if (respType != kSshFxpAttrs) {
        m_transportBroken = true;
        if (error) {
            *error = QObject::tr("SFTP stat 返回意外响应类型 %1").arg(respType);
        }
        return false;
    }

    Attributes attrs;
    if (!reader.readAttrs(&attrs)) {
        m_transportBroken = true;
        if (error) {
            *error = QObject::tr("无法解析 SFTP 文件属性");
        }
        return false;
    }
    if (attrsOut) {
        *attrsOut = attrs;
    }
    return true;
}

bool SftpClient::stat(const QString &remotePath,
                      Attributes *attrsOut,
                      QString *error,
                      const std::shared_ptr<std::atomic_bool> &cancelToken)
{
    return statInternal(kSshFxpStat, remotePath, attrsOut, error, cancelToken);
}

bool SftpClient::lstat(const QString &remotePath,
                       Attributes *attrsOut,
                       QString *error,
                       const std::shared_ptr<std::atomic_bool> &cancelToken)
{
    return statInternal(kSshFxpLstat, remotePath, attrsOut, error, cancelToken);
}

bool SftpClient::fstatHandle(const QByteArray &handle,
                             Attributes *attrsOut,
                             QString *error,
                             const std::shared_ptr<std::atomic_bool> &cancelToken)
{
    const quint32 reqId = nextRequestId();
    QByteArray payload;
    appendUint32(payload, reqId);
    appendBytes(payload, handle);
    if (!sendPacket(kSshFxpFstat, payload, error, cancelToken)) {
        return false;
    }

    quint8 respType = 0;
    QByteArray respPayload;
    if (!readPacket(&respType, &respPayload, error, cancelToken)) {
        return false;
    }

    PacketReader reader(respPayload);
    quint32 respId = 0;
    if (!reader.readUint32(&respId) || respId != reqId) {
        m_transportBroken = true;
        if (error) {
            *error = QObject::tr("SFTP 响应序号不匹配");
        }
        return false;
    }
    if (respType == kSshFxpStatus) {
        return false;
    }
    if (respType != kSshFxpAttrs) {
        m_transportBroken = true;
        return false;
    }

    Attributes attrs;
    if (!reader.readAttrs(&attrs)) {
        m_transportBroken = true;
        return false;
    }
    if (attrsOut) {
        *attrsOut = attrs;
    }
    return true;
}

void SftpClient::closeHandleBestEffort(const QByteArray &handle)
{
    if (handle.isEmpty() || m_transportBroken || !m_device || !m_device->isOpen()) {
        return;
    }

    const quint32 reqId = nextRequestId();
    QByteArray payload;
    appendUint32(payload, reqId);
    appendBytes(payload, handle);
    QString ignoredError;
    if (!sendPacket(kSshFxpClose, payload, &ignoredError, {})) {
        return;
    }
    quint8 respType = 0;
    QByteArray respPayload;
    readPacket(&respType, &respPayload, &ignoredError, {});
}

bool SftpClient::listDirectory(const QString &remotePath,
                               QVector<SftpEntry> *entriesOut,
                               bool resolveSymlinks,
                               QString *error,
                               const std::shared_ptr<std::atomic_bool> &cancelToken,
                               const std::function<void(const SftpEntry &)> &onEntry)
{
    if (!m_initialized) {
        if (error) {
            *error = QObject::tr("SFTP 会话尚未初始化");
        }
        return false;
    }

    const QString normalizedDir = SshPath::normalizeRemotePath(remotePath);
    const quint32 openId = nextRequestId();
    QByteArray openPayload;
    appendUint32(openPayload, openId);
    appendString(openPayload, normalizedDir);
    if (!sendPacket(kSshFxpOpendir, openPayload, error, cancelToken)) {
        return false;
    }

    quint8 respType = 0;
    QByteArray respPayload;
    if (!readPacket(&respType, &respPayload, error, cancelToken)) {
        return false;
    }

    PacketReader openReader(respPayload);
    quint32 respId = 0;
    if (!openReader.readUint32(&respId) || respId != openId) {
        m_transportBroken = true;
        if (error) {
            *error = QObject::tr("SFTP 响应序号不匹配");
        }
        return false;
    }

    if (respType == kSshFxpStatus) {
        quint32 code = 0;
        QString msg;
        openReader.readStatus(&code, &msg);
        if (error) {
            *error = statusCodeMessage(code, msg);
        }
        return false;
    }

    if (respType != kSshFxpHandle) {
        m_transportBroken = true;
        if (error) {
            *error = QObject::tr("打开远程目录失败：响应类型 %1").arg(respType);
        }
        return false;
    }

    QByteArray handle;
    if (!openReader.readBytes(&handle)) {
        m_transportBroken = true;
        if (error) {
            *error = QObject::tr("无法解析远程目录句柄");
        }
        return false;
    }

    auto closeGuard = qScopeGuard([this, &handle]() {
        closeHandleBestEffort(handle);
    });

    QVector<SftpEntry> entries;
    while (true) {
        if (isCancelled(cancelToken)) {
            if (error) {
                *error = QObject::tr("操作已取消");
            }
            return false;
        }

        const quint32 readId = nextRequestId();
        QByteArray readPayload;
        appendUint32(readPayload, readId);
        appendBytes(readPayload, handle);
        if (!sendPacket(kSshFxpReaddir, readPayload, error, cancelToken)) {
            return false;
        }

        if (!readPacket(&respType, &respPayload, error, cancelToken)) {
            return false;
        }

        PacketReader reader(respPayload);
        if (!reader.readUint32(&respId) || respId != readId) {
            m_transportBroken = true;
            if (error) {
                *error = QObject::tr("SFTP readdir 响应序号不匹配");
            }
            return false;
        }

        if (respType == kSshFxpStatus) {
            quint32 code = 0;
            QString msg;
            reader.readStatus(&code, &msg);
            if (code == kSshFxEof) {
                break;
            }
            if (error) {
                *error = statusCodeMessage(code, msg);
            }
            return false;
        }

        if (respType != kSshFxpName) {
            m_transportBroken = true;
            if (error) {
                *error = QObject::tr("读取远程目录失败：意外响应类型 %1").arg(respType);
            }
            return false;
        }

        quint32 count = 0;
        if (!reader.readUint32(&count)) {
            m_transportBroken = true;
            if (error) {
                *error = QObject::tr("无法解析远程目录条目数量");
            }
            return false;
        }

        for (quint32 i = 0; i < count; ++i) {
            QString name;
            QString longName;
            Attributes attrs;
            if (!reader.readString(&name) ||
                !reader.readString(&longName) ||
                !reader.readAttrs(&attrs)) {
                m_transportBroken = true;
                if (error) {
                    *error = QObject::tr("无法解析远程目录条目");
                }
                return false;
            }

            if (name == QStringLiteral(".") || name == QStringLiteral("..")) {
                continue;
            }

            SftpEntry entry;
            entry.name = name;
            entry.fullRemotePath = joinPosix(normalizedDir, name);
            entry.size = attrs.hasSize ? attrs.size : 0;
            entry.modifiedUtc = attrs.hasModTime ? attrs.modifiedUtc : QDateTime();

            if (attrs.hasPermissions) {
                entry.isDir = attrs.isDir();
                entry.isFile = attrs.isFile();
                entry.isSymlink = attrs.isSymlink();
            } else if (!longName.isEmpty()) {
                const QChar modeChar = longName.at(0);
                entry.isDir = (modeChar == QLatin1Char('d'));
                entry.isSymlink = (modeChar == QLatin1Char('l'));
                entry.isFile = (modeChar == QLatin1Char('-'));
            }
            const bool needsStat = resolveSymlinks && entry.isSymlink;
            if (onEntry && !needsStat) {
                onEntry(entry);
            }
            if (entriesOut || needsStat) {
                entries.append(std::move(entry));
            }
        }
    }

    // Close the directory handle before issuing symlink stat calls.
    closeGuard.dismiss();
    closeHandleBestEffort(handle);

    if (resolveSymlinks) {
        for (SftpEntry &entry : entries) {
            if (!entry.isSymlink) {
                continue;
            }
            if (isCancelled(cancelToken)) {
                if (error) {
                    *error = QObject::tr("操作已取消");
                }
                return false;
            }
            Attributes targetAttrs;
            QString statError;
            if (stat(entry.fullRemotePath, &targetAttrs, &statError, cancelToken)) {
                entry.isDir = targetAttrs.isDir();
                entry.isFile = targetAttrs.isFile();
                if (targetAttrs.hasSize) {
                    entry.size = targetAttrs.size;
                }
                if (targetAttrs.hasModTime) {
                    entry.modifiedUtc = targetAttrs.modifiedUtc;
                }
            } else if (m_transportBroken) {
                if (error) {
                    *error = statError;
                }
                return false;
            }
            if (onEntry) {
                onEntry(entry);
            }
        }
    }

    if (entriesOut) {
        *entriesOut = std::move(entries);
    }
    return true;
}

bool SftpClient::readFile(const QString &remotePath,
                          QByteArray *dataOut,
                          quint64 maxBytes,
                          QString *error,
                          const std::shared_ptr<std::atomic_bool> &cancelToken,
                          SftpEntry *metadata)
{
    if (!m_initialized) {
        if (error) {
            *error = QObject::tr("SFTP 会话尚未初始化");
        }
        return false;
    }

    const QString normalizedPath = SshPath::normalizeRemotePath(remotePath);
    const quint32 openId = nextRequestId();
    QByteArray openPayload;
    appendUint32(openPayload, openId);
    appendString(openPayload, normalizedPath);
    appendUint32(openPayload, kSshFxfRead);
    appendUint32(openPayload, 0);  // empty ATTRS
    if (!sendPacket(kSshFxpOpen, openPayload, error, cancelToken)) {
        return false;
    }

    quint8 respType = 0;
    QByteArray respPayload;
    if (!readPacket(&respType, &respPayload, error, cancelToken)) {
        return false;
    }

    PacketReader openReader(respPayload);
    quint32 respId = 0;
    if (!openReader.readUint32(&respId) || respId != openId) {
        m_transportBroken = true;
        if (error) {
            *error = QObject::tr("SFTP 响应序号不匹配");
        }
        return false;
    }

    if (respType == kSshFxpStatus) {
        quint32 code = 0;
        QString msg;
        openReader.readStatus(&code, &msg);
        if (error) {
            *error = statusCodeMessage(code, msg);
        }
        return false;
    }

    if (respType != kSshFxpHandle) {
        m_transportBroken = true;
        if (error) {
            *error = QObject::tr("打开远程文件失败：响应类型 %1").arg(respType);
        }
        return false;
    }

    QByteArray handle;
    if (!openReader.readBytes(&handle)) {
        m_transportBroken = true;
        if (error) {
            *error = QObject::tr("无法解析远程文件句柄");
        }
        return false;
    }

    auto closeGuard = qScopeGuard([this, &handle]() {
        closeHandleBestEffort(handle);
    });

    Attributes attrs;
    QElapsedTimer sample;
    sample.start();
    const bool haveAttrs = fstatHandle(handle, &attrs, nullptr, cancelToken);
    if (m_transportBroken) {
        if (error) {
            *error = QObject::tr("读取远程文件属性失败");
        }
        return false;
    }

    const qint64 rttNs = sample.nsecsElapsed();
    if (metadata) {
        metadata->size = haveAttrs && attrs.hasSize ? attrs.size : 0;
        metadata->modifiedUtc = haveAttrs && attrs.hasModTime ? attrs.modifiedUtc : QDateTime();
    }
    if (haveAttrs && attrs.hasSize) {
        if (attrs.size == 0) {
            if (dataOut) {
                dataOut->clear();
            }
            return true;
        }
        const quint64 targetBytes = qMin(attrs.size, maxBytes);
        if (targetBytes > static_cast<quint64>(std::numeric_limits<qsizetype>::max())) {
            if (error) {
                *error = QObject::tr("远程文件过大，超出内存限制");
            }
            return false;
        }

        QByteArray result(static_cast<qsizetype>(targetBytes), Qt::Uninitialized);
        struct PendingRead
        {
            quint64 offset = 0;
            quint32 length = 0;
        };
        std::queue<PendingRead> pendingRanges;
        for (quint64 off = 0; off < targetBytes; off += kReadChunkSize) {
            const quint32 chunk = static_cast<quint32>(
                qMin<quint64>(kReadChunkSize, targetBytes - off));
            pendingRanges.push({off, chunk});
        }

        QHash<quint32, PendingRead> inFlight;
        auto pendingReadGuard = qScopeGuard([this, &inFlight] {
            if (!inFlight.isEmpty()) {
                m_transportBroken = true;
            }
        });
        bool sawEof = false;
        quint64 minEofOffset = targetBytes;

        // Start conservatively. Measure sustained bytes per FSTAT round trip
        // and allow two windows of traffic to cover request/response jitter.
        int depth = 8;
        qint64 sampleBytes = 0;
        sample.restart();
        auto dispatchMore = [&]() -> bool {
            while (!pendingRanges.empty() &&
                   inFlight.size() < depth &&
                   !sawEof) {
                PendingRead pr = pendingRanges.front();
                pendingRanges.pop();
                if (pr.offset >= minEofOffset) {
                    continue;
                }
                const quint32 id = nextRequestId();
                QByteArray payload;
                appendUint32(payload, id);
                appendBytes(payload, handle);
                appendUint64(payload, pr.offset);
                appendUint32(payload, pr.length);
                if (!sendPacket(kSshFxpRead, payload, error, cancelToken)) {
                    return false;
                }
                inFlight.insert(id, pr);
            }
            return true;
        };

        if (!dispatchMore()) {
            return false;
        }

        while (!inFlight.isEmpty()) {
            if (!readPacket(&respType, &respPayload, error, cancelToken)) {
                return false;
            }
            PacketReader reader(respPayload);
            if (!reader.readUint32(&respId)) {
                m_transportBroken = true;
                if (error) {
                    *error = QObject::tr("读取远程文件响应损坏");
                }
                return false;
            }
            const auto it = inFlight.find(respId);
            if (it == inFlight.end()) {
                m_transportBroken = true;
                if (error) {
                    *error = QObject::tr("SFTP 响应序号不匹配");
                }
                return false;
            }
            const PendingRead pr = it.value();
            inFlight.erase(it);

            if (respType == kSshFxpStatus) {
                quint32 code = 0;
                QString msg;
                reader.readStatus(&code, &msg);
                if (code == kSshFxEof) {
                    sawEof = true;
                    minEofOffset = qMin(minEofOffset, pr.offset);
                    continue;
                }
                if (error) {
                    *error = statusCodeMessage(code, msg);
                }
                return false;
            }

            if (respType != kSshFxpData) {
                m_transportBroken = true;
                if (error) {
                    *error = QObject::tr("读取远程文件返回意外响应类型 %1").arg(respType);
                }
                return false;
            }

            QByteArray chunk;
            if (!reader.readBytes(&chunk)) {
                m_transportBroken = true;
                if (error) {
                    *error = QObject::tr("无法解析远程文件数据块");
                }
                return false;
            }

            const quint64 available = static_cast<quint64>(chunk.size());
            if (available == 0) {
                sawEof = true;
                minEofOffset = qMin(minEofOffset, pr.offset);
                continue;
            }
            const quint64 copyLen = qMin(available, targetBytes - pr.offset);
            std::copy_n(chunk.constData(),
                        static_cast<qsizetype>(copyLen),
                        result.data() + static_cast<qsizetype>(pr.offset));

            sampleBytes += qint64(copyLen);
            if (sampleBytes >= qint64(depth) * kReadChunkSize) {
                const qint64 elapsed = qMax<qint64>(1, sample.nsecsElapsed());
                const double chunks = double(sampleBytes) * rttNs / elapsed / kReadChunkSize;
                depth = int(qBound(8.0, 2.0 * chunks + 1, double(qMin(depth * 2, kMaxPipelineDepth))));
                sampleBytes = 0;
                sample.restart();
            }

            // Handle short reads (e.g., SFTP servers capping single read size).
            if (available < pr.length && pr.offset + available < minEofOffset) {
                pendingRanges.push({
                    pr.offset + available,
                    static_cast<quint32>(pr.length - available)
                });
            }

            if (!dispatchMore()) {
                return false;
            }
        }

        if (minEofOffset < targetBytes) {
            result.truncate(static_cast<qsizetype>(minEofOffset));
        }
        if (dataOut) {
            *dataOut = std::move(result);
        }
        return true;
    }

    // Fallback path when remote server omits size from FSTAT: sequential read until EOF.
    QByteArray result;
    quint64 offset = 0;
    while (offset < maxBytes) {
        if (isCancelled(cancelToken)) {
            if (error) {
                *error = QObject::tr("操作已取消");
            }
            return false;
        }
        const quint32 chunkLen = static_cast<quint32>(
            qMin<quint64>(kReadChunkSize, maxBytes - offset));
        const quint32 id = nextRequestId();
        QByteArray payload;
        appendUint32(payload, id);
        appendBytes(payload, handle);
        appendUint64(payload, offset);
        appendUint32(payload, chunkLen);
        if (!sendPacket(kSshFxpRead, payload, error, cancelToken)) {
            return false;
        }

        if (!readPacket(&respType, &respPayload, error, cancelToken)) {
            return false;
        }

        PacketReader reader(respPayload);
        if (!reader.readUint32(&respId) || respId != id) {
            m_transportBroken = true;
            if (error) {
                *error = QObject::tr("SFTP 响应序号不匹配");
            }
            return false;
        }

        if (respType == kSshFxpStatus) {
            quint32 code = 0;
            QString msg;
            reader.readStatus(&code, &msg);
            if (code == kSshFxEof) {
                break;
            }
            if (error) {
                *error = statusCodeMessage(code, msg);
            }
            return false;
        }

        if (respType != kSshFxpData) {
            m_transportBroken = true;
            if (error) {
                *error = QObject::tr("读取远程文件返回意外响应类型 %1").arg(respType);
            }
            return false;
        }

        QByteArray chunk;
        if (!reader.readBytes(&chunk)) {
            m_transportBroken = true;
            if (error) {
                *error = QObject::tr("无法解析远程文件数据块");
            }
            return false;
        }
        if (chunk.isEmpty()) {
            break;
        }
        result.append(chunk);
        offset += static_cast<quint64>(chunk.size());
    }

    if (dataOut) {
        *dataOut = std::move(result);
    }
    return true;
}
