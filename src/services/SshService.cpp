#include "SshService.h"

#include "services/SettingsManager.h"
#include "services/SftpProtocol.h"
#include "services/SshAskPass.h"
#include "utils/SshConfigParser.h"

#include <QDir>
#include <QJsonDocument>
#include <QSettings>
#include <QElapsedTimer>
#include <QLoggingCategory>
#include <QFileInfo>
#include <QMutexLocker>
#include <QProcess>
#include <QQueue>
#include <QSet>
#include <QStandardPaths>
#include <QThread>
#include <QUuid>
#include <QWaitCondition>

#include <algorithm>
#include <utility>

#ifdef Q_OS_UNIX
#include <unistd.h>
#endif

Q_LOGGING_CATEGORY(sshPerformance, "imagecompare.ssh.performance", QtWarningMsg)

namespace
{
constexpr int kMaxChannelsPerServer = 3;
constexpr unsigned long kChannelIdleTimeoutMs = 120000;

QString lowerSuffix(const QString &fileName)
{
    const int dot = fileName.lastIndexOf(QLatin1Char('.'));
    return dot >= 0 ? fileName.mid(dot + 1).toLower() : QString();
}

QString resolveRemotePathWithHome(SftpClient &client,
                                  const QString &rawPath,
                                  QString &cachedHomeDir,
                                  QString *error,
                                  const std::shared_ptr<std::atomic_bool> &cancelToken)
{
    const QString normalized = SshPath::normalizeRemotePath(rawPath);
    if (normalized == QStringLiteral("~") || normalized.startsWith(QStringLiteral("~/"))) {
        if (cachedHomeDir.isEmpty()) {
            const QString home = client.realPath(QStringLiteral("."), error, cancelToken);
            if (home.isEmpty()) {
                return QString();
            }
            cachedHomeDir = home;
        }
        if (normalized == QStringLiteral("~")) {
            return cachedHomeDir;
        }
        const QString suffix = normalized.mid(2);  // after "~/"
        if (cachedHomeDir == QStringLiteral("/")) {
            return QLatin1Char('/') + suffix;
        }
        return cachedHomeDir + QLatin1Char('/') + suffix;
    }
    return normalized;
}

class SshProcessTransport
{
public:
    ~SshProcessTransport() { close(); }

    bool open(const QString &sshExecutable,
              const SshServerConfig &config,
              const QString &secret,
              const SshBackend::TransportFactory &customFactory,
              int timeoutMs,
              QString *error,
              const std::shared_ptr<std::atomic_bool> &cancelToken,
              const std::shared_ptr<std::atomic_bool> &abortFlag = {},
              bool *authFailedOut = nullptr)
    {
        close();
        if (authFailedOut) {
            *authFailedOut = false;
        }

        if (customFactory) {
            SshBackend::CustomTransport custom = customFactory(config, secret, error);
            if (!custom.device) {
                if (error && error->isEmpty()) {
                    *error = QObject::tr("无法建立 SFTP 传输连接");
                }
                return false;
            }
            m_customDevice = std::move(custom.device);
            m_customErrorReader = std::move(custom.readErrorOutput);
            m_customClose = std::move(custom.close);
            m_client = std::make_unique<SftpClient>(m_customDevice.get(), timeoutMs);
            m_client->setAbortFlag(abortFlag);
            if (!m_client->init(error, cancelToken)) {
                const QString stderrText = m_customErrorReader ? m_customErrorReader() : QString();
                if (authFailedOut &&
                    stderrText.toLower().contains(QStringLiteral("permission denied"))) {
                    *authFailedOut = true;
                }
                if (error) {
                    *error = SshBackend::formatSshError(*error, stderrText, false);
                }
                close();
                return false;
            }
            return true;
        }

        if (sshExecutable.isEmpty()) {
            if (error) {
                *error = QObject::tr("未找到系统 ssh 客户端，请先安装 OpenSSH Client");
            }
            return false;
        }

        const bool useAskPass = (config.authType == SshServerConfig::AuthType::Password) ||
                                (config.authType == SshServerConfig::AuthType::KeyFile &&
                                 !secret.isEmpty());
        std::unique_ptr<SshAskPassServer> askPass;
        QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
        if (useAskPass) {
            askPass = std::make_unique<SshAskPassServer>(secret);
            if (!askPass->start()) {
                if (error) {
                    *error = QObject::tr("无法启动本地 SSH 认证服务");
                }
                return false;
            }
            askPass->applyToEnvironment(env);
        }

        auto process = std::make_unique<QProcess>();
        process->setProcessEnvironment(env);
        process->setProcessChannelMode(QProcess::SeparateChannels);
#ifdef Q_OS_UNIX
        if (useAskPass) {
            process->setChildProcessModifier([]() {
                ::setsid();
            });
        }
#endif

        const QStringList args = SshBackend::buildSshArguments(config, !secret.isEmpty());
        process->start(sshExecutable, args, QIODevice::ReadWrite);
        if (!process->waitForStarted(qMin(timeoutMs, 10000))) {
            if (error) {
                *error = QObject::tr("无法启动 ssh 进程（%1）：%2")
                             .arg(sshExecutable, process->errorString());
            }
            return false;
        }

        auto client = std::make_unique<SftpClient>(process.get(), timeoutMs);
        client->setAbortFlag(abortFlag);
        QString initError;
        const bool ok = client->init(&initError, cancelToken);
        const bool rejected = askPass ? askPass->secondAttemptRejected() : false;
        const bool passwordRequested = askPass ? askPass->passwordWasRequested() : false;
        if (askPass) {
            askPass->stop();
        }

        if (!ok) {
            process->closeWriteChannel();
            process->waitForFinished(1500);
            const QString stderrText = QString::fromLocal8Bit(process->readAllStandardError()).trimmed();
            if (process->state() != QProcess::NotRunning) {
                process->kill();
                process->waitForFinished(1000);
            }
            if (authFailedOut &&
                (rejected ||
                 passwordRequested ||
                 stderrText.toLower().contains(QStringLiteral("permission denied")))) {
                *authFailedOut = true;
            }
            if (error) {
                *error = SshBackend::formatSshError(initError, stderrText, rejected);
            }
            return false;
        }

        m_process = std::move(process);
        m_client = std::move(client);
        return true;
    }

    bool isOpen() const
    {
        if (!m_client || m_client->isTransportBroken()) {
            return false;
        }
        if (m_process) {
            return m_process->state() == QProcess::Running;
        }
        if (m_customDevice) {
            return m_customDevice->isOpen();
        }
        return false;
    }

    SftpClient *client() const { return m_client.get(); }

    QString readStderr()
    {
        if (m_process) {
            return QString::fromLocal8Bit(m_process->readAllStandardError()).trimmed();
        }
        if (m_customErrorReader) {
            return m_customErrorReader();
        }
        return QString();
    }

    void close()
    {
        m_client.reset();
        if (m_process) {
            if (m_process->state() != QProcess::NotRunning) {
                m_process->closeWriteChannel();
                if (!m_process->waitForFinished(800)) {
                    m_process->terminate();
                    if (!m_process->waitForFinished(500)) {
                        m_process->kill();
                        m_process->waitForFinished(500);
                    }
                }
            }
            m_process.reset();
        }
        if (m_customClose) {
            auto closeFn = std::move(m_customClose);
            closeFn();
        }
        m_customErrorReader = nullptr;
        m_customDevice.reset();
    }

private:
    std::unique_ptr<QProcess> m_process;
    std::unique_ptr<QIODevice> m_customDevice;
    std::function<QString()> m_customErrorReader;
    std::function<void()> m_customClose;
    std::unique_ptr<SftpClient> m_client;
};

} // namespace

class SshBackend::ServerPool : public std::enable_shared_from_this<ServerPool>
{
public:
    using OperationFn = std::function<bool(SftpClient &, QString &, QString *)>;

    struct Task
    {
        OperationFn op;
        std::shared_ptr<std::atomic_bool> cancelToken;
        QMutex doneMutex;
        QWaitCondition doneCond;
        bool finished = false;
        bool ok = false;
        bool authFailed = false;
        QString error;
    };

    ServerPool(SshServerConfig config,
               QString secret,
               QString sshExecutable,
               TransportFactory transportFactory,
               int timeoutMs)
        : m_config(std::move(config))
        , m_secret(std::move(secret))
        , m_sshExecutable(std::move(sshExecutable))
        , m_transportFactory(std::move(transportFactory))
        , m_timeoutMs(timeoutMs)
        , m_abortFlag(std::make_shared<std::atomic_bool>(false))
    {
    }

    ~ServerPool()
    {
        stopAndJoin();
    }

    bool matches(const SshServerConfig &config,
                 const QString &secret,
                 const QString &sshExecutable) const
    {
        return m_config == config &&
               m_secret == secret &&
               m_sshExecutable == sshExecutable;
    }

    bool execute(OperationFn op,
                 QString *error,
                 const std::shared_ptr<std::atomic_bool> &cancelToken,
                 bool *authFailedOut = nullptr)
    {
        if (authFailedOut) {
            *authFailedOut = false;
        }
        auto task = std::make_shared<Task>();
        task->op = std::move(op);
        task->cancelToken = cancelToken;

        QList<QThread *> toReap;
        {
            QMutexLocker locker(&m_mutex);
            for (int i = m_finishedWorkers.size() - 1; i >= 0; --i) {
                if (!m_finishedWorkers[i]->isRunning()) {
                    toReap.append(m_finishedWorkers.takeAt(i));
                }
            }
            if (m_stopping) {
                locker.unlock();
                for (QThread *t : toReap) {
                    t->wait(1000);
                    delete t;
                }
                if (error) {
                    *error = QObject::tr("SSH 连接已关闭");
                }
                return false;
            }
            m_queue.enqueue(task);
            // Spawn a new channel thread on demand when all existing threads are busy.
            if (m_idleWorkers == 0 && m_workers.size() < kMaxChannelsPerServer) {
                auto *worker = new ChannelThread(shared_from_this());
                m_workers.append(worker);
                worker->start();
            }
            m_cond.wakeOne();
        }
        for (QThread *t : toReap) {
            t->wait(1000);
            delete t;
        }

        QMutexLocker doneLocker(&task->doneMutex);
        while (!task->finished) {
            task->doneCond.wait(&task->doneMutex, 100);
        }
        if (authFailedOut) {
            *authFailedOut = task->authFailed;
        }
        if (error && !task->ok) {
            *error = task->error;
        }
        return task->ok;
    }

    void stopAndJoin()
    {
        QList<QThread *> threadsToJoin;
        {
            QMutexLocker locker(&m_mutex);
            m_stopping = true;
            m_abortFlag->store(true, std::memory_order_release);
            while (!m_queue.isEmpty()) {
                auto pending = m_queue.dequeue();
                QMutexLocker doneLocker(&pending->doneMutex);
                pending->ok = false;
                pending->error = QObject::tr("SSH 连接已断开");
                pending->finished = true;
                pending->doneCond.wakeAll();
            }
            m_cond.wakeAll();
            threadsToJoin = m_workers;
            threadsToJoin.append(m_finishedWorkers);
            m_workers.clear();
            m_finishedWorkers.clear();
        }

        for (QThread *t : threadsToJoin) {
            t->wait(4000);
            delete t;
        }
    }

private:
    class ChannelThread final : public QThread
    {
    public:
        explicit ChannelThread(std::shared_ptr<ServerPool> pool)
            : m_pool(std::move(pool))
        {
        }

    protected:
        void run() override
        {
            m_pool->runChannelLoop(this);
        }

    private:
        std::shared_ptr<ServerPool> m_pool;
    };

    void runChannelLoop(ChannelThread *self)
    {
        SshProcessTransport transport;
        QString cachedHomeDir;

        while (true) {
            std::shared_ptr<Task> task;
            {
                QMutexLocker locker(&m_mutex);
                ++m_idleWorkers;
                while (m_queue.isEmpty() && !m_stopping) {
                    if (!m_cond.wait(&m_mutex, kChannelIdleTimeoutMs)) {
                        // Idle timeout expired: detach cleanly before closing transport outside lock.
                        --m_idleWorkers;
                        m_workers.removeOne(self);
                        m_finishedWorkers.append(self);
                        locker.unlock();
                        transport.close();
                        return;
                    }
                }
                --m_idleWorkers;
                if (m_stopping && m_queue.isEmpty()) {
                    locker.unlock();
                    transport.close();
                    return;
                }
                task = m_queue.dequeue();
            }

            const auto &callerCancel = task->cancelToken;

            bool ok = false;
            bool authFailed = false;
            QString err;
            if (m_abortFlag->load(std::memory_order_acquire) ||
                (callerCancel && callerCancel->load(std::memory_order_relaxed))) {
                err = QObject::tr("操作已取消");
            } else {
                const bool wasReused = transport.isOpen();
                if (!wasReused) {
                    QElapsedTimer connectionTimer;
                    connectionTimer.start();
                    cachedHomeDir.clear();
                    ok = transport.open(m_sshExecutable,
                                        m_config,
                                        m_secret,
                                        m_transportFactory,
                                        m_timeoutMs,
                                        &err,
                                        callerCancel,
                                        m_abortFlag,
                                        &authFailed);
                    qCDebug(sshPerformance) << "SSH negotiation and SFTP initialization"
                                            << connectionTimer.elapsed() << "ms, ready:" << ok;
                } else {
                    ok = true;
                }

                if (ok) {
                    ok = task->op(*transport.client(), cachedHomeDir, &err);
                    if (!ok &&
                        wasReused &&
                        transport.client()->isTransportBroken() &&
                        !m_abortFlag->load(std::memory_order_acquire) &&
                        !(callerCancel && callerCancel->load(std::memory_order_relaxed))) {
                        // One transparent reconnect attempt when a pooled idle
                        // connection was closed by the remote server.
                        transport.close();
                        cachedHomeDir.clear();
                        err.clear();
                        if (transport.open(m_sshExecutable,
                                           m_config,
                                           m_secret,
                                           m_transportFactory,
                                           m_timeoutMs,
                                           &err,
                                           callerCancel,
                                           m_abortFlag,
                                           &authFailed)) {
                            ok = task->op(*transport.client(), cachedHomeDir, &err);
                        }
                    }

                    if (!ok && transport.client() && transport.client()->isTransportBroken()) {
                        const QString stderrText = transport.readStderr();
                        err = SshBackend::formatSshError(err, stderrText, false);
                        transport.close();
                    }
                }
            }

            {
                QMutexLocker doneLocker(&task->doneMutex);
                task->ok = ok;
                task->authFailed = authFailed;
                task->error = err;
                task->finished = true;
                task->doneCond.wakeAll();
            }
        }
    }

    SshServerConfig m_config;
    QString m_secret;
    QString m_sshExecutable;
    TransportFactory m_transportFactory;
    int m_timeoutMs = 20000;
    std::shared_ptr<std::atomic_bool> m_abortFlag;

    QMutex m_mutex;
    QWaitCondition m_cond;
    QQueue<std::shared_ptr<Task>> m_queue;
    QList<QThread *> m_workers;
    QList<QThread *> m_finishedWorkers;
    int m_idleWorkers = 0;
    bool m_stopping = false;
};

// ============================================================================
// SshBackend
// ============================================================================

SshBackend::SshBackend()
    : m_sshExecutable(findDefaultSshExecutable())
{
}

SshBackend::~SshBackend()
{
    m_shuttingDown.store(true, std::memory_order_release);
    disconnectAll();
}

QString SshBackend::findDefaultSshExecutable()
{
    QString found = QStandardPaths::findExecutable(QStringLiteral("ssh"));
    if (!found.isEmpty()) {
        return found;
    }
#ifdef Q_OS_WIN
    const QString winSsh = QStringLiteral("C:/Windows/System32/OpenSSH/ssh.exe");
    if (QFileInfo::exists(winSsh)) {
        return QDir::toNativeSeparators(winSsh);
    }
#endif
    return QString();
}

QStringList SshBackend::buildSshArguments(const SshServerConfig &config, bool hasSecret)
{
    QStringList args;
    args << QStringLiteral("-T")
         << QStringLiteral("-x")
         << QStringLiteral("-o") << QStringLiteral("StrictHostKeyChecking=accept-new")
         << QStringLiteral("-o") << QStringLiteral("ConnectTimeout=15")
         << QStringLiteral("-o") << QStringLiteral("ServerAliveInterval=30")
         << QStringLiteral("-o") << QStringLiteral("ServerAliveCountMax=3")
         << QStringLiteral("-o") << QStringLiteral("LogLevel=ERROR");

    const QString customConfig = config.configFilePath.trimmed();
    if (!customConfig.isEmpty()) {
        args << QStringLiteral("-F") << SshConfigParser::expandTilde(customConfig);
    }

    const bool useAskPass = (config.authType == SshServerConfig::AuthType::Password) ||
                            (config.authType == SshServerConfig::AuthType::KeyFile && hasSecret);
    if (useAskPass) {
        args << QStringLiteral("-o") << QStringLiteral("NumberOfPasswordPrompts=1");
        if (config.authType == SshServerConfig::AuthType::Password) {
            args << QStringLiteral("-o") << QStringLiteral("PubkeyAuthentication=no");
        }
    } else {
        args << QStringLiteral("-o") << QStringLiteral("BatchMode=yes");
    }

    const QString keyPath = config.identityFile.trimmed();
    if (config.authType == SshServerConfig::AuthType::KeyFile && !keyPath.isEmpty()) {
        args << QStringLiteral("-i") << SshConfigParser::expandTilde(keyPath)
             << QStringLiteral("-o") << QStringLiteral("IdentitiesOnly=yes");
    } else if (config.authType == SshServerConfig::AuthType::Auto &&
               !keyPath.isEmpty() &&
               config.configHost.trimmed().isEmpty()) {
        args << QStringLiteral("-i") << SshConfigParser::expandTilde(keyPath);
    }

    const QString proxyJump = config.proxyJump.trimmed();
    if (!proxyJump.isEmpty()) {
        args << QStringLiteral("-J") << proxyJump;
    }

    const QString username = config.username.trimmed();
    if (!username.isEmpty()) {
        args << QStringLiteral("-l") << username;
    }

    const QString configHost = config.configHost.trimmed();
    const QString host = config.host.trimmed();
    if (config.port > 0 && (config.port != 22 || configHost.isEmpty())) {
        args << QStringLiteral("-p") << QString::number(config.port);
    }

    QString destination;
    if (!configHost.isEmpty()) {
        if (!host.isEmpty() && host != configHost && !host.contains(QLatin1Char('%'))) {
            args << QStringLiteral("-o") << QStringLiteral("HostName=%1").arg(host);
        }
        destination = configHost;
    } else {
        destination = host;
    }

    args << QStringLiteral("-s")
         << QStringLiteral("--")
         << destination
         << QStringLiteral("sftp");
    return args;
}

QString SshBackend::formatSshError(const QString &rawError,
                                   const QString &stderrOutput,
                                   bool secondAttemptRejected)
{
    if (secondAttemptRejected) {
        return QObject::tr("认证失败：用户名、密码或私钥口令不正确");
    }

    const QString lowerStderr = stderrOutput.toLower();
    if (lowerStderr.contains(QStringLiteral("permission denied"))) {
        return QObject::tr("认证失败（Permission denied），请检查用户名、密钥或密码");
    }
    if (lowerStderr.contains(QStringLiteral("host key verification failed"))) {
        return QObject::tr("主机密钥校验失败，请检查 ~/.ssh/known_hosts");
    }
    if (lowerStderr.contains(QStringLiteral("connection refused"))) {
        return QObject::tr("连接被拒绝，请检查主机地址与 SSH 端口");
    }
    if (lowerStderr.contains(QStringLiteral("could not resolve hostname")) ||
        lowerStderr.contains(QStringLiteral("name or service not known")) ||
        lowerStderr.contains(QStringLiteral("nodename nor servname"))) {
        return QObject::tr("无法解析主机名，请检查主机地址或网络设置");
    }
    if (lowerStderr.contains(QStringLiteral("operation timed out")) ||
        lowerStderr.contains(QStringLiteral("connection timed out"))) {
        return QObject::tr("连接超时，服务器无响应");
    }
    if (lowerStderr.contains(QStringLiteral("subsystem request failed"))) {
        return QObject::tr("服务器未启用 SFTP 子系统");
    }
    if (!stderrOutput.trimmed().isEmpty()) {
        return stderrOutput.trimmed();
    }
    return rawError.isEmpty() ? QObject::tr("SSH 连接失败") : rawError;
}

void SshBackend::setServers(const QList<SshServerConfig> &servers)
{
    QList<std::shared_ptr<ServerPool>> poolsToStop;
    {
        QMutexLocker locker(&m_mutex);
        m_servers = servers;
        QSet<QString> validIds;
        for (const SshServerConfig &s : m_servers) {
            validIds.insert(s.id);
        }
        for (auto it = m_pools.begin(); it != m_pools.end();) {
            if (!validIds.contains(it.key())) {
                poolsToStop.append(it.value());
                it = m_pools.erase(it);
            } else {
                ++it;
            }
        }
    }
    for (const auto &pool : poolsToStop) {
        pool->stopAndJoin();
    }
}

void SshBackend::upsertServer(const SshServerConfig &server)
{
    std::shared_ptr<ServerPool> oldPool;
    {
        QMutexLocker locker(&m_mutex);
        bool updated = false;
        for (SshServerConfig &existing : m_servers) {
            if (existing.id == server.id) {
                existing = server;
                updated = true;
                break;
            }
        }
        if (!updated) {
            m_servers.append(server);
        }
        if (!server.password.isEmpty()) {
            m_sessionPasswords.insert(server.id, server.password);
        }
        oldPool = m_pools.take(server.id);
    }
    if (oldPool) {
        oldPool->stopAndJoin();
    }
}

void SshBackend::removeServer(const QString &serverId)
{
    std::shared_ptr<ServerPool> oldPool;
    {
        QMutexLocker locker(&m_mutex);
        m_servers.erase(
            std::remove_if(m_servers.begin(), m_servers.end(),
                           [&serverId](const SshServerConfig &s) { return s.id == serverId; }),
            m_servers.end());
        m_sessionPasswords.remove(serverId);
        oldPool = m_pools.take(serverId);
    }
    if (oldPool) {
        oldPool->stopAndJoin();
    }
}

QList<SshServerConfig> SshBackend::servers() const
{
    QMutexLocker locker(&m_mutex);
    return m_servers;
}

bool SshBackend::findServer(const QString &serverId, SshServerConfig *out) const
{
    QMutexLocker locker(&m_mutex);
    for (const SshServerConfig &server : m_servers) {
        if (server.id == serverId) {
            if (out) {
                *out = server;
            }
            return true;
        }
    }
    return false;
}

bool SshBackend::findServerByNameOrHost(const QString &nameOrHost,
                                        SshServerConfig *out) const
{
    const QString target = nameOrHost.trimmed();
    if (target.isEmpty()) {
        return false;
    }

    QMutexLocker locker(&m_mutex);
    for (const SshServerConfig &server : m_servers) {
        if (server.id == target ||
            server.name.compare(target, Qt::CaseInsensitive) == 0 ||
            server.configHost.compare(target, Qt::CaseInsensitive) == 0 ||
            server.host.compare(target, Qt::CaseInsensitive) == 0) {
            if (out) {
                *out = server;
            }
            return true;
        }
    }
    return false;
}

QString SshBackend::serverDisplayName(const QString &serverId) const
{
    SshServerConfig config;
    if (findServer(serverId, &config)) {
        return config.effectiveDisplayName();
    }
    return serverId;
}

void SshBackend::setSessionPassword(const QString &serverId, const QString &password)
{
    QMutexLocker locker(&m_mutex);
    if (password.isEmpty()) {
        m_sessionPasswords.remove(serverId);
    } else {
        m_sessionPasswords.insert(serverId, password);
    }
}

void SshBackend::clearSessionPassword(const QString &serverId)
{
    QMutexLocker locker(&m_mutex);
    m_sessionPasswords.remove(serverId);
}

void SshBackend::setPasswordPromptHandler(PasswordPromptHandler handler)
{
    QMutexLocker locker(&m_mutex);
    m_passwordPromptHandler = std::move(handler);
}

void SshBackend::setSshExecutable(const QString &executablePath)
{
    QMutexLocker locker(&m_mutex);
    m_sshExecutable = executablePath;
}

QString SshBackend::sshExecutable() const
{
    QMutexLocker locker(&m_mutex);
    return m_sshExecutable;
}

void SshBackend::setTransportFactory(TransportFactory factory)
{
    QList<std::shared_ptr<ServerPool>> poolsToStop;
    {
        QMutexLocker locker(&m_mutex);
        m_transportFactory = std::move(factory);
        poolsToStop = m_pools.values();
        m_pools.clear();
    }
    for (const auto &pool : poolsToStop) {
        pool->stopAndJoin();
    }
}

void SshBackend::setOperationTimeoutMs(int timeoutMs)
{
    QMutexLocker locker(&m_mutex);
    m_timeoutMs = qMax(1000, timeoutMs);
}

bool SshBackend::resolveConfigAndSecret(const QString &serverId,
                                        SshServerConfig *configOut,
                                        QString *secretOut,
                                        QString *error)
{
    SshServerConfig config;
    QString secret;
    PasswordPromptHandler promptHandler;
    {
        QMutexLocker locker(&m_mutex);
        bool found = false;
        for (const SshServerConfig &s : m_servers) {
            if (s.id == serverId) {
                config = s;
                found = true;
                break;
            }
        }
        if (!found) {
            if (error) {
                *error = QObject::tr("未找到对应的 SSH 服务器配置（%1）").arg(serverId);
            }
            return false;
        }
        secret = m_sessionPasswords.value(serverId);
        if (secret.isEmpty() && config.rememberPassword) {
            secret = config.password;
        }
        promptHandler = m_passwordPromptHandler;
    }

    if (config.authType == SshServerConfig::AuthType::Password && secret.isEmpty()) {
        if (promptHandler) {
            QString entered;
            if (!promptHandler(config, &entered)) {
                if (error) {
                    *error = QObject::tr("已取消密码输入");
                }
                return false;
            }
            secret = entered;
            setSessionPassword(serverId, secret);
        } else {
            if (error) {
                *error = QObject::tr("该 SSH 服务器需要密码，请在编辑服务器中输入密码");
            }
            return false;
        }
    }

    *configOut = std::move(config);
    *secretOut = std::move(secret);
    return true;
}

std::shared_ptr<SshBackend::ServerPool> SshBackend::poolForServer(
    const SshServerConfig &config,
    const QString &secret)
{
    std::shared_ptr<ServerPool> oldPool;
    std::shared_ptr<ServerPool> activePool;
    {
        QMutexLocker locker(&m_mutex);
        auto it = m_pools.constFind(config.id);
        if (it != m_pools.constEnd() && it.value()->matches(config, secret, m_sshExecutable)) {
            return it.value();
        }
        if (it != m_pools.constEnd()) {
            oldPool = it.value();
        }
        activePool = std::make_shared<ServerPool>(
            config, secret, m_sshExecutable, m_transportFactory, m_timeoutMs);
        m_pools.insert(config.id, activePool);
    }
    if (oldPool) {
        oldPool->stopAndJoin();
    }
    return activePool;
}

bool SshBackend::executeOnServer(const SshServerConfig &config,
                                 const QString &secret,
                                 const std::function<bool(SftpClient &,
                                                          QString &,
                                                          QString *)> &op,
                                 QString *error,
                                 const std::shared_ptr<std::atomic_bool> &cancelToken)
{
    if (m_shuttingDown.load(std::memory_order_acquire)) {
        if (error) {
            *error = QObject::tr("SSH 服务正在关闭");
        }
        return false;
    }
    if (!config.isValid()) {
        if (error) {
            *error = QObject::tr("SSH 服务器配置无效");
        }
        return false;
    }

    auto pool = poolForServer(config, secret);
    bool authFailed = false;
    const bool ok = pool->execute(op, error, cancelToken, &authFailed);
    if (!ok && authFailed && !secret.isEmpty() && !config.rememberPassword) {
        std::shared_ptr<ServerPool> poolToStop;
        {
            QMutexLocker locker(&m_mutex);
            if (m_sessionPasswords.value(config.id) == secret) {
                m_sessionPasswords.remove(config.id);
            }
            if (m_pools.value(config.id) == pool) {
                poolToStop = m_pools.take(config.id);
            }
        }
        if (poolToStop) {
            poolToStop->stopAndJoin();
        }
    }
    return ok;
}

bool SshBackend::testConnection(const SshServerConfig &config,
                                QString *resolvedInitialPathOut,
                                QString *error,
                                const std::shared_ptr<std::atomic_bool> &cancelToken)
{
    if (!config.isValid()) {
        if (error) {
            *error = QObject::tr("请填写有效的 SSH 主机、端口与认证信息");
        }
        return false;
    }

    QString sshExe;
    TransportFactory factory;
    int timeoutMs = 20000;
    {
        QMutexLocker locker(&m_mutex);
        sshExe = m_sshExecutable;
        factory = m_transportFactory;
        timeoutMs = m_timeoutMs;
    }

    QElapsedTimer timer;
    timer.start();
    SshProcessTransport transport;
    if (!transport.open(sshExe, config, config.password, factory, timeoutMs, error, cancelToken)) {
        return false;
    }

    qCDebug(sshPerformance) << "SSH connection test negotiation" << timer.elapsed() << "ms";
    QString cachedHome;
    const QString targetPath = resolveRemotePathWithHome(
        *transport.client(),
        config.normalizedInitialPath(),
        cachedHome,
        error,
        cancelToken);
    if (targetPath.isEmpty()) {
        return false;
    }

    SftpClient::Attributes attrs;
    if (!transport.client()->stat(targetPath, &attrs, error, cancelToken)) {
        return false;
    }
    if (attrs.hasPermissions && !attrs.isDir()) {
        if (error) {
            *error = QObject::tr("初始路径不是目录：%1").arg(targetPath);
        }
        return false;
    }

    if (resolvedInitialPathOut) {
        *resolvedInitialPathOut = targetPath;
    }
    return true;
}

QStringList SshBackend::listSubdirectories(const QString &sshDirPath,
                                           QString *resolvedDirPathOut,
                                           QString *error,
                                           const std::shared_ptr<std::atomic_bool> &cancelToken,
                                           int *imageCount)
{
    if (imageCount) {
        *imageCount = -1;
    }
    QVector<SftpEntry> entries;
    QString resolvedRemote;
    if (!listEntries(sshDirPath, &entries, &resolvedRemote, true, error, cancelToken)) {
        return {};
    }

    const SshPath::Parsed parsed = SshPath::parse(sshDirPath);
    if (resolvedDirPathOut && parsed.valid && !resolvedRemote.isEmpty()) {
        *resolvedDirPathOut = SshPath::make(parsed.serverId, resolvedRemote);
    }

    int count = 0;
    QStringList subdirs;
    for (const SftpEntry &entry : entries) {
        if (imageCount && entry.isFile && FileUtils::hasSupportedImageExtension(entry.name)) {
            ++count;
        }
        if (!entry.isDir) {
            continue;
        }
        // Mirror local FileUtils::getSubdirectories (QDir::Dirs without QDir::Hidden).
        if (entry.name.startsWith(QLatin1Char('.'))) {
            continue;
        }
        subdirs.append(SshPath::make(parsed.serverId, entry.fullRemotePath));
    }
    if (imageCount) {
        *imageCount = count;
    }

    std::sort(subdirs.begin(), subdirs.end(), [](const QString &a, const QString &b) {
        return SshPath::fileName(a).compare(SshPath::fileName(b), Qt::CaseInsensitive) < 0;
    });
    return subdirs;
}

bool SshBackend::listEntries(const QString &sshDirPath,
                             QVector<SftpEntry> *entriesOut,
                             QString *resolvedDirPathOut,
                             bool resolveSymlinks,
                             QString *error,
                             const std::shared_ptr<std::atomic_bool> &cancelToken,
                             const std::function<void(const SftpEntry &)> &onEntry)
{
    const SshPath::Parsed parsed = SshPath::parse(sshDirPath);
    if (!parsed.valid) {
        if (error) {
            *error = QObject::tr("无效的 SSH 路径：%1").arg(sshDirPath);
        }
        return false;
    }

    SshServerConfig config;
    QString secret;
    if (!resolveConfigAndSecret(parsed.serverId, &config, &secret, error)) {
        return false;
    }

    QVector<SftpEntry> entries;
    QString resolvedRemote;
    const bool ok = executeOnServer(
        config,
        secret,
        [&](SftpClient &client, QString &cachedHomeDir, QString *opError) {
            resolvedRemote = resolveRemotePathWithHome(
                client, parsed.remotePath, cachedHomeDir, opError, cancelToken);
            if (resolvedRemote.isEmpty()) {
                return false;
            }
            return client.listDirectory(
                resolvedRemote, entriesOut ? &entries : nullptr, resolveSymlinks, opError, cancelToken, onEntry);
        },
        error,
        cancelToken);

    if (!ok) {
        return false;
    }

    if (resolvedDirPathOut) {
        *resolvedDirPathOut = resolvedRemote;
    }
    if (entriesOut) {
        *entriesOut = std::move(entries);
    }
    return true;
}

bool SshBackend::statPath(const QString &sshPath,
                          SftpEntry *entryOut,
                          QString *error,
                          const std::shared_ptr<std::atomic_bool> &cancelToken)
{
    const SshPath::Parsed parsed = SshPath::parse(sshPath);
    if (!parsed.valid) {
        if (error) {
            *error = QObject::tr("无效的 SSH 路径：%1").arg(sshPath);
        }
        return false;
    }

    SshServerConfig config;
    QString secret;
    if (!resolveConfigAndSecret(parsed.serverId, &config, &secret, error)) {
        return false;
    }

    SftpClient::Attributes attrs;
    QString resolvedRemote;
    const bool ok = executeOnServer(
        config,
        secret,
        [&](SftpClient &client, QString &cachedHomeDir, QString *opError) {
            resolvedRemote = resolveRemotePathWithHome(
                client, parsed.remotePath, cachedHomeDir, opError, cancelToken);
            if (resolvedRemote.isEmpty()) {
                return false;
            }
            return client.stat(resolvedRemote, &attrs, opError, cancelToken);
        },
        error,
        cancelToken);

    if (!ok) {
        return false;
    }

    if (entryOut) {
        SftpEntry entry;
        entry.fullRemotePath = resolvedRemote;
        entry.name = SshPath::fileName(SshPath::make(parsed.serverId, resolvedRemote));
        entry.isDir = attrs.isDir();
        entry.isFile = attrs.isFile();
        entry.isSymlink = attrs.isSymlink();
        entry.size = attrs.hasSize ? attrs.size : 0;
        entry.modifiedUtc = attrs.hasModTime ? attrs.modifiedUtc : QDateTime();
        *entryOut = std::move(entry);
    }
    return true;
}

bool SshBackend::readFileBytes(const QString &sshFilePath,
                               QByteArray *bytesOut,
                               quint64 maxBytes,
                               QString *error,
                               const std::shared_ptr<std::atomic_bool> &cancelToken,
                               SftpEntry *metadata)
{
    const SshPath::Parsed parsed = SshPath::parse(sshFilePath);
    if (!parsed.valid) {
        if (error) {
            *error = QObject::tr("无效的 SSH 文件路径：%1").arg(sshFilePath);
        }
        return false;
    }

    SshServerConfig config;
    QString secret;
    if (!resolveConfigAndSecret(parsed.serverId, &config, &secret, error)) {
        return false;
    }

    QByteArray data;
    const bool ok = executeOnServer(
        config,
        secret,
        [&](SftpClient &client, QString &cachedHomeDir, QString *opError) {
            const QString resolved = resolveRemotePathWithHome(
                client, parsed.remotePath, cachedHomeDir, opError, cancelToken);
            if (resolved.isEmpty()) {
                return false;
            }
            return client.readFile(resolved, &data, maxBytes, opError, cancelToken, metadata);
        },
        error,
        cancelToken);

    if (!ok) {
        return false;
    }
    if (bytesOut) {
        *bytesOut = std::move(data);
    }
    return true;
}

void SshBackend::rememberImageHeader(const QString &path, const QByteArray &bytes)
{
    QMutexLocker lock(&m_imageReadsMutex);
    auto *header = new QByteArray(bytes.left(1024 * 1024));
    m_headers.insert(path, header, int(header->size()));
}

QByteArray SshBackend::imageHeader(const QString &path)
{
    {
        QMutexLocker lock(&m_imageReadsMutex);
        if (const auto *header = m_headers.object(path))
            return *header;
    }
    QByteArray bytes;
    if (readFileBytes(path, &bytes, 1024 * 1024))
        rememberImageHeader(path, bytes);
    return bytes;
}

struct SshBackend::ImageRead {
    QWaitCondition ready;
    QList<std::weak_ptr<std::atomic_bool>> consumers;
    std::shared_ptr<std::atomic_bool> cancelled = std::make_shared<std::atomic_bool>(false);
    QByteArray bytes;
    bool finished = false;
    bool ok = false;
};

bool SshBackend::readImageBytes(const QString &sshFilePath, QByteArray *bytesOut,
                                const std::shared_ptr<std::atomic_bool> &consumerCancelled)
{
    QMutexLocker lock(&m_imageReadsMutex);
    if (consumerCancelled->load(std::memory_order_relaxed)) {
        return false;
    }

    auto read = m_imageReads.value(sshFilePath);
    if (read && !read->cancelled->load(std::memory_order_relaxed)) {
        read->consumers.append(consumerCancelled);
        while (!read->finished && !consumerCancelled->load(std::memory_order_relaxed)) {
            read->ready.wait(&m_imageReadsMutex);
        }
        if (read->ok && !consumerCancelled->load(std::memory_order_relaxed)) {
            *bytesOut = read->bytes;
            return true;
        }
        return false;
    }

    read = std::make_shared<ImageRead>();
    read->consumers.append(consumerCancelled);
    m_imageReads.insert(sshFilePath, read);
    lock.unlock();

    QElapsedTimer timer;
    timer.start();
    QByteArray bytes;
    const auto generation = m_originalCache.generation();
    SshServerConfig server;
    QString path;
    if (findServer(SshPath::serverId(sshFilePath), &server)) {
        auto identity = server.toJson(false);
        identity.insert(QStringLiteral("uri"), sshFilePath);
        path = m_originalCache.pathFor(QJsonDocument(identity).toJson(QJsonDocument::Compact));
    }
    SftpEntry entry;
    if (!path.isEmpty() && QFileInfo::exists(path) &&
        statPath(sshFilePath, &entry, nullptr, read->cancelled))
        bytes = m_originalCache.load(path, entry.size, entry.modifiedUtc);
    bool ok = !bytes.isEmpty();
    if (!ok && !read->cancelled->load()) {
        ok = readFileBytes(sshFilePath, &bytes, 256ULL * 1024ULL * 1024ULL, nullptr,
                           read->cancelled, &entry);
        if (ok && quint64(bytes.size()) == entry.size && !read->cancelled->load())
            m_originalCache.store(path, bytes, entry.modifiedUtc, generation);
    }
    qCDebug(sshPerformance) << "Image transfer" << timer.elapsed() << "ms,"
                            << bytes.size() << "bytes, complete:" << ok;

    lock.relock();
    if (m_imageReads.value(sshFilePath) == read) {
        m_imageReads.remove(sshFilePath);
    }
    read->bytes = std::move(bytes);
    read->ok = ok;
    read->finished = true;
    read->ready.wakeAll();
    if (ok && !consumerCancelled->load(std::memory_order_relaxed)) {
        *bytesOut = read->bytes;
        return true;
    }
    return false;
}

void SshBackend::cancelUnusedImageReads()
{
    QMutexLocker lock(&m_imageReadsMutex);
    for (const auto &read : std::as_const(m_imageReads)) {
        const bool hasConsumer = std::any_of(read->consumers.cbegin(), read->consumers.cend(),
                                            [](const auto &consumer) {
            const auto token = consumer.lock();
            return token && !token->load(std::memory_order_relaxed);
        });
        if (!hasConsumer) {
            read->cancelled->store(true, std::memory_order_relaxed);
        }
        read->ready.wakeAll();
    }
}

void SshBackend::scanImagesBatched(
    const QString &sshDirPath,
    const FileUtils::ScanOptions &options,
    const std::function<void(const QVector<FileUtils::ScannedImage> &batch,
                             bool initialBatch)> &onBatch,
    const std::function<void(const FileUtils::ScanProgress &progress)> &onProgress,
    const std::shared_ptr<FileUtils::ScanCancelToken> &cancelToken,
    QString *error)
{
    if (!onBatch) {
        return;
    }

    auto isCancelled = [&cancelToken]() {
        return cancelToken && cancelToken->isCancelled();
    };
    if (isCancelled()) {
        return;
    }

    const SshPath::Parsed parsed = SshPath::parse(sshDirPath);
    if (!parsed.valid) {
        if (error) {
            *error = QObject::tr("无效的 SSH 目录路径：%1").arg(sshDirPath);
        }
        if (onProgress) {
            onProgress({0, true});
        }
        return;
    }

    const std::shared_ptr<std::atomic_bool> atomicCancel =
        cancelToken ? cancelToken->atomicFlag() : nullptr;
    QElapsedTimer scanTimer;
    scanTimer.start();
    QSet<QString> extensionSet;
    extensionSet.reserve(options.extensions.size());
    for (const QString &ext : options.extensions) {
        extensionSet.insert(ext.toLower());
    }

    const int batchSize = qBound(1, options.batchSize, 5000);
    const int initialBatchSize = options.initialBatchSize > 0
        ? qMin(options.initialBatchSize, batchSize)
        : 0;
    bool initialBatchSent = (initialBatchSize == 0);
    int discoveredCount = 0;
    QSet<QString> emittedPaths;

    QVector<FileUtils::ScannedImage> buffer;
    buffer.reserve(batchSize);

    auto flush = [&](bool initialBatch) {
        if (buffer.isEmpty()) {
            return;
        }
        onBatch(buffer, initialBatch);
        if (initialBatch) {
            qCDebug(sshPerformance) << "First image batch" << scanTimer.elapsed() << "ms," << buffer.size() << "files";
        }
        buffer.clear();
        if (onProgress) {
            onProgress({discoveredCount, false});
        }
    };

    auto onEntry = [&](const SftpEntry &entry) {
        if (isCancelled() || !entry.isFile || !extensionSet.contains(lowerSuffix(entry.name))) {
            return;
        }
        const QString fullUri = SshPath::make(parsed.serverId, entry.fullRemotePath);
        // A pooled connection can retry enumeration after a transport failure.
        if (emittedPaths.contains(fullUri)) {
            return;
        }
        emittedPaths.insert(fullUri);
        buffer.push_back({fullUri, entry.name, entry.modifiedUtc});
        ++discoveredCount;
        if (!initialBatchSent && buffer.size() >= initialBatchSize) {
            flush(true);
            initialBatchSent = true;
        } else if (buffer.size() >= batchSize) {
            flush(false);
        }
    };

    const bool complete = listEntries(sshDirPath, nullptr, nullptr, true, error, atomicCancel, onEntry);
    qCDebug(sshPerformance) << "Image directory scan" << scanTimer.elapsed() << "ms,"
                            << discoveredCount << "files, complete:" << complete;

    if (isCancelled()) {
        return;
    }
    if (!buffer.isEmpty()) {
        flush(!initialBatchSent);
    }
    if (onProgress) {
        onProgress({discoveredCount, true});
    }
}

void SshBackend::disconnectServer(const QString &serverId)
{
    std::shared_ptr<ServerPool> pool;
    {
        QMutexLocker locker(&m_mutex);
        pool = m_pools.take(serverId);
    }
    if (pool) {
        pool->stopAndJoin();
    }
}

void SshBackend::disconnectAll()
{
    QList<std::shared_ptr<ServerPool>> pools;
    {
        QMutexLocker locker(&m_mutex);
        pools = m_pools.values();
        m_pools.clear();
    }
    for (const auto &pool : pools) {
        pool->stopAndJoin();
    }
}

// ============================================================================
// SshService
// ============================================================================

SshService::SshService(SettingsManager *settingsManager, QObject *parent)
    : QObject(parent)
    , m_settingsManager(settingsManager)
    , m_backend(std::make_shared<SshBackend>())
{
    m_backend->originalCache().setLimit(
        qBound(0, QSettings().value(QStringLiteral("ssh/cacheGiB"), 10).toInt(), 100) * (1LL << 30));
    loadFromSettings();
}

SshService::~SshService()
{
    if (m_backend) {
        m_backend->disconnectAll();
    }
}

QList<SshServerConfig> SshService::servers() const
{
    return m_backend->servers();
}

bool SshService::findServer(const QString &serverId, SshServerConfig *out) const
{
    return m_backend->findServer(serverId, out);
}

bool SshService::findServerByNameOrHost(const QString &nameOrHost,
                                        SshServerConfig *out) const
{
    return m_backend->findServerByNameOrHost(nameOrHost, out);
}

QString SshService::serverDisplayName(const QString &serverId) const
{
    return m_backend->serverDisplayName(serverId);
}

SshServerConfig SshService::addServer(SshServerConfig config)
{
    config.id = config.id.trimmed();
    if (config.id.isEmpty()) {
        config.id = QUuid::createUuid().toString(QUuid::WithoutBraces);
    }
    config.name = config.effectiveDisplayName();
    config.initialPath = config.normalizedInitialPath();

    m_backend->upsertServer(config);
    persistToSettings();
    emit serverAdded(config);
    emit serversChanged();
    return config;
}

QList<SshServerConfig> SshService::addServers(const QList<SshServerConfig> &configs)
{
    QList<SshServerConfig> added;
    added.reserve(configs.size());
    for (SshServerConfig config : configs) {
        if (!config.isValid()) {
            continue;
        }
        config.id = config.id.trimmed();
        if (config.id.isEmpty()) {
            config.id = QUuid::createUuid().toString(QUuid::WithoutBraces);
        }
        config.name = config.effectiveDisplayName();
        config.initialPath = config.normalizedInitialPath();
        m_backend->upsertServer(config);
        added.append(config);
    }

    if (!added.isEmpty()) {
        persistToSettings();
        for (const SshServerConfig &config : std::as_const(added)) {
            emit serverAdded(config);
        }
        emit serversChanged();
    }
    return added;
}

bool SshService::updateServer(SshServerConfig config)
{
    if (config.id.trimmed().isEmpty() || !config.isValid()) {
        return false;
    }
    SshServerConfig existing;
    if (!m_backend->findServer(config.id, &existing)) {
        return false;
    }
    config.name = config.effectiveDisplayName();
    config.initialPath = config.normalizedInitialPath();

    m_backend->upsertServer(config);
    if (!config.rememberPassword && config.password.isEmpty()) {
        m_backend->clearSessionPassword(config.id);
    }
    persistToSettings();
    emit serverUpdated(config);
    emit serversChanged();
    return true;
}

bool SshService::removeServer(const QString &serverId)
{
    SshServerConfig existing;
    if (!m_backend->findServer(serverId, &existing)) {
        return false;
    }
    m_backend->removeServer(serverId);
    persistToSettings();
    emit serverRemoved(serverId);
    emit serversChanged();
    return true;
}

void SshService::clearServers()
{
    const QList<SshServerConfig> current = m_backend->servers();
    if (current.isEmpty()) {
        return;
    }
    m_backend->setServers({});
    persistToSettings();
    for (const SshServerConfig &s : current) {
        emit serverRemoved(s.id);
    }
    emit serversChanged();
}

void SshService::setSessionPassword(const QString &serverId, const QString &password)
{
    m_backend->setSessionPassword(serverId, password);
}

void SshService::disconnectServer(const QString &serverId)
{
    m_backend->disconnectServer(serverId);
}

void SshService::disconnectAll()
{
    m_backend->disconnectAll();
}

void SshService::setPasswordPromptHandler(SshBackend::PasswordPromptHandler handler)
{
    m_backend->setPasswordPromptHandler(std::move(handler));
}

void SshService::loadFromSettings()
{
    if (!m_settingsManager) {
        return;
    }
    m_backend->setServers(m_settingsManager->sshServers());
}

void SshService::persistToSettings()
{
    if (!m_settingsManager) {
        return;
    }
    m_settingsManager->setSshServers(m_backend->servers());
}
