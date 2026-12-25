#include "ImageContentMatcher.h"
#include "SshService.h"
#include "utils/ImageUtils.h"
#include "utils/SshTypes.h"

#include <QCache>
#include <QFileInfo>
#include <QFutureWatcher>
#include <QMutex>
#include <QPromise>
#include <QtConcurrentRun>

#include <limits>

namespace
{
constexpr int kSide = 16;
constexpr int kSamples = kSide * kSide;
constexpr QSize kDecodeSize(64, 64);

// Compare spatial colour samples and the contrast/structure term of SSIM.
// The latter favours the same scene after exposure changes. Colour and alpha
// also distinguish flat images, for which the structure term is identical.
double distance(const QImage &a, const QImage &b)
{
    int colourError = 0;
    int sumA = 0, sumB = 0, sumAA = 0, sumBB = 0, sumAB = 0;
    for (int y = 0; y < kSide; ++y) {
        const auto *rowA = reinterpret_cast<const QRgb *>(a.constScanLine(y));
        const auto *rowB = reinterpret_cast<const QRgb *>(b.constScanLine(y));
        for (int x = 0; x < kSide; ++x) {
            const QRgb p = rowA[x], q = rowB[x];
            colourError += qAbs(qRed(p) - qRed(q)) + qAbs(qGreen(p) - qGreen(q))
                         + qAbs(qBlue(p) - qBlue(q)) + qAbs(qAlpha(p) - qAlpha(q));
            const int u = qGray(p), v = qGray(q);
            sumA += u;
            sumB += v;
            sumAA += u * u;
            sumBB += v * v;
            sumAB += u * v;
        }
    }
    const double variance = sumAA + sumBB
        - (double(sumA) * sumA + double(sumB) * sumB) / kSamples;
    const double covariance = sumAB - double(sumA) * sumB / kSamples;
    constexpr double c2 = (0.03 * 255) * (0.03 * 255);
    return colourError / (4.0 * 255 * kSamples)
         + (variance - 2 * covariance) / (variance + kSamples * c2);
}
} // namespace

struct ImageContentMatcher::Cache
{
    struct Entry {
        QDateTime modified;
        qint64 size;
        QImage samples;
    };

    QMutex mutex;
    QCache<QString, Entry> entries{32768}; // 32 MiB of 16x16 ARGB samples

    QImage samplesFor(const QString &path, const std::shared_ptr<SshBackend> &backend,
                      const QHash<QString, QImage> &remoteThumbnails,
                      const std::shared_ptr<std::atomic_bool> &cancelled)
    {
        const bool remote = SshPath::isSshPath(path);
        // Remote entries live only for the current folder scan. Avoid an SSH
        // stat per candidate on every keypress.
        const QFileInfo file = remote ? QFileInfo() : QFileInfo(path);
        const auto modified = remote ? QDateTime() : file.lastModified();
        const qint64 size = remote ? 0 : file.size();
        {
            QMutexLocker lock(&mutex);
            const auto *entry = entries.object(path);
            if (entry && entry->modified == modified && entry->size == size)
                return entry->samples;
        }

        QImage image = remote
            ? remoteThumbnails.value(path)
            : ImageUtils::generateThumbnail(path, kDecodeSize, Qt::SmoothTransformation, true);
        if (remote && image.isNull()) {
            QByteArray bytes;
            if (!backend || !backend->readImageBytes(path, &bytes, cancelled))
                return {};
            image = ImageUtils::generateThumbnailFromData(bytes, kDecodeSize,
                                                           Qt::SmoothTransformation, true);
        }
        if (image.isNull() || cancelled->load())
            return {};

        // Premultiply before scaling so invisible RGB values don't affect a match.
        const QImage samples = image.convertToFormat(QImage::Format_ARGB32_Premultiplied)
            .scaled(kSide, kSide, Qt::IgnoreAspectRatio, Qt::SmoothTransformation);
        QMutexLocker lock(&mutex);
        entries.insert(path, new Entry{modified, size, samples});
        return samples;
    }
};

ImageContentMatcher::ImageContentMatcher(QObject *parent)
    : QObject(parent), m_cache(std::make_shared<Cache>())
{
}

ImageContentMatcher::~ImageContentMatcher()
{
    cancel();
}

void ImageContentMatcher::cancel()
{
    if (m_cancelled) {
        m_cancelled->store(true);
        m_cancelled.reset();
        if (m_backend)
            m_backend->cancelUnusedImageReads();
        m_backend.reset();
    }
}

void ImageContentMatcher::clearCache()
{
    cancel();
    m_cache = std::make_shared<Cache>();
}

void ImageContentMatcher::start(const QString &referencePath, const QList<QStringList> &columns,
                                const std::shared_ptr<SshBackend> &backend,
                                const QHash<QString, QImage> &remoteThumbnails)
{
    cancel();
    m_backend = backend;
    m_cancelled = std::make_shared<std::atomic_bool>(false);
    const auto cancelled = m_cancelled;
    int total = 0;
    for (const auto &paths : columns)
        total += paths.size();

    auto *watcher = new QFutureWatcher<QStringList>(this);
    connect(watcher, &QFutureWatcher<QStringList>::progressValueChanged, this,
            [this, cancelled, total](int value) {
        if (!cancelled->load())
            emit progressChanged(value, total);
    });
    connect(watcher, &QFutureWatcher<QStringList>::finished, this, [this, watcher, cancelled] {
        watcher->deleteLater();
        if (cancelled->load())
            return;
        m_cancelled.reset();
        m_backend.reset();
        emit finished(watcher->result());
    });
    watcher->setFuture(QtConcurrent::run(
        [cache = m_cache, referencePath, columns, backend, remoteThumbnails, cancelled, total]
        (QPromise<QStringList> &promise) {
            promise.setProgressRange(0, total);
            if (cancelled->load())
                return;
            const auto reference = cache->samplesFor(referencePath, backend, remoteThumbnails, cancelled);
            if (reference.isNull()) {
                promise.addResult(QStringList{});
                return;
            }

            int processed = 0;
            QStringList matches;
            for (const auto &paths : columns) {
                QString bestPath;
                double bestDistance = std::numeric_limits<double>::infinity();
                for (int i = 0; i < paths.size(); ++i) {
                    if (cancelled->load())
                        return;
                    const auto &path = paths.at(i);
                    const auto samples = cache->samplesFor(path, backend, remoteThumbnails, cancelled);
                    promise.setProgressValue(processed + i + 1);
                    if (samples.isNull())
                        continue;
                    const double d = distance(reference, samples);
                    if (d < bestDistance) {
                        bestDistance = d;
                        bestPath = path;
                        // Rows are visited in display order, so a perfect match
                        // cannot be beaten, even by a later identical image.
                        if (d == 0)
                            break;
                    }
                }
                processed += paths.size();
                promise.setProgressValue(processed);
                matches.append(bestPath);
            }
            promise.addResult(matches);
        }));
}
