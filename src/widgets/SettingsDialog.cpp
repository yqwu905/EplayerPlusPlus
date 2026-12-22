#include "SettingsDialog.h"
#include "VlmProviderSettingsDialog.h"
#include "services/ComparisonLinkHandler.h"
#include "services/ImageLoader.h"

#include "services/SshService.h"
#include <QSettings>
#include <QSpinBox>
#include <QtConcurrent/QtConcurrentRun>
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
        if (auto backend = imageLoader->sshBackend()) {
            auto *hint = new QLabel(tr("SSH 原图会以未加密的形式缓存在本机，按最近使用时间淘汰。"
                                       "设为 0 可停止缓存，已保存的文件需单独清理。"), cachePage);
            hint->setWordWrap(true);
            cacheLayout->addSpacing(16);
            cacheLayout->addWidget(hint);
            auto *row = new QHBoxLayout;
            auto *limit = new QSpinBox(cachePage);
            limit->setObjectName(QStringLiteral("sshCacheLimit"));
            limit->setRange(0, 100);
            limit->setSpecialValueText(tr("关闭"));
            limit->setSuffix(QStringLiteral(" GiB"));
            limit->setValue(QSettings().value(QStringLiteral("ssh/cacheGiB"), 10).toInt());
            auto *apply = new QPushButton(tr("应用上限"), cachePage);
            auto *clear = new QPushButton(tr("清理 SSH 原图"), cachePage);
            auto *feedback = new QLabel(cachePage);
            row->addWidget(new QLabel(tr("SSH 原图缓存上限"), cachePage));
            row->addWidget(limit);
            row->addWidget(apply);
            row->addWidget(clear);
            row->addStretch();
            cacheLayout->addLayout(row);
            cacheLayout->addWidget(feedback);
            connect(apply, &QPushButton::clicked, this, [backend, limit, feedback] {
                QSettings().setValue(QStringLiteral("ssh/cacheGiB"), limit->value());
                backend->originalCache().setLimit(limit->value() * (1LL << 30));
                feedback->setText(tr("已应用。新的上限将在下次写入时生效。"));
            });
            connect(clear, &QPushButton::clicked, this, [this, backend, clear, feedback] {
                clear->setEnabled(false);
                feedback->setText(tr("正在清理 SSH 原图…"));
                auto *watcher = new QFutureWatcher<RemoteImageCache::Result>(this);
                connect(watcher, &QFutureWatcher<RemoteImageCache::Result>::finished, this,
                        [clear, watcher, feedback] {
                    const auto result = watcher->result();
                    feedback->setText(tr("已清理 %1，未能删除 %2 个文件。")
                        .arg(QLocale().formattedDataSize(result.bytesRemoved)).arg(result.filesNotRemoved));
                    clear->setEnabled(true);
                    watcher->deleteLater();
                });
                watcher->setFuture(QtConcurrent::run([backend] { return backend->originalCache().clear(); }));
            });
        }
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
#if defined(Q_OS_WIN) || defined(Q_OS_LINUX)
    auto *linksPage = new QWidget(m_tabWidget);
    auto *linksLayout = new QVBoxLayout(linksPage);
    auto *hint = new QLabel(tr("将当前版本设为 imagecompare:// 链接的默认打开方式。"
                               "注册后，点击链接即可打开指定目录和图片。"), linksPage);
    hint->setWordWrap(true);
    auto *registerButton = new QPushButton(tr("注册对比链接"), linksPage);
    registerButton->setObjectName(QStringLiteral("registerComparisonLinksButton"));
    auto *result = new QLabel(linksPage);
    linksLayout->addWidget(hint);
    linksLayout->addWidget(registerButton, 0, Qt::AlignLeft);
    linksLayout->addWidget(result);
    linksLayout->addStretch();
    m_tabWidget->addTab(linksPage, tr("对比链接"));
    connect(registerButton, &QPushButton::clicked, this, [linksPage, registerButton, result] {
        registerButton->setEnabled(false);
        result->setText(tr("正在注册…"));
        auto *watcher = new QFutureWatcher<bool>(linksPage);
        connect(watcher, &QFutureWatcher<bool>::finished, linksPage, [watcher, registerButton, result] {
            registerButton->setEnabled(true);
            result->setText(watcher->result() ? tr("已注册，可点击链接打开对比。")
                                              : tr("注册失败。可将链接粘贴到左侧路径栏打开。"));
            watcher->deleteLater();
        });
        watcher->setFuture(QtConcurrent::run(&ComparisonLinkHandler::registerForCurrentUser));
    });
#endif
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
