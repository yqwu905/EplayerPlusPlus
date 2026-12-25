#include "MainWindow.h"
#include "styles/FluentStyle.h"
#include "widgets/FolderPanel.h"
#include "widgets/BrowsePanel.h"
#include "widgets/ComparePanel.h"
#include "widgets/VideoBrowserPanel.h"
#include "widgets/VideoComparePanel.h"
#include "widgets/VlmAnnotationDialog.h"
#include "widgets/SettingsDialog.h"
#include "widgets/UpdateDialog.h"
#include "services/SettingsManager.h"
#include "services/ImageLoader.h"
#include "services/ImageMarkManager.h"
#include "services/CategoryExporter.h"
#include "services/SshService.h"
#include "models/CompareSession.h"
#include "models/FolderModel.h"
#include "utils/ComparisonLink.h"
#include "utils/SshTypes.h"

#include <QClipboard>
#include <QSplitter>
#include <QMenuBar>
#include <QMenu>
#include <QMouseEvent>
#include <QMessageBox>
#include <QApplication>
#include <QAction>
#include <QActionGroup>
#include <QDir>
#include <QEvent>
#include <QFileDialog>
#include <QFileInfo>
#include <QFrame>
#include <QHBoxLayout>
#include <QIcon>
#include <QInputDialog>
#include <QKeySequence>
#include <QLabel>
#include <QLineEdit>
#include <QMetaObject>
#include <QPushButton>
#include <QResizeEvent>
#include <QSaveFile>
#include <QScopedValueRollback>
#include <QShortcut>
#include <QStackedWidget>
#include <QTabBar>
#include <QSizePolicy>
#include <QSlider>
#include <QStatusBar>
#include <QThread>
#include <QTimer>
#include <QToolButton>
#include <QVBoxLayout>
#include <algorithm>
#include <functional>

namespace
{

class CommandBarWidget final : public QWidget
{
public:
    explicit CommandBarWidget(QWidget *parent = nullptr)
        : QWidget(parent)
    {
    }

    void setResizeCallback(std::function<void()> callback)
    {
        m_onResize = std::move(callback);
    }

    QSize minimumSizeHint() const override
    {
        return QSize(0, 44);
    }

protected:
    void resizeEvent(QResizeEvent *event) override
    {
        QWidget::resizeEvent(event);
        if (m_onResize) {
            m_onResize();
        }
    }

    void showEvent(QShowEvent *event) override
    {
        QWidget::showEvent(event);
        if (m_onResize) {
            m_onResize();
        }
    }

    void changeEvent(QEvent *event) override
    {
        QWidget::changeEvent(event);
        if (event->type() == QEvent::FontChange || event->type() == QEvent::StyleChange) {
            updateAfterStyleChange();
        }
    }

    bool eventFilter(QObject *watched, QEvent *event) override
    {
        if (event->type() == QEvent::FontChange || event->type() == QEvent::StyleChange) {
            updateAfterStyleChange();
        }
        return QWidget::eventFilter(watched, event);
    }

    bool event(QEvent *event) override
    {
        const bool handled = QWidget::event(event);
        // QWidget handles Polish and child geometry updates (LayoutRequest) in
        // event() without forwarding them to changeEvent().
        if (event->type() == QEvent::Polish) {
            updateAfterStyleChange();
        } else if (event->type() == QEvent::LayoutRequest && isVisible() && m_onResize) {
            m_onResize();
        }
        return handled;
    }

private:
    void updateAfterStyleChange()
    {
        if (m_styleUpdateScheduled || !isVisible() || !m_onResize) {
            return;
        }
        m_styleUpdateScheduled = true;
        // The child controls can receive their style and font changes after the bar.
        QTimer::singleShot(0, this, [this]() {
            m_styleUpdateScheduled = false;
            if (isVisible() && m_onResize) {
                m_onResize();
            }
        });
    }

    std::function<void()> m_onResize;
    bool m_styleUpdateScheduled = false;
};

class CommandBarMeasureItem final : public QWidgetItem
{
public:
    using QWidgetItem::QWidgetItem;

    // Use Qt's constrained, style-adjusted hint even for hidden commands.
    bool isEmpty() const override { return false; }
};

constexpr int kSliderMinWidth = 88;
constexpr int kSliderPreferredWidth = 150;

} // namespace

MainWindow::MainWindow(QWidget *parent)
    : QMainWindow(parent)
{
    m_settingsManager = new SettingsManager(this);
    m_compareSession = new CompareSession(this);
    m_imageLoader = new ImageLoader(this);
    m_imageMarkManager = new ImageMarkManager(this);
    m_sshService = new SshService(m_settingsManager, this);

    m_imageLoader->setSshService(m_sshService);
    QPointer<MainWindow> guard(this);
    m_sshService->setPasswordPromptHandler(
        [guard](const SshServerConfig &config, QString *passwordOut) {
            if (!guard) {
                return false;
            }
            bool accepted = false;
            QString entered;
            auto askOnGuiThread = [guard, config, &accepted, &entered]() {
                if (!guard) {
                    return;
                }
                entered = QInputDialog::getText(
                    guard,
                    MainWindow::tr("输入 SSH 密码"),
                    MainWindow::tr("请输入服务器“%1”（%2）的密码：")
                        .arg(config.effectiveDisplayName(), config.targetSummary()),
                    QLineEdit::Password,
                    QString(),
                    &accepted);
            };
            if (QThread::currentThread() == guard->thread()) {
                askOnGuiThread();
            } else {
                QMetaObject::invokeMethod(guard.data(), askOnGuiThread,
                                          Qt::BlockingQueuedConnection);
            }
            if (accepted && passwordOut) {
                *passwordOut = entered;
            }
            return accepted;
        });

    // Push persisted color-profile policy into the loader before any decode
    // is requested, so the first thumbnail batch already uses the right key.
    m_imageLoader->setIgnoreColorProfile(m_settingsManager->ignoreImageColorProfile());

    setupUi();
    setupMenuBar();
    setupConnections();
    syncFilePanelActions();
    updateFilePanelToggles();
}

MainWindow::~MainWindow() = default;

void MainWindow::setupUi()
{
    setWindowTitle(tr("图像对比"));
    // Roomy enough that FolderPanel(280) + a usable BrowsePanel + ComparePanel(650)
    // plus splitter handles all fit without squeezing the compare area.
    setMinimumSize(1280, 800);
    resize(1680, 940);
    statusBar()->hide();

    auto *central = new QWidget(this);
    central->setObjectName(QStringLiteral("mainChrome"));
    auto *rootLayout = new QVBoxLayout(central);
    rootLayout->setContentsMargins(8, 8, 8, 8);
    rootLayout->setSpacing(8);

    // ---- Main splitter: three panels side by side ----
    m_mainSplitter = new QSplitter(Qt::Horizontal, central);
    m_mainSplitter->setHandleWidth(8);
    m_mainSplitter->setObjectName(QStringLiteral("contentSplitter"));

    // Left panel — Folder management
    m_folderPanel = new FolderPanel(m_settingsManager, m_mainSplitter, m_sshService);
    m_folderPanel->setMinimumWidth(280);

    m_pages = new QTabBar(central);
    m_pages->setObjectName(QStringLiteral("compareModeTabs"));
    m_pages->setExpanding(false);
    m_pages->addTab(tr("图片对比"));
    m_pages->addTab(tr("视频对比"));
    m_pageBar = new QWidget(central);
    auto *pageLayout = new QHBoxLayout(m_pageBar);
    pageLayout->setContentsMargins(0, 0, 0, 0);
    pageLayout->addWidget(m_pages);
    pageLayout->addStretch();
    auto *updateButton = new QPushButton(m_pageBar);
    updateButton->setObjectName(QStringLiteral("updateNoticeButton"));
    updateButton->hide();
    pageLayout->addWidget(updateButton);
    rootLayout->addWidget(m_pageBar);

    m_updateDialog = new UpdateDialog(this);
    connect(updateButton, &QPushButton::clicked, m_updateDialog, &UpdateDialog::activateUpdate);
    connect(m_updateDialog, &UpdateDialog::updateNoticeChanged, updateButton,
            [updateButton](const QString &text) {
        updateButton->setText(text);
        updateButton->setVisible(!text.isEmpty());
    });

    m_browseStack = new QStackedWidget(m_mainSplitter);
    m_browsePanel = new BrowsePanel(m_compareSession, m_imageLoader, m_browseStack);
    m_browsePanel->setImageMarkManager(m_imageMarkManager);
    m_browsePanel->setSshService(m_sshService);
    m_browsePanel->setImageMatchStrategy(m_settingsManager->imageMatchStrategy());
    m_videoBrowser = new VideoBrowserPanel(m_browseStack);
    m_browseStack->addWidget(m_browsePanel);
    m_browseStack->addWidget(m_videoBrowser);

    m_compareStack = new QStackedWidget(m_mainSplitter);
    m_comparePanel = new ComparePanel(m_compareSession, m_settingsManager, m_imageLoader, m_compareStack);
    m_comparePanel->setImageMarkManager(m_imageMarkManager);
    m_comparePanel->setSshService(m_sshService);
    m_comparePanel->setControlsVisible(false);
    m_comparePanel->setMinimumWidth(650);
    m_videoCompare = new VideoComparePanel(m_compareStack);
    m_compareStack->addWidget(m_comparePanel);
    m_compareStack->addWidget(m_videoCompare);

    rootLayout->addWidget(createCommandBar());

    m_mainSplitter->addWidget(m_folderPanel);
    m_mainSplitter->addWidget(m_browseStack);
    m_mainSplitter->addWidget(m_compareStack);

    // FolderPanel can be collapsed by dragging; BrowsePanel cannot — dragging its
    // handle to the edge just shrinks the thumbnails to their minimum and stops,
    // rather than collapsing the panel. The Browse panel is still fully hidable via
    // its toggle action (Ctrl+2), which hides the widget instead of collapsing it.
    m_mainSplitter->setCollapsible(0, true);
    m_mainSplitter->setCollapsible(1, false);
    m_mainSplitter->setCollapsible(2, false);

    // Only the compare panel grows on window resize; the folder rail and the
    // browse panel keep their user-set widths (the browse width is the thumbnail
    // zoom level, so it should stay where the user dragged it — and be restored
    // from settings across sessions).
    m_mainSplitter->setStretchFactor(0, 0);
    m_mainSplitter->setStretchFactor(1, 0);
    m_mainSplitter->setStretchFactor(2, 1);

    const QList<int> savedSizes = m_settingsManager->splitterSizes();
    int savedTotal = 0;
    for (int s : savedSizes) {
        savedTotal += s;
    }
    if (savedSizes.size() == 3 && savedTotal > 0) {
        m_mainSplitter->setSizes(savedSizes);
    } else {
        // Compact-ish browser, large compare area by default.
        m_mainSplitter->setSizes({280, 430, 970});
    }
    m_savedSplitterSizes = m_mainSplitter->sizes();

    // Floating buttons stay reachable when their splitter handles disappear.
    for (int i = 0; i < 2; ++i) {
        auto *button = new QToolButton(central);
        button->setObjectName(i == 0 ? QStringLiteral("folderPanelToggle")
                                     : QStringLiteral("previewPanelToggle"));
        button->setProperty("filePanelToggle", true);
        button->setFixedSize(20, 40);
        button->setIconSize(QSize(12, 12));
        button->setCursor(Qt::PointingHandCursor);
        button->setFocusPolicy(Qt::StrongFocus);
        connect(button, &QToolButton::clicked, this, [this, i] {
            (i == 0 ? m_toggleFolderPanelAction : m_toggleBrowsePanelAction)->trigger();
        });
        m_filePanelToggles[i] = button;
    }

    m_mainSplitter->installEventFilter(this);
    m_mainSplitter->handle(1)->installEventFilter(this);
    m_mainSplitter->handle(2)->installEventFilter(this);
    connect(m_mainSplitter, &QSplitter::splitterMoved, this, [this] {
        syncFilePanelActions();
        updateFilePanelToggles();
        saveSplitterSizes();
    });

    rootLayout->addWidget(m_mainSplitter, 1);

    central->setStyleSheet(
        "QWidget#mainChrome { background: palette(window); }"
        "QSplitter#contentSplitter::handle { background: palette(window); border: none; }"
        "QToolButton[filePanelToggle=\"true\"] { background: palette(base); border: 1px solid palette(mid); border-radius: 9px; padding: 0; }"
        "QToolButton[filePanelToggle=\"true\"]:hover { background: palette(light); border-color: palette(link); }"
        "QToolButton[filePanelToggle=\"true\"]:focus { border-color: palette(link); }"
        "QToolButton[filePanelToggle=\"true\"]:pressed { background: palette(midlight); }"
        "QWidget#commandBar { background: palette(base); border: 1px solid palette(mid); border-radius: 8px; }"
        "QFrame#commandSeparator, QFrame#optionsEndSeparator { background: palette(mid); border: none; max-width: 1px; min-width: 1px; }"
        "QToolButton#commandButton, QToolButton#commandOverflowButton { background: transparent; border: 1px solid transparent; border-radius: 6px; padding: 5px 8px; color: palette(window-text); font-size: 12px; }"
        "QToolButton#commandButton:hover, QToolButton#commandOverflowButton:hover { background: palette(light); border-color: palette(mid); }"
        "QToolButton#commandButton:pressed, QToolButton#commandOverflowButton:pressed { background: palette(midlight); }"
        "QToolButton#commandButton:checked { background: palette(midlight); border-color: palette(midlight); color: palette(link); font-weight: 600; }"
        "QToolButton#commandOverflowButton::menu-indicator { image: none; }"
        "QLabel#valuePill { background: palette(alternate-base); border: 1px solid palette(mid); border-radius: 5px; padding: 3px 6px; color: palette(window-text); font-size: 12px; font-weight: 600; }"
        "QLabel#toolbarLabel { color: palette(window-text); font-size: 12px; background: transparent; border: none; }");

    setCentralWidget(central);
}

void MainWindow::setupMenuBar()
{
    menuBar()->hide();

    auto *exitAction = new QAction(tr("E&xit"), this);
    exitAction->setShortcut(QKeySequence::Quit);
    connect(exitAction, &QAction::triggered, qApp, &QApplication::quit);

    m_toggleFolderPanelAction = new QAction(tr("Folder Panel"), this);
    m_toggleFolderPanelAction->setCheckable(true);
    m_toggleFolderPanelAction->setChecked(true);
    m_toggleFolderPanelAction->setShortcut(QKeySequence(tr("Ctrl+1")));
    addAction(m_toggleFolderPanelAction);
    connect(m_toggleFolderPanelAction, &QAction::triggered, this, [this]() {
        togglePanel(0);
    });

    m_toggleBrowsePanelAction = new QAction(tr("Browse Panel"), this);
    m_toggleBrowsePanelAction->setCheckable(true);
    m_toggleBrowsePanelAction->setChecked(true);
    m_toggleBrowsePanelAction->setShortcut(QKeySequence(tr("Ctrl+2")));
    addAction(m_toggleBrowsePanelAction);
    connect(m_toggleBrowsePanelAction, &QAction::triggered, this, [this]() {
        togglePanel(1);
    });
}

QWidget *MainWindow::createCommandBar()
{
    auto *bar = new CommandBarWidget(this);
    bar->setObjectName(QStringLiteral("commandBar"));
    bar->setFixedHeight(44);
    m_commandBar = bar;
    m_optionsEndSeparator = nullptr;
    m_overflowCommandItems.clear();

    auto *layout = new QHBoxLayout(bar);
    layout->setContentsMargins(10, 4, 10, 4);
    layout->setSpacing(4);

    auto markCommands = [layout](int start, QList<QWidget *> &commands) {
        for (int i = start; i < layout->count(); ++i) {
            if (auto *widget = layout->itemAt(i)->widget()) {
                commands.append(widget);
            }
        }
    };

    auto addSeparator = [layout, bar]() {
        auto *line = new QFrame(bar);
        line->setObjectName(QStringLiteral("commandSeparator"));
        line->setFixedSize(1, 22);
        layout->addWidget(line);
        return line;
    };

    auto addButton = [layout, bar, this](QAction *action,
                                         bool collapsible = false,
                                         bool inOptionsGroup = false) {
        auto *button = new QToolButton(bar);
        button->setObjectName(QStringLiteral("commandButton"));
        button->setDefaultAction(action);
        button->setIconSize(QSize(15, 15));
        button->setToolButtonStyle(action->icon().isNull()
                                       ? Qt::ToolButtonTextOnly
                                       : Qt::ToolButtonTextBesideIcon);
        button->setAutoRaise(false);
        button->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
        layout->addWidget(button);
        if (collapsible) {
            button->installEventFilter(bar);
            m_overflowCommandItems.append(CommandOverflowItem{button, action, inOptionsGroup});
        }
        return button;
    };

    addButton(addCommandAction(FluentStyle::icon(FluentStyle::Icon::FolderAdd),
                               tr("添加"), tr("添加文件夹"),
                               m_folderPanel, SLOT(addFolderViaDialog())));
    addButton(addCommandAction(FluentStyle::icon(FluentStyle::Icon::ServerAdd),
                               tr("SSH"), tr("添加 SSH 服务器（手动输入或从 SSH Config 导入）"),
                               m_folderPanel, SLOT(addSshServerViaDialog())),
              /*collapsible=*/true);
    addButton(addCommandAction(FluentStyle::icon(FluentStyle::Icon::Refresh),
                               tr("刷新"), tr("刷新文件夹"),
                               m_folderPanel, SLOT(refreshFolders())));
    addButton(addCommandAction(FluentStyle::icon(FluentStyle::Icon::Clear),
                               tr("清空"), tr("清空文件夹"),
                               m_folderPanel, SLOT(clearFolders())));

    addSeparator();

    const int compareModeStart = layout->count();
    m_swapModeAction = new QAction(FluentStyle::icon(FluentStyle::Icon::Swap), tr("交换"), bar);
    m_swapModeAction->setCheckable(true);
    m_swapModeAction->setChecked(true);
    m_toleranceModeAction = new QAction(FluentStyle::icon(FluentStyle::Icon::Tolerance), tr("容差图"), bar);
    m_toleranceModeAction->setCheckable(true);
    auto *modeGroup = new QActionGroup(bar);
    modeGroup->addAction(m_swapModeAction);
    modeGroup->addAction(m_toleranceModeAction);
    modeGroup->setExclusive(true);
    connect(m_swapModeAction, &QAction::triggered, this, [this]() {
        m_comparePanel->setCompareMode(ComparePanel::SwapMode);
    });
    connect(m_toleranceModeAction, &QAction::triggered, this, [this]() {
        m_comparePanel->setCompareMode(ComparePanel::ToleranceMode);
    });

    addButton(m_swapModeAction);
    addButton(m_toleranceModeAction);

    m_reverseSwapDirectionAction = new QAction(tr("反向交换"), bar);
    m_reverseSwapDirectionAction->setCheckable(true);
    m_reverseSwapDirectionAction->setChecked(
        m_comparePanel ? m_comparePanel->reverseSwapDirectionEnabled() : false);
    m_reverseSwapDirectionAction->setToolTip(
        tr("开启后，按住交换按钮时将目标图片显示到当前图片；关闭时将当前图片显示到目标图片。"));
    connect(m_reverseSwapDirectionAction, &QAction::toggled,
            m_comparePanel, &ComparePanel::setReverseSwapDirectionEnabled);
    addButton(m_reverseSwapDirectionAction, /*collapsible=*/true);

    addSeparator();

    auto *thresholdLabel = new QLabel(tr("阈值"), bar);
    thresholdLabel->setObjectName(QStringLiteral("toolbarLabel"));
    thresholdLabel->setToolTip(tr("容差图像素差值阈值（0–255）"));
    layout->addWidget(thresholdLabel);

    m_thresholdSlider = new QSlider(Qt::Horizontal, bar);
    m_thresholdSlider->setRange(0, 255);
    m_thresholdSlider->setValue(m_comparePanel ? m_comparePanel->comparisonThreshold() : 10);
    m_thresholdSlider->setFixedWidth(kSliderPreferredWidth);
    m_thresholdSlider->setToolTip(tr("容差图像素差值阈值（0–255）"));
    layout->addWidget(m_thresholdSlider);

    m_thresholdValueLabel = new QLabel(QString::number(m_thresholdSlider->value()), bar);
    m_thresholdValueLabel->setObjectName(QStringLiteral("valuePill"));
    m_thresholdValueLabel->setAlignment(Qt::AlignCenter);
    m_thresholdValueLabel->setFixedWidth(42);
    m_thresholdValueLabel->setToolTip(tr("当前容差阈值（范围 0–255）"));
    layout->addWidget(m_thresholdValueLabel);

    connect(m_thresholdSlider, &QSlider::valueChanged, this, [this](int value) {
        if (m_thresholdValueLabel) {
            m_thresholdValueLabel->setText(QString::number(value));
        }
        m_comparePanel->setComparisonThreshold(value);
    });

    addSeparator();

    markCommands(compareModeStart, m_imageOnlyCommands);

    m_previousAction = new QAction(FluentStyle::icon(FluentStyle::Icon::ArrowUp), tr("上一张"), bar);
    m_nextAction = new QAction(FluentStyle::icon(FluentStyle::Icon::ArrowDown), tr("下一张"), bar);
    m_previousAction->setObjectName(QStringLiteral("previousComparisonAction"));
    m_nextAction->setObjectName(QStringLiteral("nextComparisonAction"));
    m_previousAction->setToolTip(tr("上一张（向上方向键）"));
    m_nextAction->setToolTip(tr("下一张（向下方向键）"));
    connect(m_previousAction, &QAction::triggered, this, [this] { navigateComparison(-1); });
    connect(m_nextAction, &QAction::triggered, this, [this] { navigateComparison(1); });
    addButton(m_previousAction);
    addButton(m_nextAction);
    addSeparator();

    const int playbackStart = layout->count();
    addButton(m_videoCompare->playAction());
    layout->addWidget(m_videoCompare->playbackControls(), 1);
    addSeparator();
    markCommands(playbackStart, m_videoOnlyCommands);

    const int resizeStart = layout->count();
    m_resizeToFirstAction = new QAction(tr("同步最大尺寸"), bar);
    m_resizeToFirstAction->setCheckable(true);
    m_resizeToFirstAction->setToolTip(
        tr("将所有对比图片平滑缩放到当前最大图片的尺寸"));
    m_resizeToFirstAction->setChecked(m_comparePanel ? m_comparePanel->resizeToFirstImageEnabled() : false);
    connect(m_resizeToFirstAction, &QAction::toggled,
            m_comparePanel, &ComparePanel::setResizeToFirstImageEnabled);
    addButton(m_resizeToFirstAction, /*collapsible=*/true, /*inOptionsGroup=*/true);
    markCommands(resizeStart, m_imageOnlyCommands);

    m_imageNameOverlayAction = new QAction(tr("名称标注"), bar);
    m_imageNameOverlayAction->setObjectName(QStringLiteral("comparisonNameOverlayAction"));
    m_imageNameOverlayAction->setCheckable(true);
    m_imageNameOverlayAction->setChecked(
        m_comparePanel ? m_comparePanel->imageNameOverlayEnabled() : false);
    m_imageNameOverlayAction->setToolTip(
        tr("开启后，在对比画面顶部显示名称。"));
    connect(m_imageNameOverlayAction, &QAction::toggled,
            m_comparePanel, &ComparePanel::setImageNameOverlayEnabled);
    addButton(m_imageNameOverlayAction, /*collapsible=*/true, /*inOptionsGroup=*/true);
    m_videoCompare->setNamesVisible(m_imageNameOverlayAction->isChecked());
    connect(m_imageNameOverlayAction, &QAction::toggled, m_videoCompare, &VideoComparePanel::setNamesVisible);

    const int imageActionsStart = layout->count();

    m_copyComparisonImageAction = new QAction(tr("复制对比图"), bar);
    m_copyComparisonImageAction->setObjectName(QStringLiteral("copyComparisonImageAction"));
    m_copyComparisonImageAction->setShortcut(QKeySequence(Qt::ALT | Qt::Key_C));
    addAction(m_copyComparisonImageAction);
    m_copyComparisonImageAction->setToolTip(
        tr("复制对比拼接图，包含开启的放大镜（Alt+C）"));
    connect(m_copyComparisonImageAction, &QAction::triggered,
            this, &MainWindow::copyComparisonImage);
    QToolButton *copyButton = addButton(m_copyComparisonImageAction,
                                        /*collapsible=*/true,
                                        /*inOptionsGroup=*/true);
    copyButton->setAccessibleName(QStringLiteral("复制对比图"));

    auto *copyLink = new QAction(tr("复制对比链接"), bar);
    copyLink->setObjectName(QStringLiteral("copyComparisonLinkAction"));
    copyLink->setToolTip(tr("复制当前各列的目录和选中图片，可在左侧路径栏粘贴打开"));
    copyLink->setEnabled(false);
    connect(m_compareSession, &CompareSession::sessionChanged, copyLink, [this, copyLink] {
        copyLink->setEnabled(m_compareSession->folderCount() > 0);
    });
    connect(copyLink, &QAction::triggered, this, [this, copyLink] {
        const QString url = ComparisonLink::create(m_browsePanel->comparisonColumns(),
                                                   m_sshService->servers());
        QApplication::clipboard()->setText(url);
        copyLink->setText(tr("✓ 已复制链接"));
        QTimer::singleShot(1500, copyLink, [copyLink] {
            copyLink->setText(tr("复制对比链接"));
        });
    });
    addButton(copyLink, /*collapsible=*/true, /*inOptionsGroup=*/true);

    m_copyFeedbackTimer = new QTimer(this);
    m_copyFeedbackTimer->setSingleShot(true);
    connect(m_copyFeedbackTimer, &QTimer::timeout, this, [this]() {
        if (m_copyComparisonImageAction) {
            m_copyComparisonImageAction->setText(tr("复制对比图"));
            updateCommandBarOverflow();
        }
    });

    m_ignoreColorProfileAction = new QAction(tr("忽略 ICC"), bar);
    m_ignoreColorProfileAction->setCheckable(true);
    m_ignoreColorProfileAction->setChecked(m_settingsManager->ignoreImageColorProfile());
    m_ignoreColorProfileAction->setToolTip(
        tr("开启后，加载图片时丢弃嵌入的 ICC 色彩配置，使带不同色彩标签的同源图片按字节对比一致。"));
    connect(m_ignoreColorProfileAction, &QAction::toggled,
            this, [this](bool enabled) {
        m_settingsManager->setIgnoreImageColorProfile(enabled);
        m_imageLoader->setIgnoreColorProfile(enabled);
        // The loader cleared its caches; nudge the panels to re-decode what's
        // currently on screen so the new policy is visible without waiting
        // for a scroll or selection change.
        if (m_browsePanel) {
            m_browsePanel->refreshAllVisibleThumbnails();
        }
        if (m_comparePanel) {
            m_comparePanel->reloadAllImages();
        }
    });
    addButton(m_ignoreColorProfileAction, /*collapsible=*/true, /*inOptionsGroup=*/true);
    markCommands(imageActionsStart, m_imageOnlyCommands);

    m_fullScreenAction = new QAction(tr("全屏看图"), this);
    m_fullScreenAction->setObjectName(QStringLiteral("comparisonFullScreenAction"));
    m_fullScreenAction->setCheckable(true);
    m_fullScreenAction->setAutoRepeat(false);
    m_fullScreenAction->setShortcut(QKeySequence(Qt::Key_F11));
    m_fullScreenAction->setToolTip(tr("全屏看图（F11，Esc 退出）"));
    addAction(m_fullScreenAction);
    connect(m_fullScreenAction, &QAction::toggled, this, &MainWindow::setCompareFullScreen);
    addButton(m_fullScreenAction, true, true);
    const int soloStart = layout->count();
    addButton(m_videoCompare->soloAction(), true, true);
    markCommands(soloStart, m_videoOnlyCommands);


    m_exitFullScreenShortcut = new QShortcut(QKeySequence(Qt::Key_Escape), this);
    m_exitFullScreenShortcut->setEnabled(false);
    connect(m_exitFullScreenShortcut, &QShortcut::activated, this, [this]() {
        m_fullScreenAction->setChecked(false);
    });

    m_magnifierAction = new QAction(tr("放大镜"), this);
    m_magnifierAction->setObjectName(QStringLiteral("comparisonMagnifierAction"));
    m_magnifierAction->setCheckable(true);
    m_magnifierAction->setAutoRepeat(false);
    m_magnifierAction->setShortcut(QKeySequence(Qt::Key_F8));
    m_magnifierAction->setToolTip(tr("同步放大镜（F8）。Alt+滚轮调整倍率，Ctrl+滚轮调整方框"));
    addAction(m_magnifierAction);
    connect(m_magnifierAction, &QAction::toggled, m_comparePanel, &ComparePanel::setMagnifierEnabled);
    connect(m_magnifierAction, &QAction::toggled, m_videoCompare, &VideoComparePanel::setMagnifierEnabled);
    connect(m_comparePanel, &ComparePanel::magnifierParametersChanged, m_videoCompare, &VideoComparePanel::setMagnifierParameters);
    connect(m_videoCompare, &VideoComparePanel::magnifierParametersChanged, m_comparePanel, &ComparePanel::setMagnifierParameters);
    addButton(m_magnifierAction, true, true);

    m_informationAction = new QAction(tr("图像信息"), this);
    m_informationAction->setObjectName(QStringLiteral("comparisonInformationAction"));
    m_informationAction->setCheckable(true);
    m_informationAction->setToolTip(tr("显示图片分辨率、创建时间、EXIF 和 RGB 直方图"));
    connect(m_informationAction, &QAction::toggled, m_comparePanel, &ComparePanel::setImageInformationVisible);
    connect(m_informationAction, &QAction::toggled, m_videoCompare, &VideoComparePanel::setVideoInformationVisible);
    addButton(m_informationAction, true, true);

    auto *darkAppearanceAction = new QAction(tr("深色外观"), this);
    darkAppearanceAction->setObjectName(QStringLiteral("darkAppearanceAction"));
    darkAppearanceAction->setCheckable(true);
    darkAppearanceAction->setChecked(m_settingsManager->darkAppearance());
    darkAppearanceAction->setToolTip(tr("在深色与浅色外观之间切换"));
    connect(darkAppearanceAction, &QAction::toggled, this, [this](bool dark) {
        m_settingsManager->setDarkAppearance(dark);
        FluentStyle::applyGlobalStyle(qApp, dark);
    });
    addButton(darkAppearanceAction, true, true);

    auto *fuzzyMatchAction = new QAction(tr("模糊匹配"), bar);
    fuzzyMatchAction->setCheckable(true);
    fuzzyMatchAction->setChecked(false);
    fuzzyMatchAction->setToolTip(
        tr("开启后，Alt+单击会按最接近的文件名匹配其他对比列。"));
    connect(fuzzyMatchAction, &QAction::toggled,
            m_browsePanel, &BrowsePanel::setFuzzyFileNameMatchEnabled);
    connect(fuzzyMatchAction, &QAction::toggled,
            m_videoBrowser, &VideoBrowserPanel::setFuzzyFileNameMatchEnabled);
    addButton(fuzzyMatchAction, /*collapsible=*/true, /*inOptionsGroup=*/true);

    m_optionsEndSeparator = addSeparator();
    m_optionsEndSeparator->setObjectName(QStringLiteral("optionsEndSeparator"));

    m_settingsAction = new QAction(FluentStyle::icon(FluentStyle::Icon::Settings), tr("设置"), bar);
    m_settingsAction->setToolTip(tr("打开全局设置"));
    connect(m_settingsAction, &QAction::triggered,
            this, &MainWindow::showSettingsDialog);
    addButton(m_settingsAction);

    auto *aboutAction = new QAction(tr("关于"), bar);
    aboutAction->setObjectName(QStringLiteral("aboutAction"));
    aboutAction->setToolTip(tr("查看版本与检查更新"));
    aboutAction->setMenuRole(QAction::AboutRole);
    addAction(aboutAction);
    connect(aboutAction, &QAction::triggered, this, &MainWindow::showAboutDialog);
    auto *aboutButton = addButton(aboutAction);
    aboutButton->installEventFilter(bar);
    // Keep About beside Settings, and move it into the menu after other optional commands.
    m_overflowCommandItems.prepend({aboutButton, aboutAction, false});

    m_vlmAnnotationAction = new QAction(FluentStyle::icon(FluentStyle::Icon::Sparkle), tr("AI 标注"), bar);
    m_vlmAnnotationAction->setToolTip(tr("使用 OpenAI 兼容 VLM API 批量标注当前过滤结果"));
    connect(m_vlmAnnotationAction, &QAction::triggered,
            this, &MainWindow::showVlmAnnotationDialog);
    m_imageOnlyCommands.append(addButton(m_vlmAnnotationAction));

    layout->addStretch();

    m_commandOverflowMenu = new QMenu(bar);
    m_commandOverflowMenu->setObjectName(QStringLiteral("commandOverflowMenu"));
    m_commandOverflowButton = new QToolButton(bar);
    m_commandOverflowButton->setObjectName(QStringLiteral("commandOverflowButton"));
    m_commandOverflowButton->setIcon(FluentStyle::icon(FluentStyle::Icon::More));
    m_commandOverflowButton->setIconSize(QSize(15, 15));
    m_commandOverflowButton->setToolTip(tr("更多命令选项"));
    m_commandOverflowButton->setPopupMode(QToolButton::InstantPopup);
    m_commandOverflowButton->setMenu(m_commandOverflowMenu);
    m_commandOverflowButton->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
    m_commandOverflowButton->hide();
    layout->addWidget(m_commandOverflowButton);

    for (auto *widget : std::as_const(m_videoOnlyCommands)) {
        widget->hide();
    }
    bar->setResizeCallback([this]() { updateCommandBarOverflow(); });

    return bar;
}

void MainWindow::updateCommandBarOverflow()
{
    if (m_updatingCommandBarOverflow || !m_commandBar || !m_thresholdSlider
        || !m_commandOverflowButton || !m_commandOverflowMenu) {
        return;
    }
    const QScopedValueRollback updating(m_updatingCommandBarOverflow, true);

    auto *layout = qobject_cast<QHBoxLayout *>(m_commandBar->layout());
    if (!layout) {
        return;
    }

    const int barWidth = m_commandBar->contentsRect().width();
    if (barWidth <= 0) {
        return;
    }

    auto itemWidthWithSpacing = [layout](QWidget *widget) {
        return CommandBarMeasureItem(widget).sizeHint().width() + layout->spacing();
    };

    auto syncOverflowMenu = [this](const QList<QAction *> &nextActions) {
        const bool anyOverflowed = !nextActions.isEmpty();
        if (!anyOverflowed && m_commandOverflowMenu->isVisible()) {
            m_commandOverflowMenu->close();
        }
        if (m_commandOverflowMenu->actions() != nextActions) {
            QAction *activeAction = m_commandOverflowMenu->activeAction();
            m_commandOverflowMenu->clear();
            m_commandOverflowMenu->addActions(nextActions);
            if (nextActions.contains(activeAction)) {
                m_commandOverflowMenu->setActiveAction(activeAction);
            }
        }
    };

    // Start with the live layout hint to include Qt's effective margins. This
    // bar has fixed spacing and always has nonempty items, so each added or
    // removed widget changes the hint by its layout item width plus one gap.
    QList<CommandOverflowItem> eligible;
    const bool videoPage = m_pages->currentIndex() == 1;
    const auto &inactive = videoPage ? m_imageOnlyCommands : m_videoOnlyCommands;
    for (const auto &item : std::as_const(m_overflowCommandItems)) {
        if (!inactive.contains(item.button)) {
            eligible.append(item);
        }
    }
    layout->invalidate();
    int neededWidth = layout->sizeHint().width();
    if (!videoPage) {
        neededWidth += kSliderMinWidth - m_thresholdSlider->minimumWidth();
    }
    for (const auto &item : std::as_const(eligible)) {
        if (item.button->isHidden()) {
            neededWidth += itemWidthWithSpacing(item.button);
        }
    }
    const int optionsSeparatorWidth = itemWidthWithSpacing(m_optionsEndSeparator);
    if (m_optionsEndSeparator->isHidden()) {
        neededWidth += optionsSeparatorWidth;
    }
    const int overflowButtonWidth = itemWidthWithSpacing(m_commandOverflowButton);
    if (!m_commandOverflowButton->isHidden()) {
        neededWidth -= overflowButtonWidth;
    }

    qsizetype visibleCount = eligible.size();
    auto visibleOptions = std::count_if(eligible.cbegin(), eligible.cend(),
                                        [](const auto &item) { return item.inOptionsGroup; });
    if (neededWidth > barWidth) {
        neededWidth += overflowButtonWidth;
        while (neededWidth > barWidth && visibleCount > 0) {
            const auto &item = eligible.at(--visibleCount);
            neededWidth -= itemWidthWithSpacing(item.button);
            if (item.inOptionsGroup && --visibleOptions == 0) {
                neededWidth -= optionsSeparatorWidth;
            }
        }
    }

    const int sliderWidth =
        qBound(kSliderMinWidth, kSliderMinWidth + barWidth - neededWidth, kSliderPreferredWidth);
    QList<QAction *> overflowActions;
    for (qsizetype i = 0; i < eligible.size(); ++i) {
        const auto &item = eligible.at(i);
        item.button->setVisible(i < visibleCount);
        if (i >= visibleCount) {
            overflowActions.append(item.action);
        }
    }
    m_optionsEndSeparator->setVisible(visibleOptions > 0);
    syncOverflowMenu(overflowActions);
    m_commandOverflowButton->setVisible(!overflowActions.isEmpty());
    if (!videoPage) {
        m_thresholdSlider->setFixedWidth(sliderWidth);
    }
    layout->activate();
    // layout->invalidate() / setVisible() / setFixedWidth() post queued
    // LayoutRequest events back to m_commandBar; clear those stale requests
    // because layout->activate() just synchronized the bar geometry.
    QCoreApplication::removePostedEvents(m_commandBar, QEvent::LayoutRequest);
}

QAction *MainWindow::addCommandAction(const QIcon &icon,
                                      const QString &text,
                                      const QString &toolTip,
                                      const QObject *receiver,
                                      const char *member)
{
    auto *action = new QAction(icon, text, this);
    action->setToolTip(toolTip);
    connect(action, SIGNAL(triggered()), receiver, member);
    return action;
}

void MainWindow::setupConnections()
{
    connect(m_folderPanel, &FolderPanel::comparisonUrlRequested,
            this, &MainWindow::openComparisonUrl);
    connect(m_pages, &QTabBar::currentChanged, this, [this](int page) {
        setVideoPage(page == 1);
    });
    connect(m_folderPanel, &FolderPanel::addToCompareRequested, this, [this](const QString &path) {
        if (m_pages->currentIndex() == 1) {
            m_videoBrowser->addFolder(path);
        } else {
            m_compareSession->addFolder(path);
        }
    });
    connect(m_videoBrowser, &VideoBrowserPanel::selectionChanged,
            m_videoCompare, &VideoComparePanel::setVideos);
    connect(m_videoBrowser, &VideoBrowserPanel::columnRemoved,
            m_videoCompare, &VideoComparePanel::removeColumnName);
    connect(m_videoCompare, &VideoComparePanel::fullScreenRequested, m_fullScreenAction, &QAction::trigger);
    connect(m_videoCompare, &VideoComparePanel::singleVideoFullScreenRequested, this, [this] {
        m_fullScreenAction->setChecked(true);
        m_videoCompare->setFocus(Qt::ShortcutFocusReason);
    });
    // Export folder classification → save dialog (from both folder tree and
    // thumbnail-column blank-area context menus).
    connect(m_folderPanel, &FolderPanel::exportCategoriesRequested,
            this, &MainWindow::exportCategoriesForFolder);
    connect(m_browsePanel, &BrowsePanel::exportCategoriesRequested,
            this, &MainWindow::exportCategoriesForFolder);

    // BrowsePanel selection changes → ComparePanel
    connect(m_browsePanel, &BrowsePanel::selectionChanged,
            m_comparePanel, &ComparePanel::setSelectedImages);

    // ComparePanel navigation → BrowsePanel
    connect(m_comparePanel, &ComparePanel::navigatePreviousRequested,
            m_browsePanel, &BrowsePanel::navigatePrevious);
    connect(m_comparePanel, &ComparePanel::navigateNextRequested,
            m_browsePanel, &BrowsePanel::navigateNext);

    for (int key : {Qt::Key_Up, Qt::Key_Down}) {
        auto *shortcut = new QShortcut(QKeySequence(key), this);
        shortcut->setContext(Qt::WindowShortcut);
        connect(shortcut, &QShortcut::activated, this, [this, key] {
            navigateComparison(key == Qt::Key_Up ? -1 : 1);
        });
    }

    connect(m_browsePanel, &BrowsePanel::scanStatusChanged,
            this, [this](const QString &statusText) {
        statusBar()->showMessage(statusText);
    });

    connect(m_comparePanel, &ComparePanel::compareModeChanged,
            this, &MainWindow::updateCompareModeActions);
    connect(m_comparePanel, &ComparePanel::comparisonThresholdChanged,
            this, [this](int value) {
        if (m_thresholdSlider && m_thresholdSlider->value() != value) {
            m_thresholdSlider->setValue(value);
        }
    });
    connect(m_comparePanel, &ComparePanel::resizeToFirstImageChanged,
            this, [this](bool enabled) {
        if (m_resizeToFirstAction && m_resizeToFirstAction->isChecked() != enabled) {
            m_resizeToFirstAction->setChecked(enabled);
        }
    });
    connect(m_comparePanel, &ComparePanel::reverseSwapDirectionChanged,
            this, [this](bool enabled) {
        if (m_reverseSwapDirectionAction &&
            m_reverseSwapDirectionAction->isChecked() != enabled) {
            m_reverseSwapDirectionAction->setChecked(enabled);
        }
    });
    connect(m_comparePanel, &ComparePanel::imageNameOverlayChanged,
            this, [this](bool enabled) {
        if (m_imageNameOverlayAction &&
            m_imageNameOverlayAction->isChecked() != enabled) {
            m_imageNameOverlayAction->setChecked(enabled);
        }
    });
}

void MainWindow::exportCategoriesForFolder(const QString &folderPath)
{
    if (folderPath.isEmpty() || !m_imageMarkManager) {
        return;
    }

    m_imageMarkManager->loadFolder(folderPath);
    const QHash<QString, QString> marks = m_imageMarkManager->marksForFolder(folderPath);
    if (marks.isEmpty()) {
        QMessageBox::information(this, tr("导出分类"),
                                 tr("该文件夹暂无已分类的图片。"));
        return;
    }

    const bool isSsh = SshPath::isSshPath(folderPath);
    QString baseName = isSsh
        ? SshPath::fileName(folderPath)
        : QFileInfo(folderPath).fileName();
    if (baseName.isEmpty() || baseName == QStringLiteral("/") || baseName == QStringLiteral("~")) {
        baseName = isSsh && m_sshService
            ? m_sshService->serverDisplayName(SshPath::serverId(folderPath))
            : QStringLiteral("remote");
    }
    const QString defaultName = baseName + tr("_分类") + QStringLiteral(".csv");
    const QString defaultDir = isSsh ? QDir::homePath() : folderPath;
    const QString defaultPath = QDir(defaultDir).filePath(defaultName);
    const QString filePath = QFileDialog::getSaveFileName(
        this, tr("导出分类"), defaultPath,
        tr("CSV (*.csv);;文本 (*.txt);;JSON (*.json)"));
    if (filePath.isEmpty()) {
        return;
    }

    const CategoryExporter::Format format =
        CategoryExporter::formatForSuffix(QFileInfo(filePath).suffix());
    const QString payload = CategoryExporter::serialize(marks, format);

    QByteArray bytes;
    if (format == CategoryExporter::Format::Csv) {
        // UTF-8 BOM so Excel renders Chinese filenames correctly.
        bytes.append("\xEF\xBB\xBF");
    }
    bytes.append(payload.toUtf8());

    QSaveFile file(filePath);
    if (!file.open(QIODevice::WriteOnly) || file.write(bytes) != bytes.size()
        || !file.commit()) {
        QMessageBox::warning(this, tr("导出分类"),
                             tr("写入文件失败：%1").arg(filePath));
        return;
    }

    statusBar()->showMessage(tr("已导出 %1 条分类到 %2").arg(marks.size()).arg(filePath), 5000);
}

void MainWindow::showVlmAnnotationDialog()
{
    if (!m_browsePanel || !m_imageMarkManager || !m_settingsManager) {
        return;
    }

    if (m_vlmAnnotationDialog) {
        m_vlmAnnotationDialog->showNormal();
        m_vlmAnnotationDialog->raise();
        m_vlmAnnotationDialog->activateWindow();
        return;
    }

    const auto snapshots = m_browsePanel->currentColumnSnapshots();
    m_vlmAnnotationDialog = new VlmAnnotationDialog(
        snapshots, m_settingsManager, m_imageMarkManager, this, m_sshService);
    m_vlmAnnotationDialog->setAttribute(Qt::WA_DeleteOnClose);
    connect(m_vlmAnnotationDialog, &QObject::destroyed, this, [this]() {
        m_vlmAnnotationDialog = nullptr;
    });
    m_vlmAnnotationDialog->show();
    m_vlmAnnotationDialog->raise();
    m_vlmAnnotationDialog->activateWindow();
}

void MainWindow::showSettingsDialog()
{
    if (!m_settingsManager) {
        return;
    }

    SettingsDialog dialog(m_settingsManager, this, m_imageLoader);
    if (m_browsePanel->isContentMatching())
        dialog.setCurrentTab(SettingsDialog::Tab::ContentMatch);
    if (dialog.exec() == QDialog::Accepted)
        m_browsePanel->setImageMatchStrategy(m_settingsManager->imageMatchStrategy());
}

void MainWindow::showAboutDialog()
{
    m_updateDialog->open();
}

void MainWindow::startAutomaticUpdates()
{
    m_updateDialog->startAutomaticChecks();
}

void MainWindow::openComparisonUrl(const QUrl &url)
{
    setWindowState(windowState() & ~Qt::WindowMinimized);
    show();
    raise();
    activateWindow();

    QString error;
    const auto columns = ComparisonLink::parse(url, m_sshService->servers(), &error);
    if (columns.isEmpty()) {
        auto *warning = new QMessageBox(QMessageBox::Warning, tr("无法打开对比链接"),
                                        error, QMessageBox::Ok, this);
        warning->setTextFormat(Qt::PlainText);
        warning->setAttribute(Qt::WA_DeleteOnClose);
        warning->open();
        return;
    }

    m_fullScreenAction->setChecked(false);
    m_pages->setCurrentIndex(0);
    if (m_browseStack->isHidden()) {
        togglePanel(1);
    }
    auto *folders = m_folderPanel->folderModel();
    for (const auto &column : columns) {
        if (SshPath::isSshPath(column.folderPath)) {
            folders->addSshFolder(column.folderPath);
        } else {
            folders->addFolder(column.folderPath);
        }
    }
    m_browsePanel->openComparison(columns);
}

void MainWindow::copyComparisonImage()
{
    if (!m_comparePanel) {
        return;
    }

    const bool copied = m_comparePanel->copyComparisonImageToClipboard();
    if (m_copyComparisonImageAction) {
        m_copyComparisonImageAction->setText(
            copied ? tr("✓ 已复制") : tr("无可复制图片"));
        updateCommandBarOverflow();
        if (m_copyFeedbackTimer) {
            m_copyFeedbackTimer->start(1500);
        }
    }
    if (m_compareFullScreen) {
        return;
    }
    statusBar()->showMessage(
        copied ? tr("已复制对比图到剪贴板") : tr("当前没有可复制的对比图片"),
        3000);
}

void MainWindow::navigateComparison(int step)
{
    if (m_pages->currentIndex() == 1) {
        m_videoBrowser->navigate(step, m_videoCompare->soloColumn());
    } else if (step < 0) {
        m_browsePanel->navigatePrevious();
    } else {
        m_browsePanel->navigateNext();
    }
}

bool MainWindow::eventFilter(QObject *watched, QEvent *event)
{
    if (m_filePanelToggles[0] &&
        (event->type() == QEvent::Move || event->type() == QEvent::Resize || event->type() == QEvent::Show) &&
        (watched == m_mainSplitter ||
         (watched->parent() == m_mainSplitter && qobject_cast<QSplitterHandle *>(watched)))) {
        updateFilePanelToggles();
    }
    if (m_compareFullScreen && m_pages->currentIndex() == 1 && event->type() == QEvent::MouseMove
        && QApplication::mouseButtons() == Qt::NoButton && !QApplication::activePopupWidget()) {
        auto *widget = qobject_cast<QWidget *>(watched);
        if (widget && widget->window() == this) {
            const auto *mouse = static_cast<QMouseEvent *>(event);
            const int y = mapFromGlobal(mouse->globalPosition().toPoint()).y();
            const bool reveal = m_commandBar->isVisible() ? y < m_commandBar->height() + 12 : y < 12;
            m_commandBar->setVisible(reveal);
        }
    }
    return QMainWindow::eventFilter(watched, event);
}

void MainWindow::setVideoPage(bool enabled)
{
    if (m_compareFullScreen) {
        m_fullScreenAction->setChecked(false);
    }
    if (!enabled) {
        m_videoCompare->pause();
    }
    m_browseStack->setCurrentIndex(enabled ? 1 : 0);
    m_compareStack->setCurrentIndex(enabled ? 1 : 0);
    m_videoBrowser->setActive(enabled);
    if (enabled) {
        m_videoCompare->setNamesVisible(m_imageNameOverlayAction->isChecked());
    }
    for (auto *widget : std::as_const(m_imageOnlyCommands)) {
        widget->setVisible(!enabled);
    }
    for (auto *widget : std::as_const(m_videoOnlyCommands)) {
        widget->setVisible(enabled);
    }
    m_previousAction->setText(enabled ? tr("上一个") : tr("上一张"));
    m_previousAction->setToolTip(m_previousAction->text() + tr("（向上方向键）"));
    m_nextAction->setText(enabled ? tr("下一个") : tr("下一张"));
    m_nextAction->setToolTip(m_nextAction->text() + tr("（向下方向键）"));
    m_fullScreenAction->setText(enabled ? tr("全屏看视频") : tr("全屏看图"));
    m_fullScreenAction->setToolTip(m_fullScreenAction->text() + tr("（F11，Esc 退出）"));
    m_informationAction->setText(enabled ? tr("视频信息") : tr("图像信息"));
    m_informationAction->setToolTip(enabled ? tr("显示视频分辨率、帧率和创建时间")
                                           : tr("显示图片分辨率、创建时间、EXIF 和 RGB 直方图"));
    updateCommandBarOverflow();
    m_copyComparisonImageAction->setEnabled(!enabled);
    if (enabled) {
        m_videoCompare->setFocus(Qt::OtherFocusReason);
    }
}

void MainWindow::setCompareFullScreen(bool enabled)
{
    m_compareFullScreen = enabled;
    updateFilePanelToggles();
    m_exitFullScreenShortcut->setEnabled(enabled);

    if (enabled) {
        m_restoreMaximized = isMaximized();
        m_windowedMinimumSize = minimumSize();
        m_windowedSplitterSizes = m_mainSplitter->sizes();
        m_windowedFocus = focusWidget();
        m_restoreFolderPanel = !m_folderPanel->isHidden();
        m_restoreBrowsePanel = !m_browseStack->isHidden();
        m_commandBar->hide();
        m_folderPanel->hide();
        m_browseStack->hide();
        m_pageBar->hide();
        m_comparePanel->setMinimumWidth(0);
        setMinimumSize(0, 0);
        centralWidget()->layout()->setContentsMargins(0, 0, 0, 0);
        m_comparePanel->setImageOnly(true);
        m_videoCompare->setFullScreenControls(true);
        if (m_pages->currentIndex() == 1) {
            qApp->installEventFilter(this);
        }
        showFullScreen();
        m_compareStack->currentWidget()->setFocus(Qt::ShortcutFocusReason);
        return;
    }

    centralWidget()->layout()->setContentsMargins(8, 8, 8, 8);
    m_comparePanel->setImageOnly(false);
    m_comparePanel->setMinimumWidth(650);
    setMinimumSize(m_windowedMinimumSize);
    qApp->removeEventFilter(this);
    m_videoCompare->setFullScreenControls(false);
    m_pageBar->show();
    m_commandBar->show();
    m_folderPanel->setVisible(m_restoreFolderPanel);
    m_browseStack->setVisible(m_restoreBrowsePanel);
    if (m_restoreMaximized) {
        showMaximized();
    } else {
        showNormal();
    }
    m_mainSplitter->setSizes(m_windowedSplitterSizes);
    syncFilePanelActions();
    updateFilePanelToggles();
    if (m_windowedFocus && m_windowedFocus->isVisible()) {
        m_windowedFocus->setFocus(Qt::ShortcutFocusReason);
    }
}

void MainWindow::togglePanel(int panelIndex)
{
    // In image-only mode the checkable actions update the panels' restored visibility.
    if (m_compareFullScreen) {
        if (panelIndex == 0) {
            m_restoreFolderPanel = m_toggleFolderPanelAction->isChecked();
            if (m_restoreFolderPanel && m_windowedSplitterSizes[0] == 0) {
                m_windowedSplitterSizes[0] = qMax(280, m_savedSplitterSizes.value(0));
            }
        } else {
            m_restoreBrowsePanel = m_toggleBrowsePanelAction->isChecked();
            if (m_restoreBrowsePanel && m_windowedSplitterSizes[1] == 0) {
                m_windowedSplitterSizes[1] = qMax(480, m_savedSplitterSizes.value(1));
            }
        }
        return;
    }
    auto *panel = m_mainSplitter->widget(panelIndex);
    auto sizes = filePanelSizes();
    if (sizes[panelIndex] > 0) {
        saveSplitterSizes();
        panel->hide();
        sizes[panelIndex] = 0;
    } else {
        panel->show();
        const int remembered = m_savedSplitterSizes.value(panelIndex);
        sizes[panelIndex] = remembered > 0 ? remembered : (panelIndex == 0 ? 280 : 480);
    }

    const int visibleHandles = int(!m_folderPanel->isHidden()) + int(!m_browseStack->isHidden());
    const int available = m_mainSplitter->contentsRect().width() - visibleHandles * m_mainSplitter->handleWidth();
    sizes[2] = qMax(m_compareStack->minimumSizeHint().width(), available - sizes[0] - sizes[1]);
    m_mainSplitter->setSizes(sizes);
    syncFilePanelActions();
    updateFilePanelToggles();
}

QList<int> MainWindow::filePanelSizes() const
{
    auto sizes = m_mainSplitter->sizes();
    sizes[0] = m_folderPanel->isHidden() ? 0 : sizes[0];
    sizes[1] = m_browseStack->isHidden() ? 0 : sizes[1];
    return sizes;
}

void MainWindow::syncFilePanelActions()
{
    const auto sizes = filePanelSizes();
    m_toggleFolderPanelAction->setChecked(sizes[0] > 0);
    m_toggleBrowsePanelAction->setChecked(sizes[1] > 0);
}

void MainWindow::updateFilePanelToggles()
{
    if (m_compareFullScreen) {
        for (auto *button : m_filePanelToggles) {
            button->hide();
        }
        return;
    }

    const auto sizes = filePanelSizes();
    const bool folder = sizes[0] > 0;
    const bool preview = sizes[1] > 0;
    const int halfWidth = m_filePanelToggles[0]->width() / 2;
    const int firstHandleX = m_mainSplitter->handle(1)->geometry().center().x() - halfWidth;
    const int secondHandleX = m_mainSplitter->handle(2)->geometry().center().x() - halfWidth;
    const std::array<int, 2> positions{
        folder ? (preview ? firstHandleX : secondHandleX) : 0,
        folder || preview ? secondHandleX : 0
    };
    const bool shareEdge = qAbs(positions[0] - positions[1]) < m_filePanelToggles[0]->width();

    const auto origin = m_mainSplitter->pos();
    for (int i = 0; i < 2; ++i) {
        auto *button = m_filePanelToggles[i];
        const bool expanded = sizes[i] > 0;
        const QString text = i == 0
            ? (expanded ? tr("收起文件夹栏") : tr("展开文件夹栏"))
            : (expanded ? tr("收起预览栏") : tr("展开预览栏"));
        if (button->toolTip() != text) {
            button->setToolTip(text);
            button->setAccessibleName(text);
            button->setIcon(FluentStyle::icon(expanded ? FluentStyle::Icon::ChevronLeft
                                                       : FluentStyle::Icon::ChevronRight));
        }
        const int centerY = (m_mainSplitter->height() - button->height()) / 2;
        const int offsetY = shareEdge ? (i == 0 ? -1 : 1) * (button->height() / 2 + 3) : 0;
        button->move(origin.x() + qMax(0, positions[i]), origin.y() + qMax(0, centerY + offsetY));
        button->show();
        button->raise();
    }
}

void MainWindow::updateCompareModeActions()
{
    if (!m_comparePanel || !m_swapModeAction || !m_toleranceModeAction) {
        return;
    }

    const bool tolerance = m_comparePanel->compareMode() == ComparePanel::ToleranceMode;
    m_swapModeAction->setChecked(!tolerance);
    m_toleranceModeAction->setChecked(tolerance);
}

void MainWindow::saveSplitterSizes()
{
    QList<int> sizes = m_mainSplitter->sizes();
    // Only save if at least one collapsible panel is visible
    for (int i = 0; i < sizes.size(); ++i) {
        if (sizes.at(i) > 0 && i < m_savedSplitterSizes.size()) {
            m_savedSplitterSizes[i] = sizes.at(i);
        }
    }
    // Persist so the browse-panel width (i.e. the thumbnail zoom level) is
    // restored on the next launch.
    if (m_settingsManager) {
        m_settingsManager->setSplitterSizes(m_savedSplitterSizes);
    }
}
