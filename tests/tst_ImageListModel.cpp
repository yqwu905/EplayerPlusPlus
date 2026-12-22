#include <QtTest>
#include <QTemporaryDir>
#include <QImage>
#include <QFile>
#include <QSignalSpy>
#include <QElapsedTimer>
#include <QThreadPool>

#include "models/ImageListModel.h"
#include "services/ImageLoader.h"
#include "services/ImageMarkManager.h"

class tst_ImageListModel : public QObject
{
    Q_OBJECT

private slots:
    void initTestCase();

    void testInitialState();
    void testSetFolder();
    void testSetFolder_empty();
    void testSetFolder_nonExistent();
    void testSetFolderAsync();
    void testIsLoading();
    void testFolderName();
    void testRefresh();
    void testImagePathAt();
    void testImagePathAt_invalid();
    void testFileNameAt();
    void testFileNameAt_invalid();
    void testImageCount();
    void testIndexOfFileName();
    void testIndexOfFileName_notFound();

    void testDataDisplayRole();
    void testDataFilePathRole();
    void testDataFileNameRole();
    void testDataIsSelectedRole();
    void testDataMarkRole_loadsExistingJson();
    void testDataVlmMetadataRolesAndTooltip();
    void testFilters_fileNameAndCategory();
    void testSetFilters_rebuildsOnce();
    void testCategoryFilter_updatesIncrementallyOnMarkChange();
    void testMarkChangedBeforeScanBatch_initializesLaterRow();

    void testSelection();
    void testSelection_outOfRange();
    void testClearSelection();
    void testSelectedIndices();
    void testSelectionSignal();
    void testSetMarkAt_persistsAndEmitsDataChanged();

    void testRowCount();
    void testRowCount_withParent();

    void testHasMoreToLoad_initial();
    void testScanProgressAndIncrementalInsert();
    void testRapidFolderSwitchAndDestruction_doNotWaitForStaleScan();
    void testFilteredScan_insertsByBatch();
    void testFolderOrder_sortedAcrossBatches();
    void testLoadNextThumbnailBatch();
    void testLoadNextThumbnailBatch_resetsOnSetFolder();
    void testHasMoreToLoad_emptyFolder();
    void testThumbnailReady_ignoresLargeSharedPreview();
    void testSetThumbnailSize_upgradesVisibleThumbnailResolution();

private:
    // Helper: set folder and wait for async scan to complete
    void setFolderAndWait(ImageListModel &model, const QString &folder);

    QTemporaryDir m_tempDir;
    QString m_testDir;
    QString m_emptyDir;
};

namespace
{
QString reloadedMark(const QString &folderPath, const QString &imagePath)
{
    ImageMarkManager reloaded;
    if (!reloaded.loadFolder(folderPath)) {
        return QString();
    }
    return reloaded.markForImage(folderPath, imagePath);
}
}

void tst_ImageListModel::setFolderAndWait(ImageListModel &model, const QString &folder)
{
    QSignalSpy spy(&model, &ImageListModel::folderReady);
    model.setFolder(folder);
    QVERIFY(spy.wait(5000));
}

void tst_ImageListModel::initTestCase()
{
    QVERIFY(m_tempDir.isValid());

    // Create test images in a directory
    m_testDir = m_tempDir.filePath("images");
    QDir().mkpath(m_testDir);

    m_emptyDir = m_tempDir.filePath("empty");
    QDir().mkpath(m_emptyDir);

    // Create test images: apple.png, banana.png, cherry.png
    QStringList names = {"apple.png", "banana.png", "cherry.png"};
    for (const QString &name : names) {
        QImage img(10, 10, QImage::Format_ARGB32);
        img.fill(Qt::red);
        QVERIFY(img.save(m_testDir + "/" + name));
    }
}

void tst_ImageListModel::testInitialState()
{
    ImageListModel model;
    QCOMPARE(model.rowCount(), 0);
    QCOMPARE(model.imageCount(), 0);
    QVERIFY(model.folderPath().isEmpty());
    QVERIFY(model.selectedIndices().isEmpty());
    QVERIFY(!model.isLoading());
    QVERIFY(!model.hasMoreToLoad());
}

void tst_ImageListModel::testSetFolder()
{
    ImageListModel model;
    setFolderAndWait(model, m_testDir);
    QCOMPARE(model.folderPath(), m_testDir);
    QCOMPARE(model.imageCount(), 3);
    QVERIFY(!model.isLoading());
}

void tst_ImageListModel::testSetFolder_empty()
{
    ImageListModel model;
    setFolderAndWait(model, m_emptyDir);
    QCOMPARE(model.imageCount(), 0);
}

void tst_ImageListModel::testSetFolder_nonExistent()
{
    ImageListModel model;
    setFolderAndWait(model, "/nonexistent/path");
    QCOMPARE(model.imageCount(), 0);
}

void tst_ImageListModel::testSetFolderAsync()
{
    ImageListModel model;
    QSignalSpy spy(&model, &ImageListModel::folderReady);

    model.setFolder(m_testDir);

    // Model should initially have 0 images (scan is async)
    QCOMPARE(model.imageCount(), 0);

    // Wait for folderReady signal
    QVERIFY(spy.wait(5000));
    QCOMPARE(spy.count(), 1);

    // Now images should be available
    QCOMPARE(model.imageCount(), 3);
    QVERIFY(!model.isLoading());
}

void tst_ImageListModel::testIsLoading()
{
    ImageListModel model;
    QVERIFY(!model.isLoading());

    QSignalSpy spy(&model, &ImageListModel::folderReady);
    model.setFolder(m_testDir);

    // Should be loading immediately after setFolder
    QVERIFY(model.isLoading());

    // Wait for completion
    QVERIFY(spy.wait(5000));
    QVERIFY(!model.isLoading());
}

void tst_ImageListModel::testFolderName()
{
    ImageListModel model;
    setFolderAndWait(model, m_testDir);
    QCOMPARE(model.folderName(), "images");
}

void tst_ImageListModel::testRefresh()
{
    ImageListModel model;
    setFolderAndWait(model, m_testDir);
    int count = model.imageCount();

    // Add a new image
    QImage img(10, 10, QImage::Format_ARGB32);
    img.fill(Qt::blue);
    img.save(m_testDir + "/date.png");

    QSignalSpy spy(&model, &ImageListModel::folderReady);
    model.refresh();
    QVERIFY(spy.wait(5000));
    QCOMPARE(model.imageCount(), count + 1);

    // Clean up the extra image
    QFile::remove(m_testDir + "/date.png");
}

void tst_ImageListModel::testImagePathAt()
{
    ImageListModel model;
    setFolderAndWait(model, m_testDir);

    // Images are sorted, so apple.png should be first
    QString path = model.imagePathAt(0);
    QVERIFY(path.endsWith("apple.png"));
}

void tst_ImageListModel::testImagePathAt_invalid()
{
    ImageListModel model;
    setFolderAndWait(model, m_testDir);
    QVERIFY(model.imagePathAt(-1).isEmpty());
    QVERIFY(model.imagePathAt(999).isEmpty());
}

void tst_ImageListModel::testFileNameAt()
{
    ImageListModel model;
    setFolderAndWait(model, m_testDir);
    QCOMPARE(model.fileNameAt(0), "apple.png");
}

void tst_ImageListModel::testFileNameAt_invalid()
{
    ImageListModel model;
    setFolderAndWait(model, m_testDir);
    QVERIFY(model.fileNameAt(-1).isEmpty());
    QVERIFY(model.fileNameAt(999).isEmpty());
}

void tst_ImageListModel::testImageCount()
{
    ImageListModel model;
    QCOMPARE(model.imageCount(), 0);
    setFolderAndWait(model, m_testDir);
    QCOMPARE(model.imageCount(), 3);
}

void tst_ImageListModel::testIndexOfFileName()
{
    ImageListModel model;
    setFolderAndWait(model, m_testDir);
    QCOMPARE(model.indexOfFileName("apple.png"), 0);
    QCOMPARE(model.indexOfFileName("banana.png"), 1);
    QCOMPARE(model.indexOfFileName("cherry.png"), 2);
}

void tst_ImageListModel::testIndexOfFileName_notFound()
{
    ImageListModel model;
    setFolderAndWait(model, m_testDir);
    QCOMPARE(model.indexOfFileName("nonexistent.png"), -1);
}

void tst_ImageListModel::testDataDisplayRole()
{
    ImageListModel model;
    setFolderAndWait(model, m_testDir);
    QVariant data = model.data(model.index(0), Qt::DisplayRole);
    QCOMPARE(data.toString(), "apple.png");
}

void tst_ImageListModel::testDataFilePathRole()
{
    ImageListModel model;
    setFolderAndWait(model, m_testDir);
    QVariant data = model.data(model.index(0), ImageListModel::FilePathRole);
    QVERIFY(data.toString().endsWith("apple.png"));
    QVERIFY(QDir::isAbsolutePath(data.toString())); // absolute path
}

void tst_ImageListModel::testDataFileNameRole()
{
    ImageListModel model;
    setFolderAndWait(model, m_testDir);
    QVariant data = model.data(model.index(1), ImageListModel::FileNameRole);
    QCOMPARE(data.toString(), "banana.png");
}

void tst_ImageListModel::testDataIsSelectedRole()
{
    ImageListModel model;
    setFolderAndWait(model, m_testDir);

    QVERIFY(!model.data(model.index(0), ImageListModel::IsSelectedRole).toBool());

    model.setSelected(0, true);
    QVERIFY(model.data(model.index(0), ImageListModel::IsSelectedRole).toBool());
}

void tst_ImageListModel::testDataMarkRole_loadsExistingJson()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());

    const QString imagePath = dir.filePath("marked.png");
    QImage img(10, 10, QImage::Format_ARGB32);
    img.fill(Qt::cyan);
    QVERIFY(img.save(imagePath));

    ImageMarkManager writer;
    QVERIFY(writer.setMarkForImage(dir.path(), imagePath, "C"));
    QTRY_COMPARE(reloadedMark(dir.path(), imagePath), QStringLiteral("C"));

    ImageMarkManager reader;
    ImageListModel model;
    model.setImageMarkManager(&reader);
    // Directory scanning and mark replay finish on independent worker pools.
    QSignalSpy marksLoaded(&reader, &ImageMarkManager::folderLoaded);
    setFolderAndWait(model, dir.path());

    QCOMPARE(model.imageCount(), 1);
    QTRY_VERIFY(!marksLoaded.isEmpty());
    QCOMPARE(model.markAt(0), QStringLiteral("C"));
    QCOMPARE(model.data(model.index(0), ImageListModel::MarkRole).toString(),
             QStringLiteral("C"));
}

void tst_ImageListModel::testDataVlmMetadataRolesAndTooltip()
{
    ImageMarkManager manager;
    const QString imagePath = QDir(m_testDir).filePath(QStringLiteral("apple.png"));
    const QString reason = QStringLiteral("VLM reason for class E.");
    QVERIFY(manager.setVlmMarkForImage(m_testDir, imagePath, "E", reason));

    ImageListModel model;
    model.setImageMarkManager(&manager);
    setFolderAndWait(model, m_testDir);

    const int row = model.indexOfFileName(QStringLiteral("apple.png"));
    QVERIFY(row >= 0);
    const QModelIndex idx = model.index(row);
    QCOMPARE(model.data(idx, ImageListModel::MarkRole).toString(), QStringLiteral("E"));
    QCOMPARE(model.data(idx, ImageListModel::MarkSourceRole).toString(),
             ImageMarkManager::vlmSource());
    QCOMPARE(model.data(idx, ImageListModel::MarkReasonRole).toString(), reason);
    QCOMPARE(model.data(idx, Qt::ToolTipRole).toString(), reason);

    QVERIFY(model.setMarkAt(row, QStringLiteral("E")));
    QCOMPARE(model.data(idx, ImageListModel::MarkRole).toString(), QStringLiteral("E"));
    QVERIFY(model.data(idx, ImageListModel::MarkSourceRole).toString().isEmpty());
    QVERIFY(model.data(idx, ImageListModel::MarkReasonRole).toString().isEmpty());
    QVERIFY(model.data(idx, Qt::ToolTipRole).toString().isEmpty());
}

void tst_ImageListModel::testFilters_fileNameAndCategory()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());

    QImage img(10, 10, QImage::Format_ARGB32);
    img.fill(Qt::green);
    const QString alphaCatPath = dir.filePath("alpha_cat.png");
    const QString betaCatPath = dir.filePath("beta_cat.png");
    const QString alphaDogPath = dir.filePath("alpha_dog.png");
    const QString plainPath = dir.filePath("plain.png");
    QVERIFY(img.save(alphaCatPath));
    QVERIFY(img.save(betaCatPath));
    QVERIFY(img.save(alphaDogPath));
    QVERIFY(img.save(plainPath));

    ImageMarkManager manager;
    QVERIFY(manager.setMarkForImage(dir.path(), alphaCatPath, "A"));
    QVERIFY(manager.setMarkForImage(dir.path(), alphaDogPath, "A"));
    QVERIFY(manager.setMarkForImage(dir.path(), betaCatPath, "B"));

    ImageListModel model;
    model.setImageMarkManager(&manager);
    setFolderAndWait(model, dir.path());

    QCOMPARE(model.unfilteredImageCount(), 4);
    QCOMPARE(model.imageCount(), 4);

    model.setFileNameFilter(QStringLiteral("cat"));
    QCOMPARE(model.imageCount(), 2);
    QVERIFY(model.indexOfFileName(QStringLiteral("alpha_cat.png")) >= 0);
    QVERIFY(model.indexOfFileName(QStringLiteral("beta_cat.png")) >= 0);
    QCOMPARE(model.indexOfFileName(QStringLiteral("alpha_dog.png")), -1);

    model.setCategoryFilter(QStringLiteral("A"));
    QCOMPARE(model.imageCount(), 1);
    QCOMPARE(model.fileNameAt(0), QStringLiteral("alpha_cat.png"));

    model.setFileNameFilter(QString());
    QCOMPARE(model.imageCount(), 2);
    QVERIFY(model.indexOfFileName(QStringLiteral("alpha_cat.png")) >= 0);
    QVERIFY(model.indexOfFileName(QStringLiteral("alpha_dog.png")) >= 0);
}

void tst_ImageListModel::testSetFilters_rebuildsOnce()
{
    ImageListModel model;
    setFolderAndWait(model, m_testDir);

    QSignalSpy resetSpy(&model, &QAbstractItemModel::modelReset);
    const QString applePath = QDir(m_testDir).filePath(QStringLiteral("apple.png"));
    model.setFilters(QStringLiteral("app"), QString(), {applePath}, true);

    QCOMPARE(resetSpy.count(), 1);
    QCOMPARE(model.imageCount(), 1);
    QCOMPARE(model.fileNameAt(0), QStringLiteral("apple.png"));
}

void tst_ImageListModel::testCategoryFilter_updatesIncrementallyOnMarkChange()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());

    QImage img(10, 10, QImage::Format_ARGB32);
    img.fill(Qt::green);
    const QString firstPath = dir.filePath("first.png");
    const QString secondPath = dir.filePath("second.png");
    QVERIFY(img.save(firstPath));
    QVERIFY(img.save(secondPath));

    ImageMarkManager manager;
    ImageListModel model;
    model.setImageMarkManager(&manager);
    setFolderAndWait(model, dir.path());

    model.setCategoryFilter(QStringLiteral("A"));
    QCOMPARE(model.imageCount(), 0);

    QSignalSpy resetSpy(&model, &QAbstractItemModel::modelReset);
    QSignalSpy insertSpy(&model, &QAbstractItemModel::rowsInserted);
    QSignalSpy removeSpy(&model, &QAbstractItemModel::rowsRemoved);

    QVERIFY(manager.setMarkForImage(dir.path(), firstPath, "A"));
    QCOMPARE(model.imageCount(), 1);
    QCOMPARE(model.fileNameAt(0), QStringLiteral("first.png"));
    QCOMPARE(resetSpy.count(), 0);
    QCOMPARE(insertSpy.count(), 1);

    QVERIFY(model.setMarkAt(0, QString()));
    QCOMPARE(model.imageCount(), 0);
    QCOMPARE(resetSpy.count(), 0);
    QCOMPARE(removeSpy.count(), 1);

    QVERIFY(manager.setMarkForImage(dir.path(), secondPath, "A"));
    QCOMPARE(model.imageCount(), 1);
    QCOMPARE(model.fileNameAt(0), QStringLiteral("second.png"));
    QCOMPARE(resetSpy.count(), 0);
    QCOMPARE(insertSpy.count(), 2);
}

void tst_ImageListModel::testMarkChangedBeforeScanBatch_initializesLaterRow()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString path = dir.filePath(QStringLiteral("late.png"));
    QImage image(12, 12, QImage::Format_ARGB32);
    image.fill(Qt::yellow);
    QVERIFY(image.save(path));

    ImageMarkManager manager;
    ImageListModel model;
    model.setImageMarkManager(&manager);
    QSignalSpy readySpy(&model, &ImageListModel::folderReady);
    model.setFolder(dir.path());

    // appendScanBatch is queued back to this thread, so without processing
    // events this markChanged signal necessarily arrives before the row exists.
    QVERIFY(manager.setMarkForImage(dir.path(), path, QStringLiteral("C")));
    QTRY_COMPARE_WITH_TIMEOUT(readySpy.count(), 1, 5000);

    QCOMPARE(model.imageCount(), 1);
    QCOMPARE(model.markAt(0), QStringLiteral("C"));
    model.setCategoryFilter(QStringLiteral("C"));
    QCOMPARE(model.imageCount(), 1);
}

void tst_ImageListModel::testSelection()
{
    ImageListModel model;
    setFolderAndWait(model, m_testDir);

    model.setSelected(0, true);
    QVERIFY(model.isSelected(0));
    QVERIFY(!model.isSelected(1));

    model.setSelected(1, true);
    QVERIFY(model.isSelected(0));
    QVERIFY(model.isSelected(1));

    model.setSelected(0, false);
    QVERIFY(!model.isSelected(0));
    QVERIFY(model.isSelected(1));
}

void tst_ImageListModel::testSelection_outOfRange()
{
    ImageListModel model;
    setFolderAndWait(model, m_testDir);

    // Should not crash
    model.setSelected(-1, true);
    model.setSelected(999, true);
    QVERIFY(model.selectedIndices().isEmpty());
}

void tst_ImageListModel::testClearSelection()
{
    ImageListModel model;
    setFolderAndWait(model, m_testDir);

    model.setSelected(0, true);
    model.setSelected(2, true);
    QCOMPARE(model.selectedIndices().size(), 2);

    model.clearSelection();
    QVERIFY(model.selectedIndices().isEmpty());
}

void tst_ImageListModel::testSelectedIndices()
{
    ImageListModel model;
    setFolderAndWait(model, m_testDir);

    model.setSelected(0, true);
    model.setSelected(2, true);

    QList<int> selected = model.selectedIndices();
    QCOMPARE(selected.size(), 2);
    QVERIFY(selected.contains(0));
    QVERIFY(selected.contains(2));
}

void tst_ImageListModel::testSelectionSignal()
{
    ImageListModel model;
    setFolderAndWait(model, m_testDir);

    QSignalSpy spy(&model, &ImageListModel::selectionChanged);

    model.setSelected(0, true);
    QCOMPARE(spy.count(), 1);

    model.setSelected(0, true); // No actual change
    QCOMPARE(spy.count(), 1);

    model.setSelected(0, false);
    QCOMPARE(spy.count(), 2);
}

void tst_ImageListModel::testSetMarkAt_persistsAndEmitsDataChanged()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());

    const QString imagePath = dir.filePath("image.png");
    QImage img(10, 10, QImage::Format_ARGB32);
    img.fill(Qt::magenta);
    QVERIFY(img.save(imagePath));

    ImageMarkManager manager;
    ImageListModel model;
    model.setImageMarkManager(&manager);
    setFolderAndWait(model, dir.path());

    QSignalSpy dataSpy(&model, &QAbstractItemModel::dataChanged);
    QVERIFY(model.setMarkAt(0, "D"));
    QCOMPARE(model.markAt(0), QStringLiteral("D"));
    QVERIFY(dataSpy.count() >= 1);

    QTRY_COMPARE(reloadedMark(dir.path(), imagePath), QStringLiteral("D"));
}

void tst_ImageListModel::testRowCount()
{
    ImageListModel model;
    QCOMPARE(model.rowCount(), 0);
    setFolderAndWait(model, m_testDir);
    QCOMPARE(model.rowCount(), 3);
}

void tst_ImageListModel::testRowCount_withParent()
{
    ImageListModel model;
    setFolderAndWait(model, m_testDir);
    // List model should return 0 for any valid parent
    QCOMPARE(model.rowCount(model.index(0)), 0);
}

void tst_ImageListModel::testHasMoreToLoad_initial()
{
    ImageListModel model;
    // No folder set — nothing to load
    QVERIFY(!model.hasMoreToLoad());

    // After setting folder and scan completes, should have items to load
    setFolderAndWait(model, m_testDir);
    QVERIFY(model.hasMoreToLoad());
}

void tst_ImageListModel::testScanProgressAndIncrementalInsert()
{
    QTemporaryDir largeDir;
    QVERIFY(largeDir.isValid());

    for (int i = 0; i < 1200; ++i) {
        QImage img(8, 8, QImage::Format_ARGB32);
        img.fill(Qt::red);
        QVERIFY(img.save(largeDir.filePath(QString("img_%1.png").arg(i, 4, 10, QChar('0')))));
    }

    ImageListModel model;
    QSignalSpy readySpy(&model, &ImageListModel::folderReady);
    QSignalSpy insertSpy(&model, &QAbstractItemModel::rowsInserted);
    QSignalSpy progressSpy(&model, &ImageListModel::scanProgressChanged);

    model.setFolder(largeDir.path());
    QVERIFY(readySpy.wait(8000));

    QCOMPARE(model.imageCount(), 1200);
    QVERIFY(insertSpy.count() >= 2);
    QCOMPARE(insertSpy.first().at(1).toInt(), 0);
    QCOMPARE(insertSpy.first().at(2).toInt(), 23);
    QVERIFY(progressSpy.count() >= 2);
}

void tst_ImageListModel::testRapidFolderSwitchAndDestruction_doNotWaitForStaleScan()
{
    QTemporaryDir largeDir;
    QTemporaryDir replacementDir;
    QVERIFY(largeDir.isValid());
    QVERIFY(replacementDir.isValid());

    // Empty image-extension files are sufficient for the metadata scan and make
    // it cheap to create enough work that the first future is normally still
    // queued/running when the folder is replaced.
    for (int i = 0; i < 5000; ++i) {
        QFile file(largeDir.filePath(QStringLiteral("stale_%1.png")
                                         .arg(i, 5, 10, QLatin1Char('0'))));
        QVERIFY(file.open(QIODevice::WriteOnly));
    }
    const QString replacementPath = replacementDir.filePath(QStringLiteral("current.png"));
    {
        QFile file(replacementPath);
        QVERIFY(file.open(QIODevice::WriteOnly));
    }

    ImageListModel model;
    QSignalSpy readySpy(&model, &ImageListModel::folderReady);
    model.setFolder(largeDir.path());

    QElapsedTimer timer;
    timer.start();
    model.setFolder(replacementDir.path());
    QVERIFY2(timer.elapsed() < 1000,
             "Replacing an in-flight folder scan blocked the GUI thread");

    QTRY_COMPARE_WITH_TIMEOUT(readySpy.count(), 1, 5000);
    QCOMPARE(model.folderPath(), replacementDir.path());
    QCOMPARE(model.imageCount(), 1);
    QCOMPARE(model.imagePathAt(0), replacementPath);

    // Give already-posted callouts from the cancelled scan a chance to run.
    // Its detached watcher/generation must keep them from repopulating the model
    // or producing a second folderReady signal.
    QTest::qWait(100);
    QCOMPARE(readySpy.count(), 1);
    QCOMPARE(model.imageCount(), 1);
    QCOMPARE(model.imagePathAt(0), replacementPath);

    timer.restart();
    {
        auto doomed = std::make_unique<ImageListModel>();
        doomed->setFolder(largeDir.path());
    }
    QVERIFY2(timer.elapsed() < 1000,
             "Destroying a model joined its in-flight directory scan");

    // Let the local cancelled workers observe their tokens before the temporary
    // directories are removed. This wait is outside the measured GUI teardown
    // path and keeps the test's filesystem lifetime deterministic.
    QVERIFY(QThreadPool::globalInstance()->waitForDone(5000));
}

void tst_ImageListModel::testFilteredScan_insertsByBatch()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    for (int i = 0; i < 120; ++i) {
        QFile file(dir.filePath(QStringLiteral("img_%1.png")
                                    .arg(i, 4, 10, QLatin1Char('0'))));
        QVERIFY(file.open(QIODevice::WriteOnly));
    }

    ImageListModel model;
    model.setFileNameFilter(QStringLiteral("img_"));
    QSignalSpy readySpy(&model, &ImageListModel::folderReady);
    QSignalSpy insertSpy(&model, &QAbstractItemModel::rowsInserted);
    model.setFolder(dir.path());
    QVERIFY(readySpy.wait(5000));

    QCOMPARE(model.imageCount(), 120);
    // Initial 24 + subsequent 64-sized scan batches: never one signal per row.
    QVERIFY(insertSpy.count() <= 3);
    QVERIFY(insertSpy.count() >= 2);
}

void tst_ImageListModel::testFolderOrder_sortedAcrossBatches()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());

    // Span several scan batches (initial batch is 24, then 64 each) with names
    // created in a deliberately shuffled order, so the directory listing is
    // unlikely to arrive pre-sorted. After the scan completes the model must
    // expose every image in globally sorted order, regardless of discovery order.
    const int fileCount = 100;
    QStringList expected;
    for (int i = 0; i < fileCount; ++i) {
        const int n = (i * 37 + 11) % fileCount; // permutation of 0..99 -> shuffled order
        const QString name = QStringLiteral("img_%1.png").arg(n, 3, 10, QChar('0'));
        QImage img(8, 8, QImage::Format_ARGB32);
        img.fill(Qt::red);
        QVERIFY(img.save(dir.filePath(name)));
        expected.append(name);
    }
    std::sort(expected.begin(), expected.end());

    ImageListModel model;
    setFolderAndWait(model, dir.path());

    QCOMPARE(model.imageCount(), fileCount);

    QStringList actual;
    actual.reserve(fileCount);
    for (int i = 0; i < model.imageCount(); ++i) {
        actual.append(model.fileNameAt(i));
    }
    QCOMPARE(actual, expected);

    // Paths must agree with the filenames and be strictly ascending.
    for (int i = 0; i < model.imageCount(); ++i) {
        QVERIFY(model.imagePathAt(i).endsWith(expected.at(i)));
        if (i > 0) {
            QVERIFY(model.imagePathAt(i - 1) < model.imagePathAt(i));
        }
    }
}

void tst_ImageListModel::testLoadNextThumbnailBatch()
{
    ImageListModel model;
    setFolderAndWait(model, m_testDir);
    QCOMPARE(model.imageCount(), 3);

    // Without an ImageLoader, loadNextThumbnailBatch should return false
    QVERIFY(!model.loadNextThumbnailBatch(2));

    // With an ImageLoader, it should progress through the images
    ImageLoader loader;
    model.setImageLoader(&loader);

    QVERIFY(model.hasMoreToLoad());

    // Load batch of 2 — should return true (1 remaining)
    bool more = model.loadNextThumbnailBatch(2);
    QVERIFY(more);

    // Load next batch of 2 — should load the remaining 1 and return false
    more = model.loadNextThumbnailBatch(2);
    QVERIFY(!more);

    // No more to load
    QVERIFY(!model.hasMoreToLoad());
}

void tst_ImageListModel::testLoadNextThumbnailBatch_resetsOnSetFolder()
{
    ImageListModel model;
    ImageLoader loader;
    model.setImageLoader(&loader);

    setFolderAndWait(model, m_testDir);
    QVERIFY(model.hasMoreToLoad());

    // Load all
    model.loadNextThumbnailBatch(100);
    QVERIFY(!model.hasMoreToLoad());

    // Refresh should reset the load index
    QSignalSpy spy(&model, &ImageListModel::folderReady);
    model.refresh();
    QVERIFY(spy.wait(5000));
    QVERIFY(model.hasMoreToLoad());
}

void tst_ImageListModel::testHasMoreToLoad_emptyFolder()
{
    ImageListModel model;
    setFolderAndWait(model, m_emptyDir);
    QVERIFY(!model.hasMoreToLoad());
    QVERIFY(!model.loadNextThumbnailBatch(6));
}

void tst_ImageListModel::testThumbnailReady_ignoresLargeSharedPreview()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());

    const QString imagePath = dir.filePath("large.png");
    QImage image(512, 512, QImage::Format_ARGB32);
    image.fill(Qt::blue);
    QVERIFY(image.save(imagePath));

    ImageLoader loader;
    ImageListModel model;
    model.setImageLoader(&loader);
    setFolderAndWait(model, dir.path());
    QCOMPARE(model.imageCount(), 1);

    const QModelIndex index = model.index(0, 0);
    model.loadThumbnailsForRange(0, 0);
    QTRY_VERIFY_WITH_TIMEOUT(
        !model.data(index, ImageListModel::ThumbnailRole).value<QImage>().isNull(),
        5000);

    const QImage browseThumbnail =
        model.data(index, ImageListModel::ThumbnailRole).value<QImage>();
    QVERIFY(browseThumbnail.width() <= 180);
    QVERIFY(browseThumbnail.height() <= 180);

    loader.requestThumbnail(imagePath, QSize(960, 960));
    QTRY_VERIFY_WITH_TIMEOUT(!loader.getCachedThumbnail(imagePath, QSize(960, 960)).isNull(),
                             5000);
    QTest::qWait(50);

    const QImage currentThumbnail =
        model.data(index, ImageListModel::ThumbnailRole).value<QImage>();
    QVERIFY(currentThumbnail.width() <= 180);
    QVERIFY(currentThumbnail.height() <= 180);
}

void tst_ImageListModel::testSetThumbnailSize_upgradesVisibleThumbnailResolution()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());

    const QString imagePath = dir.filePath("square.png");
    QImage image(512, 512, QImage::Format_ARGB32);
    image.fill(Qt::darkCyan);
    QVERIFY(image.save(imagePath));

    ImageLoader loader;
    ImageListModel model;
    model.setImageLoader(&loader);
    setFolderAndWait(model, dir.path());
    QCOMPARE(model.imageCount(), 1);

    QCOMPARE(model.thumbnailSize(), QSize(180, 180));

    // Decode at a small bucket first.
    model.setThumbnailSize(QSize(128, 128));
    QCOMPARE(model.thumbnailSize(), QSize(128, 128));

    const QModelIndex index = model.index(0, 0);
    model.loadThumbnailsForRange(0, 0);
    QTRY_COMPARE_WITH_TIMEOUT(
        model.data(index, ImageListModel::ThumbnailRole).value<QImage>().width(), 128, 5000);

    // Zooming in must upgrade the cached thumbnail to a sharper decode and be
    // accepted by the (now larger) size guard.
    model.setThumbnailSize(QSize(256, 256));
    model.loadThumbnailsForRange(0, 0);
    QTRY_COMPARE_WITH_TIMEOUT(
        model.data(index, ImageListModel::ThumbnailRole).value<QImage>().width(), 256, 5000);
}

QTEST_MAIN(tst_ImageListModel)
#include "tst_ImageListModel.moc"
