#include <QTest>
#include <QLineEdit>
#include <QDir>
#include <QFile>
#include <QStandardPaths>
#include <QPushButton>
#include <QRadioButton>
#include <QSettings>
#include <QTabWidget>

#include "services/SettingsManager.h"
#include "services/ImageLoader.h"
#include "widgets/SettingsDialog.h"

class tst_SettingsDialog : public QObject
{
    Q_OBJECT

private slots:
    void init();
    void containsVlmSettingsTab();
    void savePersistsVlmProviders();
    void matchStrategyIndependentOfVlm();
    void clearsOnlyApplicationThumbnailFiles();
};

void tst_SettingsDialog::init()
{
    QCoreApplication::setOrganizationName(QStringLiteral("ImageCompare_Test"));
    QCoreApplication::setApplicationName(QStringLiteral("tst_SettingsDialog"));
    QSettings().clear();
}

void tst_SettingsDialog::containsVlmSettingsTab()
{
    SettingsManager settings;
    SettingsDialog dialog(&settings);

    auto *tabs = dialog.findChild<QTabWidget *>(QStringLiteral("settingsTabWidget"));
    auto *baseUrl = dialog.findChild<QLineEdit *>(QStringLiteral("vlmProviderBaseUrlEdit"));
    auto *model = dialog.findChild<QLineEdit *>(QStringLiteral("vlmProviderModelEdit"));
    auto *test = dialog.findChild<QPushButton *>(QStringLiteral("vlmProviderTestButton"));
    auto *save = dialog.findChild<QPushButton *>(QStringLiteral("settingsSaveButton"));
    QVERIFY(tabs != nullptr);
    QVERIFY(baseUrl != nullptr);
    QVERIFY(model != nullptr);
    QVERIFY(test != nullptr);
    QVERIFY(save != nullptr);

#if defined(Q_OS_WIN) || defined(Q_OS_LINUX)
    QCOMPARE(tabs->count(), 3);
    QCOMPARE(tabs->tabText(2), QStringLiteral("对比链接"));
    QVERIFY(dialog.findChild<QPushButton *>(QStringLiteral("registerComparisonLinksButton")));
#else
    QCOMPARE(tabs->count(), 2);
#endif
    QCOMPARE(tabs->tabText(0), QStringLiteral("VLM"));
    QCOMPARE(tabs->tabText(1), QStringLiteral("图片匹配"));
    QCOMPARE(baseUrl->text(), QStringLiteral("https://api.openai.com/v1"));
    QVERIFY(!save->isEnabled());

    model->setText(QStringLiteral("vision-model"));
    QTRY_VERIFY(save->isEnabled());
}

void tst_SettingsDialog::savePersistsVlmProviders()
{
    SettingsManager settings;
    SettingsDialog dialog(&settings);

    auto *name = dialog.findChild<QLineEdit *>(QStringLiteral("vlmProviderNameEdit"));
    auto *baseUrl = dialog.findChild<QLineEdit *>(QStringLiteral("vlmProviderBaseUrlEdit"));
    auto *model = dialog.findChild<QLineEdit *>(QStringLiteral("vlmProviderModelEdit"));
    auto *apiKey = dialog.findChild<QLineEdit *>(QStringLiteral("vlmProviderApiKeyEdit"));
    auto *save = dialog.findChild<QPushButton *>(QStringLiteral("settingsSaveButton"));
    QVERIFY(name != nullptr);
    QVERIFY(baseUrl != nullptr);
    QVERIFY(model != nullptr);
    QVERIFY(apiKey != nullptr);
    QVERIFY(save != nullptr);

    name->setText(QStringLiteral("Provider A"));
    baseUrl->setText(QStringLiteral("https://a.test/v1"));
    model->setText(QStringLiteral("model-a"));
    apiKey->setText(QStringLiteral("key-a"));
    QTRY_VERIFY(save->isEnabled());
    QTest::mouseClick(save, Qt::LeftButton);

    const QList<SettingsManager::VlmProvider> providers = settings.vlmProviders();
    QCOMPARE(providers.size(), 1);
    QCOMPARE(providers.first().name, QStringLiteral("Provider A"));
    QCOMPARE(providers.first().baseUrl, QStringLiteral("https://a.test/v1"));
    QCOMPARE(providers.first().model, QStringLiteral("model-a"));
    QCOMPARE(providers.first().apiKey, QStringLiteral("key-a"));
}

void tst_SettingsDialog::matchStrategyIndependentOfVlm()
{
    SettingsManager settings;
    QCOMPARE(settings.imageMatchStrategy(), ImageMatchStrategy::ColorAndStructure);
    SettingsDialog dialog(&settings);
    dialog.setCurrentTab(SettingsDialog::Tab::ContentMatch);
    auto *structure = dialog.findChild<QRadioButton *>("structureMatchRadio");
    auto *histogram = dialog.findChild<QRadioButton *>("histogramMatchRadio");
    auto *save = dialog.findChild<QPushButton *>("settingsSaveButton");
    QVERIFY(structure && histogram && save);
    QVERIFY(structure->isChecked());
    histogram->click();
    QVERIFY(save->isEnabled());
    save->click();
    QCOMPARE(dialog.result(), int(QDialog::Accepted));
    QCOMPARE(SettingsManager().imageMatchStrategy(), ImageMatchStrategy::ColorHistogram);

    SettingsDialog reopened(&settings);
    reopened.setCurrentTab(SettingsDialog::Tab::ContentMatch);
    QVERIFY(reopened.findChild<QRadioButton *>("histogramMatchRadio")->isChecked());
    reopened.findChild<QRadioButton *>("structureMatchRadio")->click();
    reopened.reject();
    QCOMPARE(settings.imageMatchStrategy(), ImageMatchStrategy::ColorHistogram);
    QSettings().setValue("comparison/content_match_strategy", "unknown");
    QCOMPARE(settings.imageMatchStrategy(), ImageMatchStrategy::ColorAndStructure);
}

void tst_SettingsDialog::clearsOnlyApplicationThumbnailFiles()
{
    const QDir cache(QStandardPaths::writableLocation(QStandardPaths::CacheLocation));
    QVERIFY(cache.mkpath(QStringLiteral("thumbnails")));
    const QDir thumbnails(cache.filePath(QStringLiteral("thumbnails")));
    QFile cached(thumbnails.filePath(QString(40, QLatin1Char('a')) + QStringLiteral(".png")));
    QFile unrelated(thumbnails.filePath(QStringLiteral("original.png")));
    for (QFile *file : {&cached, &unrelated}) {
        QVERIFY(file->open(QIODevice::WriteOnly));
        QCOMPARE(file->write("fixture"), 7);
        file->close();
    }

    SettingsManager settings;
    ImageLoader loader;
    SettingsDialog dialog(&settings, nullptr, &loader);
    auto *clear = dialog.findChild<QPushButton *>(QStringLiteral("clearDiskThumbnailCacheButton"));
    QVERIFY(clear);
    clear->click();

    QTRY_VERIFY_WITH_TIMEOUT(clear->isEnabled(), 5000);
    QVERIFY(!cached.exists());
    QVERIFY(unrelated.exists());
    QVERIFY(unrelated.remove());
}

QTEST_MAIN(tst_SettingsDialog)
#include "tst_SettingsDialog.moc"
