#include "MockSftpDevice.h"
#include "services/ImageContentMatcher.h"
#include "services/SshService.h"

#include <QImage>
#include <QPainter>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTest>

class tst_ImageContentMatcher : public QObject
{
    Q_OBJECT

private slots:
    void prefersSimilarLayoutAcrossScaleAndExposure();
    void distinguishesSolidColoursAndTransparency();
    void skipsBadInputsAndInvalidatesChangedFiles();
    void strategySwitchReusesFeaturesAndInvalidatesResults();
    void predictionRequiresCompleteSamples();
    void reusesSshSamplesAndDiscardsSupersededSearches();
};

void tst_ImageContentMatcher::prefersSimilarLayoutAcrossScaleAndExposure()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    auto picture = [](int size, int brightness, bool horizontal) {
        QImage image(size * 2, size, QImage::Format_RGB32);
        image.fill(QColor(30 + brightness, 20 + brightness, 45 + brightness));
        QPainter painter(&image);
        painter.fillRect(0, 0, horizontal ? 2 * size : size, horizontal ? size / 2 : size,
                         QColor(160 + brightness, 175 + brightness, 140 + brightness));
        painter.end();
        return image;
    };
    const auto reference = dir.filePath("reference.png");
    const auto sameColours = dir.filePath("different-layout.png");
    const auto brighter = dir.filePath("brighter.jpg");
    QVERIFY(picture(96, 0, false).save(reference));
    QVERIFY(picture(96, 0, true).save(sameColours));
    QVERIFY(picture(32, 35, false).save(brighter, "JPEG", 75));

    ImageContentMatcher matcher;
    QSignalSpy done(&matcher, &ImageContentMatcher::finished);
    matcher.start(reference, {{sameColours, brighter}, {brighter, reference}});
    QVERIFY(done.wait());
    QCOMPARE(done.takeFirst().first().toStringList(), QStringList({brighter, reference}));
}

void tst_ImageContentMatcher::distinguishesSolidColoursAndTransparency()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const auto reference = dir.filePath("ref.png");
    const auto blue = dir.filePath("blue.png");
    const auto first = dir.filePath("first.png");
    const auto second = dir.filePath("second.png");
    const auto transparent = dir.filePath("transparent.png");
    QImage image(12, 9, QImage::Format_ARGB32);
    image.fill(Qt::red);
    QVERIFY(image.save(reference));
    image.fill(Qt::blue);
    QVERIFY(image.save(blue));
    image.fill(qRgb(240, 5, 5));
    QVERIFY(image.save(first));
    QVERIFY(image.save(second));
    image.fill(qRgba(255, 0, 0, 0));
    QVERIFY(image.save(transparent));

    ImageContentMatcher matcher;
    QSignalSpy done(&matcher, &ImageContentMatcher::finished);
    matcher.start(reference, {{blue, transparent, second, first}, {first, second}});
    QVERIFY(done.wait());
    QCOMPARE(done.takeFirst().first().toStringList(), QStringList({second, first}));
}

void tst_ImageContentMatcher::strategySwitchReusesFeaturesAndInvalidatesResults()
{
    const QString ref = SshPath::make("test", "~/ref.png");
    const QString swapped = SshPath::make("test", "~/swapped.png");
    const QString near = SshPath::make("test", "~/near.png");
    auto split = [](int left, int right) {
        QImage img(16, 16, QImage::Format_RGB32);
        img.fill(qRgb(left, 0, 0));
        QPainter painter(&img);
        painter.fillRect(8, 0, 8, 16, QColor(right, 0, 0));
        return img;
    };
    ImageContentMatcher matcher;
    QSignalSpy done(&matcher, &ImageContentMatcher::finished);
    const QList<QStringList> columns{{swapped, near}};
    matcher.start(ref, columns, {}, {{ref, split(20, 220)}, {swapped, split(220, 20)},
                                     {near, split(24, 224)}});
    QVERIFY(done.wait());
    QCOMPARE(done.takeFirst().first().toStringList(), QStringList{near});

    // No thumbnails or backend are supplied after the first search.
    matcher.start(ref, columns);
    matcher.setStrategy(ImageMatchStrategy::ColorHistogram);
    matcher.start(ref, columns);
    QVERIFY(done.wait());
    QCOMPARE(done.size(), 1);
    QCOMPARE(done.takeFirst().first().toStringList(), QStringList{swapped});
    matcher.start(ref, {{near}});
    QVERIFY(done.wait());
    QCOMPARE(done.takeFirst().first().toStringList(), QStringList{near});
    matcher.clearCache();
    matcher.start(ref, columns);
    QVERIFY(done.wait());
    QVERIFY(done.takeFirst().first().toStringList().isEmpty());
}

void tst_ImageContentMatcher::predictionRequiresCompleteSamples()
{
    const auto red = SshPath::make("test", "~/red.png");
    const auto blue = SshPath::make("test", "~/blue.png");
    const auto next = SshPath::make("test", "~/next.png");
    QImage a(16, 16, QImage::Format_RGB32), b(a.size(), a.format());
    a.fill(Qt::red);
    b.fill(Qt::blue);
    ImageContentMatcher matcher;
    QSignalSpy done(&matcher, &ImageContentMatcher::finished);
    QSignalSpy predicted(&matcher, &ImageContentMatcher::prefetchReady);
    const QList<QStringList> columns{{red, blue}};
    matcher.start(red, columns, {}, {{red, a}});
    QVERIFY(done.wait());
    QCOMPARE(done.takeFirst().first().toStringList(), QStringList{red});
    // The perfect match skipped blue. A prediction cannot silently ignore it.
    matcher.prepareNext(next, {{next, b}});
    QTest::qWait(50);
    QCOMPARE(predicted.size(), 0);
    QCOMPARE(done.size(), 0);
    matcher.start(next, columns, {}, {{next, b}, {blue, b}});
    QVERIFY(done.wait());
    QCOMPARE(done.takeFirst().first().toStringList(), QStringList{blue});
    const auto third = SshPath::make("test", "~/third.png");
    matcher.prepareNext(third, {{third, b}});
    QVERIFY(predicted.wait());
    QCOMPARE(predicted.takeFirst().first().toStringList(), QStringList{blue});
    QCOMPARE(done.size(), 0);
}

void tst_ImageContentMatcher::skipsBadInputsAndInvalidatesChangedFiles()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const auto ref = dir.filePath("ref.png");
    const auto changed = dir.filePath("changed.png");
    const auto near = dir.filePath("near.png");
    const auto missing = dir.filePath("missing.png");
    QImage image(16, 16, QImage::Format_RGB32);
    image.fill(Qt::green);
    QVERIFY(image.save(ref));
    QVERIFY(image.save(changed));
    image.fill(qRgb(0, 240, 0));
    QVERIFY(image.save(near));
    ImageContentMatcher matcher;
    QSignalSpy done(&matcher, &ImageContentMatcher::finished);
    const QList<QStringList> columns = {{}, {missing}, {missing, changed, near}};
    matcher.start(ref, columns);
    QVERIFY(done.wait());
    QCOMPARE(done.takeFirst().first().toStringList(), QStringList({{}, {}, changed}));

    image.fill(Qt::blue);
    QVERIFY(image.scaled(128, 128).save(changed));
    matcher.start(ref, columns);
    QVERIFY(done.wait());
    QCOMPARE(done.takeFirst().first().toStringList(), QStringList({{}, {}, near}));
    matcher.start(missing, columns);
    QVERIFY(done.wait());
    QVERIFY(done.takeFirst().first().toStringList().isEmpty());
}

void tst_ImageContentMatcher::reusesSshSamplesAndDiscardsSupersededSearches()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    QImage image(24, 24, QImage::Format_RGB32);
    image.fill(Qt::blue);
    QVERIFY(image.save(dir.filePath("blue.png")));
    image.fill(Qt::green);
    QVERIFY(image.save(dir.filePath("green.png")));

    QFile brokenFile(dir.filePath("bad.png"));
    QVERIFY(brokenFile.open(QIODevice::WriteOnly));
    brokenFile.write("broken");
    brokenFile.close();

    std::atomic_int reads{0};
    auto backend = std::make_shared<SshBackend>();
    SshServerConfig config;
    config.id = QStringLiteral("match-test");
    config.host = QStringLiteral("mock.invalid");
    config.username = QStringLiteral("testuser");
    backend->upsertServer(config);
    backend->originalCache().setLimit(0);
    backend->setTransportFactory([root = dir.path(), &reads](const auto &, const auto &, auto *) {
        SshBackend::CustomTransport transport;
        auto device = std::make_unique<MockSftpDevice>(root);
        device->setPacketObserver([&reads](quint8 type) {
            if (type == 5) // SSH_FXP_READ
                ++reads;
        });
        transport.device = std::move(device);
        return transport;
    });
    const auto broken = SshPath::make(config.id, "~/bad.png");
    const auto green = SshPath::make(config.id, "~/green.png");
    const auto blue = SshPath::make(config.id, "~/blue.png");
    ImageContentMatcher matcher;
    QSignalSpy done(&matcher, &ImageContentMatcher::finished);
    matcher.start(dir.filePath("blue.png"), {{broken, green, blue}}, backend);
    QVERIFY(done.wait());
    QCOMPARE(done.takeFirst().first().toStringList(), QStringList({blue}));
    const int firstReads = reads.load();
    QVERIFY(firstReads > 0);

    matcher.start(blue, {{blue}}, backend);
    matcher.start(green, {{broken, blue, green}}, backend);
    QVERIFY(done.wait());
    QCOMPARE(done.takeFirst().first().toStringList(), QStringList({green}));
    QCOMPARE(reads.load(), firstReads);

    // The first candidate has a cached thumbnail and exactly matches the
    // reference. Neither it nor the remaining candidate needs an SSH read.
    matcher.clearCache();
    matcher.start(dir.filePath("green.png"), {{green, blue}}, backend, {{green, image}});
    QVERIFY(done.wait());
    QCOMPARE(done.takeFirst().first().toStringList(), QStringList({green}));
    QCOMPARE(reads.load(), firstReads);
}

QTEST_MAIN(tst_ImageContentMatcher)
#include "tst_ImageContentMatcher.moc"
