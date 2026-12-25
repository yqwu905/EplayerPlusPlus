#pragma once

#include "utils/ImageMatchStrategy.h"

#include <QCache>
#include <QHash>
#include <QImage>
#include <QObject>
#include <QStringList>

#include <atomic>
#include <memory>

class SshBackend;

// One search at a time per panel. Workers own their inputs and can finish
// safely after the panel has been closed or a new selection has superseded them.
class ImageContentMatcher : public QObject
{
    Q_OBJECT

public:
    explicit ImageContentMatcher(QObject *parent = nullptr);
    ~ImageContentMatcher() override;

    ImageMatchStrategy strategy() const { return m_strategy; }
    void setStrategy(ImageMatchStrategy strategy);
    void start(const QString &referencePath, const QList<QStringList> &columns,
               const std::shared_ptr<SshBackend> &backend = {},
               const QHash<QString, QImage> &remoteThumbnails = {});
    // Predict one more reference against the same columns, using memory only.
    // Incomplete predictions never become selections or trigger downloads.
    void prepareNext(const QString &referencePath, const QHash<QString, QImage> &remoteThumbnails);
    void cancel();
    void clearCache();

signals:
    void progressChanged(int processed, int total);
    // One path per input column, empty for a column with no decodable images.
    // An empty list indicates the reference itself could not be decoded.
    void finished(const QStringList &matches);
    void prefetchReady(const QStringList &matches);

private:
    void search(const QString &referencePath, const std::shared_ptr<SshBackend> &backend,
                const QHash<QString, QImage> &remoteThumbnails, bool prediction);
    struct Cache;
    ImageMatchStrategy m_strategy = ImageMatchStrategy::ColorAndStructure;
    std::shared_ptr<Cache> m_cache;
    QList<QStringList> m_columns;
    QCache<QString, QStringList> m_remoteMatches{512};
    std::shared_ptr<std::atomic_bool> m_cancelled;
    std::shared_ptr<SshBackend> m_backend;
};
