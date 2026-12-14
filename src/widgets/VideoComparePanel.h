#ifndef VIDEOCOMPAREPANEL_H
#define VIDEOCOMPAREPANEL_H

#include <QElapsedTimer>
#include <QHash>
#include <QList>
#include <QWidget>

#include <optional>

class QAction;
class QAudioOutput;
class QComboBox;
class QGridLayout;
class QLabel;
class QMediaPlayer;
class QSlider;
class QTimer;
class VideoViewport;
struct VideoSelection;

class VideoComparePanel : public QWidget
{
    Q_OBJECT

public:
    explicit VideoComparePanel(QWidget *parent = nullptr);
    QWidget *playbackControls() const { return m_controls; }
    QAction *playAction() const { return m_play; }
    QAction *soloAction() const { return m_soloAction; }
    void setVideos(const QList<VideoSelection> &videos);
    void setNamesVisible(bool visible);
    void removeColumnName(quint64 columnId);
    void setVideoInformationVisible(bool visible);
    void setMagnifierEnabled(bool enabled);
    void setMagnifierParameters(double magnification, double size);
    void pause();
    void setFullScreenControls(bool fullScreen);
    quint64 soloColumn() const;

signals:
    void magnifierParametersChanged(double magnification, double size);
    void fullScreenRequested();
    void singleVideoFullScreenRequested();

private:
    friend class VideoViewport;
    struct Track {
        quint64 columnId;
        QString path;
        QString folderName;
        QWidget *card;
        QLabel *title;
        QWidget *header;
        QLabel *headerLabel;
        VideoViewport *viewport;
        QMediaPlayer *player;
        QAudioOutput *audio;
    };

    Track createTrack(const VideoSelection &video);
    QString displayName(const Track &track) const;
    void updateTrackLabels(int index);
    void renameTrack(quint64 columnId);
    void rebuildGrid();
    void setSoloTrack(QMediaPlayer *player);
    void selectTrack(QMediaPlayer *player);
    void setMagnifierAnchor(std::optional<QPointF> anchor);
    bool isActive(const Track &track) const;
    void updateControls();
    void updateAudio();
    void togglePlayback();
    void startPlayback();
    void seek(qint64 position);
    void tick();
    qint64 groupPosition() const;
    qint64 duration() const;

    QList<Track> m_tracks;
    QHash<quint64, QString> m_customNames;
    QWidget *m_controls;
    QGridLayout *m_grid;
    QLabel *m_empty;
    QAction *m_play;
    QAction *m_soloAction;
    QSlider *m_timeline;
    QLabel *m_time;
    QComboBox *m_audioTrack;
    QSlider *m_volume;
    QComboBox *m_speed;
    QTimer *m_timer;
    QTimer *m_scrubTimer;
    QMediaPlayer *m_selected = nullptr;
    QMediaPlayer *m_solo = nullptr;
    VideoViewport *m_magnifierSource = nullptr;
    QElapsedTimer m_clock;
    QElapsedTimer m_lastSync;
    qint64 m_position = 0;
    qreal m_rate = 1.0;
    double m_magnification = 3.0;
    double m_magnifierSize = 160.0;
    bool m_namesVisible = false;
    bool m_fullScreen = false;
    bool m_informationVisible = false;
    bool m_magnifierEnabled = false;
    bool m_resumeAfterScrub = false;
    bool m_playOnLoad = false;
};

#endif
