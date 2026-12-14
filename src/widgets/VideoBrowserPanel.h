#ifndef VIDEOBROWSERPANEL_H
#define VIDEOBROWSERPANEL_H

#include <QStringList>
#include <QWidget>

class QHBoxLayout;
class QLabel;
class QListWidget;
class QListWidgetItem;
class QMediaPlayer;
class QScrollArea;
class QTimer;
class QVideoFrame;

struct VideoSelection {
    quint64 columnId;
    QString folder;
    QString path;
};

class VideoBrowserPanel : public QWidget
{
    Q_OBJECT

public:
    explicit VideoBrowserPanel(QWidget *parent = nullptr);
    void addFolder(const QString &path);
    void setActive(bool active);
    void navigate(int step, quint64 onlyColumn = 0);
    void setFuzzyFileNameMatchEnabled(bool enabled);

signals:
    void selectionChanged(const QList<VideoSelection> &videos);
    void columnRemoved(quint64 id);

private:
    struct Column {
        quint64 id;
        QString folder;
        QWidget *widget;
        QListWidget *list;
        QStringList paths;
        int selected = -1;
    };

    void select(QListWidget *list, int row, Qt::KeyboardModifiers modifiers);
    void applyMatch(quint64 anchor, int row, bool byName);
    int matchName(const Column &column, const QString &name) const;
    void selectRow(Column &column, int row, bool scroll);
    void emitSelection();
    void loadNextPoster();
    void finishPoster(const QVideoFrame &frame);
    void resetSampler();
    void removeFolder(QWidget *column);

    QList<Column> m_columns;
    QScrollArea *m_scroll;
    QHBoxLayout *m_layout;
    QLabel *m_status;
    QMediaPlayer *m_sampler;
    QTimer *m_posterTimer;
    QTimer *m_timeout;
    QListWidgetItem *m_poster = nullptr;
    quint64 m_nextColumn = 0;
    quint64 m_nameAnchor = 0;
    bool m_fuzzyMatch = false;
    bool m_active = false;
};

#endif
