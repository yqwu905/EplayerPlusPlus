#ifndef FOLDERMODEL_H
#define FOLDERMODEL_H

#include "utils/SshTypes.h"

#include <QAbstractItemModel>
#include <QDir>
#include <QFileIconProvider>
#include <QFutureWatcher>
#include <QList>
#include <QMap>
#include <QSet>
#include <QStringList>

#include <memory>

class SshBackend;
class SshService;

/**
 * @brief Tree model for managing user-added local folders and SSH servers/directories.
 *
 * Top-level items are user-added local root folders and configured SSH servers.
 * Expanding any folder lazily loads its immediate subdirectories in a background
 * thread (via FileUtils for local folders or SshBackend/SFTP for SSH servers).
 */
class FolderModel : public QAbstractItemModel
{
    Q_OBJECT

public:
    enum Roles {
        PathRole = Qt::UserRole + 1,
        IsRootRole,
        IsSshRole,
        IsSshServerRootRole,
        ServerIdRole,
        LastErrorRole,
        ImageCountRole
    };

    explicit FolderModel(QObject *parent = nullptr);
    ~FolderModel() override;

    void setSshService(SshService *sshService);
    void setSshBackend(std::shared_ptr<SshBackend> sshBackend);

    // ---- QAbstractItemModel interface ----
    QModelIndex index(int row, int column, const QModelIndex &parent = QModelIndex()) const override;
    QModelIndex parent(const QModelIndex &child) const override;
    int rowCount(const QModelIndex &parent = QModelIndex()) const override;
    int columnCount(const QModelIndex &parent = QModelIndex()) const override;
    QVariant data(const QModelIndex &index, int role = Qt::DisplayRole) const override;
    bool hasChildren(const QModelIndex &parent = QModelIndex()) const override;
    bool canFetchMore(const QModelIndex &parent) const override;
    void fetchMore(const QModelIndex &parent) override;

    // Fill available background slots without expanding folders or inserting children.
    void requestImageCounts(const QModelIndexList &visibleRows);

    // ---- Local folder management API ----

    /**
     * @brief Add a local root folder to the model.
     * @param path Absolute path to the folder.
     * @return true if added successfully, false if already exists or invalid.
     */
    bool addFolder(const QString &path);

    /**
     * @brief Remove a root folder or SSH server from the model.
     * @param index Model index of the root item to remove.
     * @return true if removed successfully.
     */
    bool removeFolder(const QModelIndex &index);

    /**
     * @brief Refresh a specific folder (re-scan subdirectories).
     * @param index Model index of the folder to refresh.
     */
    void refreshFolder(const QModelIndex &index);

    /**
     * @brief Refresh all root folders.
     */
    void refreshAll();

    /**
     * @brief Remove all root items (local folders and SSH roots).
     */
    void clearAll();

    /**
     * @brief Remove only local root folders, preserving SSH server entries.
     */
    void clearLocalFolders();

    // ---- SSH server / remote directory API ----

    bool addSshServer(const SshServerConfig &config);
    bool updateSshServer(const SshServerConfig &config);
    bool removeSshServer(const QString &serverId);
    void setSshServers(const QList<SshServerConfig> &servers);
    bool addSshFolder(const QString &sshPath, const QString &displayLabel = QString());

    /**
     * @brief Get the absolute local path or virtual `ssh://` path for a model index.
     */
    QString filePath(const QModelIndex &index) const;

    /**
     * @brief Check if the given index is a root-level item.
     */
    bool isRootFolder(const QModelIndex &index) const;

    bool isSshItem(const QModelIndex &index) const;
    bool isSshServerRoot(const QModelIndex &index) const;
    QString sshServerId(const QModelIndex &index) const;
    QString lastError(const QModelIndex &index) const;
    QModelIndex indexForSshServer(const QString &serverId) const;

    /**
     * @brief Get the list of all root paths (local folders + SSH roots).
     */
    QStringList rootFolderPaths() const;

    /**
     * @brief Get only local root folder paths (for persisting local folders).
     */
    QStringList localRootFolderPaths() const;

    int sshServerRootCount() const;

    /**
     * @brief Set local root folders from a list (used for restoring from settings).
     * Preserves any existing SSH server roots.
     */
    void setRootFolders(const QStringList &paths);

signals:
    /**
     * @brief Emitted when a folder is requested to be added to comparison.
     * @param path Absolute local path or virtual ssh:// path of the folder.
     */
    void addToCompareRequested(const QString &path);

    /**
     * @brief Emitted when async fetch starts for a folder.
     */
    void fetchStarted(const QModelIndex &index);

    /**
     * @brief Emitted when async fetch completes for a folder.
     */
    void fetchFinished(const QModelIndex &index);

    /**
     * @brief Emitted when an async remote fetch fails with an error message.
     */
    void fetchFailed(const QModelIndex &index, const QString &errorMessage);

private:
    class ListingWatcher;

    struct FetchResult
    {
        QStringList subdirs;
        QString resolvedPath;
        QString error;
        int imageCount = -1;
        bool ok = true;
    };

    struct FolderNode
    {
        QString path;           // Local absolute path or ssh://<serverId>/<remotePath>
        QString displayName;    // Display label
        QString serverId;       // Non-empty for SSH items
        QString serverLabel;    // Server display name for SSH server roots
        QString serverSummary;  // e.g., user@host:port for tooltip
        QString lastError;      // Last remote fetch error (if any)
        bool isSsh = false;
        bool isSshServerRoot = false;
        FolderNode *parent = nullptr;
        int rowInParent = -1;
        quint64 generation = 0;
        QList<FolderNode *> children;
        bool fetched = false;   // Whether subdirectories have been loaded
        bool fetching = false;  // Whether the view requested the children
        int imageCount = -1;
        bool countRequested = false;

        ~FolderNode() { qDeleteAll(children); }
    };

    QList<FolderNode *> m_rootNodes;
    QSet<FolderNode *> m_liveNodes;
    QFileIconProvider m_iconProvider;
    std::shared_ptr<SshBackend> m_sshBackend;

    FolderNode *nodeFromIndex(const QModelIndex &index) const;
    QModelIndex indexFromNode(FolderNode *node) const;
    void populateChildren(FolderNode *node, const QStringList &subdirs);
    void clearChildren(FolderNode *node);
    void unregisterSubtree(FolderNode *node);

    void startListing(FolderNode *node);
    void onFetchFinished(FolderNode *node, quint64 generation, const FetchResult &result);
    void cancelAllWatchers();
    void cancelWatchersForSubtree(FolderNode *node);
    void reindexRoots();
    static QString formatSshServerRootLabel(const QString &serverLabel, const QString &remotePath);

    QMap<FolderNode *, ListingWatcher *> m_activeWatchers;
    quint64 m_nextNodeGeneration = 1;
};

#endif // FOLDERMODEL_H
