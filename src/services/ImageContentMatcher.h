#pragma once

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

    void start(const QString &referencePath, const QList<QStringList> &columns,
               const std::shared_ptr<SshBackend> &backend = {},
               const QHash<QString, QImage> &remoteThumbnails = {});
    void cancel();
    void clearCache();

signals:
    void progressChanged(int processed, int total);
    // One path per input column, empty for a column with no decodable images.
    // An empty list indicates the reference itself could not be decoded.
    void finished(const QStringList &matches);

private:
    struct Cache;
    std::shared_ptr<Cache> m_cache;
    std::shared_ptr<std::atomic_bool> m_cancelled;
    std::shared_ptr<SshBackend> m_backend;
};
