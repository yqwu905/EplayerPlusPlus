#include "ImageContentMatcher.h"
#include "SshService.h"
#include "utils/ImageUtils.h"
#include "utils/SshTypes.h"

#include <QElapsedTimer>
#include <QFileInfo>
#include <QFutureWatcher>
#include <QMutex>
#include <QPromise>
#include <QtConcurrentRun>

#include <array>
#include <limits>
#include <utility>

#ifdef Q_PROCESSOR_X86_64
#include <emmintrin.h>
#endif

namespace
{
constexpr int kSide = 16;
constexpr int kSamples = kSide * kSide;
constexpr QSize kDecodeSize(64, 64);
constexpr int kBins = 16;

struct Features {
    std::array<quint16, 4 * kBins> histogram{};
    std::array<QRgb, kSamples> pixels;
    std::array<quint16, kSamples> gray;
    int sum = 0;
    double variance = 0;

    explicit Features(const QImage &image)
    {
        // Premultiply before scaling so invisible RGB values don't affect a match.
        const auto samples = image.convertToFormat(QImage::Format_ARGB32_Premultiplied)
            .scaled(kSide, kSide, Qt::IgnoreAspectRatio, Qt::SmoothTransformation);
        int sumSquares = 0;
        for (int y = 0; y < kSide; ++y) {
            const auto *row = reinterpret_cast<const QRgb *>(samples.constScanLine(y));
            for (int x = 0; x < kSide; ++x) {
                const int i = y * kSide + x;
                pixels[i] = row[x];
                gray[i] = qGray(row[x]);
                sum += gray[i];
                sumSquares += gray[i] * gray[i];
                // Split the weight across adjacent bins so colours a single
                // level apart stay close even across a bin boundary.
                for (int channel = 0; channel < 4; ++channel) {
                    const int value = (pixels[i] >> (8 * channel)) & 255;
                    const int bin = value / 16;
                    const int fraction = value % 16;
                    const int offset = channel * kBins + bin;
                    histogram[offset] += 16 - fraction;
                    if (bin + 1 < kBins)
                        histogram[offset + 1] += fraction;
                }
            }
        }
        variance = sumSquares - double(sum) * sum / kSamples;
        for (int channel = 0; channel < 4; ++channel) {
            auto *bins = histogram.data() + channel * kBins;
            for (int i = 1; i < kBins; ++i)
                bins[i] += bins[i - 1];
        }
    }
};

// L1 distance between cumulative histograms approximates the transport
// distance along each colour/alpha channel, independent of pixel position.
int histogramDistance(const Features &a, const Features &b)
{
    int error = 0;
    for (size_t i = 0; i < a.histogram.size(); ++i)
        error += qAbs(int(a.histogram[i]) - int(b.histogram[i]));
    return error;
}

// Compare spatial colour samples and the contrast/structure term of SSIM.
// Only the absolute channel differences and the gray dot product depend on
// both images. All the other statistics are computed once per image.
double distance(const Features &a, const Features &b)
{
#ifdef Q_PROCESSOR_X86_64
    // SSE2 is baseline on x64, including Windows. Each group covers eight
    // pixels. Even the full dot product (256 * 255^2) fits in a signed int.
    auto load = [](const void *p) { return _mm_loadu_si128(static_cast<const __m128i *>(p)); };
    __m128i errors = _mm_setzero_si128();
    __m128i products = _mm_setzero_si128();
    for (int i = 0; i < kSamples; i += 8) {
        const auto *p = a.pixels.data() + i;
        const auto *q = b.pixels.data() + i;
        errors = _mm_add_epi32(errors, _mm_sad_epu8(load(p), load(q)));
        errors = _mm_add_epi32(errors, _mm_sad_epu8(load(p + 4), load(q + 4)));
        products = _mm_add_epi32(products, _mm_madd_epi16(load(a.gray.data() + i),
                                                          load(b.gray.data() + i)));
    }
    const int colourError = _mm_cvtsi128_si32(_mm_add_epi32(errors, _mm_srli_si128(errors, 8)));
    products = _mm_add_epi32(products, _mm_srli_si128(products, 8));
    const int sumAB = _mm_cvtsi128_si32(_mm_add_epi32(products, _mm_srli_si128(products, 4)));
#else
    int colourError = 0, sumAB = 0;
    for (int i = 0; i < kSamples; ++i) {
        const QRgb p = a.pixels[i], q = b.pixels[i];
        colourError += qAbs(qRed(p) - qRed(q)) + qAbs(qGreen(p) - qGreen(q))
                     + qAbs(qBlue(p) - qBlue(q)) + qAbs(qAlpha(p) - qAlpha(q));
        sumAB += a.gray[i] * b.gray[i];
    }
#endif
    const double variance = a.variance + b.variance;
    const double covariance = sumAB - double(a.sum) * b.sum / kSamples;
    constexpr double c2 = (0.03 * 255) * (0.03 * 255);
    return colourError / (4.0 * 255 * kSamples)
         + (variance - 2 * covariance) / (variance + kSamples * c2);
}

struct SearchResult {
    QStringList matches;
    bool reusable = true;
};
} // namespace

struct ImageContentMatcher::Cache
{
    using Sample = std::shared_ptr<const Features>;
    struct Entry {
        QDateTime modified;
        qint64 size;
        Sample features;
    };

    QMutex mutex;
    QCache<QString, Entry> entries{32 * 1024 * 1024 / sizeof(Features)};

    Sample samplesFor(const QString &path, const std::shared_ptr<SshBackend> &backend,
                      const QHash<QString, QImage> &remoteThumbnails,
                      const std::shared_ptr<std::atomic_bool> &cancelled,
                      bool prediction, bool &reusable)
    {
        const bool remote = SshPath::isSshPath(path);
        // Local files can change without a rescan. Only SSH results can be
        // reused without revalidating the files on the next keypress.
        if (!remote) {
            reusable = false;
            if (prediction)
                return {};
        }
        const QFileInfo file = remote ? QFileInfo() : QFileInfo(path);
        const auto modified = remote ? QDateTime() : file.lastModified();
        const qint64 size = remote ? 0 : file.size();
        {
            QMutexLocker lock(&mutex);
            const auto *entry = entries.object(path);
            if (entry && entry->modified == modified && entry->size == size)
                return entry->features;
        }

        QImage image = remote
            ? remoteThumbnails.value(path)
            : ImageUtils::generateThumbnail(path, kDecodeSize, Qt::SmoothTransformation, true);
        // A prefetched original can be available before its browse thumbnail.
        // Downscale it on the worker before converting pixel formats.
        if (image.width() > 1024 || image.height() > 1024)
            image = ImageUtils::generateThumbnail(image, kDecodeSize, Qt::SmoothTransformation, true);
        if (remote && image.isNull()) {
            QByteArray bytes;
            if (!backend || !backend->readImageBytes(path, &bytes, cancelled)) {
                // Missing samples in a prediction and transient transfer errors
                // both require a real search next time.
                reusable = false;
                return {};
            }
            image = ImageUtils::generateThumbnailFromData(bytes, kDecodeSize,
                                                           Qt::SmoothTransformation, true);
        }
        if (cancelled->load())
            return {};

        // Remember a successfully downloaded but undecodable SSH image for
        // this scan. Otherwise every reference retries the same broken file.
        Sample features;
        if (!image.isNull())
            features = std::make_shared<Features>(image);
        else if (!remote)
            return {};
        QMutexLocker lock(&mutex);
        entries.insert(path, new Entry{modified, size, features});
        return features;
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

void ImageContentMatcher::setStrategy(ImageMatchStrategy strategy)
{
    if (m_strategy == strategy)
        return;
    cancel();
    m_strategy = strategy;
    m_remoteMatches.clear();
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
    m_remoteMatches.clear();
    m_columns.clear();
}

void ImageContentMatcher::start(const QString &referencePath, const QList<QStringList> &columns,
                                const std::shared_ptr<SshBackend> &backend,
                                const QHash<QString, QImage> &remoteThumbnails)
{
    cancel();
    // A reordered or filtered column can change even the tie-breaking order.
    if (m_columns != columns) {
        m_remoteMatches.clear();
        m_columns = columns;
    }
    search(referencePath, backend, remoteThumbnails, false);
}

void ImageContentMatcher::prepareNext(const QString &referencePath,
                                      const QHash<QString, QImage> &remoteThumbnails)
{
    if (m_cancelled || m_columns.isEmpty() || !SshPath::isSshPath(referencePath))
        return;
    search(referencePath, {}, remoteThumbnails, true);
}

void ImageContentMatcher::search(const QString &referencePath,
                                 const std::shared_ptr<SshBackend> &backend,
                                 const QHash<QString, QImage> &remoteThumbnails, bool prediction)
{
    m_cancelled = std::make_shared<std::atomic_bool>(false);
    const auto cancelled = m_cancelled;
    if (const auto *hit = m_remoteMatches.object(referencePath)) {
        QMetaObject::invokeMethod(this, [this, cancelled, prediction, matches = *hit] {
            if (cancelled->load())
                return;
            m_cancelled.reset();
            if (prediction)
                emit prefetchReady(matches);
            else
                emit finished(matches);
        }, Qt::QueuedConnection);
        return;
    }

    m_backend = backend;
    int total = 0;
    for (const auto &paths : std::as_const(m_columns))
        total += paths.size();

    auto *watcher = new QFutureWatcher<SearchResult>(this);
    if (!prediction) {
        connect(watcher, &QFutureWatcher<SearchResult>::progressValueChanged, this,
                [this, cancelled, total](int value) {
            if (value > 0 && !cancelled->load())
                emit progressChanged(value, total);
        });
    }
    connect(watcher, &QFutureWatcher<SearchResult>::finished, this,
            [this, watcher, cancelled, referencePath, prediction] {
        watcher->deleteLater();
        if (cancelled->load())
            return;
        m_cancelled.reset();
        m_backend.reset();
        const auto result = watcher->result();
        if (result.reusable && !result.matches.isEmpty())
            m_remoteMatches.insert(referencePath, new QStringList(result.matches));
        if (!prediction)
            emit finished(result.matches);
        else if (result.reusable && !result.matches.isEmpty())
            emit prefetchReady(result.matches);
    });
    watcher->setFuture(QtConcurrent::run(
        [cache = m_cache, referencePath, columns = m_columns, backend, remoteThumbnails,
         cancelled, total, prediction, strategy = m_strategy](QPromise<SearchResult> &promise) {
            promise.setProgressRange(0, total);
            QElapsedTimer progress;
            progress.start();
            if (cancelled->load())
                return;
            SearchResult result;
            auto sample = [&](const QString &path) {
                return cache->samplesFor(path, backend, remoteThumbnails, cancelled,
                                         prediction, result.reusable);
            };
            const auto reference = sample(referencePath);
            if (!reference) {
                promise.addResult(result);
                return;
            }

            int processed = 0;
            for (const auto &paths : columns) {
                QString bestPath;
                double bestDistance = std::numeric_limits<double>::infinity();
                for (int i = 0; i < paths.size(); ++i) {
                    if (cancelled->load())
                        return;
                    const auto &path = paths.at(i);
                    const auto samples = sample(path);
                    if (prediction && !result.reusable) {
                        promise.addResult(result);
                        return;
                    }
                    if (!prediction && progress.elapsed() >= 50) {
                        promise.setProgressValue(processed + i + 1);
                        progress.restart();
                    }
                    if (!samples)
                        continue;
                    const double d = strategy == ImageMatchStrategy::ColorHistogram
                        ? histogramDistance(*reference, *samples) : distance(*reference, *samples);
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
                result.matches.append(bestPath);
            }
            promise.addResult(result);
        }));
}
