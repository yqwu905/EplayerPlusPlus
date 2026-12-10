#include "UpdateDialog.h"

#include <QCoreApplication>
#include <QDesktopServices>
#include <QDialogButtonBox>
#include <QDir>
#include <QFile>
#include <QFileDialog>
#include <QFileInfo>
#include <QLabel>
#include <QPlainTextEdit>
#include <QProgressBar>
#include <QPushButton>
#include <QSaveFile>
#include <QScopedValueRollback>
#include <QSettings>
#include <QStandardPaths>
#include <QSysInfo>
#include <QTemporaryDir>
#include <QTimer>
#include <QVBoxLayout>

#include <chrono>

#ifdef Q_OS_WIN
#include <QtCore/qt_windows.h>
#include <shellapi.h>
#endif

namespace
{
const QUrl releasesPage(QStringLiteral("https://github.com/yqwu905/EplayerPlusPlus/releases"));

#ifdef Q_OS_WIN
bool isInstalledCopy()
{
    const QString currentDir = QFileInfo(QCoreApplication::applicationDirPath()).canonicalFilePath();
    if (currentDir.isEmpty()) {
        return false;
    }

    // AppId of the existing Inno Setup package. The path distinguishes an
    // installed copy from a portable ZIP running alongside it.
    const QString uninstallKey = QStringLiteral(
        "\\SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\Uninstall\\"
        "{E09282BF-72E4-428D-9293-D7AE12C21753}_is1");
    for (const auto &root : {QStringLiteral("HKEY_LOCAL_MACHINE"), QStringLiteral("HKEY_CURRENT_USER")}) {
        for (const auto format : {QSettings::Registry64Format, QSettings::Registry32Format}) {
            const QSettings registry(root + uninstallKey, format);
            for (const auto &key : {QStringLiteral("InstallLocation"), QStringLiteral("Inno Setup: App Path")}) {
                const QString recorded = registry.value(key).toString();
                if (!recorded.isEmpty() &&
                    QFileInfo(recorded).canonicalFilePath().compare(currentDir, Qt::CaseInsensitive) == 0) {
                    return true;
                }
            }
        }
    }
    return false;
}
#endif

UpdatePackage packageForThisApp()
{
    if (QSysInfo::buildCpuArchitecture() != QStringLiteral("x86_64")) {
        return UpdatePackage::Unsupported;
    }
#if defined(Q_OS_WIN)
    return isInstalledCopy() ? UpdatePackage::WindowsInstaller : UpdatePackage::WindowsPortable;
#elif defined(Q_OS_MACOS)
    return UpdatePackage::Mac;
#elif defined(Q_OS_LINUX)
    return UpdatePackage::Linux;
#else
    return UpdatePackage::Unsupported;
#endif
}
}

UpdateDialog::UpdateDialog(QWidget *parent)
    : UpdateDialog(parent, packageForThisApp(), nullptr)
{
}

UpdateDialog::UpdateDialog(QWidget *parent, UpdatePackage package, QNetworkAccessManager *network)
    : QDialog(parent)
    , m_updater(this, network)
    , m_package(package)
{
    setObjectName(QStringLiteral("updateDialog"));
    setWindowTitle(tr("关于图像对比"));
    resize(560, 175);

    auto *layout = new QVBoxLayout(this);
    auto *heading = new QLabel(tr("图像对比 v%1").arg(QCoreApplication::applicationVersion()), this);
    heading->setTextFormat(Qt::PlainText);
    auto font = heading->font();
    font.setBold(true);
    font.setPointSize(font.pointSize() + 3);
    heading->setFont(font);
    layout->addWidget(heading);
    m_status = new QLabel(tr("更新来源：EplayerPlusPlus 的 GitHub 正式发布"), this);
    m_status->setObjectName(QStringLiteral("updateStatus"));
    m_status->setTextFormat(Qt::PlainText);
    m_status->setWordWrap(true);
    m_status->setTextInteractionFlags(Qt::TextSelectableByMouse);
    layout->addWidget(m_status);

    m_notes = new QPlainTextEdit(this);
    m_notes->setReadOnly(true);
    m_notes->setAccessibleName(tr("发布说明"));
    m_notes->hide();
    layout->addWidget(m_notes, 1);
    layout->addStretch();

    m_progress = new QProgressBar(this);
    m_progress->setAccessibleName(tr("下载进度"));
    m_progress->setRange(0, 100);
    m_progress->hide();
    layout->addWidget(m_progress);

    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Close, this);
    buttons->button(QDialogButtonBox::Close)->setText(tr("关闭"));
    m_check = buttons->addButton(tr("检查更新"), QDialogButtonBox::ActionRole);
    m_check->setObjectName(QStringLiteral("checkUpdateButton"));
    m_download = buttons->addButton(tr("下载更新"), QDialogButtonBox::ActionRole);
    m_download->setObjectName(QStringLiteral("downloadUpdateButton"));
    m_cancel = buttons->addButton(tr("取消操作"), QDialogButtonBox::ActionRole);
    m_install = buttons->addButton(tr("退出并安装"), QDialogButtonBox::ActionRole);
    m_openRelease = buttons->addButton(tr("发布页面"), QDialogButtonBox::ActionRole);
    layout->addWidget(buttons);
    connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
    connect(m_check, &QPushButton::clicked, this, &UpdateDialog::check);
    connect(m_download, &QPushButton::clicked, this, &UpdateDialog::download);
    connect(m_install, &QPushButton::clicked, this, &UpdateDialog::activateUpdate);
    connect(m_openRelease, &QPushButton::clicked, this, [this] {
        QDesktopServices::openUrl(m_release.page.isEmpty() ? releasesPage : m_release.page);
    });
    connect(m_cancel, &QPushButton::clicked, this, [this] {
        m_updater.cancel();
        m_checking = false;
        m_downloading = false;
        m_status->setText(tr("操作已取消。"));
        refreshControls();
    });

    connect(&m_updater, &ReleaseUpdater::checked, this, &UpdateDialog::showRelease);
    connect(&m_updater, &ReleaseUpdater::progress, this, [this](qint64 received, qint64 total) {
        m_progress->setValue(int(received * 100 / total));
    });
    connect(&m_updater, &ReleaseUpdater::downloaded, this, [this] {
        m_downloading = false;
        m_ready = true;
        showReadyStatus();
        refreshControls();
    });
    connect(&m_updater, &ReleaseUpdater::failed, this, [this](const QString &error) {
        m_checking = false;
        m_downloading = false;
        m_status->setText(error);
        refreshControls();
    });
    connect(&m_checkTimer, &QTimer::timeout, this, &UpdateDialog::check);
    refreshControls();
}

UpdateDialog::~UpdateDialog()
{
    m_updater.cancel();
}

void UpdateDialog::startAutomaticChecks()
{
    if (m_checkTimer.isActive()) {
        return;
    }
    m_checkTimer.start(std::chrono::hours(4));
    QTimer::singleShot(std::chrono::seconds(5), this, &UpdateDialog::check);
}

void UpdateDialog::refreshControls()
{
    const bool busy = m_checking || m_downloading;
    m_check->setEnabled(!busy);
    m_cancel->setVisible(busy);
    m_download->setVisible(!busy && !m_ready && m_release.asset.has_value());
    m_progress->setVisible(m_downloading);
    m_install->setVisible(m_ready);
    m_install->setEnabled(!m_checking);

    QString notice;
    if (m_ready) {
        if (m_package == UpdatePackage::WindowsInstaller) {
            notice = tr("安装更新 v%1").arg(m_release.version);
        } else {
            notice = tr("保存更新 v%1").arg(m_release.version);
        }
    } else if (m_downloading) {
        notice = tr("正在下载更新 v%1…").arg(m_release.version);
    } else if (m_release.newer) {
        notice = tr("发现更新 v%1").arg(m_release.version);
    }
    emit updateNoticeChanged(notice);
}

void UpdateDialog::check()
{
    if (m_checking || m_downloading || m_saving) {
        return;
    }

    m_checking = true;
    m_status->setText(tr("正在检查正式版…"));
    refreshControls();
    m_updater.check(QCoreApplication::applicationVersion(), m_package);
}

void UpdateDialog::showRelease(const UpdateRelease &release)
{
    m_checking = false;
    if (m_ready && m_release.asset && release.asset &&
        m_release.asset->url == release.asset->url &&
        m_release.asset->sha256 == release.asset->sha256 &&
        m_release.asset->size == release.asset->size &&
        QFileInfo(m_destination).size() == release.asset->size) {
        m_release = release;
        m_notes->setPlainText(release.notes);
        showReadyStatus();
        refreshControls();
        return;
    }

    // GitHub may briefly return an older or incomplete release while publishing.
    // Keep an already verified download when there is no replacement asset.
    if (m_ready && !release.asset) {
        showReadyStatus();
        refreshControls();
        return;
    }

    m_ready = false;
    m_packageDir.reset();
    m_release = release;
    m_notes->setVisible(release.newer);
    if (!release.newer) {
        m_status->setText(tr("当前已是最新版本。"));
    } else {
        m_status->setText(tr("发现新版本 v%1。发布页面提供了完整的下载列表。").arg(release.version));
        m_notes->setPlainText(release.notes.isEmpty() ? tr("发布页面可查看详细说明。") : release.notes);
        resize(width(), qMax(height(), 380));
        if (release.asset) {
            download();
            return;
        }
    }
    refreshControls();
}

void UpdateDialog::download()
{
    if (!m_release.asset || m_checking || m_downloading || m_ready) {
        return;
    }

    m_packageDir = std::make_unique<QTemporaryDir>();
    if (!m_packageDir->isValid()) {
        m_status->setText(tr("无法创建更新包的临时目录。"));
        refreshControls();
        return;
    }

    const auto &asset = *m_release.asset;
    m_destination = m_packageDir->filePath(asset.name);
    m_progress->setValue(0);
    m_downloading = true;
    m_status->setText(tr("正在后台下载 %1…").arg(asset.name));
    refreshControls();
    m_updater.download(asset, m_destination);
}

void UpdateDialog::showReadyStatus()
{
    const bool installer = m_package == UpdatePackage::WindowsInstaller;
    m_install->setText(installer ? tr("退出并安装") : tr("保存更新包"));
    m_status->setText(installer ? tr("v%1 已下载并校验完成，可以退出并安装。").arg(m_release.version)
                                : tr("v%1 已下载并校验完成，可以保存更新包。").arg(m_release.version));
}

void UpdateDialog::activateUpdate()
{
    if (m_saving) {
        return;
    }
    if (!m_ready || m_checking) {
        open();
    } else if (m_package == UpdatePackage::WindowsInstaller) {
        install();
    } else {
        savePackage();
    }
}

void UpdateDialog::savePackage()
{
    QScopedValueRollback saving(m_saving, true);
    const auto downloads = QStandardPaths::writableLocation(QStandardPaths::DownloadLocation);
    const auto destination = QFileDialog::getSaveFileName(
        parentWidget(), tr("保存更新包"), QDir(downloads).filePath(m_release.asset->name));
    if (destination.isEmpty()) {
        return;
    }

    QFile input(m_destination);
    QSaveFile output(destination);
    QCryptographicHash hash(QCryptographicHash::Sha256);
    const auto &asset = *m_release.asset;
    bool ok = input.open(QIODevice::ReadOnly) && input.size() == asset.size &&
              output.open(QIODevice::WriteOnly);
    while (ok && !input.atEnd()) {
        const auto bytes = input.read(1024 * 1024);
        ok = !bytes.isEmpty() && output.write(bytes) == bytes.size();
        hash.addData(bytes);
    }
    if (ok && hash.result() == asset.sha256 && output.commit()) {
        m_status->setText(tr("文件已保存到 %1").arg(QDir::toNativeSeparators(destination)));
    } else {
        m_status->setText(tr("保存更新包失败，请重试。"));
    }
    if (!isVisible()) {
        open();
    }
}

void UpdateDialog::install()
{
#ifdef Q_OS_WIN
    if (!m_packageDir || !m_release.asset ||
        !ReleaseUpdater::verifyFile(m_destination, *m_release.asset)) {
        m_ready = false;
        m_status->setText(tr("安装器校验失败，请重新下载。"));
        refreshControls();
        open();
        return;
    }

    const auto file = QDir::toNativeSeparators(m_destination).toStdWString();
    const auto directory = QDir::toNativeSeparators(m_packageDir->path()).toStdWString();
    const auto result = ShellExecuteW(nullptr, L"open", file.c_str(), nullptr, directory.c_str(), SW_SHOWNORMAL);
    if (reinterpret_cast<qintptr>(result) <= 32) {
        m_status->setText(tr("安装器未启动，可以重试。"));
        open();
        return;
    }

    m_packageDir->setAutoRemove(false);
    accept();
    QTimer::singleShot(0, QCoreApplication::instance(), [] { QCoreApplication::quit(); });
#endif
}
