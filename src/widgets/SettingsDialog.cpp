#include "SettingsDialog.h"
#include "VlmProviderSettingsDialog.h"
#include "services/ImageLoader.h"

#include <QFutureWatcher>
#include <QHBoxLayout>
#include <QLabel>
#include <QLocale>
#include <QPushButton>
#include <QTabWidget>
#include <QVBoxLayout>

SettingsDialog::SettingsDialog(SettingsManager *settingsManager,
                               QWidget *parent, ImageLoader *imageLoader)
    : QDialog(parent)
{
    setObjectName(QStringLiteral("settingsDialog"));
    setWindowTitle(tr("设置"));
    resize(780, 520);
    setModal(true);

    auto *root = new QVBoxLayout(this);
    root->setContentsMargins(16, 16, 16, 16);
    root->setSpacing(12);

    m_tabWidget = new QTabWidget(this);
    m_tabWidget->setObjectName(QStringLiteral("settingsTabWidget"));
    m_vlmPage = new VlmProviderSettingsDialog(settingsManager, m_tabWidget, true);
    m_vlmPage->setObjectName(QStringLiteral("settingsVlmPage"));
    m_tabWidget->addTab(m_vlmPage, tr("VLM"));
    if (imageLoader) {
        auto *cachePage = new QWidget(m_tabWidget);
        auto *cacheLayout = new QVBoxLayout(cachePage);
        auto *description = new QLabel(tr("删除保存在本机的图片缩略图缓存。再次浏览时会按需生成。"), cachePage);
        description->setWordWrap(true);
        auto *clearButton = new QPushButton(tr("清理缓存"), cachePage);
        clearButton->setObjectName(QStringLiteral("clearDiskThumbnailCacheButton"));
        auto *status = new QLabel(cachePage);
        status->setWordWrap(true);
        cacheLayout->addWidget(description);
        cacheLayout->addWidget(clearButton, 0, Qt::AlignLeft);
        cacheLayout->addWidget(status);
        cacheLayout->addStretch();
        m_tabWidget->addTab(cachePage, tr("缓存"));

        connect(clearButton, &QPushButton::clicked, this, [this, imageLoader, clearButton, status] {
            clearButton->setEnabled(false);
            status->setText(tr("正在清理缓存…"));
            auto *watcher = new QFutureWatcher<ImageLoader::DiskCacheClearResult>(this);
            connect(watcher, &QFutureWatcher<ImageLoader::DiskCacheClearResult>::finished, this,
                    [this, watcher, clearButton, status] {
                const auto result = watcher->result();
                const auto size = QLocale().formattedDataSize(result.bytesRemoved);
                status->setText(result.filesNotRemoved == 0 ? tr("已清理 %1。").arg(size)
                    : tr("已清理 %1，另有 %2 个缓存文件无法删除。").arg(size).arg(result.filesNotRemoved));
                clearButton->setEnabled(true);
                watcher->deleteLater();
            });
            watcher->setFuture(imageLoader->clearDiskThumbnailCache());
        });
    }
    root->addWidget(m_tabWidget, 1);

    auto *buttons = new QHBoxLayout();
    buttons->addStretch();
    m_saveButton = new QPushButton(tr("保存"), this);
    m_saveButton->setObjectName(QStringLiteral("settingsSaveButton"));
    m_cancelButton = new QPushButton(tr("取消"), this);
    m_cancelButton->setObjectName(QStringLiteral("settingsCancelButton"));
    m_saveButton->setEnabled(m_vlmPage ? m_vlmPage->settingsValid() : true);
    buttons->addWidget(m_saveButton);
    buttons->addWidget(m_cancelButton);
    root->addLayout(buttons);

    connect(m_saveButton, &QPushButton::clicked,
            this, &SettingsDialog::saveAndAccept);
    connect(m_cancelButton, &QPushButton::clicked,
            this, &QDialog::reject);
    if (m_vlmPage) {
        connect(m_vlmPage, &VlmProviderSettingsDialog::settingsValidityChanged,
                m_saveButton, &QPushButton::setEnabled);
    }
}

SettingsDialog::~SettingsDialog() = default;

void SettingsDialog::setCurrentTab(Tab tab)
{
    if (!m_tabWidget) {
        return;
    }
    m_tabWidget->setCurrentIndex(static_cast<int>(tab));
}

void SettingsDialog::saveAndAccept()
{
    if (m_vlmPage && !m_vlmPage->saveSettings()) {
        return;
    }
    accept();
}
