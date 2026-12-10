#ifndef UPDATEDIALOG_H
#define UPDATEDIALOG_H

#include "services/ReleaseUpdater.h"

#include <QDialog>
#include <QTimer>

class QNetworkAccessManager;
class QLabel;
class QPlainTextEdit;
class QProgressBar;
class QPushButton;
class QTemporaryDir;

class UpdateDialog final : public QDialog
{
    Q_OBJECT

public:
    explicit UpdateDialog(QWidget *parent = nullptr);
    UpdateDialog(QWidget *parent, UpdatePackage package, QNetworkAccessManager *network);
    ~UpdateDialog() override;

    void startAutomaticChecks();
    void activateUpdate();

signals:
    void updateNoticeChanged(const QString &text);

public slots:
    void check();

private:
    void download();
    void install();
    void savePackage();
    void refreshControls();
    void showReadyStatus();
    void showRelease(const UpdateRelease &release);

    ReleaseUpdater m_updater;
    UpdatePackage m_package;
    UpdateRelease m_release;
    QString m_destination;
    std::unique_ptr<QTemporaryDir> m_packageDir;
    bool m_checking = false;
    bool m_downloading = false;
    bool m_ready = false;
    bool m_saving = false;
    QTimer m_checkTimer;
    QLabel *m_status;
    QPlainTextEdit *m_notes;
    QProgressBar *m_progress;
    QPushButton *m_check;
    QPushButton *m_download;
    QPushButton *m_cancel;
    QPushButton *m_install;
    QPushButton *m_openRelease;
};

#endif
