#ifndef FOLDERPANEL_H
#define FOLDERPANEL_H

#include "utils/SshTypes.h"

#include <QWidget>

class QTreeView;
class QToolBar;
class QToolButton;
class QLineEdit;
class QLabel;
class FolderModel;
class SettingsManager;
class SshService;

/**
 * @brief Left-side folder & SSH server management panel.
 *
 * Contains a QTreeView displaying user-added local folders and SSH servers
 * with their lazily-loaded subdirectories. Supports right-click context menus
 * for Add to Compare, Export Categories, Copy Path, Refresh, Delete, and
 * SSH server actions (Edit, Jump to Remote Path, Disconnect).
 */
class FolderPanel : public QWidget
{
    Q_OBJECT

public:
    explicit FolderPanel(SettingsManager *settingsManager,
                         QWidget *parent = nullptr,
                         SshService *sshService = nullptr);
    ~FolderPanel() override;

    void setSshService(SshService *sshService);

    /**
     * @brief Get the folder model.
     */
    FolderModel *folderModel() const { return m_folderModel; }

public slots:
    void addFolderViaDialog();
    void addSshServerViaDialog();
    void importSshConfigViaDialog();
    void refreshFolders();
    void clearFolders();

signals:
    void comparisonUrlRequested(const QUrl &url);

    /**
     * @brief Emitted when a folder (local or SSH) is requested to be added to comparison.
     * @param path Absolute local path or virtual ssh:// path of the folder.
     */
    void addToCompareRequested(const QString &path);

    /**
     * @brief Emitted when the user requests exporting a folder's classification.
     * @param path Absolute local path or virtual ssh:// path of the folder.
     */
    void exportCategoriesRequested(const QString &path);

private slots:
    void onPathSubmitted();
    void onContextMenu(const QPoint &pos);

private:
    void setupUi();
    void setupConnections();
    void connectSshService();
    void openSshServerDialog(int initialTab);
    enum class ServerAction { Edit, Duplicate };
    void editSshServerViaDialog(const QString &serverId, ServerAction action);
    void openRemoteDirectoryForServer(const QString &serverId);
    void saveFolderList();
    void restoreFolderList();
    void restoreSshServers();
    void syncRootList();

    QTreeView *m_treeView = nullptr;
    QToolBar *m_toolBar = nullptr;
    QLineEdit *m_pathInput = nullptr;
    QToolButton *m_addSshButton = nullptr;
    QLabel *m_statusLabel = nullptr;
    FolderModel *m_folderModel = nullptr;
    SettingsManager *m_settingsManager = nullptr;
    SshService *m_sshService = nullptr;
};

#endif // FOLDERPANEL_H
