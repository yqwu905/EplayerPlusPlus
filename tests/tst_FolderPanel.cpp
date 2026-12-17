#include <QTest>
#include <QDir>
#include <QFile>
#include <QLineEdit>
#include <QListWidget>
#include <QSettings>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QToolButton>
#include <QTreeView>

#include "MockSftpDevice.h"
#include "models/FolderModel.h"
#include "services/SettingsManager.h"
#include "services/SshService.h"
#include "widgets/FolderPanel.h"

class tst_FolderPanel : public QObject
{
    Q_OBJECT

private slots:
    void init();
    void cleanup();
    void enterPathAndPressReturn_addsFolder();
    void enterInvalidPathAndPressReturn_doesNotAddFolder();
    void rootFolderSummaryList_isNotShown();
    void visibleFolders_showCountsAndRefresh();
    void scrolling_requestsNewlyVisibleCounts();
    void pathInput_scalesHeightWithLargerFont();
    void sshServer_appearsInTreeAndBrowsesRemoteDirectories();
    void sshPathInput_resolvesServerNameAndAddsRemoteRoot();
};

void tst_FolderPanel::init()
{
    QCoreApplication::setOrganizationName("ImageCompareTests");
    QCoreApplication::setApplicationName("tst_FolderPanel");
    QSettings().clear();
}

void tst_FolderPanel::cleanup()
{
    QSettings().clear();
}

void tst_FolderPanel::enterPathAndPressReturn_addsFolder()
{
    QTemporaryDir tempDir;
    QVERIFY(tempDir.isValid());

    SettingsManager settingsManager;
    FolderPanel panel(&settingsManager);
    panel.show();
    QVERIFY(QTest::qWaitForWindowExposed(&panel));

    auto *pathInput = panel.findChild<QLineEdit *>("folderPathInput");
    QVERIFY(pathInput != nullptr);

    pathInput->setFocus();
    QTest::keyClicks(pathInput, tempDir.path());
    QTest::keyClick(pathInput, Qt::Key_Return);

    const QStringList roots = panel.folderModel()->rootFolderPaths();
    QCOMPARE(roots.size(), 1);
    QCOMPARE(roots.first(), tempDir.path());
}

void tst_FolderPanel::enterInvalidPathAndPressReturn_doesNotAddFolder()
{
    SettingsManager settingsManager;
    FolderPanel panel(&settingsManager);
    panel.show();
    QVERIFY(QTest::qWaitForWindowExposed(&panel));

    auto *pathInput = panel.findChild<QLineEdit *>("folderPathInput");
    QVERIFY(pathInput != nullptr);

    pathInput->setFocus();
    QTest::keyClicks(pathInput, "/path/that/does/not/exist");
    QTest::keyClick(pathInput, Qt::Key_Return);

    QCOMPARE(panel.folderModel()->rootFolderPaths().size(), 0);
}

void tst_FolderPanel::rootFolderSummaryList_isNotShown()
{
    SettingsManager settingsManager;
    FolderPanel panel(&settingsManager);
    panel.show();
    QVERIFY(QTest::qWaitForWindowExposed(&panel));

    QVERIFY(panel.findChild<QListWidget *>("rootFolderList") == nullptr);
}

void tst_FolderPanel::visibleFolders_showCountsAndRefresh()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    QVERIFY(QDir(dir.path()).mkdir("photos"));
    QVERIFY(QFile(dir.filePath("photos/photo.JPG")).open(QIODevice::WriteOnly));

    SettingsManager settings;
    settings.saveFolderList({dir.path()});
    FolderPanel panel(&settings);
    panel.show();
    QVERIFY(QTest::qWaitForWindowExposed(&panel));
    auto *tree = panel.findChild<QTreeView *>("folderTreeView");
    QVERIFY(tree);
    auto *model = panel.folderModel();
    const auto root = model->index(0, 0);
    QTRY_COMPARE(root.data(FolderModel::ImageCountRole), QVariant(0));
    tree->expand(root);
    QTRY_COMPARE(model->index(0, 0, root).data(FolderModel::ImageCountRole), QVariant(1));

    QVERIFY(QFile(dir.filePath("cover.webp")).open(QIODevice::WriteOnly));
    panel.refreshFolders();
    QTRY_COMPARE(root.data(FolderModel::ImageCountRole), QVariant(1));
    QTRY_COMPARE(model->index(0, 0, root).data(FolderModel::ImageCountRole), QVariant(1));
}

void tst_FolderPanel::scrolling_requestsNewlyVisibleCounts()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    FolderPanel panel(nullptr);
    auto *model = panel.folderModel();
    for (int i = 0; i < 30; ++i) {
        const QString path = dir.filePath(QString::number(i));
        QVERIFY(QDir().mkpath(path));
        QVERIFY(model->addFolder(path));
    }
    auto *tree = panel.findChild<QTreeView *>("folderTreeView");
    QVERIFY(tree);
    panel.resize(280, 240);
    panel.show();
    QVERIFY(QTest::qWaitForWindowExposed(&panel));
    QTRY_COMPARE(model->index(2, 0).data(FolderModel::ImageCountRole), QVariant(0));
    const auto last = model->index(29, 0);
    QVERIFY(!last.data(FolderModel::ImageCountRole).isValid());
    tree->scrollTo(last);
    QTRY_COMPARE(last.data(FolderModel::ImageCountRole), QVariant(0));
    QVERIFY(!model->index(15, 0).data(FolderModel::ImageCountRole).isValid());
}

void tst_FolderPanel::pathInput_scalesHeightWithLargerFont()
{
    SettingsManager settingsManager;
    FolderPanel panel(&settingsManager);
    panel.show();
    QVERIFY(QTest::qWaitForWindowExposed(&panel));

    auto *pathInput = panel.findChild<QLineEdit *>("folderPathInput");
    QVERIFY(pathInput != nullptr);

    QFont largeFont = pathInput->font();
    largeFont.setPointSize(18);
    pathInput->setFont(largeFont);
    QCoreApplication::processEvents();

    QVERIFY2(pathInput->sizeHint().height() > 30,
             qPrintable(QStringLiteral("expected height > 30 for 18pt font, got %1")
                            .arg(pathInput->sizeHint().height())));
    QVERIFY(pathInput->height() >= pathInput->fontMetrics().height());
}

void tst_FolderPanel::sshServer_appearsInTreeAndBrowsesRemoteDirectories()
{
    QTemporaryDir remoteRoot;
    QVERIFY(remoteRoot.isValid());
    QVERIFY(QDir(remoteRoot.path()).mkpath(QStringLiteral("exp1/camA")));
    QVERIFY(QDir(remoteRoot.path()).mkpath(QStringLiteral("exp2")));
    QVERIFY(QFile(remoteRoot.filePath("cover.PNG")).open(QIODevice::WriteOnly));
    QVERIFY(QFile(remoteRoot.filePath("exp1/photo.jpg")).open(QIODevice::WriteOnly));
    QVERIFY(QFile(remoteRoot.filePath("exp1/notes.txt")).open(QIODevice::WriteOnly));

    SettingsManager settingsManager;
    SshService sshService(&settingsManager);
    const QString rootPath = remoteRoot.path();
    sshService.backend()->setTransportFactory(
        [rootPath](const SshServerConfig &, const QString &, QString *) {
            SshBackend::CustomTransport t;
            t.device = std::make_unique<MockSftpDevice>(rootPath, QStringLiteral("/home/ml"));
            return t;
        });

    FolderPanel panel(&settingsManager, nullptr, &sshService);
    panel.show();
    QVERIFY(QTest::qWaitForWindowExposed(&panel));

    auto *sshButton = panel.findChild<QToolButton *>(QStringLiteral("addSshServerButton"));
    QVERIFY(sshButton != nullptr);
    QVERIFY(!sshButton->icon().isNull());

    SshServerConfig srv;
    srv.name = QStringLiteral("GPU-Cluster");
    srv.host = QStringLiteral("gpu.local");
    srv.username = QStringLiteral("ml");
    srv.initialPath = QStringLiteral("~");
    srv = sshService.addServer(srv);

    QCOMPARE(panel.folderModel()->rowCount(), 1);
    const QModelIndex srvIdx = panel.folderModel()->index(0, 0);
    QVERIFY(panel.folderModel()->isSshServerRoot(srvIdx));

    auto *tree = panel.findChild<QTreeView *>(QStringLiteral("folderTreeView"));
    QVERIFY(tree != nullptr);

    QSignalSpy fetchSpy(panel.folderModel(), &FolderModel::fetchFinished);
    QVERIFY(!srvIdx.data(FolderModel::ImageCountRole).isValid());
    tree->expand(srvIdx);
    QVERIFY(fetchSpy.wait(5000));
    QCOMPARE(panel.folderModel()->rowCount(srvIdx), 2);
    QCOMPARE(srvIdx.data(FolderModel::ImageCountRole), QVariant(1));
    QTRY_COMPARE(panel.folderModel()->index(0, 0, srvIdx).data(FolderModel::ImageCountRole), QVariant(1));
    QTRY_COMPARE(panel.folderModel()->index(1, 0, srvIdx).data(FolderModel::ImageCountRole), QVariant(0));
}

void tst_FolderPanel::sshPathInput_resolvesServerNameAndAddsRemoteRoot()
{
    SettingsManager settingsManager;
    SshService sshService(&settingsManager);

    SshServerConfig srv;
    srv.name = QStringLiteral("lab-box");
    srv.host = QStringLiteral("10.0.0.2");
    srv.initialPath = QStringLiteral("~");
    srv = sshService.addServer(srv);

    FolderPanel panel(&settingsManager, nullptr, &sshService);
    panel.show();
    QVERIFY(QTest::qWaitForWindowExposed(&panel));

    auto *pathInput = panel.findChild<QLineEdit *>(QStringLiteral("folderPathInput"));
    QVERIFY(pathInput != nullptr);
    pathInput->setFocus();
    QTest::keyClicks(pathInput, QStringLiteral("ssh://lab-box/data/outputs"));
    QTest::keyClick(pathInput, Qt::Key_Return);

    QCOMPARE(panel.folderModel()->rowCount(), 2);
    const QModelIndex addedIdx = panel.folderModel()->index(1, 0);
    QCOMPARE(panel.folderModel()->filePath(addedIdx),
             SshPath::make(srv.id, QStringLiteral("/data/outputs")));
}

QTEST_MAIN(tst_FolderPanel)
#include "tst_FolderPanel.moc"
