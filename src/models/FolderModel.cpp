#include "FolderModel.h"

#include "services/SshService.h"
#include "styles/FluentStyle.h"
#include "utils/FileUtils.h"

#include <QDir>
#include <QFileInfo>
#include <QtConcurrent>

#include <utility>

class FolderModel::ListingWatcher final : public QFutureWatcher<FetchResult>
{
public:
    using QFutureWatcher<FetchResult>::QFutureWatcher;
    const std::shared_ptr<FileUtils::ScanCancelToken> token = std::make_shared<FileUtils::ScanCancelToken>();

    void stop()
    {
        // QtConcurrent::run cannot interrupt a directory read on its own.
        token->cancel();
        disconnect();
        cancel();
        deleteLater();
    }
};

FolderModel::FolderModel(QObject *parent)
    : QAbstractItemModel(parent)
{
}

FolderModel::~FolderModel()
{
    cancelAllWatchers();
    qDeleteAll(m_rootNodes);
}

void FolderModel::setSshService(SshService *sshService)
{
    setSshBackend(sshService ? sshService->backend() : std::shared_ptr<SshBackend>{});
}

void FolderModel::setSshBackend(std::shared_ptr<SshBackend> sshBackend)
{
    m_sshBackend = std::move(sshBackend);
}

// ---- QAbstractItemModel interface ----

QModelIndex FolderModel::index(int row, int column, const QModelIndex &parent) const
{
    if (column != 0) {
        return QModelIndex();
    }

    if (!parent.isValid()) {
        if (row >= 0 && row < m_rootNodes.size()) {
            return createIndex(row, 0, m_rootNodes[row]);
        }
        return QModelIndex();
    }

    FolderNode *parentNode = nodeFromIndex(parent);
    if (!parentNode || row < 0 || row >= parentNode->children.size()) {
        return QModelIndex();
    }

    return createIndex(row, 0, parentNode->children[row]);
}

QModelIndex FolderModel::parent(const QModelIndex &child) const
{
    if (!child.isValid()) {
        return QModelIndex();
    }

    FolderNode *childNode = nodeFromIndex(child);
    if (!childNode || !childNode->parent) {
        return QModelIndex();
    }

    FolderNode *parentNode = childNode->parent;

    if (!parentNode->parent) {
        const int row = parentNode->rowInParent;
        if (row < 0 || row >= m_rootNodes.size()) {
            return QModelIndex();
        }
        return createIndex(row, 0, parentNode);
    }

    const int row = parentNode->rowInParent;
    if (row < 0 || row >= parentNode->parent->children.size()) {
        return QModelIndex();
    }
    return createIndex(row, 0, parentNode);
}

int FolderModel::rowCount(const QModelIndex &parent) const
{
    if (!parent.isValid()) {
        return m_rootNodes.size();
    }

    FolderNode *node = nodeFromIndex(parent);
    return node ? node->children.size() : 0;
}

int FolderModel::columnCount(const QModelIndex & /*parent*/) const
{
    return 1;
}

QVariant FolderModel::data(const QModelIndex &index, int role) const
{
    if (!index.isValid()) {
        return QVariant();
    }

    FolderNode *node = nodeFromIndex(index);
    if (!node) {
        return QVariant();
    }

    switch (role) {
    case Qt::DisplayRole:
        return node->displayName;
    case Qt::AccessibleTextRole:
        return node->imageCount < 0 ? node->displayName
            : tr("%1，%2 张图片").arg(node->displayName).arg(node->imageCount);
    case Qt::DecorationRole:
        if (node->isSshServerRoot) {
            return FluentStyle::icon(FluentStyle::Icon::Server);
        }
        return m_iconProvider.icon(QFileIconProvider::Folder);
    case Qt::ToolTipRole: {
        if (node->isSsh) {
            QString serverInfo = node->serverLabel;
            if (!node->serverSummary.isEmpty() && node->serverSummary != node->serverLabel) {
                serverInfo = QStringLiteral("%1 (%2)").arg(node->serverLabel, node->serverSummary);
            }
            if (serverInfo.isEmpty() && m_sshBackend) {
                serverInfo = m_sshBackend->serverDisplayName(node->serverId);
            }
            QString tip = SshPath::displayLocation(node->path, serverInfo);
            if (!node->lastError.isEmpty()) {
                tip += QStringLiteral("\n%1").arg(tr("错误：%1").arg(node->lastError));
            }
            return tip;
        }
        return node->path;
    }
    case PathRole:
        return node->path;
    case IsRootRole:
        return (node->parent == nullptr);
    case IsSshRole:
        return node->isSsh;
    case IsSshServerRootRole:
        return node->isSshServerRoot;
    case ServerIdRole:
        return node->serverId;
    case LastErrorRole:
        return node->lastError;
    case ImageCountRole:
        return node->imageCount < 0 ? QVariant() : QVariant(node->imageCount);
    default:
        return QVariant();
    }
}

bool FolderModel::hasChildren(const QModelIndex &parent) const
{
    if (!parent.isValid()) {
        return !m_rootNodes.isEmpty();
    }

    FolderNode *node = nodeFromIndex(parent);
    if (!node) {
        return false;
    }

    // Optimistic strategy: assume unfetched nodes have children.
    // This avoids synchronous disk/network I/O on the GUI thread.
    if (!node->fetched) {
        return true;
    }

    return !node->children.isEmpty();
}

bool FolderModel::canFetchMore(const QModelIndex &parent) const
{
    if (!parent.isValid()) {
        return false;
    }

    FolderNode *node = nodeFromIndex(parent);
    return node && !node->fetched && !node->fetching;
}

void FolderModel::fetchMore(const QModelIndex &parent)
{
    if (!parent.isValid()) {
        return;
    }

    FolderNode *node = nodeFromIndex(parent);
    if (!node || node->fetched || node->fetching) {
        return;
    }

    node->fetching = true;
    node->lastError.clear();
    emit fetchStarted(parent);

    // An in-flight count already reads this directory. Use its listing for the expansion.
    if (!m_activeWatchers.contains(node)) {
        startListing(node);
    }
}

void FolderModel::requestImageCounts(const QModelIndexList &visibleRows)
{
    // Reconsider the current viewport as each listing finishes, without queuing
    // a backlog of local or SFTP requests for rows that have scrolled away.
    constexpr int maxBackgroundListings = 2;
    for (const auto &index : visibleRows) {
        if (m_activeWatchers.size() >= maxBackgroundListings) {
            break;
        }
        FolderNode *node = nodeFromIndex(index);
        // Restoring a saved SSH server must not connect or prompt for credentials.
        if (node && !node->isSshServerRoot && !node->countRequested) {
            startListing(node);
        }
    }
}

void FolderModel::startListing(FolderNode *node)
{
    node->countRequested = true;
    const QString path = node->path;
    const bool isSsh = node->isSsh;
    auto sshBackend = m_sshBackend;

    auto *watcher = new ListingWatcher(this);
    QFuture<FetchResult> future = QtConcurrent::run([path, isSsh, sshBackend, token = watcher->token]() {
        FetchResult res;
        if (token->isCancelled()) {
            return res;
        }
        if (isSsh) {
            if (!sshBackend) {
                res.ok = false;
                res.error = QObject::tr("SSH 服务未初始化");
                return res;
            }
            res.subdirs = sshBackend->listSubdirectories(
                path, &res.resolvedPath, &res.error, token->atomicFlag(), &res.imageCount);
            res.ok = res.error.isEmpty();
            return res;
        }

        res.subdirs = FileUtils::getSubdirectories(path, &res.imageCount, token);
        return res;
    });

    m_activeWatchers.insert(node, watcher);
    const quint64 nodeGeneration = node->generation;

    connect(watcher, &QFutureWatcher<FetchResult>::finished, this,
            [this, node, nodeGeneration, watcher]() {
        const FetchResult result = watcher->result();
        auto activeIt = m_activeWatchers.find(node);
        if (activeIt != m_activeWatchers.end() && activeIt.value() == watcher) {
            m_activeWatchers.erase(activeIt);
        }
        watcher->deleteLater();
        onFetchFinished(node, nodeGeneration, result);
    });

    watcher->setFuture(future);
}

// ---- Folder management API ----

bool FolderModel::addFolder(const QString &path)
{
    QFileInfo fi(path);
    if (!fi.exists() || !fi.isDir()) {
        return false;
    }

    const QString absPath = fi.absoluteFilePath();

    for (const FolderNode *node : m_rootNodes) {
        if (!node->isSsh && node->path == absPath) {
            return false;
        }
    }

    // Insert local folders before SSH server roots for a clean visual grouping.
    int insertRow = 0;
    while (insertRow < m_rootNodes.size() && !m_rootNodes[insertRow]->isSsh) {
        ++insertRow;
    }

    beginInsertRows(QModelIndex(), insertRow, insertRow);

    auto *node = new FolderNode();
    node->path = absPath;
    node->displayName = QDir(absPath).dirName();
    if (node->displayName.isEmpty()) {
        node->displayName = absPath;
    }
    node->parent = nullptr;
    node->rowInParent = insertRow;
    node->generation = m_nextNodeGeneration++;
    m_rootNodes.insert(insertRow, node);
    m_liveNodes.insert(node);
    reindexRoots();

    endInsertRows();
    return true;
}

bool FolderModel::addSshServer(const SshServerConfig &config)
{
    if (!config.isValid() || config.id.trimmed().isEmpty()) {
        return false;
    }

    for (const FolderNode *node : m_rootNodes) {
        if (node->isSshServerRoot && node->serverId == config.id) {
            return false;
        }
    }

    const int row = m_rootNodes.size();
    beginInsertRows(QModelIndex(), row, row);

    const QString initial = config.normalizedInitialPath();
    auto *node = new FolderNode();
    node->path = SshPath::make(config.id, initial);
    node->serverId = config.id;
    node->serverLabel = config.effectiveDisplayName();
    node->serverSummary = config.targetSummary();
    node->displayName = formatSshServerRootLabel(node->serverLabel, initial);
    node->isSsh = true;
    node->isSshServerRoot = true;
    node->parent = nullptr;
    node->rowInParent = row;
    node->generation = m_nextNodeGeneration++;
    m_rootNodes.append(node);
    m_liveNodes.insert(node);

    endInsertRows();
    return true;
}

bool FolderModel::updateSshServer(const SshServerConfig &config)
{
    if (!config.isValid() || config.id.trimmed().isEmpty()) {
        return false;
    }

    for (int i = 0; i < m_rootNodes.size(); ++i) {
        FolderNode *node = m_rootNodes[i];
        if (!node->isSshServerRoot || node->serverId != config.id) {
            continue;
        }

        const QModelIndex idx = index(i, 0);
        const QString initial = config.normalizedInitialPath();
        node->path = SshPath::make(config.id, initial);
        node->serverLabel = config.effectiveDisplayName();
        node->serverSummary = config.targetSummary();
        node->displayName = formatSshServerRootLabel(node->serverLabel, initial);
        refreshFolder(idx);
        return true;
    }
    return false;
}

bool FolderModel::removeSshServer(const QString &serverId)
{
    bool removedAny = false;
    for (int i = m_rootNodes.size() - 1; i >= 0; --i) {
        if (m_rootNodes[i]->isSsh && m_rootNodes[i]->serverId == serverId) {
            if (removeFolder(index(i, 0))) {
                removedAny = true;
            }
        }
    }
    return removedAny;
}

void FolderModel::setSshServers(const QList<SshServerConfig> &servers)
{
    // Remove existing SSH server roots, keep local folders intact.
    for (int i = m_rootNodes.size() - 1; i >= 0; --i) {
        if (m_rootNodes[i]->isSshServerRoot) {
            removeFolder(index(i, 0));
        }
    }
    for (const SshServerConfig &config : servers) {
        addSshServer(config);
    }
}

bool FolderModel::addSshFolder(const QString &sshPath, const QString &displayLabel)
{
    const SshPath::Parsed parsed = SshPath::parse(sshPath);
    if (!parsed.valid) {
        return false;
    }

    const QString normalized = SshPath::make(parsed.serverId, parsed.remotePath);
    for (const FolderNode *node : m_rootNodes) {
        if (node->isSsh && node->path == normalized) {
            return false;
        }
    }

    QString serverLabel;
    QString serverSummary;
    if (m_sshBackend) {
        SshServerConfig cfg;
        if (m_sshBackend->findServer(parsed.serverId, &cfg)) {
            serverLabel = cfg.effectiveDisplayName();
            serverSummary = cfg.targetSummary();
        }
    }
    if (serverLabel.isEmpty()) {
        serverLabel = parsed.serverId;
    }

    const int row = m_rootNodes.size();
    beginInsertRows(QModelIndex(), row, row);

    auto *node = new FolderNode();
    node->path = normalized;
    node->serverId = parsed.serverId;
    node->serverLabel = serverLabel;
    node->serverSummary = serverSummary;
    node->displayName = !displayLabel.trimmed().isEmpty()
        ? displayLabel.trimmed()
        : formatSshServerRootLabel(serverLabel, parsed.remotePath);
    node->isSsh = true;
    node->isSshServerRoot = false;
    node->parent = nullptr;
    node->rowInParent = row;
    node->generation = m_nextNodeGeneration++;
    m_rootNodes.append(node);
    m_liveNodes.insert(node);

    endInsertRows();
    return true;
}

bool FolderModel::removeFolder(const QModelIndex &index)
{
    if (!index.isValid()) {
        return false;
    }

    FolderNode *node = nodeFromIndex(index);
    if (!node || node->parent != nullptr) {
        return false;
    }

    const int row = node->rowInParent;
    if (row < 0 || row >= m_rootNodes.size()) {
        return false;
    }

    cancelWatchersForSubtree(node);

    beginRemoveRows(QModelIndex(), row, row);
    m_rootNodes.removeAt(row);
    unregisterSubtree(node);
    delete node;
    reindexRoots();
    endRemoveRows();

    return true;
}

void FolderModel::refreshFolder(const QModelIndex &index)
{
    if (!index.isValid()) {
        return;
    }

    FolderNode *node = nodeFromIndex(index);
    if (!node) {
        return;
    }

    cancelWatchersForSubtree(node);

    if (!node->children.isEmpty()) {
        beginRemoveRows(index, 0, node->children.size() - 1);
        clearChildren(node);
        endRemoveRows();
    }

    node->lastError.clear();
    node->fetched = false;
    node->fetching = false;
    node->imageCount = -1;
    node->countRequested = false;

    emit dataChanged(index, index);
}

void FolderModel::refreshAll()
{
    for (int i = 0; i < m_rootNodes.size(); ++i) {
        refreshFolder(index(i, 0));
    }
}

void FolderModel::clearAll()
{
    if (m_rootNodes.isEmpty()) {
        return;
    }

    cancelAllWatchers();

    beginResetModel();
    m_liveNodes.clear();
    qDeleteAll(m_rootNodes);
    m_rootNodes.clear();
    endResetModel();
}

void FolderModel::clearLocalFolders()
{
    for (int i = m_rootNodes.size() - 1; i >= 0; --i) {
        if (!m_rootNodes[i]->isSsh) {
            removeFolder(index(i, 0));
        }
    }
}

QString FolderModel::filePath(const QModelIndex &index) const
{
    if (!index.isValid()) {
        return QString();
    }

    FolderNode *node = nodeFromIndex(index);
    return node ? node->path : QString();
}

bool FolderModel::isRootFolder(const QModelIndex &index) const
{
    if (!index.isValid()) {
        return false;
    }

    FolderNode *node = nodeFromIndex(index);
    return node && (node->parent == nullptr);
}

bool FolderModel::isSshItem(const QModelIndex &index) const
{
    FolderNode *node = nodeFromIndex(index);
    return node && node->isSsh;
}

bool FolderModel::isSshServerRoot(const QModelIndex &index) const
{
    FolderNode *node = nodeFromIndex(index);
    return node && node->isSshServerRoot;
}

QString FolderModel::sshServerId(const QModelIndex &index) const
{
    FolderNode *node = nodeFromIndex(index);
    return node ? node->serverId : QString();
}

QString FolderModel::lastError(const QModelIndex &index) const
{
    FolderNode *node = nodeFromIndex(index);
    return node ? node->lastError : QString();
}

QModelIndex FolderModel::indexForSshServer(const QString &serverId) const
{
    for (int i = 0; i < m_rootNodes.size(); ++i) {
        if (m_rootNodes[i]->isSshServerRoot && m_rootNodes[i]->serverId == serverId) {
            return index(i, 0);
        }
    }
    return QModelIndex();
}

QStringList FolderModel::rootFolderPaths() const
{
    QStringList paths;
    paths.reserve(m_rootNodes.size());
    for (const FolderNode *node : m_rootNodes) {
        paths << node->path;
    }
    return paths;
}

QStringList FolderModel::localRootFolderPaths() const
{
    QStringList paths;
    for (const FolderNode *node : m_rootNodes) {
        if (!node->isSsh) {
            paths << node->path;
        }
    }
    return paths;
}

int FolderModel::sshServerRootCount() const
{
    int count = 0;
    for (const FolderNode *node : m_rootNodes) {
        if (node->isSshServerRoot) {
            ++count;
        }
    }
    return count;
}

void FolderModel::setRootFolders(const QStringList &paths)
{
    // Preserve SSH root nodes across local-folder reset.
    QList<FolderNode *> preservedSsh;
    for (FolderNode *node : m_rootNodes) {
        if (node->isSsh) {
            cancelWatchersForSubtree(node);
            preservedSsh.append(node);
        }
    }

    cancelAllWatchers();
    beginResetModel();

    for (FolderNode *node : m_rootNodes) {
        if (!node->isSsh) {
            unregisterSubtree(node);
            delete node;
        }
    }
    m_rootNodes.clear();

    QSet<QString> seenLocal;
    for (const QString &path : paths) {
        QFileInfo fi(path);
        if (fi.exists() && fi.isDir()) {
            const QString absPath = fi.absoluteFilePath();
            if (seenLocal.contains(absPath)) {
                continue;
            }
            seenLocal.insert(absPath);

            auto *node = new FolderNode();
            node->path = absPath;
            node->displayName = QDir(absPath).dirName();
            if (node->displayName.isEmpty()) {
                node->displayName = absPath;
            }
            node->parent = nullptr;
            node->rowInParent = m_rootNodes.size();
            node->generation = m_nextNodeGeneration++;
            m_rootNodes.append(node);
            m_liveNodes.insert(node);
        }
    }

    for (FolderNode *sshNode : preservedSsh) {
        sshNode->rowInParent = m_rootNodes.size();
        m_rootNodes.append(sshNode);
    }

    endResetModel();
}

// ---- Private helpers ----

FolderModel::FolderNode *FolderModel::nodeFromIndex(const QModelIndex &index) const
{
    if (!index.isValid()) {
        return nullptr;
    }
    return static_cast<FolderNode *>(index.internalPointer());
}

QModelIndex FolderModel::indexFromNode(FolderNode *node) const
{
    if (!node) {
        return QModelIndex();
    }

    const int row = node->rowInParent;
    return (row >= 0) ? createIndex(row, 0, node) : QModelIndex();
}

void FolderModel::populateChildren(FolderNode *node, const QStringList &subdirs)
{
    if (!node) {
        return;
    }

    if (!subdirs.isEmpty()) {
        const QModelIndex parentIndex = indexFromNode(node);
        beginInsertRows(parentIndex, 0, subdirs.size() - 1);

        for (const QString &subdir : subdirs) {
            auto *child = new FolderNode();
            child->path = subdir;
            child->isSsh = node->isSsh;
            child->isSshServerRoot = false;
            child->serverId = node->serverId;
            child->serverLabel = node->serverLabel;
            child->serverSummary = node->serverSummary;
            child->displayName = node->isSsh
                ? SshPath::fileName(subdir)
                : QDir(subdir).dirName();
            child->parent = node;
            child->rowInParent = node->children.size();
            child->generation = m_nextNodeGeneration++;
            node->children.append(child);
            m_liveNodes.insert(child);
        }

        endInsertRows();
    }

    node->fetched = true;
    node->fetching = false;
}

void FolderModel::clearChildren(FolderNode *node)
{
    for (FolderNode *child : std::as_const(node->children)) {
        unregisterSubtree(child);
    }
    qDeleteAll(node->children);
    node->children.clear();
    node->fetched = false;
    node->fetching = false;
}

void FolderModel::unregisterSubtree(FolderNode *node)
{
    if (!node) {
        return;
    }
    for (FolderNode *child : std::as_const(node->children)) {
        unregisterSubtree(child);
    }
    m_liveNodes.remove(node);
}

void FolderModel::onFetchFinished(FolderNode *node, quint64 generation, const FetchResult &result)
{
    if (!m_liveNodes.contains(node) || node->generation != generation) {
        return;
    }

    const QModelIndex idx = indexFromNode(node);
    node->imageCount = result.imageCount;
    if (!node->fetching) {
        emit dataChanged(idx, idx, {ImageCountRole, Qt::AccessibleTextRole});
        return;
    }
    if (!result.ok) {
        node->fetching = false;
        node->fetched = false;
        node->lastError = result.error;
        emit dataChanged(idx, idx);
        emit fetchFailed(idx, result.error);
        emit fetchFinished(idx);
        return;
    }

    node->lastError.clear();
    if (node->isSsh && !result.resolvedPath.isEmpty() && node->path != result.resolvedPath) {
        node->path = result.resolvedPath;
        if (node->isSshServerRoot) {
            node->displayName = formatSshServerRootLabel(
                node->serverLabel, SshPath::remotePath(node->path));
        }
    }

    populateChildren(node, result.subdirs);
    emit dataChanged(idx, idx);
    emit fetchFinished(idx);
}

void FolderModel::cancelWatchersForSubtree(FolderNode *node)
{
    if (!node) {
        return;
    }
    if (auto *watcher = m_activeWatchers.take(node)) {
        watcher->stop();
        node->fetching = false;
        node->countRequested = false;
    }
    for (FolderNode *child : node->children) {
        cancelWatchersForSubtree(child);
    }
}

void FolderModel::cancelAllWatchers()
{
    for (auto *watcher : std::as_const(m_activeWatchers)) {
        watcher->stop();
    }
    m_activeWatchers.clear();
}

void FolderModel::reindexRoots()
{
    for (int i = 0; i < m_rootNodes.size(); ++i) {
        m_rootNodes[i]->rowInParent = i;
    }
}

QString FolderModel::formatSshServerRootLabel(const QString &serverLabel,
                                              const QString &remotePath)
{
    const QString label = serverLabel.trimmed();
    const QString remote = remotePath.trimmed();
    if (remote.isEmpty()) {
        return label;
    }
    return QStringLiteral("%1 (%2)").arg(label, remote);
}
