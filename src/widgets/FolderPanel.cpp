#include "FolderPanel.h"

#include "models/FolderModel.h"
#include "services/SettingsManager.h"
#include "services/SshService.h"
#include "styles/FluentStyle.h"
#include "widgets/SshServerDialog.h"

#include <QAbstractItemModel>
#include <QAction>
#include <QApplication>
#include <QClipboard>
#include <QDir>
#include <QFileDialog>
#include <QGuiApplication>
#include <QHBoxLayout>
#include <QInputDialog>
#include <QLabel>
#include <QLineEdit>
#include <QMenu>
#include <QMessageBox>
#include <QPainter>
#include <QSizePolicy>
#include <QStyledItemDelegate>
#include <QTimer>
#include <QToolBar>
#include <QToolButton>
#include <QTreeView>
#include <QVBoxLayout>

namespace
{
class FolderTreeView final : public QTreeView
{
public:
    FolderTreeView(FolderModel *model, QWidget *parent)
        : QTreeView(parent)
    {
        setModel(model);
        m_countTimer.setSingleShot(true);
        connect(&m_countTimer, &QTimer::timeout, this, [this, model] {
            if (!isVisible()) {
                return;
            }
            const QRect visible = viewport()->rect();
            QModelIndexList rows;
            auto row = indexAt(visible.topLeft());
            while (row.isValid() && visualRect(row).intersects(visible)) {
                rows.append(row);
                row = indexBelow(row);
            }
            model->requestImageCounts(rows);
        });
        // A completed count can be off-screen and cause no repaint.
        connect(model, &FolderModel::dataChanged, this, [this] { m_countTimer.start(0); });
    }

protected:
    void paintEvent(QPaintEvent *event) override
    {
        QTreeView::paintEvent(event);
        if (!m_countTimer.isActive()) {
            m_countTimer.start(50);
        }
    }

private:
    QTimer m_countTimer;
};

class FolderDelegate final : public QStyledItemDelegate
{
public:
    using QStyledItemDelegate::QStyledItemDelegate;

    void paint(QPainter *painter, const QStyleOptionViewItem &option,
               const QModelIndex &index) const override
    {
        const QVariant count = index.data(FolderModel::ImageCountRole);
        if (!count.isValid()) {
            QStyledItemDelegate::paint(painter, option, index);
            return;
        }

        QStyleOptionViewItem item(option);
        initStyleOption(&item, index);
        QStyle *style = item.widget ? item.widget->style() : QApplication::style();
        const QRect textRect = style->subElementRect(QStyle::SE_ItemViewItemText, &item, item.widget);
        const QString label = FolderPanel::tr("%1 张").arg(count.toInt());
        const int labelWidth = item.fontMetrics.horizontalAdvance(label);
        // Keep the full-row hover/selection background while eliding just the name.
        item.text = item.fontMetrics.elidedText(item.text, item.textElideMode,
                                                qMax(0, textRect.width() - labelWidth - 16));
        style->drawControl(QStyle::CE_ItemViewItem, &item, painter, item.widget);
        painter->save();
        painter->setFont(item.font);
        painter->setPen(item.palette.color(QPalette::ButtonText));
        painter->drawText(textRect.adjusted(0, 0, -4, 0), Qt::AlignVCenter | Qt::AlignRight, label);
        painter->restore();
    }
};
}

FolderPanel::FolderPanel(SettingsManager *settingsManager,
                         QWidget *parent,
                         SshService *sshService)
    : QWidget(parent)
    , m_settingsManager(settingsManager)
    , m_sshService(sshService)
{
    m_folderModel = new FolderModel(this);

    setupUi();
    setupConnections();
    restoreFolderList();
    if (m_sshService) {
        connectSshService();
        restoreSshServers();
    }
}

FolderPanel::~FolderPanel() = default;

void FolderPanel::setSshService(SshService *sshService)
{
    if (m_sshService == sshService) {
        return;
    }
    if (m_sshService) {
        disconnect(m_sshService, nullptr, this, nullptr);
    }
    m_sshService = sshService;
    m_folderModel->setSshService(m_sshService);
    if (m_sshService) {
        connectSshService();
        restoreSshServers();
    } else {
        m_folderModel->setSshServers({});
        syncRootList();
    }
}

void FolderPanel::setupUi()
{
    auto *layout = new QVBoxLayout(this);
    layout->setContentsMargins(16, 16, 16, 12);
    layout->setSpacing(10);

    setObjectName(QStringLiteral("folderPanelRoot"));
    setStyleSheet(
        "QWidget#folderPanelRoot { background-color: palette(base); border: 1px solid palette(mid); border-radius: 8px; }"
        "QLabel#folderTitle { color: palette(window-text); font-size: 15px; font-weight: 700; border: none; background: transparent; }"
        "QLabel#folderSubtitle { color: palette(button-text); font-size: 11px; border: none; background: transparent; }"
        "QTreeView#folderTreeView { background-color: palette(base); border: none; padding: 2px; outline: none; }"
        "QTreeView#folderTreeView::item { padding: 3px 6px; border-radius: 5px; min-height: 24px; color: palette(window-text); }"
        "QTreeView#folderTreeView::item:hover { background-color: palette(light); }"
        "QTreeView#folderTreeView::item:selected { background-color: palette(midlight); color: palette(window-text); }"
        "QLineEdit#folderPathInput { background-color: palette(alternate-base); border: 1px solid palette(mid); border-radius: 6px; padding: 5px 8px; color: palette(window-text); }"
        "QLineEdit#folderPathInput:focus { background-color: palette(base); border-color: #0078D4; }"
        "QToolButton#addSshServerButton { background-color: palette(alternate-base); border: 1px solid palette(mid); border-radius: 6px; padding: 4px 8px; color: palette(window-text); font-size: 12px; }"
        "QToolButton#addSshServerButton:hover { background-color: palette(light); border-color: #0078D4; }"
        "QToolButton#addSshServerButton:pressed { background-color: palette(midlight); }"
        "QLabel#folderStatusLabel { color: palette(button-text); font-size: 11px; border: none; background: transparent; }");

    // ---- Toolbar retained for command actions, hidden visually in the new shell ----
    m_toolBar = new QToolBar(this);
    m_toolBar->setVisible(false);
    m_toolBar->setIconSize(QSize(16, 16));
    m_toolBar->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
    m_toolBar->setStyleSheet(
        "QToolBar { background-color: palette(window); border: none; "
        "border-bottom: 1px solid palette(mid); padding: 4px 8px; spacing: 4px; }");

    QAction *addAction = m_toolBar->addAction(
        FluentStyle::icon(FluentStyle::Icon::FolderAdd), tr("添加"));
    addAction->setToolTip(tr("Add a folder to the list"));

    QAction *addSshAction = m_toolBar->addAction(
        FluentStyle::icon(FluentStyle::Icon::ServerAdd), tr("添加 SSH"));
    addSshAction->setToolTip(tr("添加 SSH 服务器（手动输入或从 SSH Config 导入）"));

    m_toolBar->addSeparator();

    QAction *refreshAction = m_toolBar->addAction(
        FluentStyle::icon(FluentStyle::Icon::Refresh), tr("刷新"));
    refreshAction->setToolTip(tr("Refresh all folders"));

    QAction *clearAction = m_toolBar->addAction(
        FluentStyle::icon(FluentStyle::Icon::Clear), tr("清空"));
    clearAction->setToolTip(tr("Remove all folders"));

    connect(addAction, &QAction::triggered, this, &FolderPanel::addFolderViaDialog);
    connect(addSshAction, &QAction::triggered, this, &FolderPanel::addSshServerViaDialog);
    connect(refreshAction, &QAction::triggered, this, &FolderPanel::refreshFolders);
    connect(clearAction, &QAction::triggered, this, &FolderPanel::clearFolders);

    // ---- Path Input + Quick SSH Button ----
    auto *inputRow = new QHBoxLayout();
    inputRow->setContentsMargins(0, 0, 0, 0);
    inputRow->setSpacing(6);

    m_pathInput = new QLineEdit(this);
    m_pathInput->setObjectName(QStringLiteral("folderPathInput"));
    m_pathInput->setPlaceholderText(tr("输入本地路径或 ssh://服务器/目录 后按 Enter"));
    m_pathInput->setClearButtonEnabled(true);
    m_pathInput->setMinimumHeight(30);
    m_pathInput->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    inputRow->addWidget(m_pathInput, 1);

    m_addSshButton = new QToolButton(this);
    m_addSshButton->setObjectName(QStringLiteral("addSshServerButton"));
    m_addSshButton->setIcon(FluentStyle::icon(FluentStyle::Icon::ServerAdd));
    m_addSshButton->setIconSize(QSize(15, 15));
    m_addSshButton->setText(tr("SSH"));
    m_addSshButton->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
    m_addSshButton->setToolTip(tr("添加 SSH 服务器（支持手动输入或从 SSH Config 导入）"));
    m_addSshButton->setMinimumHeight(30);
    m_addSshButton->setCursor(Qt::PointingHandCursor);
    inputRow->addWidget(m_addSshButton);

    layout->addLayout(inputRow);

    // ---- Tree View ----
    m_treeView = new FolderTreeView(m_folderModel, this);
    m_treeView->setObjectName(QStringLiteral("folderTreeView"));
    m_treeView->setItemDelegate(new FolderDelegate(m_treeView));
    m_treeView->setHeaderHidden(true);
    m_treeView->setUniformRowHeights(true);
    m_treeView->setContextMenuPolicy(Qt::CustomContextMenu);
    m_treeView->setSelectionMode(QAbstractItemView::SingleSelection);
    m_treeView->setAnimated(true);
    m_treeView->setExpandsOnDoubleClick(true);
    m_treeView->setIndentation(20);
    m_treeView->setRootIsDecorated(true);

    layout->addWidget(m_treeView);

    m_statusLabel = new QLabel(this);
    m_statusLabel->setObjectName(QStringLiteral("folderStatusLabel"));
    layout->addWidget(m_statusLabel);
}

void FolderPanel::setupConnections()
{
    connect(m_treeView, &QTreeView::customContextMenuRequested,
            this, &FolderPanel::onContextMenu);

    connect(m_folderModel, &FolderModel::addToCompareRequested,
            this, &FolderPanel::addToCompareRequested);
    connect(m_folderModel, &QAbstractItemModel::rowsInserted,
            this, &FolderPanel::syncRootList);
    connect(m_folderModel, &QAbstractItemModel::rowsRemoved,
            this, &FolderPanel::syncRootList);
    connect(m_folderModel, &QAbstractItemModel::modelReset,
            this, &FolderPanel::syncRootList);

    connect(m_folderModel, &FolderModel::fetchStarted,
            this, [this](const QModelIndex &index) {
        if (m_statusLabel && m_folderModel->isSshItem(index)) {
            m_statusLabel->setText(tr("● 正在连接并读取远程目录…"));
            m_statusLabel->setToolTip(QString());
        }
    });
    connect(m_folderModel, &FolderModel::fetchFinished,
            this, [this](const QModelIndex &index) {
        if (m_folderModel->lastError(index).isEmpty()) {
            syncRootList();
        }
    });
    connect(m_folderModel, &FolderModel::fetchFailed,
            this, [this](const QModelIndex &index, const QString &errorMessage) {
        if (m_treeView && index.isValid()) {
            m_treeView->collapse(index);
        }
        if (m_statusLabel) {
            m_statusLabel->setText(tr("⚠ %1").arg(errorMessage));
            m_statusLabel->setToolTip(errorMessage);
        }
    });

    connect(m_pathInput, &QLineEdit::returnPressed,
            this, &FolderPanel::onPathSubmitted);
    connect(m_addSshButton, &QToolButton::clicked,
            this, &FolderPanel::addSshServerViaDialog);
}

void FolderPanel::connectSshService()
{
    if (!m_sshService) {
        return;
    }
    m_folderModel->setSshService(m_sshService);
    connect(m_sshService, &SshService::serverAdded,
            this, [this](const SshServerConfig &config) {
        m_folderModel->addSshServer(config);
        syncRootList();
    });
    connect(m_sshService, &SshService::serverUpdated,
            this, [this](const SshServerConfig &config) {
        m_folderModel->updateSshServer(config);
        syncRootList();
    });
    connect(m_sshService, &SshService::serverRemoved,
            this, [this](const QString &serverId) {
        m_folderModel->removeSshServer(serverId);
        syncRootList();
    });
}

void FolderPanel::addFolderViaDialog()
{
    QString dir = QFileDialog::getExistingDirectory(
        this,
        tr("选择文件夹"),
        QString(),
        QFileDialog::ShowDirsOnly | QFileDialog::DontResolveSymlinks
    );

    if (dir.isEmpty()) {
        return;
    }

    if (m_folderModel->addFolder(dir)) {
        saveFolderList();
        syncRootList();
    }
}

void FolderPanel::addSshServerViaDialog()
{
    openSshServerDialog(static_cast<int>(SshServerDialog::ManualTab));
}

void FolderPanel::importSshConfigViaDialog()
{
    openSshServerDialog(static_cast<int>(SshServerDialog::ImportTab));
}

void FolderPanel::openSshServerDialog(int initialTab)
{
    SshServerDialog dialog(m_sshService, this,
                           static_cast<SshServerDialog::TabIndex>(initialTab));
    if (dialog.exec() != QDialog::Accepted) {
        return;
    }

    const QList<SshServerConfig> servers = dialog.resultServers();
    if (servers.isEmpty()) {
        return;
    }

    QList<SshServerConfig> added;
    if (m_sshService) {
        added = m_sshService->addServers(servers);
    } else {
        for (const SshServerConfig &cfg : servers) {
            if (m_folderModel->addSshServer(cfg)) {
                added.append(cfg);
            }
        }
        syncRootList();
    }

    // Auto-expand when adding a single server so the user immediately browses its directories.
    if (added.size() == 1 && m_treeView) {
        const QModelIndex idx = m_folderModel->indexForSshServer(added.first().id);
        if (idx.isValid()) {
            m_treeView->setCurrentIndex(idx);
            m_treeView->expand(idx);
        }
    }
}

void FolderPanel::editSshServerViaDialog(const QString &serverId)
{
    if (!m_sshService || serverId.isEmpty()) {
        return;
    }

    SshServerConfig existing;
    if (!m_sshService->findServer(serverId, &existing)) {
        return;
    }

    SshServerDialog dialog(m_sshService, existing, this);
    if (dialog.exec() != QDialog::Accepted) {
        return;
    }

    const QList<SshServerConfig> results = dialog.resultServers();
    if (!results.isEmpty()) {
        m_sshService->updateServer(results.first());
    }
}

void FolderPanel::openRemoteDirectoryForServer(const QString &serverId)
{
    if (!m_sshService || serverId.isEmpty()) {
        return;
    }

    SshServerConfig cfg;
    if (!m_sshService->findServer(serverId, &cfg)) {
        return;
    }

    const QModelIndex serverIdx = m_folderModel->indexForSshServer(serverId);
    const QString currentRemote = serverIdx.isValid()
        ? SshPath::remotePath(m_folderModel->filePath(serverIdx))
        : cfg.normalizedInitialPath();

    bool ok = false;
    const QString entered = QInputDialog::getText(
        this,
        tr("打开远程目录"),
        tr("请输入服务器“%1”上的目录路径（如 ~、/ 或 /data/images）：")
            .arg(cfg.effectiveDisplayName()),
        QLineEdit::Normal,
        currentRemote,
        &ok);
    if (!ok || entered.trimmed().isEmpty()) {
        return;
    }

    cfg.initialPath = SshPath::normalizeRemotePath(entered);
    if (m_sshService->updateServer(cfg)) {
        const QModelIndex updatedIdx = m_folderModel->indexForSshServer(serverId);
        if (updatedIdx.isValid() && m_treeView) {
            m_treeView->setCurrentIndex(updatedIdx);
            m_treeView->expand(updatedIdx);
        }
    }
}

void FolderPanel::refreshFolders()
{
    m_folderModel->refreshAll();
}

void FolderPanel::onPathSubmitted()
{
    if (!m_pathInput) {
        return;
    }

    const QString inputPath = m_pathInput->text().trimmed();
    if (inputPath.isEmpty()) {
        return;
    }

    if (SshPath::isSshPath(inputPath)) {
        const SshPath::Parsed parsed = SshPath::parse(inputPath);
        if (parsed.valid && m_sshService) {
            SshServerConfig cfg;
            if (m_sshService->findServerByNameOrHost(parsed.serverId, &cfg)) {
                const QString canonical = SshPath::make(cfg.id, parsed.remotePath);
                if (m_folderModel->addSshFolder(canonical)) {
                    syncRootList();
                    m_pathInput->clear();
                }
                return;
            }
        }
        if (m_statusLabel) {
            m_statusLabel->setText(tr("⚠ 未找到匹配的 SSH 服务器，请先点击 SSH 按钮添加"));
        }
        return;
    }

    if (m_folderModel->addFolder(inputPath)) {
        saveFolderList();
        syncRootList();
        m_pathInput->clear();
    }
}

void FolderPanel::clearFolders()
{
    if (m_folderModel->rootFolderPaths().isEmpty()) {
        return;
    }

    QMessageBox::StandardButton reply = QMessageBox::question(
        this,
        tr("Clear All Folders"),
        tr("Are you sure you want to remove all folders?"),
        QMessageBox::Yes | QMessageBox::No,
        QMessageBox::No
    );

    if (reply == QMessageBox::Yes) {
        m_folderModel->clearAll();
        if (m_sshService) {
            m_sshService->clearServers();
        }
        saveFolderList();
        syncRootList();
    }
}

void FolderPanel::onContextMenu(const QPoint &pos)
{
    const QModelIndex index = m_treeView->indexAt(pos);
    QMenu contextMenu(this);

    if (!index.isValid()) {
        QAction *addLocalAction = contextMenu.addAction(tr("添加本地文件夹…"));
        connect(addLocalAction, &QAction::triggered, this, &FolderPanel::addFolderViaDialog);

        QAction *addSshAction = contextMenu.addAction(tr("添加 SSH 服务器…"));
        connect(addSshAction, &QAction::triggered, this, &FolderPanel::addSshServerViaDialog);

        QAction *importSshAction = contextMenu.addAction(tr("从 SSH Config 导入…"));
        connect(importSshAction, &QAction::triggered, this, &FolderPanel::importSshConfigViaDialog);

        contextMenu.exec(m_treeView->viewport()->mapToGlobal(pos));
        return;
    }

    const QString path = m_folderModel->filePath(index);
    const bool isRoot = m_folderModel->isRootFolder(index);
    const bool isSsh = m_folderModel->isSshItem(index);
    const bool isSshServerRoot = m_folderModel->isSshServerRoot(index);
    const QString serverId = m_folderModel->sshServerId(index);

    // "Add to Compare" — available for any local or SSH folder
    QAction *addToCompareAction = contextMenu.addAction(tr("Add to Compare"));
    connect(addToCompareAction, &QAction::triggered, this, [this, path]() {
        emit addToCompareRequested(path);
    });

    // "Export Categories" — available for any folder
    QAction *exportAction = contextMenu.addAction(tr("导出分类…"));
    connect(exportAction, &QAction::triggered, this, [this, path]() {
        emit exportCategoriesRequested(path);
    });

    // "Copy Path" — available for any folder
    QAction *copyPathAction = contextMenu.addAction(tr("复制路径"));
    copyPathAction->setObjectName(QStringLiteral("copyFolderPathAction"));
    copyPathAction->setEnabled(!path.isEmpty());
    const QString copyText = isSsh
        ? SshPath::displayLocation(path, m_sshService ? m_sshService->serverDisplayName(serverId) : QString())
        : QDir::toNativeSeparators(path);
    connect(copyPathAction, &QAction::triggered, this, [copyText]() {
        if (copyText.isEmpty()) {
            return;
        }
        if (QClipboard *clipboard = QGuiApplication::clipboard()) {
            clipboard->setText(copyText);
        }
    });

    if (isSshServerRoot && m_sshService) {
        contextMenu.addSeparator();

        QAction *jumpDirAction = contextMenu.addAction(tr("打开指定远程目录…"));
        connect(jumpDirAction, &QAction::triggered, this, [this, serverId]() {
            openRemoteDirectoryForServer(serverId);
        });

        QAction *editServerAction = contextMenu.addAction(tr("编辑 SSH 服务器…"));
        connect(editServerAction, &QAction::triggered, this, [this, serverId]() {
            editSshServerViaDialog(serverId);
        });

        QAction *disconnectAction = contextMenu.addAction(tr("断开连接"));
        connect(disconnectAction, &QAction::triggered, this, [this, serverId, index]() {
            if (m_sshService) {
                m_sshService->disconnectServer(serverId);
            }
            if (m_treeView && index.isValid()) {
                m_treeView->collapse(index);
            }
            m_folderModel->refreshFolder(index);
            syncRootList();
        });
    }

    contextMenu.addSeparator();

    // "Refresh" — available for any folder
    QAction *refreshAction = contextMenu.addAction(tr("Refresh"));
    connect(refreshAction, &QAction::triggered, this, [this, index]() {
        const bool wasExpanded = m_treeView && m_treeView->isExpanded(index);
        m_folderModel->refreshFolder(index);
        if (wasExpanded && m_treeView) {
            m_treeView->expand(index);
            m_folderModel->fetchMore(index);
        }
    });

    // "Delete" — only for root items
    if (isRoot) {
        QAction *deleteAction = contextMenu.addAction(tr("Delete"));
        connect(deleteAction, &QAction::triggered, this, [this, index, isSshServerRoot, serverId]() {
            if (isSshServerRoot && m_sshService) {
                m_sshService->removeServer(serverId);
            } else {
                m_folderModel->removeFolder(index);
                saveFolderList();
                syncRootList();
            }
        });
    }

    contextMenu.exec(m_treeView->viewport()->mapToGlobal(pos));
}

void FolderPanel::saveFolderList()
{
    if (m_settingsManager) {
        m_settingsManager->saveFolderList(m_folderModel->localRootFolderPaths());
    }
}

void FolderPanel::restoreFolderList()
{
    if (m_settingsManager) {
        QStringList folders = m_settingsManager->loadFolderList();
        m_folderModel->setRootFolders(folders);
        syncRootList();
    }
}

void FolderPanel::restoreSshServers()
{
    if (m_sshService) {
        m_folderModel->setSshServers(m_sshService->servers());
        syncRootList();
    }
}

void FolderPanel::syncRootList()
{
    if (!m_statusLabel) {
        return;
    }

    const int localCount = m_folderModel->localRootFolderPaths().size();
    const int sshCount = m_folderModel->sshServerRootCount();
    m_statusLabel->setToolTip(QString());
    if (sshCount > 0) {
        m_statusLabel->setText(
            tr("● 已选 %1 个文件夹 · %2 个 SSH 服务器").arg(localCount).arg(sshCount));
    } else {
        m_statusLabel->setText(tr("● 已选 %1 个文件夹").arg(localCount));
    }
}
