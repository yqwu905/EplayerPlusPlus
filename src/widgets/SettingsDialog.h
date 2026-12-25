#ifndef SETTINGSDIALOG_H
#define SETTINGSDIALOG_H

#include <QDialog>

class ImageLoader;
class QPushButton;
class QRadioButton;
class QTabWidget;
class SettingsManager;
class VlmProviderSettingsDialog;

class SettingsDialog : public QDialog
{
    Q_OBJECT

public:
    enum class Tab {
        Vlm = 0,
        ContentMatch
    };

    explicit SettingsDialog(SettingsManager *settingsManager,
                            QWidget *parent = nullptr, ImageLoader *imageLoader = nullptr);
    ~SettingsDialog() override;

    void setCurrentTab(Tab tab);

private slots:
    void saveAndAccept();

private:
    SettingsManager *m_settingsManager = nullptr;
    QRadioButton *m_histogram = nullptr;
    QTabWidget *m_tabWidget = nullptr;
    VlmProviderSettingsDialog *m_vlmPage = nullptr;
    QPushButton *m_saveButton = nullptr;
    QPushButton *m_cancelButton = nullptr;
};

#endif // SETTINGSDIALOG_H
