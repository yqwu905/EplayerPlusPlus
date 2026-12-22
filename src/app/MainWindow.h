#ifndef MAINWINDOW_H
#define MAINWINDOW_H

#include <QMainWindow>
#include <QList>
#include <QPointer>

#include <array>

class QSplitter;
class QAction;
class QIcon;
class QMenu;
class QSlider;
class QShortcut;
class QLabel;
class QTimer;
class QToolButton;
class QStackedWidget;
class QTabBar;
class VideoBrowserPanel;
class VideoComparePanel;
class FolderPanel;
class BrowsePanel;
class ComparePanel;
class SettingsManager;
class CompareSession;
class ImageLoader;
class ImageMarkManager;
class SshService;
class VlmAnnotationDialog;

/**
 * @brief The MainWindow class
 *
 * Main application window with a three-panel layout:
 *   Left:   Folder management panel (FolderPanel)
 *   Center: Image or video browsing
 *   Right:  Image or video comparison
 */
class MainWindow : public QMainWindow
{
    Q_OBJECT

public:
    explicit MainWindow(QWidget *parent = nullptr);
    ~MainWindow() override;
    void startAutomaticUpdates();
    void openComparisonUrl(const QUrl &url);

private:
    void setupUi();
    void setupMenuBar();
    QWidget *createCommandBar();
    void updateCommandBarOverflow();
    QAction *addCommandAction(const QIcon &icon,
                              const QString &text,
                              const QString &toolTip,
                              const QObject *receiver,
                              const char *member);
    void setupConnections();
    void exportCategoriesForFolder(const QString &folderPath);
    void showVlmAnnotationDialog();
    void showSettingsDialog();
    void showAboutDialog();
    void copyComparisonImage();
    void setCompareFullScreen(bool enabled);
    void setVideoPage(bool enabled);
    void navigateComparison(int step);
    bool eventFilter(QObject *watched, QEvent *event) override;
    void togglePanel(int panelIndex);
    void updateFilePanelToggles();
    void syncFilePanelActions();
    QList<int> filePanelSizes() const;
    void saveSplitterSizes();
    void updateCompareModeActions();

    QSplitter *m_mainSplitter = nullptr;
    std::array<QToolButton *, 2> m_filePanelToggles{};
    QStackedWidget *m_browseStack = nullptr;
    QStackedWidget *m_compareStack = nullptr;
    QTabBar *m_pages = nullptr;
    QWidget *m_pageBar = nullptr;
    class UpdateDialog *m_updateDialog = nullptr;
    VideoBrowserPanel *m_videoBrowser = nullptr;
    VideoComparePanel *m_videoCompare = nullptr;
    QAction *m_fullScreenAction = nullptr;
    QAction *m_magnifierAction = nullptr;
    QAction *m_informationAction = nullptr;

    // Services
    SettingsManager *m_settingsManager = nullptr;
    CompareSession *m_compareSession = nullptr;
    ImageLoader *m_imageLoader = nullptr;
    ImageMarkManager *m_imageMarkManager = nullptr;
    SshService *m_sshService = nullptr;

    // Panels
    FolderPanel *m_folderPanel = nullptr;
    BrowsePanel *m_browsePanel = nullptr;

    // View menu toggle actions
    QAction *m_toggleFolderPanelAction = nullptr;
    QAction *m_toggleBrowsePanelAction = nullptr;
    QAction *m_swapModeAction = nullptr;
    QAction *m_toleranceModeAction = nullptr;
    QAction *m_reverseSwapDirectionAction = nullptr;
    QAction *m_resizeToFirstAction = nullptr;
    QAction *m_imageNameOverlayAction = nullptr;
    QAction *m_copyComparisonImageAction = nullptr;
    QAction *m_ignoreColorProfileAction = nullptr;
    QAction *m_settingsAction = nullptr;
    QAction *m_vlmAnnotationAction = nullptr;
    QShortcut *m_exitFullScreenShortcut = nullptr;
    QPointer<QWidget> m_windowedFocus;
    QSize m_windowedMinimumSize;
    QList<int> m_windowedSplitterSizes;
    bool m_restoreFolderPanel = false;
    bool m_restoreBrowsePanel = false;
    bool m_restoreMaximized = false;
    bool m_compareFullScreen = false;
    QTimer *m_copyFeedbackTimer = nullptr;
    struct CommandOverflowItem {
        QToolButton *button = nullptr;
        QAction *action = nullptr;
        bool inOptionsGroup = false;
    };

    QWidget *m_commandBar = nullptr;
    QList<QWidget *> m_imageOnlyCommands;
    QList<QWidget *> m_videoOnlyCommands;
    QAction *m_previousAction = nullptr;
    QAction *m_nextAction = nullptr;
    QToolButton *m_commandOverflowButton = nullptr;
    QMenu *m_commandOverflowMenu = nullptr;
    QWidget *m_optionsEndSeparator = nullptr;
    QList<CommandOverflowItem> m_overflowCommandItems;
    bool m_updatingCommandBarOverflow = false;
    QLabel *m_thresholdValueLabel = nullptr;
    QSlider *m_thresholdSlider = nullptr;
    VlmAnnotationDialog *m_vlmAnnotationDialog = nullptr;

    // Saved sizes for restoring collapsed panels
    QList<int> m_savedSplitterSizes;
    ComparePanel *m_comparePanel = nullptr;
};

#endif // MAINWINDOW_H
