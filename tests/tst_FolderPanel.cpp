#include <QTest>
#include <QDir>
#include <QFile>
#include <QLineEdit>
#include <QListWidget>
#include <QMenu>
#include <QPushButton>
#include <QSettings>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTimer>
#include <QToolButton>
#include <QTreeView>

#include <atomic>

#include "MockSftpDevice.h"
#include "models/FolderModel.h"
#include "services/SettingsManager.h"
#include "services/SshService.h"
#include "widgets/FolderPanel.h"
#include "widgets/SshServerDialog.h"

class tst_FolderPanel : public QObject
{
    Q_OBJECT

private slots:
    void init();
    void cleanup();
    void enterPathAndPressReturn_addsFolder();
    void enterInvalidPathAndPressReturn_doesNotAddFolder();
    void rootFolderSummaryList_isNotShown();
    void imageSummary_followsExpansionAndRefresh();
    void pathInput_scalesHeightWithLargerFont();
    void sshServer_appearsInTreeAndBrowsesRemoteDirectories();
    void duplicateSshServer_editsIndependentCopy();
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

void tst_FolderPanel::imageSummary_followsExpansionAndRefresh()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QDir rootDir(dir.filePath("Dir_A"));
    QVERIFY(rootDir.mkpath("subdir_a"));
    QVERIFY(rootDir.mkpath("subdir_b"));
    QVERIFY(QFile(rootDir.filePath("subdir_a/photo.JPG")).open(QIODevice::WriteOnly));
    QVERIFY(QFile(rootDir.filePath("cover.png")).open(QIODevice::WriteOnly));
    QVERIFY(QFile(rootDir.filePath("cover2.webp")).open(QIODevice::WriteOnly));

    SettingsManager settings;
    settings.saveFolderList({rootDir.path()});
    FolderPanel panel(&settings);
    auto *tree = panel.findChild<QTreeView *>("folderTreeView");
    QVERIFY(tree);
    tree->setAnimated(false);
    panel.resize(300, 400);
    panel.show();
    QVERIFY(QTest::qWaitForWindowExposed(&panel));

    auto *model = panel.folderModel();
    const auto root = model->index(0, 0);
    QCOMPARE(model->rowCount(root), 0);
    tree->expand(root);
    QTRY_COMPARE(model->rowCount(root), 3);
    const auto first = model->index(0, 0, root);
    const auto second = model->index(1, 0, root);
    const auto summary = model->index(2, 0, root);
    QCOMPARE(first.data().toString(), "subdir_a");
    QCOMPARE(second.data().toString(), "subdir_b");
    QCOMPARE(summary.data().toString(), QStringLiteral("2 张图片（Dir_A）"));
    QCOMPARE(tree->indexBelow(second), summary);
    QVERIFY(!tree->isExpanded(first));
    QCOMPARE(model->rowCount(first), 0);
    QCOMPARE(model->rowCount(second), 0);

    tree->expand(first);
    QTRY_COMPARE(model->rowCount(first), 1);
    QCOMPARE(tree->indexBelow(first).data().toString(), QStringLiteral("1 张图片（subdir_a）"));
    QCOMPARE(summary.data(FolderModel::ImageCountRole), QVariant(2));
    tree->collapse(first);
    QCOMPARE(tree->indexBelow(first), second);
    tree->collapse(root);
    QVERIFY(tree->visualRect(summary).isEmpty());
    tree->expand(root);
    QCOMPARE(tree->indexBelow(second), summary);

    QVERIFY(QFile::remove(rootDir.filePath("cover.png")));
    panel.refreshFolders();
    QTRY_COMPARE(model->index(2, 0, root).data(FolderModel::ImageCountRole), QVariant(1));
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
    auto listings = std::make_shared<std::atomic_int>(0);
    sshService.backend()->setTransportFactory(
        [rootPath, listings](const SshServerConfig &, const QString &, QString *) {
            SshBackend::CustomTransport t;
            auto device = std::make_unique<MockSftpDevice>(rootPath, QStringLiteral("/home/ml"));
            device->setPacketObserver([listings](quint8 type) {
                if (type == 11) { // SSH_FXP_OPENDIR
                    ++(*listings);
                }
            });
            t.device = std::move(device);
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
    auto *model = panel.folderModel();
    QCOMPARE(model->rowCount(srvIdx), 3);
    QCOMPARE(model->index(2, 0, srvIdx).data(FolderModel::ImageCountRole), QVariant(1));
    const auto exp1 = model->index(0, 0, srvIdx);
    QVERIFY(!exp1.data(FolderModel::ImageCountRole).isValid());
    QCOMPARE(listings->load(), 1);

    tree->expand(exp1);
    QTRY_COMPARE(model->rowCount(exp1), 2);
    QCOMPARE(model->index(1, 0, exp1).data().toString(), QStringLiteral("1 张图片（exp1）"));
    QCOMPARE(listings->load(), 2);
}

void tst_FolderPanel::duplicateSshServer_editsIndependentCopy()
{
    SettingsManager settingsManager;
    SshService sshService(&settingsManager);
    SshServerConfig source;
    source.name = QStringLiteral("lab");
    source.host = QStringLiteral("lab.example");
    source.port = 2222;
    source.username = QStringLiteral("alice");
    source.proxyJump = QStringLiteral("gateway");
    source.initialPath = QStringLiteral("/data");
    source = sshService.addServer(source);

    FolderPanel panel(&settingsManager, nullptr, &sshService);
    panel.show();
    QVERIFY(QTest::qWaitForWindowExposed(&panel));
    auto *tree = panel.findChild<QTreeView *>();
    QVERIFY(tree);
    const auto index = panel.folderModel()->indexForSshServer(source.id);
    QVERIFY(index.isValid());

    for (bool save : {false, true}) {
        QTimer::singleShot(0, &panel, [&panel, save]() {
            auto *menu = panel.findChild<QMenu *>();
            QVERIFY(menu);
            menu->close();
            auto *action = menu->findChild<QAction *>("duplicateSshServerAction");
            QVERIFY(action);
            QTimer::singleShot(0, &panel, [&panel, save]() {
                auto *dialog = panel.findChild<SshServerDialog *>();
                QVERIFY(dialog);
                QTimer::singleShot(0, dialog, &QDialog::reject);
                auto *name = dialog->findChild<QLineEdit *>("sshNameEdit");
                auto *host = dialog->findChild<QLineEdit *>("sshHostEdit");
                auto *confirm = dialog->findChild<QPushButton *>("sshDialogConfirmButton");
                QVERIFY(name && host && confirm);
                QCOMPARE(name->text(), QStringLiteral("lab（副本）"));
                QCOMPARE(host->text(), QStringLiteral("lab.example"));
                host->setText(QStringLiteral("new.example"));
                if (save) {
                    confirm->click();
                }
            });
            action->trigger();
        });
        tree->customContextMenuRequested(tree->visualRect(index).center());
        QCOMPARE(sshService.servers().size(), save ? 2 : 1);
        SshServerConfig original;
        QVERIFY(sshService.findServer(source.id, &original));
        QCOMPARE(original, source);
    }

    const QString copyId = panel.folderModel()->sshServerId(tree->currentIndex());
    QVERIFY(!copyId.isEmpty() && copyId != source.id);
    SshServerConfig copy;
    QVERIFY(sshService.findServer(copyId, &copy));
    auto expected = source;
    expected.id = copyId;
    expected.name = QStringLiteral("lab（副本）");
    expected.host = QStringLiteral("new.example");
    QCOMPARE(copy, expected);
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
