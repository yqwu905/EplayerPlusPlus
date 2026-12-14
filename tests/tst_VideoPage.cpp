#include <QtTest>
#include <QAction>
#include <QAudioOutput>
#include <QComboBox>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QInputDialog>
#include <QLineEdit>
#include <QLabel>
#include <QListWidget>
#include <QLocale>
#include <QMouseEvent>
#include <QMediaPlayer>
#include <QPushButton>
#include <QScreen>
#include <QSettings>
#include <QSlider>
#include <QSplitter>
#include <QStyleOptionSlider>
#include <QTabBar>
#include <QTemporaryDir>
#include <QTimer>
#include <QToolButton>
#include <QVideoFrame>
#include <QVideoSink>
#include <QWheelEvent>

#include "app/MainWindow.h"
#include "models/CompareSession.h"
#include "widgets/FolderPanel.h"
#include "widgets/VideoBrowserPanel.h"
#include "widgets/VideoComparePanel.h"
#include "widgets/ZoomableImageWidget.h"

class tst_VideoPage : public QObject
{
    Q_OBJECT

private slots:
    void videoLabelsFollowComparisonColumns()
    {
        const QString sample = QFINDTESTDATA("fixtures/video-sample.mp4");
        QVERIFY(!sample.isEmpty());
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const auto secondClip = dir.filePath(QStringLiteral("next.mp4"));
        QVERIFY(QFile::copy(sample, secondClip));

        VideoComparePanel panel;
        panel.resize(850, 480);
        panel.show();
        const VideoSelection left{1, dir.path(), sample};
        const VideoSelection right{2, dir.path(), sample};
        auto buttons = [&] { return panel.findChildren<QPushButton *>(QStringLiteral("videoCellRenameButton")); };
        auto titles = [&] { return panel.findChildren<QLabel *>(QStringLiteral("compareImageNameOverlay")); };
        panel.setVideos({left, right});
        QCOMPARE(buttons().size(), 2);
        QTRY_VERIFY(buttons().first()->isVisible());
        const auto defaultName = QDir(dir.path()).dirName();
        QCOMPARE(titles().first()->text(), defaultName);

        auto rename = [](QPushButton *button, const QString &name, bool accept = true) {
            QTimer::singleShot(0, button, [button, name, accept] {
                auto *dialog = button->window()->findChild<QInputDialog *>();
                if (!dialog) {
                    return;
                }
                auto *edit = dialog->findChild<QLineEdit *>();
                if (edit) {
                    edit->setText(name);
                }
                dialog->done(accept && edit ? QDialog::Accepted : QDialog::Rejected);
            });
            button->click();
        };

        auto *player = panel.findChildren<QMediaPlayer *>().first();
        QSignalSpy sourceChanges(player, &QMediaPlayer::sourceChanged);
        rename(buttons().first(), QStringLiteral("  对照组  "));
        QCOMPARE(sourceChanges.count(), 0);
        QCOMPARE(titles().first()->text(), QStringLiteral("对照组"));
        QCOMPARE(titles().last()->text(), defaultName);
        auto *audio = panel.findChild<QComboBox *>(QStringLiteral("videoAudioSource"));
        QVERIFY(audio);
        QVERIFY(audio->itemText(1).startsWith(QStringLiteral("对照组")));
        rename(buttons().first(), QStringLiteral("取消"), false);
        QCOMPARE(titles().first()->text(), QStringLiteral("对照组"));

        panel.setNamesVisible(true);
        panel.setFullScreenControls(true);
        QVERIFY(titles().first()->isVisible());
        QVERIFY(!buttons().first()->isVisible());
        panel.setFullScreenControls(false);
        QTRY_VERIFY(buttons().first()->isVisible());

        panel.setVideos({{left.columnId, left.folder, secondClip}, right});
        QCOMPARE(titles().first()->text(), QStringLiteral("对照组"));
        panel.setVideos({right});
        QTRY_COMPARE(titles().size(), 1);
        panel.setVideos({right, left});
        QCOMPARE(titles().last()->text(), QStringLiteral("对照组"));
        rename(buttons().last(), QStringLiteral("  "));
        QCOMPARE(titles().last()->text(), defaultName);
    }

    void videoPageSharesImageWorkflow()
    {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        QCoreApplication::setOrganizationName(QStringLiteral("ImageCompareTests"));
        QSettings::setDefaultFormat(QSettings::IniFormat);
        QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, temp.path());
        const QString sample = QFINDTESTDATA("fixtures/video-sample.mp4");
        QVERIFY(!sample.isEmpty());

        MainWindow window;
        window.show();
        QVERIFY(QTest::qWaitForWindowExposed(&window));
        auto *folders = window.findChild<FolderPanel *>();
        auto *session = window.findChild<CompareSession *>();
        auto *tabs = window.findChild<QTabBar *>(QStringLiteral("compareModeTabs"));
        auto *comparison = window.findChild<VideoComparePanel *>();
        auto *browser = window.findChild<VideoBrowserPanel *>();
        auto *bar = window.findChild<QWidget *>(QStringLiteral("commandBar"));
        QVERIFY(folders && session && tabs && comparison && browser && bar);
        auto *play = window.findChild<QAction *>(QStringLiteral("videoPlayAction"));
        auto *solo = window.findChild<QAction *>(QStringLiteral("videoSoloAction"));
        auto *timeline = bar->findChild<QSlider *>(QStringLiteral("videoTimeline"));
        auto *audio = bar->findChild<QComboBox *>(QStringLiteral("videoAudioSource"));
        auto *speed = bar->findChild<QComboBox *>(QStringLiteral("videoPlaybackSpeed"));
        auto *names = bar->findChild<QAction *>(QStringLiteral("comparisonNameOverlayAction"));
        auto *previous = bar->findChild<QAction *>(QStringLiteral("previousComparisonAction"));
        auto *next = bar->findChild<QAction *>(QStringLiteral("nextComparisonAction"));
        auto *fullScreen = window.findChild<QAction *>(QStringLiteral("comparisonFullScreenAction"));
        QVERIFY(play && timeline && audio && speed && names && previous && next && fullScreen && solo);
        auto *information = window.findChild<QAction *>(QStringLiteral("comparisonInformationAction"));
        auto *magnifier = window.findChild<QAction *>(QStringLiteral("comparisonMagnifierAction"));
        QVERIFY(information && magnifier);
        QCOMPARE(information->text(), QStringLiteral("图像信息"));
        QVERIFY(timeline->isHidden() || !timeline->isVisible());

        emit folders->addToCompareRequested(temp.path());
        QCOMPARE(session->folders(), QStringList{temp.path()});
        tabs->setCurrentIndex(1);
        QVERIFY(comparison->isVisible());
        QVERIFY(timeline->isVisible());
        QCOMPARE(information->text(), QStringLiteral("视频信息"));
        auto *folderToggle = window.findChild<QToolButton *>(QStringLiteral("folderPanelToggle"));
        auto *previewToggle = window.findChild<QToolButton *>(QStringLiteral("previewPanelToggle"));
        auto *splitter = window.findChild<QSplitter *>(QStringLiteral("contentSplitter"));
        QVERIFY(folderToggle && previewToggle && splitter);
        QVERIFY(folderToggle->isVisible() && previewToggle->isVisible());
        const auto filePanelWidths = splitter->sizes();
        QTest::mouseClick(folderToggle, Qt::LeftButton);
        QTRY_COMPARE(splitter->sizes()[0], 0);
        QCOMPARE(splitter->sizes()[1], filePanelWidths[1]);
        QTest::mouseClick(previewToggle, Qt::LeftButton);
        QTRY_COMPARE(splitter->sizes()[1], 0);
        QTest::mouseClick(previewToggle, Qt::LeftButton);
        QTRY_COMPARE(splitter->sizes()[1], filePanelWidths[1]);
        QCOMPARE(splitter->sizes()[0], 0);
        QTest::mouseClick(folderToggle, Qt::LeftButton);
        QTRY_COMPARE(splitter->sizes(), filePanelWidths);

        for (const auto &name : {QStringLiteral("left"), QStringLiteral("right")}) {
            QVERIFY(QDir(temp.path()).mkdir(name));
            const QString folder = QDir(temp.path()).filePath(name);
            if (name == QStringLiteral("right")) {
                QVERIFY(QFile::copy(sample, QDir(folder).filePath(QStringLiteral("00.mp4"))));
            }
            for (const auto &clip : {QStringLiteral("01.mp4"), QStringLiteral("02.mp4")}) {
                QVERIFY(QFile::copy(sample, QDir(folder).filePath(clip)));
            }
            emit folders->addToCompareRequested(folder);
        }
        QCOMPARE(session->folders(), QStringList{temp.path()});
        auto columns = browser->findChildren<QListWidget *>(QStringLiteral("videoFolderList"));
        QCOMPARE(columns.size(), 2);
        QTRY_COMPARE(columns[0]->count(), 2);
        QTRY_COMPARE(columns[1]->count(), 3);
        QTRY_VERIFY(columns[0]->item(0)->text().endsWith(QStringLiteral("0:05")));
        auto click = [](QListWidget *column, int row, Qt::KeyboardModifiers modifiers = Qt::NoModifier) {
            auto *item = column->item(row);
            column->scrollToItem(item);
            QTest::mouseClick(column->viewport(), Qt::LeftButton, modifiers, column->visualItemRect(item).center());
        };
        click(columns[0], 1);
        QCOMPARE(comparison->findChildren<QMediaPlayer *>().size(), 1);
        click(columns[0], 0);
        QCOMPARE(comparison->findChildren<QMediaPlayer *>().size(), 1);
        click(columns[0], 0, Qt::ControlModifier);

        const auto players = comparison->findChildren<QMediaPlayer *>();
        const auto views = comparison->findChildren<ZoomableImageWidget *>();
        QCOMPARE(players.size(), 2);
        QCOMPARE(views.size(), 2);
        auto fileName = [](QMediaPlayer *player) { return QFileInfo(player->source().toLocalFile()).fileName(); };
        QCOMPARE(fileName(players[0]), QStringLiteral("01.mp4"));
        QCOMPARE(fileName(players[1]), QStringLiteral("00.mp4"));
        click(columns[0], 0, Qt::AltModifier);
        QCOMPARE(fileName(players[1]), QStringLiteral("01.mp4"));
        next->trigger();
        QCOMPARE(fileName(players[0]), QStringLiteral("02.mp4"));
        QCOMPARE(fileName(players[1]), QStringLiteral("02.mp4"));
        previous->trigger();
        QCOMPARE(fileName(players[0]), QStringLiteral("01.mp4"));
        QCOMPARE(fileName(players[1]), QStringLiteral("01.mp4"));

        for (auto *player : players) {
            QTRY_VERIFY_WITH_TIMEOUT(player->duration() >= 4000, 10000);
            QTRY_VERIFY(player->isSeekable());
        }
        play->trigger();
        for (auto *view : views) {
            QTRY_VERIFY(view->hasImage());
        }
        QTRY_VERIFY(timeline->value() >= 200);
        speed->setCurrentIndex(speed->findData(2.0));
        for (auto *player : players) {
            QCOMPARE(player->playbackRate(), 2.0);
        }
        speed->setCurrentIndex(speed->findData(1.0));

        QStyleOptionSlider option;
        option.initFrom(timeline);
        option.orientation = Qt::Horizontal;
        option.minimum = timeline->minimum();
        option.maximum = timeline->maximum();
        option.sliderPosition = timeline->sliderPosition();
        option.sliderValue = timeline->value();
        const QRect handle = timeline->style()->subControlRect(QStyle::CC_Slider, &option, QStyle::SC_SliderHandle, timeline);
        const QPoint grab = handle.center();
        const QPoint target(timeline->width() * 2 / 3, grab.y());
        QTest::mousePress(timeline, Qt::LeftButton, Qt::NoModifier, grab);
        QVERIFY(timeline->isSliderDown());
        QTest::mouseMove(timeline, target);
        QTRY_VERIFY(timeline->sliderPosition() >= 2500);
        const int draggedPosition = timeline->sliderPosition();
        for (auto *player : players) {
            QTRY_COMPARE(player->playbackState(), QMediaPlayer::PausedState);
            QTRY_VERIFY(qAbs(player->videoSink()->videoFrame().startTime() / 1000 - draggedPosition) < 350);
        }
        QTest::mouseRelease(timeline, Qt::LeftButton, Qt::NoModifier, target);
        for (auto *player : players) {
            QTRY_COMPARE(player->playbackState(), QMediaPlayer::PlayingState);
        }
        play->trigger();

        const auto titles = comparison->findChildren<QLabel *>(QStringLiteral("compareImageNameOverlay"));
        QCOMPARE(titles.size(), 2);
        names->setChecked(true);
        QVERIFY(titles[0]->isVisible());
        names->setChecked(false);
        QVERIFY(titles[0]->isHidden());

        information->setChecked(true);
        const QDateTime created = QDateTime::fromString(QStringLiteral("2024-03-04T12:34:56Z"), Qt::ISODate);
        const QString localCreated = QLocale().toString(created.toLocalTime(), QStringLiteral("yyyy-MM-dd HH:mm:ss"));
        for (auto *view : views) {
            QTRY_VERIFY(view->accessibleDescription().contains(QStringLiteral("32 × 32")));
            QVERIFY(view->accessibleDescription().contains(QStringLiteral("10 fps")));
            QVERIFY(view->accessibleDescription().contains(QStringLiteral("创建时间 ") + localCreated));
        }
        information->setChecked(false);
        QVERIFY(views[1]->accessibleDescription().isEmpty());

        const QImage plainVideo = views[1]->grab().toImage();
        magnifier->setChecked(true);
        const QPointF hover = views[0]->rect().center();
        QMouseEvent hoverEvent(QEvent::MouseMove, hover, views[0]->mapToGlobal(hover), Qt::NoButton,
                               Qt::NoButton, Qt::NoModifier);
        QCoreApplication::sendEvent(views[0], &hoverEvent);
        QVERIFY(views[1]->grab().toImage() != plainVideo);
        QSignalSpy lensSettings(views[0], &ZoomableImageWidget::magnifierParametersChanged);
        QWheelEvent altWheel(hover, views[0]->mapToGlobal(hover), {}, QPoint(120, 0),
                             Qt::NoButton, Qt::AltModifier, Qt::NoScrollPhase, false);
        QCoreApplication::sendEvent(views[0], &altWheel);
        QCOMPARE(lensSettings.count(), 1);
        QVERIFY(lensSettings.last().at(0).toDouble() > 3.0);
        QWheelEvent ctrlWheel(hover, views[0]->mapToGlobal(hover), {}, QPoint(0, 120),
                              Qt::NoButton, Qt::ControlModifier, Qt::NoScrollPhase, false);
        QCoreApplication::sendEvent(views[0], &ctrlWheel);
        QCOMPARE(lensSettings.count(), 2);
        QVERIFY(lensSettings.last().at(1).toDouble() > 160.0);
        magnifier->setChecked(false);
        QCOMPARE(views[1]->grab().toImage(), plainVideo);

        const QPoint center = views[0]->rect().center();
        QWheelEvent wheel(center, views[0]->mapToGlobal(center), {}, QPoint(0, 240),
                          Qt::NoButton, Qt::NoModifier, Qt::NoScrollPhase, false);
        QCoreApplication::sendEvent(views[0], &wheel);
        QVERIFY(views[0]->zoomLevel() > 1.0);
        QCOMPARE(views[0]->zoomLevel(), views[1]->zoomLevel());
        QTest::mouseDClick(views[0], Qt::LeftButton, Qt::NoModifier, center);
        QCOMPARE(views[0]->zoomLevel(), 1.0);
        QCOMPARE(views[1]->zoomLevel(), 1.0);

        audio->setCurrentIndex(2);
        QVERIFY(players[0]->audioOutput()->isMuted());
        QVERIFY(!players[1]->audioOutput()->isMuted());
        fullScreen->trigger();
        QTRY_VERIFY(window.isFullScreen());
        QTRY_COMPARE(window.size(), window.screen()->size());
        QTRY_VERIFY(window.isActiveWindow());
        QVERIFY(!bar->isVisible());
        QVERIFY(!browser->isVisible());
        QTest::keyClick(window.focusWidget(), Qt::Key_Escape);
        QTRY_VERIFY(!window.isFullScreen());
        QVERIFY(browser->isVisible());

        QTest::mouseClick(views[0], Qt::LeftButton);
        play->trigger();
        solo->trigger();
        QTRY_VERIFY(window.isFullScreen());
        QVERIFY(views[0]->isVisible());
        QVERIFY(!views[1]->isVisible());
        QTRY_COMPARE(players[0]->playbackState(), QMediaPlayer::PlayingState);
        QTRY_COMPARE(players[1]->playbackState(), QMediaPlayer::PausedState);
        fullScreen->trigger();
        QTRY_VERIFY(!window.isFullScreen());
        QTRY_VERIFY(views[1]->isVisible());
        QVERIFY(players[0]->audioOutput()->isMuted());
        QVERIFY(!players[1]->audioOutput()->isMuted());

        tabs->setCurrentIndex(0);
        for (auto *player : players) {
            QTRY_COMPARE(player->playbackState(), QMediaPlayer::PausedState);
        }
        QVERIFY(!timeline->isVisible());
        tabs->setCurrentIndex(1);

        emit folders->addToCompareRequested(QDir(temp.path()).filePath(QStringLiteral("left")));
        columns = browser->findChildren<QListWidget *>(QStringLiteral("videoFolderList"));
        QCOMPARE(columns.size(), 3);
        QTRY_COMPARE(columns.last()->count(), 2);
        click(columns.last(), 1);
        QCOMPARE(comparison->findChildren<QMediaPlayer *>().size(), 3);
        QCOMPARE(fileName(players[0]), QStringLiteral("01.mp4"));
        QCOMPARE(fileName(comparison->findChildren<QMediaPlayer *>().last()), QStringLiteral("02.mp4"));
    }
};

QTEST_MAIN(tst_VideoPage)
#include "tst_VideoPage.moc"
