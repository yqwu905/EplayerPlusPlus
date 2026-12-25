#include <QTest>
#include <QTemporaryDir>
#include <QImage>
#include <QSet>
#include <QPushButton>
#include <QCheckBox>
#include <QClipboard>
#include <QGuiApplication>
#include <QSignalSpy>
#include <QLabel>
#include <QDir>
#include <QCoreApplication>
#include <QApplication>
#include <QInputDialog>
#include <QLineEdit>
#include <QScrollArea>
#include <QScrollBar>
#include <QTimer>
#include <algorithm>

#include "models/CompareSession.h"
#include "services/ImageLoader.h"
#include "services/ImageMarkManager.h"
#include "widgets/ComparePanel.h"
#include "widgets/ZoomableImageWidget.h"

class tst_ComparePanel : public QObject
{
    Q_OBJECT

private slots:
    void emptyMatch_clearsPreviousImageInThatColumn();
    void layout_oneToThreeImages_singleRow();
    void layout_manyFolders_wrapsIntoGrid();
    void compareButtons_nMinusOnePerImage();
    void compareHeader_placesTitleAndButtonsInHeaderBlock();
    void layout_imageAreaExpandsToFillAvailableGridHeight();
    void magnifierSynchronizesAcrossImages();
    void customGridName_updatesOnlyThatCellAndCompareTooltips();
    void imageNameOverlay_toggleShowsProminentDisplayNames();
    void folderSwap_reordersGridCellsAndImages();
    void layout_shrinksFromManyFoldersToTwo_cellsExpand();
    void numberShortcut_swapModePreviewsTargetUntilRelease();
    void reverseSwapMode_keyboardAndButtonPreviewCurrentUntilRelease();
    void numberShortcut_toleranceModeTogglesTargetImage();
    void toleranceMode_compareButtonTogglesTargetImage();
    void toleranceMode_usesPreviewWhenFullImageIsNotLoaded();
    void resizeToLargestImage_toggleResizesAllCells();
    void resizeToLargestImage_refreshesLoadedCellsWhenLargestFullImageArrives();
    void resizeToLargestImage_scalesPreviewForSwitchedImage();
    void resizeToLargestImage_rapidReferenceChangesKeepLatest();
    void markButton_clickPersistsSingleImage();
    void markButton_ctrlClickMarksAllCurrentImages();
    void markShortcut_marksCurrentCellOnly();
    void markShortcut_ctrlMarksAllCurrentImages();
    void copyComparisonImage_returnsFalseWhenNoImagesLoaded();
    void copyComparisonImage_copiesCompositeImageWithCustomNameAndColors();
    void copyComparisonImage_respectsZoomedViewport();
    void copyComparisonImage_doesNotMislabelDuringSwapPreview();
    void copyComparisonImage_handlesPartialGridToleranceAndReorder();
    void longFolderNames_elideHeadersWithoutHorizontalOverflow();
    void rotateButtons_presentAboveEachGridImageInHeader();
    void rotateButtons_clickRotatesOnlyCurrentCellLeftAndRight();
    void rotateButtons_ctrlClickRotatesAllCells();
    void rotateButtons_integratesWithSwapToleranceResizeCopyReorderAndSwitch();

private:
    static QString createImageInFolder(const QString &folderPath, const QString &name, const QColor &color);
    static QList<QWidget *> findCells(ComparePanel &panel);
    static QList<QWidget *> sortedCells(ComparePanel &panel);
    static void acceptNextRenameDialog(const QString &name);
};

QString tst_ComparePanel::createImageInFolder(const QString &folderPath, const QString &name, const QColor &color)
{
    QImage image(32, 32, QImage::Format_ARGB32);
    image.fill(color);
    const QString imagePath = folderPath + "/" + name;
    if (!image.save(imagePath)) {
        return QString();
    }
    return imagePath;
}

QList<QWidget *> tst_ComparePanel::findCells(ComparePanel &panel)
{
    return panel.findChildren<QWidget *>(QStringLiteral("compareCellContainer"));
}

QList<QWidget *> tst_ComparePanel::sortedCells(ComparePanel &panel)
{
    auto cells = findCells(panel);
    std::sort(cells.begin(), cells.end(), [&panel](QWidget *lhs, QWidget *rhs) {
        const QPoint lhsPos = lhs->mapTo(&panel, QPoint(0, 0));
        const QPoint rhsPos = rhs->mapTo(&panel, QPoint(0, 0));
        if (lhsPos.y() / 20 != rhsPos.y() / 20) {
            return lhsPos.y() < rhsPos.y();
        }
        return lhsPos.x() < rhsPos.x();
    });
    return cells;
}

void tst_ComparePanel::acceptNextRenameDialog(const QString &name)
{
    QTimer::singleShot(0, [name]() {
        QInputDialog *dialog = qobject_cast<QInputDialog *>(QApplication::activeModalWidget());
        if (!dialog) {
            for (QWidget *widget : QApplication::topLevelWidgets()) {
                dialog = qobject_cast<QInputDialog *>(widget);
                if (dialog) {
                    break;
                }
            }
        }

        if (!dialog) {
            return;
        }

        if (auto *lineEdit = dialog->findChild<QLineEdit *>()) {
            lineEdit->setText(name);
        }
        dialog->accept();
    });
}

void tst_ComparePanel::emptyMatch_clearsPreviousImageInThatColumn()
{
    QTemporaryDir root;
    QVERIFY(root.isValid());
    const auto path = createImageInFolder(root.path(), "image.png", Qt::red);
    QVERIFY(!path.isEmpty());
    CompareSession session;
    ComparePanel panel(&session, nullptr);
    panel.resize(900, 500);
    panel.show();
    QVERIFY(session.addFolder(root.path()));
    QVERIFY(session.addFolder(root.path()));
    panel.setSelectedImages({{root.path(), path}, {root.path(), path}});
    QCoreApplication::processEvents();
    const auto cells = sortedCells(panel);
    QCOMPARE(cells.size(), 2);
    auto *first = cells[0]->findChild<ZoomableImageWidget *>();
    auto *second = cells[1]->findChild<ZoomableImageWidget *>();
    QVERIFY(first && first->hasImage());
    QVERIFY(second && second->hasImage());
    panel.setSelectedImages({{root.path(), {}}, {root.path(), path}});
    QVERIFY(!first->hasImage());
    QVERIFY(second->hasImage());
}

void tst_ComparePanel::layout_oneToThreeImages_singleRow()
{
    QTemporaryDir root;
    QVERIFY(root.isValid());

    CompareSession session;
    ImageLoader loader;
    ComparePanel panel(&session, nullptr, &loader);
    panel.resize(1200, 800);
    panel.show();
    QVERIFY(QTest::qWaitForWindowExposed(&panel));

    QList<QPair<QString, QString>> selected;
    for (int i = 0; i < 3; ++i) {
        const QString folder = root.filePath(QString("folder_%1").arg(i));
        QVERIFY(QDir().mkpath(folder));
        const QString imagePath = createImageInFolder(folder, "img.png", QColor::fromHsv((i * 60) % 360, 255, 255));
        QVERIFY(!imagePath.isEmpty());
        QVERIFY(session.addFolder(folder));
        selected.append({folder, imagePath});
    }
    panel.setSelectedImages(selected);
    QCoreApplication::processEvents();

    const auto cells = findCells(panel);
    QCOMPARE(cells.size(), 3);

    QSet<int> uniqueRows;
    for (QWidget *cell : cells) {
        uniqueRows.insert(cell->mapTo(&panel, QPoint(0, 0)).y() / 20);
    }
    QCOMPARE(uniqueRows.size(), 1);
}

void tst_ComparePanel::layout_manyFolders_wrapsIntoGrid()
{
    QTemporaryDir root;
    QVERIFY(root.isValid());

    CompareSession session;
    ImageLoader loader;
    ComparePanel panel(&session, nullptr, &loader);
    panel.resize(1400, 900);
    panel.show();
    QVERIFY(QTest::qWaitForWindowExposed(&panel));

    constexpr int folderCount = 8;
    QList<QPair<QString, QString>> selected;
    for (int i = 0; i < folderCount; ++i) {
        const QString folder = root.filePath(QString("folder_%1").arg(i));
        QVERIFY(QDir().mkpath(folder));
        const QString imagePath = createImageInFolder(folder, "img.png", QColor::fromHsv((i * 40) % 360, 255, 255));
        QVERIFY(!imagePath.isEmpty());
        QVERIFY(session.addFolder(folder));
        selected.append({folder, imagePath});
    }
    panel.setSelectedImages(selected);
    QCoreApplication::processEvents();

    const auto cells = findCells(panel);
    QCOMPARE(cells.size(), folderCount);

    // Eight cells should wrap into a roughly square 3-column × 3-row grid.
    QSet<int> uniqueRows;
    QSet<int> uniqueCols;
    for (QWidget *cell : cells) {
        const QPoint origin = cell->mapTo(&panel, QPoint(0, 0));
        uniqueRows.insert(origin.y() / 20);
        uniqueCols.insert(origin.x() / 20);
    }
    QCOMPARE(uniqueRows.size(), 3);
    QCOMPARE(uniqueCols.size(), 3);
}

void tst_ComparePanel::compareButtons_nMinusOnePerImage()
{
    QTemporaryDir root;
    QVERIFY(root.isValid());

    CompareSession session;
    ImageLoader loader;
    ComparePanel panel(&session, nullptr, &loader);
    panel.resize(1400, 900);
    panel.show();
    QVERIFY(QTest::qWaitForWindowExposed(&panel));

    constexpr int folderCount = 8;
    QList<QPair<QString, QString>> selected;
    for (int i = 0; i < folderCount; ++i) {
        const QString folder = root.filePath(QString("folder_%1").arg(i));
        QVERIFY(QDir().mkpath(folder));
        const QString imagePath = createImageInFolder(folder, "img.png", QColor::fromHsv((i * 30) % 360, 255, 255));
        QVERIFY(!imagePath.isEmpty());
        QVERIFY(session.addFolder(folder));
        selected.append({folder, imagePath});
    }
    panel.setSelectedImages(selected);
    QCoreApplication::processEvents();

    const auto cells = findCells(panel);
    QCOMPARE(cells.size(), folderCount);

    for (QWidget *cell : cells) {
        const auto buttons = cell->findChildren<QPushButton *>(
            QStringLiteral("compareTargetButton"));
        int compareButtonCount = 0;
        for (QPushButton *button : buttons) {
            bool isNumber = false;
            const int targetNumber = button->text().toInt(&isNumber);
            if (isNumber && targetNumber >= 1 && targetNumber <= folderCount) {
                QVERIFY(!button->text().contains(QStringLiteral("对比")));
                ++compareButtonCount;
            }
        }
        QCOMPARE(compareButtonCount, folderCount - 1);
    }
}

void tst_ComparePanel::compareHeader_placesTitleAndButtonsInHeaderBlock()
{
    QTemporaryDir root;
    QVERIFY(root.isValid());

    CompareSession session;
    ImageLoader loader;
    ComparePanel panel(&session, nullptr, &loader);
    panel.resize(1000, 700);
    panel.show();
    QVERIFY(QTest::qWaitForWindowExposed(&panel));

    QList<QPair<QString, QString>> selected;
    for (int i = 0; i < 3; ++i) {
        const QString folder = root.filePath(QString("folder_%1").arg(i));
        QVERIFY(QDir().mkpath(folder));
        const QString imagePath = createImageInFolder(
            folder,
            QString("image_%1.png").arg(i),
            QColor::fromHsv((i * 50) % 360, 255, 255));
        QVERIFY(!imagePath.isEmpty());
        QVERIFY(session.addFolder(folder));
        selected.append({folder, imagePath});
    }
    panel.setSelectedImages(selected);
    QCoreApplication::processEvents();

    const auto cells = findCells(panel);
    QCOMPARE(cells.size(), 3);

    for (QWidget *cell : cells) {
        auto *title = cell->findChild<QLabel *>(QStringLiteral("compareCellHeaderLabel"));
        QVERIFY(title != nullptr);

        const auto buttons = cell->findChildren<QPushButton *>(
            QStringLiteral("compareTargetButton"));
        QCOMPARE(buttons.size(), 2);
        for (QPushButton *button : buttons) {
            bool isNumber = false;
            button->text().toInt(&isNumber);
            QVERIFY(isNumber);

            const int titleTop = title->mapTo(cell, title->rect().topLeft()).y();
            const int titleBottom = title->mapTo(cell, title->rect().bottomLeft()).y();
            const int buttonTop = button->mapTo(cell, button->rect().topLeft()).y();
            QVERIFY2(buttonTop >= titleTop,
                     qPrintable(QString("titleTop=%1, buttonTop=%2")
                                    .arg(titleTop)
                                    .arg(buttonTop)));
            QVERIFY2(buttonTop - titleBottom <= 28,
                     qPrintable(QString("titleBottom=%1, buttonTop=%2")
                                    .arg(titleBottom)
                                    .arg(buttonTop)));
        }
    }
}

void tst_ComparePanel::layout_imageAreaExpandsToFillAvailableGridHeight()
{
    QTemporaryDir root;
    QVERIFY(root.isValid());

    CompareSession session;
    ImageLoader loader;
    ComparePanel panel(&session, nullptr, &loader);
    panel.resize(1200, 800);
    panel.show();
    QVERIFY(QTest::qWaitForWindowExposed(&panel));

    QList<QPair<QString, QString>> selected;
    for (int i = 0; i < 2; ++i) {
        const QString folder = root.filePath(QString("folder_%1").arg(i));
        QVERIFY(QDir().mkpath(folder));
        const QString imagePath = createImageInFolder(
            folder,
            QString("image_%1.png").arg(i),
            QColor::fromHsv(i * 80, 255, 230));
        QVERIFY(!imagePath.isEmpty());
        QVERIFY(session.addFolder(folder));
        selected.append({folder, imagePath});
    }
    panel.setSelectedImages(selected);
    QCoreApplication::processEvents();

    const auto cells = findCells(panel);
    QCOMPARE(cells.size(), 2);

    for (QWidget *cell : cells) {
        auto *imageWidget = cell->findChild<ZoomableImageWidget *>();
        QVERIFY(imageWidget != nullptr);
        QVERIFY2(imageWidget->height() > 300,
                 qPrintable(QString("image height should exceed the old cap, got %1")
                                .arg(imageWidget->height())));
    }
}

void tst_ComparePanel::customGridName_updatesOnlyThatCellAndCompareTooltips()
{
    QTemporaryDir root;
    QVERIFY(root.isValid());

    CompareSession session;
    ImageLoader loader;
    ComparePanel panel(&session, nullptr, &loader);
    panel.resize(1000, 700);
    panel.show();
    QVERIFY(QTest::qWaitForWindowExposed(&panel));

    QList<QPair<QString, QString>> selected;
    for (int i = 0; i < 2; ++i) {
        const QString folder = root.filePath(QString("folder_%1").arg(i));
        QVERIFY(QDir().mkpath(folder));
        const QString imagePath = createImageInFolder(
            folder,
            QString("image_%1.png").arg(i),
            QColor::fromHsv(i * 80, 255, 230));
        QVERIFY(!imagePath.isEmpty());
        QVERIFY(session.addFolder(folder));
        selected.append({folder, imagePath});
    }
    panel.setSelectedImages(selected);
    QCoreApplication::processEvents();

    const auto cells = sortedCells(panel);
    QCOMPARE(cells.size(), 2);

    auto *firstRename = cells[0]->findChild<QPushButton *>(
        QStringLiteral("compareCellRenameButton"));
    auto *secondRename = cells[1]->findChild<QPushButton *>(
        QStringLiteral("compareCellRenameButton"));
    QVERIFY(firstRename != nullptr);
    QVERIFY(secondRename != nullptr);

    acceptNextRenameDialog(QStringLiteral("Baseline"));
    QTest::mouseClick(firstRename, Qt::LeftButton);
    acceptNextRenameDialog(QStringLiteral("Candidate"));
    QTest::mouseClick(secondRename, Qt::LeftButton);
    QCoreApplication::processEvents();

    auto *firstTitle = cells[0]->findChild<QLabel *>(QStringLiteral("compareCellHeaderLabel"));
    auto *secondTitle = cells[1]->findChild<QLabel *>(QStringLiteral("compareCellHeaderLabel"));
    QVERIFY(firstTitle != nullptr);
    QVERIFY(secondTitle != nullptr);
    QVERIFY(firstTitle->text().contains(QStringLiteral("Baseline")));
    QVERIFY(!firstTitle->text().contains(QStringLiteral("Candidate")));
    QVERIFY(secondTitle->text().contains(QStringLiteral("Candidate")));
    QVERIFY(!secondTitle->text().contains(QStringLiteral("Baseline")));

    const auto firstButtons = cells[0]->findChildren<QPushButton *>(
        QStringLiteral("compareTargetButton"));
    const auto secondButtons = cells[1]->findChildren<QPushButton *>(
        QStringLiteral("compareTargetButton"));
    QCOMPARE(firstButtons.size(), 1);
    QCOMPARE(secondButtons.size(), 1);
    QVERIFY(firstButtons.first()->toolTip().contains(QStringLiteral("Candidate")));
    QVERIFY(secondButtons.first()->toolTip().contains(QStringLiteral("Baseline")));
}

void tst_ComparePanel::imageNameOverlay_toggleShowsProminentDisplayNames()
{
    QTemporaryDir root;
    QVERIFY(root.isValid());

    CompareSession session;
    ImageLoader loader;
    ComparePanel panel(&session, nullptr, &loader);
    panel.resize(1000, 700);
    panel.show();
    QVERIFY(QTest::qWaitForWindowExposed(&panel));

    QList<QPair<QString, QString>> selected;
    for (const QString &folderName : {QStringLiteral("Baseline"),
                                      QStringLiteral("Candidate")}) {
        const QString folder = root.filePath(folderName);
        QVERIFY(QDir().mkpath(folder));
        const QString imagePath = createImageInFolder(folder, "shared.png", Qt::white);
        QVERIFY(!imagePath.isEmpty());
        QVERIFY(session.addFolder(folder));
        selected.append({folder, imagePath});
    }
    panel.setSelectedImages(selected);
    QCoreApplication::processEvents();

    const auto cells = sortedCells(panel);
    QCOMPARE(cells.size(), 2);
    QVERIFY(!panel.imageNameOverlayEnabled());

    for (QWidget *cell : cells) {
        auto *overlay = cell->findChild<QLabel *>(
            QStringLiteral("compareImageNameOverlay"));
        QVERIFY(overlay != nullptr);
        QVERIFY(overlay->isHidden());
        QVERIFY(overlay->testAttribute(Qt::WA_TransparentForMouseEvents));
    }

    panel.setImageNameOverlayEnabled(true);
    QCoreApplication::processEvents();
    QVERIFY(panel.imageNameOverlayEnabled());

    for (int i = 0; i < cells.size(); ++i) {
        auto *overlay = cells[i]->findChild<QLabel *>(
            QStringLiteral("compareImageNameOverlay"));
        auto *imageWidget = cells[i]->findChild<ZoomableImageWidget *>();
        QVERIFY(overlay != nullptr);
        QVERIFY(imageWidget != nullptr);
        QVERIFY(overlay->isVisible());
        QCOMPARE(overlay->text(), i == 0 ? QStringLiteral("Baseline")
                                         : QStringLiteral("Candidate"));
        QVERIFY(overlay->font().bold());
        QVERIFY(overlay->font().pixelSize() >= 28);
        QVERIFY(overlay->styleSheet().contains(QStringLiteral("#C50F1F")));

        QCOMPARE(overlay->parentWidget(), imageWidget->parentWidget());
        QVERIFY(overlay->geometry().top() >= 0);
        QVERIFY(overlay->geometry().top() <= 20);
    }

    auto *firstRename = cells[0]->findChild<QPushButton *>(
        QStringLiteral("compareCellRenameButton"));
    QVERIFY(firstRename != nullptr);
    acceptNextRenameDialog(QStringLiteral("Reference"));
    QTest::mouseClick(firstRename, Qt::LeftButton);
    QCoreApplication::processEvents();

    auto *firstOverlay = cells[0]->findChild<QLabel *>(
        QStringLiteral("compareImageNameOverlay"));
    auto *secondOverlay = cells[1]->findChild<QLabel *>(
        QStringLiteral("compareImageNameOverlay"));
    QCOMPARE(firstOverlay->text(), QStringLiteral("Reference"));
    QCOMPARE(secondOverlay->text(), QStringLiteral("Candidate"));

    panel.setImageNameOverlayEnabled(false);
    QVERIFY(firstOverlay->isHidden());
    QVERIFY(secondOverlay->isHidden());
}

void tst_ComparePanel::folderSwap_reordersGridCellsAndImages()
{
    QTemporaryDir root;
    QVERIFY(root.isValid());

    CompareSession session;
    ComparePanel panel(&session, nullptr, nullptr);
    panel.resize(1100, 700);
    panel.show();
    QVERIFY(QTest::qWaitForWindowExposed(&panel));

    QList<QPair<QString, QString>> selected;
    const QList<QColor> colors = {Qt::red, Qt::green, Qt::blue};
    for (int i = 0; i < colors.size(); ++i) {
        const QString folder = root.filePath(QString("folder_%1").arg(i));
        QVERIFY(QDir().mkpath(folder));
        const QString imagePath = createImageInFolder(
            folder,
            QString("image_%1.png").arg(i),
            colors.at(i));
        QVERIFY(!imagePath.isEmpty());
        QVERIFY(session.addFolder(folder));
        selected.append({folder, imagePath});
    }

    panel.setSelectedImages(selected);
    QCoreApplication::processEvents();

    auto cells = sortedCells(panel);
    QCOMPARE(cells.size(), 3);

    auto *firstTitle = cells[0]->findChild<QLabel *>(QStringLiteral("compareCellHeaderLabel"));
    auto *thirdTitle = cells[2]->findChild<QLabel *>(QStringLiteral("compareCellHeaderLabel"));
    QVERIFY(firstTitle != nullptr);
    QVERIFY(thirdTitle != nullptr);
    QVERIFY(firstTitle->text().contains(QStringLiteral("image_0.png")));
    QVERIFY(thirdTitle->text().contains(QStringLiteral("image_2.png")));

    QVERIFY(session.swapFolders(0, 2));
    QCoreApplication::processEvents();

    cells = sortedCells(panel);
    QCOMPARE(cells.size(), 3);

    firstTitle = cells[0]->findChild<QLabel *>(QStringLiteral("compareCellHeaderLabel"));
    thirdTitle = cells[2]->findChild<QLabel *>(QStringLiteral("compareCellHeaderLabel"));
    QVERIFY(firstTitle != nullptr);
    QVERIFY(thirdTitle != nullptr);
    QVERIFY(firstTitle->text().contains(QStringLiteral("image_2.png")));
    QVERIFY(thirdTitle->text().contains(QStringLiteral("image_0.png")));

    auto *firstImage = cells[0]->findChild<ZoomableImageWidget *>();
    auto *thirdImage = cells[2]->findChild<ZoomableImageWidget *>();
    QVERIFY(firstImage != nullptr);
    QVERIFY(thirdImage != nullptr);
    QCOMPARE(firstImage->image().pixelColor(0, 0), QColor(Qt::blue));
    QCOMPARE(thirdImage->image().pixelColor(0, 0), QColor(Qt::red));

    auto *firstBadge = cells[0]->findChild<QLabel *>(QStringLiteral("compareCellIndexBadge"));
    auto *thirdBadge = cells[2]->findChild<QLabel *>(QStringLiteral("compareCellIndexBadge"));
    QVERIFY(firstBadge != nullptr);
    QVERIFY(thirdBadge != nullptr);
    QCOMPARE(firstBadge->text(), QStringLiteral("1"));
    QCOMPARE(thirdBadge->text(), QStringLiteral("3"));
}

void tst_ComparePanel::layout_shrinksFromManyFoldersToTwo_cellsExpand()
{
    QTemporaryDir root;
    QVERIFY(root.isValid());

    CompareSession session;
    ImageLoader loader;
    ComparePanel panel(&session, nullptr, &loader);
    panel.resize(1400, 900);
    panel.show();
    QVERIFY(QTest::qWaitForWindowExposed(&panel));

    constexpr int folderCount = 8;
    QList<QPair<QString, QString>> selected;
    for (int i = 0; i < folderCount; ++i) {
        const QString folder = root.filePath(QString("folder_%1").arg(i));
        QVERIFY(QDir().mkpath(folder));
        const QString imagePath = createImageInFolder(folder, "img.png", QColor::fromHsv((i * 35) % 360, 255, 255));
        QVERIFY(!imagePath.isEmpty());
        QVERIFY(session.addFolder(folder));
        selected.append({folder, imagePath});
    }
    panel.setSelectedImages(selected);
    QCoreApplication::processEvents();

    auto cells = findCells(panel);
    QCOMPARE(cells.size(), folderCount);
    int heightBefore = cells.first()->height();
    QVERIFY(heightBefore > 0);

    while (session.folderCount() > 2) {
        QVERIFY(session.removeFolderAt(session.folderCount() - 1));
    }
    QCoreApplication::processEvents();

    cells = findCells(panel);
    QCOMPARE(cells.size(), 2);

    // Many cells lay out across several rows; shrinking to 2 cells reduces the
    // row count, so each remaining cell gains height. We only assert on height.
    int heightAfter = cells.first()->height();
    QVERIFY(heightAfter > heightBefore);
}

void tst_ComparePanel::numberShortcut_swapModePreviewsTargetUntilRelease()
{
    QTemporaryDir root;
    QVERIFY(root.isValid());

    CompareSession session;
    ComparePanel panel(&session, nullptr, nullptr);
    panel.resize(1000, 700);
    panel.show();
    QVERIFY(QTest::qWaitForWindowExposed(&panel));

    QList<QPair<QString, QString>> selected;
    const QList<QColor> colors = {Qt::red, Qt::green, Qt::blue};
    for (int i = 0; i < colors.size(); ++i) {
        const QString folder = root.filePath(QString("folder_%1").arg(i));
        QVERIFY(QDir().mkpath(folder));
        const QString imagePath = createImageInFolder(
            folder,
            QString("image_%1.png").arg(i),
            colors.at(i));
        QVERIFY(!imagePath.isEmpty());
        QVERIFY(session.addFolder(folder));
        selected.append({folder, imagePath});
    }
    panel.setSelectedImages(selected);
    panel.setFocus();
    QCoreApplication::processEvents();

    const auto cells = sortedCells(panel);
    QCOMPARE(cells.size(), 3);
    auto *targetWidget = cells.at(1)->findChild<ZoomableImageWidget *>();
    QVERIFY(targetWidget != nullptr);
    QCOMPARE(targetWidget->image().pixelColor(0, 0), QColor(Qt::green));

    QTest::keyPress(&panel, Qt::Key_2);
    QTRY_COMPARE(targetWidget->image().pixelColor(0, 0), QColor(Qt::red));

    QTest::keyRelease(&panel, Qt::Key_2);
    QTRY_COMPARE(targetWidget->image().pixelColor(0, 0), QColor(Qt::green));
}

void tst_ComparePanel::reverseSwapMode_keyboardAndButtonPreviewCurrentUntilRelease()
{
    QTemporaryDir root;
    QVERIFY(root.isValid());

    CompareSession session;
    ComparePanel panel(&session, nullptr, nullptr);
    panel.resize(1000, 700);
    panel.show();
    QVERIFY(QTest::qWaitForWindowExposed(&panel));

    QList<QPair<QString, QString>> selected;
    const QList<QColor> colors = {Qt::red, Qt::green};
    for (int i = 0; i < colors.size(); ++i) {
        const QString folder = root.filePath(QString("folder_%1").arg(i));
        QVERIFY(QDir().mkpath(folder));
        const QString imagePath = createImageInFolder(
            folder,
            QString("image_%1.png").arg(i),
            colors.at(i));
        QVERIFY(!imagePath.isEmpty());
        QVERIFY(session.addFolder(folder));
        selected.append({folder, imagePath});
    }
    panel.setSelectedImages(selected);
    panel.setReverseSwapDirectionEnabled(true);
    panel.setFocus();
    QCoreApplication::processEvents();

    const auto cells = sortedCells(panel);
    QCOMPARE(cells.size(), 2);
    auto *currentWidget = cells.at(0)->findChild<ZoomableImageWidget *>();
    auto *targetWidget = cells.at(1)->findChild<ZoomableImageWidget *>();
    QVERIFY(currentWidget != nullptr);
    QVERIFY(targetWidget != nullptr);
    QCOMPARE(currentWidget->image().pixelColor(0, 0), QColor(Qt::red));
    QCOMPARE(targetWidget->image().pixelColor(0, 0), QColor(Qt::green));

    QTest::keyPress(&panel, Qt::Key_2);
    QTRY_COMPARE(currentWidget->image().pixelColor(0, 0), QColor(Qt::green));
    QCOMPARE(targetWidget->image().pixelColor(0, 0), QColor(Qt::green));

    QTest::keyRelease(&panel, Qt::Key_2);
    QTRY_COMPARE(currentWidget->image().pixelColor(0, 0), QColor(Qt::red));

    auto *targetButton = cells.at(0)->findChild<QPushButton *>(
        QStringLiteral("compareTargetButton"));
    QVERIFY(targetButton != nullptr);
    QCOMPARE(targetButton->text(), QStringLiteral("2"));

    QTest::mousePress(targetButton, Qt::LeftButton);
    QTRY_COMPARE(currentWidget->image().pixelColor(0, 0), QColor(Qt::green));
    QCOMPARE(targetWidget->image().pixelColor(0, 0), QColor(Qt::green));

    QTest::mouseRelease(targetButton, Qt::LeftButton);
    QTRY_COMPARE(currentWidget->image().pixelColor(0, 0), QColor(Qt::red));
}

void tst_ComparePanel::numberShortcut_toleranceModeTogglesTargetImage()
{
    QTemporaryDir root;
    QVERIFY(root.isValid());

    CompareSession session;
    ComparePanel panel(&session, nullptr, nullptr);
    panel.resize(900, 600);
    panel.show();
    QVERIFY(QTest::qWaitForWindowExposed(&panel));

    QList<QPair<QString, QString>> selected;
    const QString folderA = root.filePath(QStringLiteral("folder_a"));
    const QString folderB = root.filePath(QStringLiteral("folder_b"));
    QVERIFY(QDir().mkpath(folderA));
    QVERIFY(QDir().mkpath(folderB));
    const QString imageA = createImageInFolder(folderA, QStringLiteral("img.png"), Qt::red);
    const QString imageB = createImageInFolder(folderB, QStringLiteral("img.png"), Qt::blue);
    QVERIFY(!imageA.isEmpty());
    QVERIFY(!imageB.isEmpty());
    QVERIFY(session.addFolder(folderA));
    QVERIFY(session.addFolder(folderB));
    selected.append({folderA, imageA});
    selected.append({folderB, imageB});
    panel.setSelectedImages(selected);
    panel.setCompareMode(ComparePanel::ToleranceMode);
    panel.setFocus();
    QCoreApplication::processEvents();

    const auto cells = sortedCells(panel);
    QCOMPARE(cells.size(), 2);

    auto *targetImageWidget = cells.at(1)->findChild<ZoomableImageWidget *>();
    QVERIFY(targetImageWidget != nullptr);
    QCOMPARE(targetImageWidget->image().pixelColor(0, 0), QColor(Qt::blue));

    QTest::keyClick(&panel, Qt::Key_2);
    QTRY_VERIFY(targetImageWidget->image().pixelColor(0, 0) != QColor(Qt::blue));

    QTest::keyClick(&panel, Qt::Key_2);
    QTRY_COMPARE(targetImageWidget->image().pixelColor(0, 0), QColor(Qt::blue));
}

void tst_ComparePanel::toleranceMode_compareButtonTogglesTargetImage()
{
    QTemporaryDir root;
    QVERIFY(root.isValid());

    CompareSession session;
    ComparePanel panel(&session, nullptr, nullptr);
    panel.resize(900, 600);
    panel.show();
    QVERIFY(QTest::qWaitForWindowExposed(&panel));

    QList<QPair<QString, QString>> selected;
    const QString folderA = root.filePath(QStringLiteral("folder_a"));
    const QString folderB = root.filePath(QStringLiteral("folder_b"));
    QVERIFY(QDir().mkpath(folderA));
    QVERIFY(QDir().mkpath(folderB));
    const QString imageA = createImageInFolder(folderA, QStringLiteral("img.png"), Qt::red);
    const QString imageB = createImageInFolder(folderB, QStringLiteral("img.png"), Qt::blue);
    QVERIFY(!imageA.isEmpty());
    QVERIFY(!imageB.isEmpty());
    QVERIFY(session.addFolder(folderA));
    QVERIFY(session.addFolder(folderB));
    selected.append({folderA, imageA});
    selected.append({folderB, imageB});
    panel.setSelectedImages(selected);
    QCoreApplication::processEvents();

    const auto cells = sortedCells(panel);
    QCOMPARE(cells.size(), 2);

    auto *targetImageWidget = cells.at(1)->findChild<ZoomableImageWidget *>();
    QVERIFY(targetImageWidget != nullptr);
    QCOMPARE(targetImageWidget->image().pixelColor(0, 0), QColor(Qt::blue));

    panel.setCompareMode(ComparePanel::ToleranceMode);
    auto *compareToSecondButton = cells.at(0)->findChild<QPushButton *>(
        QStringLiteral("compareTargetButton"));
    QVERIFY(compareToSecondButton != nullptr);
    QCOMPARE(compareToSecondButton->text(), QStringLiteral("2"));

    QTest::mouseClick(compareToSecondButton, Qt::LeftButton);
    QTRY_VERIFY(targetImageWidget->image().pixelColor(0, 0) != QColor(Qt::blue));

    QTest::mouseClick(compareToSecondButton, Qt::LeftButton);
    QTRY_COMPARE(targetImageWidget->image().pixelColor(0, 0), QColor(Qt::blue));
}

void tst_ComparePanel::toleranceMode_usesPreviewWhenFullImageIsNotLoaded()
{
    QTemporaryDir root;
    QVERIFY(root.isValid());

    CompareSession session;
    ImageLoader loader;
    ComparePanel panel(&session, nullptr, &loader);
    panel.resize(900, 600);
    panel.show();
    QVERIFY(QTest::qWaitForWindowExposed(&panel));

    const QString folderA = root.filePath(QStringLiteral("folder_a"));
    const QString folderB = root.filePath(QStringLiteral("folder_b"));
    QVERIFY(QDir().mkpath(folderA));
    QVERIFY(QDir().mkpath(folderB));
    QVERIFY(session.addFolder(folderA));
    QVERIFY(session.addFolder(folderB));

    const QString imageA = folderA + QStringLiteral("/not_loaded_a.png");
    const QString imageB = folderB + QStringLiteral("/not_loaded_b.png");
    panel.setSelectedImages({{folderA, imageA}, {folderB, imageB}});

    QImage previewA(32, 32, QImage::Format_ARGB32);
    previewA.fill(Qt::red);
    QImage previewB(32, 32, QImage::Format_ARGB32);
    previewB.fill(Qt::blue);
    QVERIFY(QMetaObject::invokeMethod(&panel, "onThumbnailReady",
                                      Qt::DirectConnection,
                                      Q_ARG(QString, imageA),
                                      Q_ARG(QImage, previewA)));
    QVERIFY(QMetaObject::invokeMethod(&panel, "onThumbnailReady",
                                      Qt::DirectConnection,
                                      Q_ARG(QString, imageB),
                                      Q_ARG(QImage, previewB)));
    QCoreApplication::processEvents();

    const auto cells = sortedCells(panel);
    QCOMPARE(cells.size(), 2);

    auto *targetImageWidget = cells.at(1)->findChild<ZoomableImageWidget *>();
    QVERIFY(targetImageWidget != nullptr);
    QCOMPARE(targetImageWidget->image().pixelColor(0, 0), QColor(Qt::blue));

    panel.setCompareMode(ComparePanel::ToleranceMode);
    auto *compareToSecondButton = cells.at(0)->findChild<QPushButton *>(
        QStringLiteral("compareTargetButton"));
    QVERIFY(compareToSecondButton != nullptr);
    QCOMPARE(compareToSecondButton->text(), QStringLiteral("2"));

    QTest::mouseClick(compareToSecondButton, Qt::LeftButton);
    QTRY_VERIFY(targetImageWidget->image().pixelColor(0, 0) != QColor(Qt::blue));

    // Upgrade the source preview to a full image equal to the target. The
    // in-flight/visible tolerance map must be invalidated and regenerated from
    // the new pixels, yielding target-blue luminance (29) rather than leaving the
    // old red-vs-blue overlay on screen.
    QImage fullA(32, 32, QImage::Format_ARGB32);
    fullA.fill(Qt::blue);
    QVERIFY(QMetaObject::invokeMethod(&panel, "onImageReady",
                                      Qt::DirectConnection,
                                      Q_ARG(QString, imageA),
                                      Q_ARG(QImage, fullA)));
    QTRY_COMPARE_WITH_TIMEOUT(targetImageWidget->image().pixelColor(0, 0),
                              QColor(29, 29, 29), 3000);
}

void tst_ComparePanel::resizeToLargestImage_toggleResizesAllCells()
{
    QTemporaryDir root;
    QVERIFY(root.isValid());

    CompareSession session;
    ImageLoader loader;
    ComparePanel panel(&session, nullptr, &loader);
    panel.resize(1200, 800);
    panel.show();
    QVERIFY(QTest::qWaitForWindowExposed(&panel));

    const QString folder0 = root.filePath("folder_0");
    const QString folder1 = root.filePath("folder_1");
    QVERIFY(QDir().mkpath(folder0));
    QVERIFY(QDir().mkpath(folder1));

    QImage image0(20, 10, QImage::Format_ARGB32);
    image0.fill(Qt::red);
    const QString image0Path = folder0 + "/img.png";
    QVERIFY(image0.save(image0Path));

    // The largest image deliberately lives in the second cell. This verifies
    // that the alignment reference is selected by pixel area, not cell order.
    QImage image1(32, 32, QImage::Format_ARGB32);
    image1.fill(Qt::green);
    const QString image1Path = folder1 + "/img.png";
    QVERIFY(image1.save(image1Path));

    QVERIFY(session.addFolder(folder0));
    QVERIFY(session.addFolder(folder1));
    panel.setSelectedImages({{folder0, image0Path}, {folder1, image1Path}});
    QCoreApplication::processEvents();

    const auto cells = sortedCells(panel);
    QCOMPARE(cells.size(), 2);
    auto *firstWidget = cells.at(0)->findChild<ZoomableImageWidget *>();
    auto *secondWidget = cells.at(1)->findChild<ZoomableImageWidget *>();
    QVERIFY(firstWidget != nullptr);
    QVERIFY(secondWidget != nullptr);
    QTRY_COMPARE_WITH_TIMEOUT(firstWidget->image().size(), QSize(20, 10), 2000);
    QTRY_COMPARE_WITH_TIMEOUT(secondWidget->image().size(), QSize(32, 32), 2000);

    auto *resizeCheckBox = panel.findChild<QCheckBox *>();
    QVERIFY(resizeCheckBox != nullptr);
    QCOMPARE(resizeCheckBox->isChecked(), false);

    resizeCheckBox->setChecked(true);
    QCoreApplication::processEvents();

    QTRY_COMPARE_WITH_TIMEOUT(firstWidget->image().size(), QSize(32, 32), 2000);
    QTRY_COMPARE_WITH_TIMEOUT(secondWidget->image().size(), QSize(32, 32), 2000);
}

void tst_ComparePanel::resizeToLargestImage_refreshesLoadedCellsWhenLargestFullImageArrives()
{
    QTemporaryDir root;
    QVERIFY(root.isValid());

    CompareSession session;
    ImageLoader loader;
    ComparePanel panel(&session, nullptr, &loader);
    panel.setResizeToFirstImageEnabled(true);
    panel.resize(1200, 800);
    panel.show();
    QVERIFY(QTest::qWaitForWindowExposed(&panel));

    const QString folder0 = root.filePath("folder_0");
    const QString folder1 = root.filePath("folder_1");
    QVERIFY(QDir().mkpath(folder0));
    QVERIFY(QDir().mkpath(folder1));
    QVERIFY(session.addFolder(folder0));
    QVERIFY(session.addFolder(folder1));

    const QString firstPath = folder0 + "/pending_first.png";
    const QString secondPath = folder1 + "/pending_second.png";
    panel.setSelectedImages({{folder0, firstPath}, {folder1, secondPath}});
    QCoreApplication::processEvents();

    QImage firstPreview(20, 20, QImage::Format_ARGB32);
    firstPreview.fill(Qt::red);
    QImage secondFullImage(80, 60, QImage::Format_ARGB32);
    secondFullImage.fill(Qt::green);
    QImage firstFullImage(100, 100, QImage::Format_ARGB32);
    firstFullImage.fill(Qt::blue);

    QVERIFY(QMetaObject::invokeMethod(&panel, "onThumbnailReady",
                                      Qt::DirectConnection,
                                      Q_ARG(QString, firstPath),
                                      Q_ARG(QImage, firstPreview)));
    QVERIFY(QMetaObject::invokeMethod(&panel, "onImageReady",
                                      Qt::DirectConnection,
                                      Q_ARG(QString, secondPath),
                                      Q_ARG(QImage, secondFullImage)));
    QCoreApplication::processEvents();

    const auto cells = sortedCells(panel);
    QCOMPARE(cells.size(), 2);
    auto *firstWidget = cells.at(0)->findChild<ZoomableImageWidget *>();
    auto *secondWidget = cells.at(1)->findChild<ZoomableImageWidget *>();
    QVERIFY(firstWidget != nullptr);
    QVERIFY(secondWidget != nullptr);
    QTRY_COMPARE_WITH_TIMEOUT(firstWidget->image().size(), QSize(80, 60), 2000);
    QTRY_COMPARE_WITH_TIMEOUT(secondWidget->image().size(), QSize(80, 60), 2000);

    QVERIFY(QMetaObject::invokeMethod(&panel, "onImageReady",
                                      Qt::DirectConnection,
                                      Q_ARG(QString, firstPath),
                                      Q_ARG(QImage, firstFullImage)));
    QCoreApplication::processEvents();

    QTRY_COMPARE_WITH_TIMEOUT(firstWidget->image().size(), QSize(100, 100), 2000);
    QTRY_COMPARE_WITH_TIMEOUT(secondWidget->image().size(), QSize(100, 100), 2000);
}

void tst_ComparePanel::resizeToLargestImage_scalesPreviewForSwitchedImage()
{
    QTemporaryDir root;
    QVERIFY(root.isValid());

    CompareSession session;
    ComparePanel panel(&session, nullptr, nullptr);
    panel.setResizeToFirstImageEnabled(true);
    panel.resize(1200, 800);
    panel.show();
    QVERIFY(QTest::qWaitForWindowExposed(&panel));

    const QString folder0 = root.filePath("folder_0");
    const QString folder1 = root.filePath("folder_1");
    QVERIFY(QDir().mkpath(folder0));
    QVERIFY(QDir().mkpath(folder1));
    QVERIFY(session.addFolder(folder0));
    QVERIFY(session.addFolder(folder1));

    const QString firstPath = folder0 + "/first.png";
    const QString secondPath = folder1 + "/second.png";
    panel.setSelectedImages({{folder0, firstPath}, {folder1, secondPath}});

    QImage firstFullImage(120, 80, QImage::Format_ARGB32);
    firstFullImage.fill(Qt::red);
    QImage secondFullImage(60, 40, QImage::Format_ARGB32);
    secondFullImage.fill(Qt::green);
    QVERIFY(QMetaObject::invokeMethod(&panel, "onImageReady",
                                      Qt::DirectConnection,
                                      Q_ARG(QString, firstPath),
                                      Q_ARG(QImage, firstFullImage)));
    QVERIFY(QMetaObject::invokeMethod(&panel, "onImageReady",
                                      Qt::DirectConnection,
                                      Q_ARG(QString, secondPath),
                                      Q_ARG(QImage, secondFullImage)));
    QCoreApplication::processEvents();

    const auto cells = sortedCells(panel);
    QCOMPARE(cells.size(), 2);
    auto *secondWidget = cells.at(1)->findChild<ZoomableImageWidget *>();
    QVERIFY(secondWidget != nullptr);
    QTRY_COMPARE_WITH_TIMEOUT(secondWidget->image().size(), QSize(120, 80), 2000);

    const QString switchedSecondPath = folder1 + "/second_switched.png";
    panel.setSelectedImages({{folder0, firstPath}, {folder1, switchedSecondPath}});
    QCoreApplication::processEvents();

    QImage switchedPreview(45, 30, QImage::Format_ARGB32);
    switchedPreview.fill(Qt::blue);
    QVERIFY(QMetaObject::invokeMethod(&panel, "onThumbnailReady",
                                      Qt::DirectConnection,
                                      Q_ARG(QString, switchedSecondPath),
                                      Q_ARG(QImage, switchedPreview)));
    QCoreApplication::processEvents();

    QTRY_COMPARE_WITH_TIMEOUT(secondWidget->image().size(), QSize(120, 80), 2000);
}

void tst_ComparePanel::resizeToLargestImage_rapidReferenceChangesKeepLatest()
{
    QTemporaryDir root;
    QVERIFY(root.isValid());

    CompareSession session;
    ComparePanel panel(&session, nullptr, nullptr);
    panel.setResizeToFirstImageEnabled(true);
    panel.resize(1200, 800);
    panel.show();
    QVERIFY(QTest::qWaitForWindowExposed(&panel));

    const QString folder0 = root.filePath(QStringLiteral("folder_0"));
    const QString folder1 = root.filePath(QStringLiteral("folder_1"));
    QVERIFY(QDir().mkpath(folder0));
    QVERIFY(QDir().mkpath(folder1));
    QVERIFY(session.addFolder(folder0));
    QVERIFY(session.addFolder(folder1));

    const QString firstPath = folder0 + QStringLiteral("/first.png");
    const QString secondPath = folder1 + QStringLiteral("/second.png");
    panel.setSelectedImages({{folder0, firstPath}, {folder1, secondPath}});

    QImage secondary(2200, 1400, QImage::Format_ARGB32);
    secondary.fill(Qt::green);
    QVERIFY(QMetaObject::invokeMethod(&panel, "onImageReady",
                                      Qt::DirectConnection,
                                      Q_ARG(QString, secondPath),
                                      Q_ARG(QImage, secondary)));

    QImage obsoleteReference(2400, 1600, QImage::Format_ARGB32);
    obsoleteReference.fill(Qt::red);
    QVERIFY(QMetaObject::invokeMethod(&panel, "onImageReady",
                                      Qt::DirectConnection,
                                      Q_ARG(QString, firstPath),
                                      Q_ARG(QImage, obsoleteReference)));

    // Replace the temporary largest image before its queued/active resize can
    // land. The second image becomes the largest again, so the coalescer must
    // publish only that latest reference geometry.
    QImage latestReference(640, 480, QImage::Format_ARGB32);
    latestReference.fill(Qt::blue);
    QVERIFY(QMetaObject::invokeMethod(&panel, "onImageReady",
                                      Qt::DirectConnection,
                                      Q_ARG(QString, firstPath),
                                      Q_ARG(QImage, latestReference)));

    const auto cells = sortedCells(panel);
    QCOMPARE(cells.size(), 2);
    auto *firstWidget = cells.at(0)->findChild<ZoomableImageWidget *>();
    auto *secondWidget = cells.at(1)->findChild<ZoomableImageWidget *>();
    QVERIFY(firstWidget != nullptr);
    QVERIFY(secondWidget != nullptr);
    QTRY_COMPARE_WITH_TIMEOUT(firstWidget->image().size(), QSize(2200, 1400), 5000);
    QTRY_COMPARE_WITH_TIMEOUT(secondWidget->image().size(), QSize(2200, 1400), 5000);
    QCOMPARE(firstWidget->image().pixelColor(10, 10), QColor(Qt::blue));
    QCOMPARE(secondWidget->image().pixelColor(10, 10), QColor(Qt::green));
}

void tst_ComparePanel::markButton_clickPersistsSingleImage()
{
    QTemporaryDir root;
    QVERIFY(root.isValid());

    CompareSession session;
    ImageLoader loader;
    ImageMarkManager marks;
    ComparePanel panel(&session, nullptr, &loader);
    panel.setImageMarkManager(&marks);
    panel.resize(1000, 700);
    panel.show();
    QVERIFY(QTest::qWaitForWindowExposed(&panel));

    const QString folder0 = root.filePath("folder_0");
    const QString folder1 = root.filePath("folder_1");
    QVERIFY(QDir().mkpath(folder0));
    QVERIFY(QDir().mkpath(folder1));
    const QString image0Path = createImageInFolder(folder0, "img.png", Qt::red);
    const QString image1Path = createImageInFolder(folder1, "img.png", Qt::green);
    QVERIFY(!image0Path.isEmpty());
    QVERIFY(!image1Path.isEmpty());

    QVERIFY(session.addFolder(folder0));
    QVERIFY(session.addFolder(folder1));
    panel.setSelectedImages({{folder0, image0Path}, {folder1, image1Path}});
    QCoreApplication::processEvents();

    const auto cells = sortedCells(panel);
    QCOMPARE(cells.size(), 2);
    auto *button = cells[0]->findChild<QPushButton *>(QStringLiteral("imageMarkButton_B"));
    QVERIFY(button != nullptr);

    QTest::mouseClick(button, Qt::LeftButton);
    QTRY_COMPARE_WITH_TIMEOUT(marks.markForImage(folder0, image0Path),
                              QStringLiteral("B"),
                              1000);
    QVERIFY(marks.markForImage(folder1, image1Path).isEmpty());

    QTest::mouseClick(button, Qt::LeftButton);
    QTRY_VERIFY_WITH_TIMEOUT(marks.markForImage(folder0, image0Path).isEmpty(),
                             1000);
    QVERIFY(marks.markForImage(folder1, image1Path).isEmpty());
}

void tst_ComparePanel::markButton_ctrlClickMarksAllCurrentImages()
{
    QTemporaryDir root;
    QVERIFY(root.isValid());

    CompareSession session;
    ImageLoader loader;
    ImageMarkManager marks;
    ComparePanel panel(&session, nullptr, &loader);
    panel.setImageMarkManager(&marks);
    panel.resize(1000, 700);
    panel.show();
    QVERIFY(QTest::qWaitForWindowExposed(&panel));

    QList<QPair<QString, QString>> selected;
    for (int i = 0; i < 3; ++i) {
        const QString folder = root.filePath(QString("folder_%1").arg(i));
        QVERIFY(QDir().mkpath(folder));
        const QString imagePath = createImageInFolder(
            folder,
            "img.png",
            QColor::fromHsv(i * 70, 255, 230));
        QVERIFY(!imagePath.isEmpty());
        QVERIFY(session.addFolder(folder));
        selected.append({folder, imagePath});
    }

    panel.setSelectedImages(selected);
    QCoreApplication::processEvents();

    const auto cells = sortedCells(panel);
    QCOMPARE(cells.size(), 3);
    auto *button = cells[1]->findChild<QPushButton *>(QStringLiteral("imageMarkButton_D"));
    QVERIFY(button != nullptr);

    QTest::mouseClick(button, Qt::LeftButton, Qt::ControlModifier);

    for (const auto &pair : selected) {
        QTRY_COMPARE_WITH_TIMEOUT(marks.markForImage(pair.first, pair.second),
                                  QStringLiteral("D"),
                                  1000);
    }
}

void tst_ComparePanel::markShortcut_marksCurrentCellOnly()
{
    QTemporaryDir root;
    QVERIFY(root.isValid());

    CompareSession session;
    ImageLoader loader;
    ImageMarkManager marks;
    ComparePanel panel(&session, nullptr, &loader);
    panel.setImageMarkManager(&marks);
    panel.resize(1000, 700);
    panel.show();
    QVERIFY(QTest::qWaitForWindowExposed(&panel));

    QList<QPair<QString, QString>> selected;
    for (int i = 0; i < 2; ++i) {
        const QString folder = root.filePath(QString("folder_%1").arg(i));
        QVERIFY(QDir().mkpath(folder));
        const QString imagePath = createImageInFolder(
            folder,
            "img.png",
            QColor::fromHsv(i * 80, 255, 230));
        QVERIFY(!imagePath.isEmpty());
        QVERIFY(session.addFolder(folder));
        selected.append({folder, imagePath});
    }

    panel.setSelectedImages(selected);
    QCoreApplication::processEvents();

    const auto cells = sortedCells(panel);
    QCOMPARE(cells.size(), 2);

    QTest::mouseClick(cells.at(1), Qt::LeftButton);
    QTest::keyClick(&panel, Qt::Key_C);

    QTRY_VERIFY_WITH_TIMEOUT(marks.markForImage(selected.at(0).first,
                                                selected.at(0).second).isEmpty(),
                             1000);
    QTRY_COMPARE_WITH_TIMEOUT(marks.markForImage(selected.at(1).first,
                                                selected.at(1).second),
                              QStringLiteral("C"),
                              1000);
}

void tst_ComparePanel::markShortcut_ctrlMarksAllCurrentImages()
{
    QTemporaryDir root;
    QVERIFY(root.isValid());

    CompareSession session;
    ImageLoader loader;
    ImageMarkManager marks;
    ComparePanel panel(&session, nullptr, &loader);
    panel.setImageMarkManager(&marks);
    panel.resize(1000, 700);
    panel.show();
    QVERIFY(QTest::qWaitForWindowExposed(&panel));

    QList<QPair<QString, QString>> selected;
    for (int i = 0; i < 3; ++i) {
        const QString folder = root.filePath(QString("folder_%1").arg(i));
        QVERIFY(QDir().mkpath(folder));
        const QString imagePath = createImageInFolder(
            folder,
            "img.png",
            QColor::fromHsv(i * 80, 255, 230));
        QVERIFY(!imagePath.isEmpty());
        QVERIFY(session.addFolder(folder));
        selected.append({folder, imagePath});
    }

    panel.setSelectedImages(selected);
    QCoreApplication::processEvents();

    QTest::keyClick(&panel, Qt::Key_D, Qt::ControlModifier);

    for (const auto &pair : selected) {
        QTRY_COMPARE_WITH_TIMEOUT(marks.markForImage(pair.first, pair.second),
                                  QStringLiteral("D"),
                                  1000);
    }
}

void tst_ComparePanel::copyComparisonImage_returnsFalseWhenNoImagesLoaded()
{
    CompareSession session;
    ImageLoader loader;
    ComparePanel panel(&session, nullptr, &loader);

    auto *copyAction = panel.findChild<QAction *>(QStringLiteral("copyComparisonImageAction"));
    QVERIFY(copyAction != nullptr);
    QCOMPARE(copyAction->text(), QStringLiteral("复制对比图"));

    QSignalSpy copiedSpy(&panel, &ComparePanel::comparisonImageCopied);
    QVERIFY(panel.buildComparisonImage().isNull());
    copyAction->trigger();
    QCOMPARE(copiedSpy.count(), 1);
    QCOMPARE(copiedSpy.at(0).at(0).toBool(), false);
    QCOMPARE(copyAction->text(), QStringLiteral("无可复制图片"));
}

void tst_ComparePanel::copyComparisonImage_copiesCompositeImageWithCustomNameAndColors()
{
    QTemporaryDir root;
    QVERIFY(root.isValid());

    CompareSession session;
    ImageLoader loader;
    ComparePanel panel(&session, nullptr, &loader);
    panel.resize(1000, 700);
    panel.show();
    QVERIFY(QTest::qWaitForWindowExposed(&panel));

    const QString folder0 = root.filePath(QStringLiteral("baseline"));
    const QString folder1 = root.filePath(QStringLiteral("candidate"));
    QVERIFY(QDir().mkpath(folder0));
    QVERIFY(QDir().mkpath(folder1));

    const QString image0Path = createImageInFolder(folder0, QStringLiteral("shot_a.png"), QColor(220, 40, 40));
    const QString image1Path = createImageInFolder(folder1, QStringLiteral("shot_b.png"), QColor(30, 170, 60));
    QVERIFY(!image0Path.isEmpty());
    QVERIFY(!image1Path.isEmpty());

    QVERIFY(session.addFolder(folder0));
    QVERIFY(session.addFolder(folder1));
    panel.setSelectedImages({{folder0, image0Path}, {folder1, image1Path}});

    const auto cells = sortedCells(panel);
    QCOMPARE(cells.size(), 2);
    auto *widget0 = cells.at(0)->findChild<ZoomableImageWidget *>();
    auto *widget1 = cells.at(1)->findChild<ZoomableImageWidget *>();
    QVERIFY(widget0 != nullptr);
    QVERIFY(widget1 != nullptr);
    QTRY_VERIFY_WITH_TIMEOUT(!loader.getCachedImage(image0Path).isNull() &&
                             !loader.getCachedImage(image1Path).isNull(), 3000);
    QCoreApplication::processEvents();
    QCOMPARE(widget0->image().size(), QSize(32, 32));
    QCOMPARE(widget1->image().size(), QSize(32, 32));

    // Rename the first grid cell and verify the header changed while image bands stay identical.
    const QImage beforeRename = panel.buildComparisonImage();
    QVERIFY(!beforeRename.isNull());

    auto *renameButton = cells.at(0)->findChild<QPushButton *>(QStringLiteral("compareCellRenameButton"));
    QVERIFY(renameButton != nullptr);
    acceptNextRenameDialog(QStringLiteral("自定义基准组"));
    QTest::mouseClick(renameButton, Qt::LeftButton);
    QCoreApplication::processEvents();

    QSignalSpy copiedSpy(&panel, &ComparePanel::comparisonImageCopied);
    auto *copyAction = panel.findChild<QAction *>(QStringLiteral("copyComparisonImageAction"));
    QVERIFY(copyAction != nullptr);
    copyAction->trigger();
    QCOMPARE(copiedSpy.count(), 1);
    QCOMPARE(copiedSpy.at(0).at(0).toBool(), true);
    QCOMPARE(copyAction->text(), QStringLiteral("✓ 已复制"));

    const QImage afterRename = panel.buildComparisonImage();
    const QImage copied = QGuiApplication::clipboard()->image();
    QVERIFY(!copied.isNull());
    QCOMPARE(copied, afterRename);
    QCOMPARE(copied.size(), beforeRename.size());

    const int headerHeight = copied.height() / 3;
    const QRect headerBand(0, 0, copied.width() / 2, headerHeight);
    const QRect imageBand(0, headerHeight, copied.width(), copied.height() - headerHeight);
    QVERIFY(copied.copy(headerBand) != beforeRename.copy(headerBand));
    QCOMPARE(copied.copy(imageBand), beforeRename.copy(imageBand));

    // Left half of the composite should contain the red image, right half the green image.
    bool foundRedOnLeft = false;
    bool foundGreenOnRight = false;
    const int halfX = copied.width() / 2;
    for (int y = headerHeight; y < copied.height(); y += 4) {
        for (int x = 0; x < halfX; x += 4) {
            const QColor c = copied.pixelColor(x, y);
            if (c.red() > 200 && c.green() < 60 && c.blue() < 60) {
                foundRedOnLeft = true;
            }
        }
        for (int x = halfX; x < copied.width(); x += 4) {
            const QColor c = copied.pixelColor(x, y);
            if (c.green() > 150 && c.red() < 50 && c.blue() < 80) {
                foundGreenOnRight = true;
            }
        }
    }
    QVERIFY(foundRedOnLeft);
    QVERIFY(foundGreenOnRight);
}

void tst_ComparePanel::copyComparisonImage_respectsZoomedViewport()
{
    QTemporaryDir root;
    QVERIFY(root.isValid());

    const QString folder0 = root.filePath(QStringLiteral("zoom_folder"));
    QVERIFY(QDir().mkpath(folder0));

    QImage splitImage(200, 200, QImage::Format_ARGB32);
    for (int y = 0; y < splitImage.height(); ++y) {
        for (int x = 0; x < splitImage.width(); ++x) {
            splitImage.setPixelColor(x, y, x < 100 ? QColor(220, 30, 30) : QColor(30, 60, 220));
        }
    }
    const QString imagePath = folder0 + QStringLiteral("/split.png");
    QVERIFY(splitImage.save(imagePath));

    CompareSession session;
    ImageLoader loader;
    ComparePanel panel(&session, nullptr, &loader);
    panel.resize(600, 600);
    panel.show();
    QVERIFY(QTest::qWaitForWindowExposed(&panel));

    QVERIFY(session.addFolder(folder0));
    panel.setSelectedImages({{folder0, imagePath}});

    const auto cells = sortedCells(panel);
    QCOMPARE(cells.size(), 1);
    auto *imageWidget = cells.at(0)->findChild<ZoomableImageWidget *>();
    QVERIFY(imageWidget != nullptr);
    QTRY_COMPARE_WITH_TIMEOUT(imageWidget->image().size(), QSize(200, 200), 3000);

    // Zoom in and pan to the right (blue) half.
    imageWidget->setZoomLevel(2.5, QPointF(0.5, 0.5));
    imageWidget->setNormalizedPan(QPointF(-0.3, 0.0));

    const QImage composite = panel.buildComparisonImage();
    QVERIFY(!composite.isNull());

    bool foundBlue = false;
    bool foundRed = false;
    // Sample lower 65% of the composite where the image region resides.
    const int imageStartY = composite.height() * 35 / 100;
    for (int y = imageStartY; y < composite.height(); y += 4) {
        for (int x = 0; x < composite.width(); x += 4) {
            const QColor c = composite.pixelColor(x, y);
            if (c.blue() > 190 && c.red() < 60 && c.green() < 90) {
                foundBlue = true;
            }
            if (c.red() > 190 && c.blue() < 60 && c.green() < 60) {
                foundRed = true;
            }
        }
    }
    QVERIFY(foundBlue);
    QVERIFY(!foundRed);
}

void tst_ComparePanel::copyComparisonImage_doesNotMislabelDuringSwapPreview()
{
    QTemporaryDir root;
    QVERIFY(root.isValid());

    const QString folder0 = root.filePath(QStringLiteral("left_group"));
    const QString folder1 = root.filePath(QStringLiteral("right_group"));
    QVERIFY(QDir().mkpath(folder0));
    QVERIFY(QDir().mkpath(folder1));

    const QString image0Path = createImageInFolder(folder0, QStringLiteral("red.png"), QColor(220, 40, 40));
    const QString image1Path = createImageInFolder(folder1, QStringLiteral("green.png"), QColor(30, 170, 60));
    QVERIFY(!image0Path.isEmpty());
    QVERIFY(!image1Path.isEmpty());

    CompareSession session;
    ImageLoader loader;
    ComparePanel panel(&session, nullptr, &loader);
    panel.resize(1000, 700);
    panel.show();
    QVERIFY(QTest::qWaitForWindowExposed(&panel));

    QVERIFY(session.addFolder(folder0));
    QVERIFY(session.addFolder(folder1));
    panel.setSelectedImages({{folder0, image0Path}, {folder1, image1Path}});

    const auto cells = sortedCells(panel);
    QCOMPARE(cells.size(), 2);
    auto *widget0 = cells.at(0)->findChild<ZoomableImageWidget *>();
    auto *widget1 = cells.at(1)->findChild<ZoomableImageWidget *>();
    QVERIFY(widget0 != nullptr);
    QVERIFY(widget1 != nullptr);
    QTRY_VERIFY_WITH_TIMEOUT(!loader.getCachedImage(image0Path).isNull() &&
                             !loader.getCachedImage(image1Path).isNull(), 3000);
    QCoreApplication::processEvents();
    QCOMPARE(widget0->image().size(), QSize(32, 32));
    QCOMPARE(widget1->image().size(), QSize(32, 32));

    // Hold swap key '2' while cell 0 is active so cell 1 temporarily previews cell 0's red image.
    QTest::mouseClick(cells.at(0), Qt::LeftButton);
    QTest::keyPress(&panel, Qt::Key_2);
    QCOMPARE(widget1->image().pixelColor(16, 16), QColor(220, 40, 40));

    // Even during an active swap preview, buildComparisonImage() must keep cell 1's own green image.
    const QImage composite = panel.buildComparisonImage();
    QVERIFY(!composite.isNull());
    const int halfX = composite.width() / 2;
    const int imageStartY = composite.height() / 3;
    bool foundRedOnRight = false;
    bool foundGreenOnRight = false;
    for (int y = imageStartY; y < composite.height(); y += 4) {
        for (int x = halfX; x < composite.width(); x += 4) {
            const QColor c = composite.pixelColor(x, y);
            if (c.red() > 200 && c.green() < 60 && c.blue() < 60) {
                foundRedOnRight = true;
            }
            if (c.green() > 150 && c.red() < 50 && c.blue() < 80) {
                foundGreenOnRight = true;
            }
        }
    }
    QVERIFY(foundGreenOnRight);
    QVERIFY(!foundRedOnRight);

    // Copying should also restore the keyboard swap preview on cell 1.
    QVERIFY(panel.copyComparisonImageToClipboard());
    QCOMPARE(widget1->image().pixelColor(16, 16), QColor(30, 170, 60));
    QTest::keyRelease(&panel, Qt::Key_2);
}

void tst_ComparePanel::copyComparisonImage_handlesPartialGridToleranceAndReorder()
{
    QTemporaryDir root;
    QVERIFY(root.isValid());

    const QString folder0 = root.filePath(QStringLiteral("alpha"));
    const QString folder1 = root.filePath(QStringLiteral("beta"));
    QVERIFY(QDir().mkpath(folder0));
    QVERIFY(QDir().mkpath(folder1));

    const QString image0Path = createImageInFolder(folder0, QStringLiteral("a.png"), QColor(220, 40, 40));
    const QString image1Path = createImageInFolder(folder1, QStringLiteral("b.png"), QColor(30, 170, 60));
    QVERIFY(!image0Path.isEmpty());
    QVERIFY(!image1Path.isEmpty());

    CompareSession session;
    ImageLoader loader;
    ComparePanel panel(&session, nullptr, &loader);
    panel.resize(1000, 700);
    panel.show();
    QVERIFY(QTest::qWaitForWindowExposed(&panel));

    QVERIFY(session.addFolder(folder0));
    QVERIFY(session.addFolder(folder1));

    // Partial grid: only folder 0 has an image selected.
    panel.setSelectedImages({{folder0, image0Path}});
    auto cells = sortedCells(panel);
    QCOMPARE(cells.size(), 2);
    auto *widget0 = cells.at(0)->findChild<ZoomableImageWidget *>();
    auto *widget1 = cells.at(1)->findChild<ZoomableImageWidget *>();
    QVERIFY(widget0 != nullptr);
    QVERIFY(widget1 != nullptr);
    QTRY_COMPARE_WITH_TIMEOUT(widget0->image().size(), QSize(32, 32), 3000);

    const QImage partial = panel.buildComparisonImage();
    QVERIFY(!partial.isNull());
    const int partialHalfX = partial.width() / 2;
    const int partialBodyY = partial.height() / 3;
    bool partialRedLeft = false;
    bool partialRedRight = false;
    for (int y = partialBodyY; y < partial.height(); y += 4) {
        for (int x = 0; x < partialHalfX; x += 4) {
            const QColor c = partial.pixelColor(x, y);
            if (c.red() > 200 && c.green() < 60 && c.blue() < 60) {
                partialRedLeft = true;
            }
        }
        for (int x = partialHalfX; x < partial.width(); x += 4) {
            const QColor c = partial.pixelColor(x, y);
            if (c.red() > 200 && c.green() < 60 && c.blue() < 60) {
                partialRedRight = true;
            }
        }
    }
    QVERIFY(partialRedLeft);
    QVERIFY(!partialRedRight);

    // Load second image and switch cell 1 to a tolerance map; export should capture the diff map.
    panel.setSelectedImages({{folder0, image0Path}, {folder1, image1Path}});
    QTRY_COMPARE_WITH_TIMEOUT(widget1->image().size(), QSize(32, 32), 3000);
    panel.setCompareMode(ComparePanel::ToleranceMode);
    panel.setComparisonThreshold(10);
    auto *compareButton = cells.at(0)->findChild<QPushButton *>(QStringLiteral("compareTargetButton"));
    QVERIFY(compareButton != nullptr);
    QTest::mouseClick(compareButton, Qt::LeftButton);
    QTRY_VERIFY_WITH_TIMEOUT(widget1->image().pixelColor(16, 16).red() >
                             widget1->image().pixelColor(16, 16).green(), 3000);
    const QColor tolerancePixel = widget1->image().pixelColor(16, 16);

    const QImage toleranceComposite = panel.buildComparisonImage();
    QVERIFY(!toleranceComposite.isNull());
    bool foundTolerancePixelOnRight = false;
    bool foundOriginalGreenOnRight = false;
    for (int y = toleranceComposite.height() / 3; y < toleranceComposite.height(); y += 4) {
        for (int x = toleranceComposite.width() / 2; x < toleranceComposite.width(); x += 4) {
            const QColor c = toleranceComposite.pixelColor(x, y);
            if (std::abs(c.red() - tolerancePixel.red()) <= 5 &&
                std::abs(c.green() - tolerancePixel.green()) <= 5 &&
                std::abs(c.blue() - tolerancePixel.blue()) <= 5) {
                foundTolerancePixelOnRight = true;
            }
            if (c.green() > 150 && c.red() < 50 && c.blue() < 80) {
                foundOriginalGreenOnRight = true;
            }
        }
    }
    QVERIFY(foundTolerancePixelOnRight);
    QVERIFY(!foundOriginalGreenOnRight);

    // Return to swap mode and reorder folders; export order must follow the new grid order.
    panel.setCompareMode(ComparePanel::SwapMode);
    QVERIFY(session.swapFolders(0, 1));
    QCoreApplication::processEvents();

    const QImage reordered = panel.buildComparisonImage();
    QVERIFY(!reordered.isNull());
    bool greenOnLeft = false;
    bool redOnRight = false;
    for (int y = reordered.height() / 3; y < reordered.height(); y += 4) {
        for (int x = 0; x < reordered.width() / 2; x += 4) {
            const QColor c = reordered.pixelColor(x, y);
            if (c.green() > 150 && c.red() < 50 && c.blue() < 80) {
                greenOnLeft = true;
            }
        }
        for (int x = reordered.width() / 2; x < reordered.width(); x += 4) {
            const QColor c = reordered.pixelColor(x, y);
            if (c.red() > 200 && c.green() < 60 && c.blue() < 60) {
                redOnRight = true;
            }
        }
    }
    QVERIFY(greenOnLeft);
    QVERIFY(redOnRight);
}

void tst_ComparePanel::longFolderNames_elideHeadersWithoutHorizontalOverflow()
{
    QTemporaryDir root;
    QVERIFY(root.isValid());

    CompareSession session;
    ImageLoader loader;
    ImageMarkManager marks;
    ComparePanel panel(&session, nullptr, &loader);
    panel.setImageMarkManager(&marks);
    panel.resize(760, 720);
    panel.show();
    QVERIFY(QTest::qWaitForWindowExposed(&panel));

    QList<QPair<QString, QString>> selected;
    for (int i = 0; i < 8; ++i) {
        const QString folderName =
            QStringLiteral("very_long_experiment_comparison_folder_name_with_extra_metadata_%1").arg(i);
        const QString folder = root.filePath(folderName);
        QVERIFY(QDir().mkpath(folder));
        const QString imagePath = createImageInFolder(
            folder,
            QStringLiteral("extremely_long_rendered_output_frame_filename_%1.png").arg(i),
            QColor::fromHsv((i * 40) % 360, 220, 220));
        QVERIFY(!imagePath.isEmpty());
        QVERIFY(session.addFolder(folder));
        selected.append({folder, imagePath});
    }

    panel.setSelectedImages(selected);
    QCoreApplication::processEvents();

    auto *scrollArea = panel.findChild<QScrollArea *>();
    QVERIFY(scrollArea != nullptr);
    QCOMPARE(scrollArea->horizontalScrollBar()->maximum(), 0);

    const auto cells = findCells(panel);
    QCOMPARE(cells.size(), 8);
    for (QWidget *cell : cells) {
        auto *renameBtn = cell->findChild<QPushButton *>(QStringLiteral("compareCellRenameButton"));
        QVERIFY(renameBtn != nullptr);
        QVERIFY(!renameBtn->icon().isNull());

        auto *compareContainer = cell->findChild<QWidget *>(QStringLiteral("compareCellButtons"));
        auto *markContainer = cell->findChild<QWidget *>(QStringLiteral("imageMarkButtons"));
        QVERIFY(compareContainer != nullptr);
        QVERIFY(markContainer != nullptr);
        QVERIFY(markContainer->isVisible());
        QVERIFY(!compareContainer->geometry().intersects(markContainer->geometry()));
    }

    // Verify ResponsiveControlsLayout boundary behavior with 5 folders (4 compare
    // buttons + 6 mark buttons): wide cells keep both groups on one row without
    // wrapping the last compare button, and narrow cells stack them into two rows
    // with compare buttons staying horizontal on row 1.
    while (session.folderCount() > 5) {
        QVERIFY(session.removeFolderAt(session.folderCount() - 1));
    }
    QCoreApplication::processEvents();

    enum class LayoutMode { SingleRow, Stacked };
    auto verifyControlsGeometry = [&](LayoutMode &outMode) {
        const auto currentCells = findCells(panel);
        QCOMPARE(currentCells.size(), 5);
        for (int i = 0; i < currentCells.size(); ++i) {
            QWidget *cell = currentCells.at(i);
            auto *compareContainer = cell->findChild<QWidget *>(QStringLiteral("compareCellButtons"));
            auto *markContainer = cell->findChild<QWidget *>(QStringLiteral("imageMarkButtons"));
            QVERIFY(compareContainer != nullptr);
            QVERIFY(markContainer != nullptr);
            const QRect cRect = compareContainer->geometry();
            const QRect mRect = markContainer->geometry();
            QVERIFY(!cRect.intersects(mRect));

            const auto compareBtns = compareContainer->findChildren<QPushButton *>(
                QStringLiteral("compareTargetButton"));
            QCOMPARE(compareBtns.size(), 4);
            const int firstY = compareBtns.first()->y();
            for (int b = 0; b < compareBtns.size(); ++b) {
                QCOMPARE(compareBtns.at(b)->y(), firstY);
                for (int other = b + 1; other < compareBtns.size(); ++other) {
                    QVERIFY(!compareBtns.at(b)->geometry().intersects(compareBtns.at(other)->geometry()));
                }
            }

            const auto markBtns = markContainer->findChildren<QPushButton *>();
            QVERIFY(!markBtns.isEmpty());
            for (int b = 0; b < markBtns.size(); ++b) {
                for (int other = b + 1; other < markBtns.size(); ++other) {
                    QVERIFY(!markBtns.at(b)->geometry().intersects(markBtns.at(other)->geometry()));
                }
            }

            const bool isSingleRow = (cRect.right() < mRect.left() && mRect.top() <= cRect.bottom());
            const bool isStacked = (mRect.top() > cRect.bottom());
            QVERIFY2(isSingleRow || isStacked,
                     qPrintable(QStringLiteral("unexpected control rects compare=%1,%2 %3x%4 mark=%5,%6 %7x%8")
                                    .arg(cRect.x()).arg(cRect.y()).arg(cRect.width()).arg(cRect.height())
                                    .arg(mRect.x()).arg(mRect.y()).arg(mRect.width()).arg(mRect.height())));
            if (i == 0) {
                outMode = isSingleRow ? LayoutMode::SingleRow : LayoutMode::Stacked;
            }
        }
    };

    // Wide layout must place compare + mark controls on a single row.
    panel.resize(1100, 720);
    QCoreApplication::processEvents();
    LayoutMode wideMode = LayoutMode::Stacked;
    verifyControlsGeometry(wideMode);
    QCOMPARE(wideMode, LayoutMode::SingleRow);

    // Narrow layout must stack them into two compact rows.
    panel.resize(680, 720);
    QCoreApplication::processEvents();
    LayoutMode narrowMode = LayoutMode::SingleRow;
    verifyControlsGeometry(narrowMode);
    QCOMPARE(narrowMode, LayoutMode::Stacked);

    // Sweep in 1px steps across the transition to confirm adjacent widths cross
    // cleanly from Stacked to SingleRow with zero wrapped compare buttons.
    bool sawStacked = false;
    bool sawSingleRow = false;
    bool sawAdjacentTransition = false;
    LayoutMode prevMode = LayoutMode::Stacked;
    for (int w = 820; w <= 960; ++w) {
        panel.resize(w, 720);
        QCoreApplication::processEvents();
        LayoutMode mode = LayoutMode::Stacked;
        verifyControlsGeometry(mode);
        if (w > 820 && prevMode == LayoutMode::Stacked && mode == LayoutMode::SingleRow) {
            sawAdjacentTransition = true;
        }
        sawStacked = sawStacked || (mode == LayoutMode::Stacked);
        sawSingleRow = sawSingleRow || (mode == LayoutMode::SingleRow);
        prevMode = mode;
    }
    QVERIFY(sawStacked);
    QVERIFY(sawSingleRow);
    QVERIFY(sawAdjacentTransition);
}

void tst_ComparePanel::magnifierSynchronizesAcrossImages()
{
    QTemporaryDir root;
    QVERIFY(root.isValid());
    const QString leftFolder = root.filePath(QStringLiteral("left"));
    const QString rightFolder = root.filePath(QStringLiteral("right"));
    QVERIFY(QDir().mkpath(leftFolder));
    QVERIFY(QDir().mkpath(rightFolder));

    CompareSession session;
    ComparePanel panel(&session, nullptr, nullptr);
    panel.resize(1100, 600);
    panel.show();
    QVERIFY(QTest::qWaitForWindowExposed(&panel));
    QVERIFY(session.addFolder(leftFolder));
    QVERIFY(session.addFolder(rightFolder));
    panel.setSelectedImages({
        {leftFolder, createImageInFolder(leftFolder, QStringLiteral("left.png"), Qt::red)},
        {rightFolder, createImageInFolder(rightFolder, QStringLiteral("right.png"), Qt::blue)},
    });
    const auto cells = sortedCells(panel);
    QCOMPARE(cells.size(), 2);
    auto *left = cells[0]->findChild<ZoomableImageWidget *>();
    auto *right = cells[1]->findChild<ZoomableImageWidget *>();
    const auto *title = cells[0]->findChild<QLabel *>(QStringLiteral("compareCellHeaderLabel"));
    QVERIFY(left && right && title);
    QVERIFY(title->text().contains(QStringLiteral("left.png  ·  32 × 32")));
    QCoreApplication::processEvents();
    const QImage original = right->grab().toImage();
    const QImage plainCopy = panel.buildComparisonImage();
    QVERIFY(!plainCopy.isNull());

    panel.setMagnifierEnabled(true);
    const QPointF anchor = left->rect().center();
    const QPointF global = left->mapToGlobal(anchor.toPoint());
    QMouseEvent move(QEvent::MouseMove, anchor, global, Qt::NoButton, Qt::NoButton, Qt::NoModifier);
    QApplication::sendEvent(left, &move);
    const QImage magnified = right->grab().toImage();
    QVERIFY(magnified != original);

    QSignalSpy adjustments(left, &ZoomableImageWidget::magnifierParametersChanged);
    const auto scroll = [&](Qt::KeyboardModifier modifier, QPoint delta) {
        QWheelEvent event(anchor, global, {}, delta, Qt::NoButton, modifier,
                          Qt::NoScrollPhase, false);
        QApplication::sendEvent(left, &event);
        QVERIFY(event.isAccepted());
    };
    // Qt on Windows reports Alt+wheel as a horizontal angle delta.
    scroll(Qt::AltModifier, QPoint(4000, 0));
    QCOMPARE(adjustments.last().at(0).toDouble(), 16.0);
    scroll(Qt::AltModifier, QPoint(0, -4000));
    QCOMPARE(adjustments.last().at(0).toDouble(), 1.5);
    scroll(Qt::ControlModifier, QPoint(0, 4000));
    QCOMPARE(adjustments.last().at(1).toDouble(), 400.0);
    QVERIFY(right->grab().toImage() != magnified);
    scroll(Qt::ControlModifier, QPoint(0, -4000));
    QCOMPARE(adjustments.last().at(1).toDouble(), 64.0);
    QCOMPARE(left->zoomLevel(), 1.0);
    QCOMPARE(right->zoomLevel(), 1.0);

    const QImage withMagnifier = panel.buildComparisonImage();
    QCOMPARE(withMagnifier.size(), plainCopy.size());
    const int halfWidth = plainCopy.width() / 2;
    const int imageTop = plainCopy.height() / 2;
    for (int x : {0, halfWidth}) {
        const QRect imageRegion(x, imageTop, halfWidth, plainCopy.height() - imageTop);
        QVERIFY(withMagnifier.copy(imageRegion) != plainCopy.copy(imageRegion));
    }

    QEvent leave(QEvent::Leave);
    QApplication::sendEvent(left, &leave);
    QCOMPARE(right->grab().toImage(), original);
    QVERIFY(panel.copyComparisonImageToClipboard());
    QCOMPARE(QGuiApplication::clipboard()->image(), withMagnifier);
    panel.setMagnifierEnabled(false);
    QCOMPARE(panel.buildComparisonImage(), plainCopy);

    panel.setImageInformationVisible(true);
    QTRY_VERIFY(right->grab().toImage() != original);
    panel.setImageInformationVisible(false);
    QCOMPARE(right->grab().toImage(), original);
}

namespace
{
QString createCornerImage(const QString &folderPath,
                          const QString &name,
                          int width,
                          int height,
                          const QColor &topLeft,
                          const QColor &topRight,
                          const QColor &bottomLeft,
                          const QColor &bottomRight)
{
    QImage image(width, height, QImage::Format_ARGB32);
    image.fill(QColor(40, 40, 40));
    image.setPixelColor(0, 0, topLeft);
    image.setPixelColor(width - 1, 0, topRight);
    image.setPixelColor(0, height - 1, bottomLeft);
    image.setPixelColor(width - 1, height - 1, bottomRight);
    const QString path = folderPath + QLatin1Char('/') + name;
    return image.save(path) ? path : QString();
}
} // namespace

void tst_ComparePanel::rotateButtons_presentAboveEachGridImageInHeader()
{
    QTemporaryDir root;
    QVERIFY(root.isValid());

    CompareSession session;
    ComparePanel panel(&session, nullptr, nullptr);
    panel.resize(1100, 720);
    panel.show();
    QVERIFY(QTest::qWaitForWindowExposed(&panel));

    QList<QPair<QString, QString>> selected;
    for (int i = 0; i < 3; ++i) {
        const QString folder = root.filePath(QStringLiteral("folder_%1").arg(i));
        QVERIFY(QDir().mkpath(folder));
        const QString imagePath = createImageInFolder(
            folder, QStringLiteral("img_%1.png").arg(i), QColor::fromHsv(i * 90, 220, 220));
        QVERIFY(!imagePath.isEmpty());
        QVERIFY(session.addFolder(folder));
        selected.append({folder, imagePath});
    }
    panel.setSelectedImages(selected);
    QCoreApplication::processEvents();

    const auto cells = sortedCells(panel);
    QCOMPARE(cells.size(), 3);
    for (QWidget *cell : cells) {
        auto *rotateLeft = cell->findChild<QPushButton *>(
            QStringLiteral("compareCellRotateLeftButton"));
        auto *rotateRight = cell->findChild<QPushButton *>(
            QStringLiteral("compareCellRotateRightButton"));
        auto *renameBtn = cell->findChild<QPushButton *>(
            QStringLiteral("compareCellRenameButton"));
        auto *imageWidget = cell->findChild<ZoomableImageWidget *>();
        QVERIFY(rotateLeft != nullptr);
        QVERIFY(rotateRight != nullptr);
        QVERIFY(renameBtn != nullptr);
        QVERIFY(imageWidget != nullptr);

        QVERIFY(rotateLeft->isVisible());
        QVERIFY(rotateRight->isVisible());
        QVERIFY(!rotateLeft->icon().isNull());
        QVERIFY(!rotateRight->icon().isNull());
        QVERIFY(rotateLeft->toolTip().contains(QStringLiteral("Ctrl")));
        QVERIFY(rotateRight->toolTip().contains(QStringLiteral("Ctrl")));

        const QRect leftRect(rotateLeft->mapTo(cell, QPoint(0, 0)), rotateLeft->size());
        const QRect rightRect(rotateRight->mapTo(cell, QPoint(0, 0)), rotateRight->size());
        const QRect renameRect(renameBtn->mapTo(cell, QPoint(0, 0)), renameBtn->size());
        const QRect imageRect(imageWidget->mapTo(cell, QPoint(0, 0)), imageWidget->size());

        // Both rotation buttons sit above the image, left button to the left of right button,
        // without overlapping each other or the rename button.
        QVERIFY(leftRect.bottom() < imageRect.top());
        QVERIFY(rightRect.bottom() < imageRect.top());
        QVERIFY(leftRect.right() < rightRect.left());
        QVERIFY(!leftRect.intersects(rightRect));
        QVERIFY(!rightRect.intersects(renameRect));
    }
}

void tst_ComparePanel::rotateButtons_clickRotatesOnlyCurrentCellLeftAndRight()
{
    QTemporaryDir root;
    QVERIFY(root.isValid());

    CompareSession session;
    ComparePanel panel(&session, nullptr, nullptr);
    panel.resize(1100, 720);
    panel.show();
    QVERIFY(QTest::qWaitForWindowExposed(&panel));

    const QColor tl(220, 20, 20);
    const QColor tr(20, 220, 20);
    const QColor bl(20, 20, 220);
    const QColor br(220, 220, 20);

    QList<QPair<QString, QString>> selected;
    for (int i = 0; i < 3; ++i) {
        const QString folder = root.filePath(QStringLiteral("folder_%1").arg(i));
        QVERIFY(QDir().mkpath(folder));
        const QString imagePath = createCornerImage(
            folder, QStringLiteral("img_%1.png").arg(i), 6, 4, tl, tr, bl, br);
        QVERIFY(!imagePath.isEmpty());
        QVERIFY(session.addFolder(folder));
        selected.append({folder, imagePath});
    }
    panel.setSelectedImages(selected);
    QCoreApplication::processEvents();

    const auto cells = sortedCells(panel);
    QCOMPARE(cells.size(), 3);
    auto *w0 = cells[0]->findChild<ZoomableImageWidget *>();
    auto *w1 = cells[1]->findChild<ZoomableImageWidget *>();
    auto *w2 = cells[2]->findChild<ZoomableImageWidget *>();
    auto *header0 = cells[0]->findChild<QLabel *>(QStringLiteral("compareCellHeaderLabel"));
    auto *rotateLeft0 = cells[0]->findChild<QPushButton *>(
        QStringLiteral("compareCellRotateLeftButton"));
    auto *rotateRight0 = cells[0]->findChild<QPushButton *>(
        QStringLiteral("compareCellRotateRightButton"));
    QVERIFY(w0 && w1 && w2 && header0 && rotateLeft0 && rotateRight0);

    QCOMPARE(w0->image().size(), QSize(6, 4));
    QCOMPARE(panel.cellRotation(0), 0);
    QVERIFY(header0->text().contains(QStringLiteral("6 × 4")));
    QVERIFY(!header0->text().contains(QStringLiteral("°")));

    // Plain click Rotate Right on cell 0 rotates ONLY cell 0 clockwise 90° (6x4 -> 4x6).
    QTest::mouseClick(rotateRight0, Qt::LeftButton);
    QCOMPARE(panel.cellRotation(0), 90);
    QCOMPARE(panel.cellRotation(1), 0);
    QCOMPARE(panel.cellRotation(2), 0);
    QCOMPARE(w0->image().size(), QSize(4, 6));
    QCOMPARE(w0->image().pixelColor(0, 0), bl);
    QCOMPARE(w0->image().pixelColor(3, 0), tl);
    QCOMPARE(w0->image().pixelColor(0, 5), br);
    QCOMPARE(w0->image().pixelColor(3, 5), tr);
    QVERIFY(header0->text().contains(QStringLiteral("4 × 6")));
    QVERIFY(header0->text().contains(QStringLiteral("90°")));
    QCOMPARE(w1->image().size(), QSize(6, 4));
    QCOMPARE(w2->image().size(), QSize(6, 4));

    // Plain click Rotate Left returns cell 0 to 0°.
    QTest::mouseClick(rotateLeft0, Qt::LeftButton);
    QCOMPARE(panel.cellRotation(0), 0);
    QCOMPARE(w0->image().size(), QSize(6, 4));
    QCOMPARE(w0->image().pixelColor(0, 0), tl);
    QCOMPARE(w0->image().pixelColor(5, 0), tr);
    QVERIFY(header0->text().contains(QStringLiteral("6 × 4")));
    QVERIFY(!header0->text().contains(QStringLiteral("°")));

    // Plain click Rotate Left again rotates cell 0 counter-clockwise 90° (270°).
    QTest::mouseClick(rotateLeft0, Qt::LeftButton);
    QCOMPARE(panel.cellRotation(0), 270);
    QCOMPARE(panel.cellRotation(1), 0);
    QCOMPARE(w0->image().size(), QSize(4, 6));
    QCOMPARE(w0->image().pixelColor(0, 0), tr);
    QCOMPARE(w0->image().pixelColor(3, 0), br);
    QCOMPARE(w0->image().pixelColor(0, 5), tl);
    QCOMPARE(w0->image().pixelColor(3, 5), bl);
    QVERIFY(header0->text().contains(QStringLiteral("270°")));

    // Three more left clicks complete the full 360° cycle back to 0°.
    QTest::mouseClick(rotateLeft0, Qt::LeftButton);
    QCOMPARE(panel.cellRotation(0), 180);
    QTest::mouseClick(rotateLeft0, Qt::LeftButton);
    QCOMPARE(panel.cellRotation(0), 90);
    QTest::mouseClick(rotateLeft0, Qt::LeftButton);
    QCOMPARE(panel.cellRotation(0), 0);
    QCOMPARE(w0->image().size(), QSize(6, 4));
    QCOMPARE(w0->image().pixelColor(0, 0), tl);
}

void tst_ComparePanel::rotateButtons_ctrlClickRotatesAllCells()
{
    QTemporaryDir root;
    QVERIFY(root.isValid());

    CompareSession session;
    ComparePanel panel(&session, nullptr, nullptr);
    panel.resize(1100, 720);
    panel.show();
    QVERIFY(QTest::qWaitForWindowExposed(&panel));

    const QColor tl(220, 20, 20);
    const QColor tr(20, 220, 20);
    const QColor bl(20, 20, 220);
    const QColor br(220, 220, 20);

    QStringList folders;
    QList<QPair<QString, QString>> selected;
    for (int i = 0; i < 4; ++i) {
        const QString folder = root.filePath(QStringLiteral("folder_%1").arg(i));
        QVERIFY(QDir().mkpath(folder));
        folders.append(folder);
        QVERIFY(session.addFolder(folder));
        // Leave cell 3 empty to verify Ctrl+click skips unloaded slots cleanly.
        if (i < 3) {
            const QString imagePath = createCornerImage(
                folder, QStringLiteral("img_%1.png").arg(i), 6, 4, tl, tr, bl, br);
            QVERIFY(!imagePath.isEmpty());
            selected.append({folder, imagePath});
        }
    }
    panel.setSelectedImages(selected);
    QCoreApplication::processEvents();

    const auto cells = sortedCells(panel);
    QCOMPARE(cells.size(), 4);
    auto *w0 = cells[0]->findChild<ZoomableImageWidget *>();
    auto *w1 = cells[1]->findChild<ZoomableImageWidget *>();
    auto *w2 = cells[2]->findChild<ZoomableImageWidget *>();
    auto *w3 = cells[3]->findChild<ZoomableImageWidget *>();
    auto *rotateRight0 = cells[0]->findChild<QPushButton *>(
        QStringLiteral("compareCellRotateRightButton"));
    auto *rotateRight1 = cells[1]->findChild<QPushButton *>(
        QStringLiteral("compareCellRotateRightButton"));
    auto *rotateLeft2 = cells[2]->findChild<QPushButton *>(
        QStringLiteral("compareCellRotateLeftButton"));
    QVERIFY(w0 && w1 && w2 && w3 && rotateRight0 && rotateRight1 && rotateLeft2);

    // Pre-rotate cell 0 by 90° so cells start at different angles (90°, 0°, 0°, empty).
    QTest::mouseClick(rotateRight0, Qt::LeftButton);
    QCOMPARE(panel.cellRotation(0), 90);
    QCOMPARE(panel.cellRotation(1), 0);
    QCOMPARE(panel.cellRotation(2), 0);
    QCOMPARE(panel.cellRotation(3), 0);

    // Ctrl+click Rotate Right on cell 1 advances ALL populated grids by +90°.
    QTest::mouseClick(rotateRight1, Qt::LeftButton, Qt::ControlModifier);
    QCOMPARE(panel.cellRotation(0), 180);
    QCOMPARE(panel.cellRotation(1), 90);
    QCOMPARE(panel.cellRotation(2), 90);
    QCOMPARE(panel.cellRotation(3), 0);
    QCOMPARE(w0->image().size(), QSize(6, 4));
    QCOMPARE(w0->image().pixelColor(0, 0), br);
    QCOMPARE(w1->image().size(), QSize(4, 6));
    QCOMPARE(w1->image().pixelColor(0, 0), bl);
    QCOMPARE(w2->image().size(), QSize(4, 6));
    QCOMPARE(w2->image().pixelColor(0, 0), bl);
    QVERIFY(w3->image().isNull());

    // Ctrl+click Rotate Left on cell 2 rotates ALL populated grids by -90°.
    QTest::mouseClick(rotateLeft2, Qt::LeftButton, Qt::ControlModifier);
    QCOMPARE(panel.cellRotation(0), 90);
    QCOMPARE(panel.cellRotation(1), 0);
    QCOMPARE(panel.cellRotation(2), 0);
    QCOMPARE(panel.cellRotation(3), 0);
    QCOMPARE(w0->image().size(), QSize(4, 6));
    QCOMPARE(w1->image().size(), QSize(6, 4));
    QCOMPARE(w2->image().size(), QSize(6, 4));
    QCOMPARE(w1->image().pixelColor(0, 0), tl);
    QCOMPARE(w2->image().pixelColor(0, 0), tl);
}

void tst_ComparePanel::rotateButtons_integratesWithSwapToleranceResizeCopyReorderAndSwitch()
{
    QTemporaryDir root;
    QVERIFY(root.isValid());

    const QString folder0 = root.filePath(QStringLiteral("folder_0"));
    const QString folder1 = root.filePath(QStringLiteral("folder_1"));
    QVERIFY(QDir().mkpath(folder0));
    QVERIFY(QDir().mkpath(folder1));

    // Upright 40x20 image with left half red and right half blue.
    QImage upright(40, 20, QImage::Format_ARGB32);
    for (int y = 0; y < upright.height(); ++y) {
        for (int x = 0; x < upright.width(); ++x) {
            upright.setPixelColor(x, y, x < 20 ? QColor(220, 30, 30) : QColor(30, 60, 220));
        }
    }
    const QString path0 = folder0 + QStringLiteral("/upright.png");
    QVERIFY(upright.save(path0));

    // Second image is the same pattern pre-rotated 90° CCW (20x40: bottom half red, top half blue),
    // so rotating it 90° clockwise aligns it pixel-for-pixel with upright!
    QImage sideways(20, 40, QImage::Format_ARGB32);
    for (int y = 0; y < sideways.height(); ++y) {
        for (int x = 0; x < sideways.width(); ++x) {
            sideways.setPixelColor(x, y, y >= 20 ? QColor(220, 30, 30) : QColor(30, 60, 220));
        }
    }
    const QString path1 = folder1 + QStringLiteral("/sideways.png");
    QVERIFY(sideways.save(path1));

    const QString path0Alt = createImageInFolder(folder0, QStringLiteral("alt.png"), Qt::green);
    QVERIFY(!path0Alt.isEmpty());

    CompareSession session;
    ComparePanel panel(&session, nullptr, nullptr);
    panel.resize(1100, 720);
    panel.show();
    QVERIFY(QTest::qWaitForWindowExposed(&panel));

    QVERIFY(session.addFolder(folder0));
    QVERIFY(session.addFolder(folder1));
    panel.setSelectedImages({{folder0, path0}, {folder1, path1}});
    QCoreApplication::processEvents();

    auto cells = sortedCells(panel);
    QCOMPARE(cells.size(), 2);
    auto *w0 = cells[0]->findChild<ZoomableImageWidget *>();
    auto *w1 = cells[1]->findChild<ZoomableImageWidget *>();
    auto *rotateRight0 = cells[0]->findChild<QPushButton *>(
        QStringLiteral("compareCellRotateRightButton"));
    auto *rotateRight1 = cells[1]->findChild<QPushButton *>(
        QStringLiteral("compareCellRotateRightButton"));
    auto *compareBtn0 = cells[0]->findChild<QPushButton *>(
        QStringLiteral("compareTargetButton"));
    QVERIFY(w0 && w1 && rotateRight0 && rotateRight1 && compareBtn0);

    // 1. Tolerance mode: before rotating cell 1, tolerance map has target cell 1's size (20x40)
    // and marks mismatched pixels red.
    panel.setCompareMode(ComparePanel::ToleranceMode);
    panel.setComparisonThreshold(5);
    QTest::mouseClick(compareBtn0, Qt::LeftButton);
    QTRY_VERIFY_WITH_TIMEOUT(w1->image().size() == QSize(20, 40) &&
                             w1->image().pixelColor(5, 10).red() > w1->image().pixelColor(5, 10).green() + 50,
                             3000);

    // Rotate cell 1 right by 90°: cell 1 now matches cell 0 pixel-for-pixel, so
    // the active tolerance map refreshes automatically into zero-diff grayscale!
    QTest::mouseClick(rotateRight1, Qt::LeftButton);
    QCOMPARE(panel.cellRotation(1), 90);
    QTRY_VERIFY_WITH_TIMEOUT(
        w1->image().size() == QSize(40, 20) &&
        w1->image().pixelColor(5, 10).red() == w1->image().pixelColor(5, 10).green() &&
        w1->image().pixelColor(5, 10).green() == w1->image().pixelColor(5, 10).blue(),
        3000);

    // 2. Swap mode: return to SwapMode, rotate cell 0 by 90° (20x40), press compare button ->
    // cell 1 previews cell 0's rotated 20x40 image, release restores cell 1's rotated 40x20 image.
    panel.setCompareMode(ComparePanel::SwapMode);
    QCOMPARE(w1->image().size(), QSize(40, 20));
    QTest::mouseClick(rotateRight0, Qt::LeftButton);
    QCOMPARE(panel.cellRotation(0), 90);
    QCOMPARE(w0->image().size(), QSize(20, 40));

    QTest::mousePress(compareBtn0, Qt::LeftButton);
    QCOMPARE(w1->image().size(), QSize(20, 40));
    QTest::mouseRelease(compareBtn0, Qt::LeftButton);
    QCOMPARE(w1->image().size(), QSize(40, 20));

    // 3. Copy comparison image captures rotated orientation (top red / bottom blue for cell 0).
    const QImage composite = panel.buildComparisonImage();
    QVERIFY(!composite.isNull());
    bool sawTopRedOnLeft = false;
    bool sawBottomBlueOnLeft = false;
    const int leftHalfW = composite.width() / 2;
    const int midY = composite.height() * 65 / 100;
    for (int y = composite.height() / 3; y < midY; y += 2) {
        for (int x = 0; x < leftHalfW; x += 2) {
            const QColor c = composite.pixelColor(x, y);
            if (c.red() > 190 && c.blue() < 60 && c.green() < 60) {
                sawTopRedOnLeft = true;
            }
        }
    }
    for (int y = midY; y < composite.height(); y += 2) {
        for (int x = 0; x < leftHalfW; x += 2) {
            const QColor c = composite.pixelColor(x, y);
            if (c.blue() > 190 && c.red() < 60 && c.green() < 90) {
                sawBottomBlueOnLeft = true;
            }
        }
    }
    QVERIFY(sawTopRedOnLeft);
    QVERIFY(sawBottomBlueOnLeft);

    // 4. Resize-to-largest uses rotated dimensions: cell 0 is 20x40, cell 1 is 40x20 ->
    // equal area 800, wider wins (40x20); rotate cell 1 by +90° (now 180°, 20x40) ->
    // both become 20x40, and rotating cell 0 back to 0° (40x20) makes reference 40x20!
    panel.setResizeToFirstImageEnabled(true);
    QTRY_COMPARE_WITH_TIMEOUT(w0->image().size(), QSize(40, 20), 3000);
    QTRY_COMPARE_WITH_TIMEOUT(w1->image().size(), QSize(40, 20), 3000);
    QTest::mouseClick(rotateRight1, Qt::LeftButton); // cell 1: 90° -> 180° (20x40)
    QCOMPARE(panel.cellRotation(1), 180);
    QTRY_COMPARE_WITH_TIMEOUT(w0->image().size(), QSize(20, 40), 3000);
    QTRY_COMPARE_WITH_TIMEOUT(w1->image().size(), QSize(20, 40), 3000);
    panel.setResizeToFirstImageEnabled(false);

    // 5. Folder swap carries rotation state and keeps button targets wired to the moved cell.
    // Currently cell 0 has 90°, cell 1 has 180°.
    QVERIFY(session.swapFolders(0, 1));
    QCoreApplication::processEvents();
    QCOMPARE(panel.cellRotation(0), 180);
    QCOMPARE(panel.cellRotation(1), 90);
    cells = sortedCells(panel);
    auto *swappedRotateRight0 = cells[0]->findChild<QPushButton *>(
        QStringLiteral("compareCellRotateRightButton"));
    QVERIFY(swappedRotateRight0 != nullptr);
    QTest::mouseClick(swappedRotateRight0, Qt::LeftButton);
    QCOMPARE(panel.cellRotation(0), 270);
    QCOMPARE(panel.cellRotation(1), 90);

    // 6. Switching to a different image resets only that cell's rotation to 0°.
    panel.setSelectedImages({{folder1, path1}, {folder0, path0Alt}});
    QCoreApplication::processEvents();
    QCOMPARE(panel.cellRotation(0), 270);
    QCOMPARE(panel.cellRotation(1), 0);

    // 7. Preview-to-full upgrade preserves user rotation made while preview was displayed.
    const QString pendingPath = folder0 + QStringLiteral("/pending_upgrade.png");
    panel.setSelectedImages({{folder1, path1}, {folder0, pendingPath}});
    QImage previewImg(12, 8, QImage::Format_ARGB32);
    previewImg.fill(Qt::cyan);
    QVERIFY(QMetaObject::invokeMethod(&panel, "onThumbnailReady",
                                      Qt::DirectConnection,
                                      Q_ARG(QString, pendingPath),
                                      Q_ARG(QImage, previewImg)));
    cells = sortedCells(panel);
    auto *swappedWidget1 = cells[1]->findChild<ZoomableImageWidget *>();
    auto *swappedRotateLeft1 = cells[1]->findChild<QPushButton *>(
        QStringLiteral("compareCellRotateLeftButton"));
    QVERIFY(swappedWidget1 && swappedRotateLeft1);
    QCOMPARE(swappedWidget1->image().size(), QSize(12, 8));

    QTest::mouseClick(swappedRotateLeft1, Qt::LeftButton);
    QCOMPARE(panel.cellRotation(1), 270);
    QCOMPARE(swappedWidget1->image().size(), QSize(8, 12));

    QImage fullImg(24, 16, QImage::Format_ARGB32);
    fullImg.fill(Qt::magenta);
    QVERIFY(QMetaObject::invokeMethod(&panel, "onImageReady",
                                      Qt::DirectConnection,
                                      Q_ARG(QString, pendingPath),
                                      Q_ARG(QImage, fullImg)));
    QCOMPARE(panel.cellRotation(1), 270);
    QCOMPARE(swappedWidget1->image().size(), QSize(16, 24));
}

QTEST_MAIN(tst_ComparePanel)
#include "tst_ComparePanel.moc"
