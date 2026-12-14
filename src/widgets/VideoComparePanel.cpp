#include "VideoComparePanel.h"
#include "VideoBrowserPanel.h"
#include "ZoomableImageWidget.h"
#include "styles/FluentStyle.h"

#include <QAction>
#include <QApplication>

#include <QAudioOutput>
#include <QComboBox>
#include <QDir>
#include <QFileInfo>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QInputDialog>
#include <QLabel>
#include <QPushButton>
#include <QLocale>
#include <QMediaMetaData>
#include <QVideoFrame>
#include <QVideoSink>
#include <QVBoxLayout>
#include <QMediaPlayer>
#include <QShortcut>
#include <QSignalBlocker>
#include <QSlider>
#include <QTimer>
#include <QUrl>

#include <algorithm>
#include <cmath>
#include <limits>
#include <utility>

namespace
{
QString playbackTime(qint64 ms)
{
    const qint64 seconds = ms / 1000;
    const QString minutes = QStringLiteral("%1:%2").arg(seconds / 60 % 60, 2, 10, QLatin1Char('0'))
        .arg(seconds % 60, 2, 10, QLatin1Char('0'));
    return seconds >= 3600 ? QString::number(seconds / 3600) + QLatin1Char(':') + minutes : minutes;
}
}

class VideoViewport : public ZoomableImageWidget
{
public:
    VideoViewport(QWidget *parent, QMediaPlayer *player, VideoComparePanel *panel)
        : ZoomableImageWidget(parent), m_player(player)
    {
        setObjectName(QStringLiteral("videoViewport"));
        setMinimumSize(0, 0);
        auto *sink = new QVideoSink(this);
        player->setVideoSink(sink);
        connect(sink, &QVideoSink::videoFrameChanged, this, [this](const QVideoFrame &frame) {
            if (frame.isValid()) {
                m_frame = frame;
                const QSize size = frame.size();
#if QT_VERSION >= QT_VERSION_CHECK(6, 8, 0)
                const qreal frameRate = frame.streamFrameRate();
#else
                const qreal frameRate = frame.surfaceFormat().frameRate();
#endif
                if (m_frameSize != size || m_frameRate != frameRate) {
                    m_frameSize = size;
                    m_frameRate = frameRate;
                    refreshInformation();
                }
                update();
            }
        });
        connect(player, &QMediaPlayer::sourceChanged, this, [this](const QUrl &source) {
            m_frame = {};
            m_frameSize = {};
            m_frameRate = 0;
            m_fileCreated = source.isLocalFile() ? QFileInfo(source.toLocalFile()).birthTime() : QDateTime{};
            setMediaInformation({});
            resetView();
            setText(tr("正在加载…"));
        });
        connect(player, &QMediaPlayer::metaDataChanged, this, [this] { refreshInformation(); });
        connect(player, &QMediaPlayer::errorOccurred, this, [this](QMediaPlayer::Error, const QString &error) {
            m_frame = {};
            setText(tr("无法播放：%1").arg(error));
        });
        // Setting focus on click also selects this card for the command bar.
        connect(qApp, &QApplication::focusChanged, this, [this, player, panel](QWidget *, QWidget *now) {
            if (now == this) {
                panel->selectTrack(player);
            }
        });
    }

    void setInformationVisible(bool visible)
    {
        m_informationVisible = visible;
        refreshInformation();
    }

protected:
    void paintEvent(QPaintEvent *event) override
    {
        if (m_frame.isValid()) {
            const QImage image = std::exchange(m_frame, QVideoFrame{}).toImage();
            if (!image.isNull()) {
                setImage(image, false);
            }
        }
        ZoomableImageWidget::paintEvent(event);
    }

private:
    void refreshInformation()
    {
        if (!m_informationVisible || m_player->source().isEmpty()) {
            setMediaInformation({});
            return;
        }

        const QMediaMetaData container = m_player->metaData();
        const auto tracks = m_player->videoTracks();
        const QMediaMetaData stream = tracks.value(m_player->activeVideoTrack());
        QSize resolution = stream.value(QMediaMetaData::Resolution).toSize();
        if (resolution.isEmpty()) {
            resolution = container.value(QMediaMetaData::Resolution).toSize();
        }
        if (resolution.isEmpty()) {
            resolution = m_frameSize;
        }
        qreal fps = stream.value(QMediaMetaData::VideoFrameRate).toReal();
        if (!(fps > 0)) {
            fps = container.value(QMediaMetaData::VideoFrameRate).toReal();
        }
        if (!(fps > 0)) {
            fps = m_frameRate;
        }
        QDateTime created = container.value(QMediaMetaData::Date).toDateTime();
        if (!created.isValid()) {
            created = stream.value(QMediaMetaData::Date).toDateTime();
        }
        const bool fromFile = !created.isValid() && m_fileCreated.isValid();
        if (fromFile) {
            created = m_fileCreated;
        }
        const auto locale = QLocale();
        setMediaInformation({
            tr("视频信息"),
            tr("分辨率 %1").arg(resolution.isEmpty() ? tr("未知") :
                QStringLiteral("%1 × %2").arg(resolution.width()).arg(resolution.height())),
            tr("帧率 %1").arg(fps > 0 && std::isfinite(fps) ? tr("%1 fps").arg(locale.toString(fps, 'g', 6)) : tr("未知")),
            (fromFile ? tr("文件创建时间 %1") : tr("创建时间 %1")).arg(created.isValid()
                ? locale.toString(created.toLocalTime(), QStringLiteral("yyyy-MM-dd HH:mm:ss")) : tr("未知"))
        });
    }

    QMediaPlayer *m_player;
    QVideoFrame m_frame;
    QSize m_frameSize;
    qreal m_frameRate = 0;
    QDateTime m_fileCreated;
    bool m_informationVisible = false;
};

VideoComparePanel::VideoComparePanel(QWidget *parent)
    : QWidget(parent)
{
    setObjectName(QStringLiteral("videoComparePanel"));
    setFocusPolicy(Qt::StrongFocus);
    setStyleSheet(
        "QWidget#videoComparePanel { background-color: palette(base); border: 1px solid palette(mid); border-radius: 8px; }");
    auto *layout = new QVBoxLayout(this);
    layout->setContentsMargins(16, 16, 16, 16);
    auto *canvas = new QWidget(this);
    m_grid = new QGridLayout(canvas);
    m_grid->setContentsMargins(0, 0, 0, 0);
    m_empty = new QLabel(tr("点击缩略图\n开始对比"), canvas);
    m_empty->setAlignment(Qt::AlignCenter);
    m_grid->addWidget(m_empty, 0, 0);
    layout->addWidget(canvas, 1);

    m_controls = new QWidget(this);
    m_controls->hide();
    auto *controls = new QHBoxLayout(m_controls);
    controls->setContentsMargins(0, 0, 0, 0);
    controls->setSpacing(4);

    m_play = new QAction(tr("播放"), this);
    m_play->setObjectName(QStringLiteral("videoPlayAction"));
    m_play->setToolTip(tr("播放或暂停（空格）"));
    m_soloAction = new QAction(tr("单路全屏"), this);
    m_soloAction->setObjectName(QStringLiteral("videoSoloAction"));
    m_soloAction->setToolTip(tr("全屏播放当前选中的视频"));

    m_timeline = new QSlider(Qt::Horizontal, m_controls);
    m_timeline->setObjectName(QStringLiteral("videoTimeline"));
    m_timeline->setAccessibleName(tr("视频进度"));
    m_timeline->setTracking(false);
    m_timeline->setSingleStep(1000);
    m_timeline->setPageStep(5000);
    m_timeline->setMinimumWidth(90);
    m_time = new QLabel(m_controls);
    m_time->setObjectName(QStringLiteral("valuePill"));

    m_speed = new QComboBox(m_controls);
    m_speed->setObjectName(QStringLiteral("videoPlaybackSpeed"));
    m_speed->setAccessibleName(tr("播放倍速"));
    m_speed->setToolTip(tr("播放倍速"));
    for (qreal rate : {0.25, 0.5, 0.75, 1.0, 1.25, 1.5, 2.0, 3.0, 4.0}) {
        m_speed->addItem(QStringLiteral("%1×").arg(rate), rate);
    }
    m_speed->setCurrentIndex(m_speed->findData(m_rate));

    m_audioTrack = new QComboBox(m_controls);
    m_audioTrack->setObjectName(QStringLiteral("videoAudioSource"));
    m_audioTrack->setAccessibleName(tr("音频来源"));
    m_audioTrack->setToolTip(tr("音频来源"));
    m_audioTrack->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
    m_audioTrack->setMinimumContentsLength(6);
    m_audioTrack->setMaximumWidth(130);
    m_audioTrack->addItem(tr("静音"));
    m_volume = new QSlider(Qt::Horizontal, m_controls);
    m_volume->setAccessibleName(tr("音量"));
    m_volume->setToolTip(tr("音量"));
    m_volume->setRange(0, 100);
    m_volume->setValue(75);
    m_volume->setFixedWidth(56);

    for (QWidget *control : QList<QWidget *>{m_timeline, m_time, m_speed, m_audioTrack, m_volume}) {
        controls->addWidget(control, control == m_timeline ? 1 : 0);
    }

    m_timer = new QTimer(this);
    m_timer->setInterval(100);
    m_scrubTimer = new QTimer(this);
    m_scrubTimer->setSingleShot(true);
    m_scrubTimer->setInterval(45);
    connect(m_timer, &QTimer::timeout, this, &VideoComparePanel::tick);
    connect(m_scrubTimer, &QTimer::timeout, this, [this] { seek(m_timeline->sliderPosition()); });
    connect(m_play, &QAction::triggered, this, &VideoComparePanel::togglePlayback);
    connect(m_soloAction, &QAction::triggered, this, [this] {
        if (m_solo) {
            emit fullScreenRequested();
        } else if (m_selected) {
            setSoloTrack(m_selected);
            emit singleVideoFullScreenRequested();
        }
    });
    connect(m_timeline, &QSlider::valueChanged, this, [this](int position) {
        if (!m_timeline->isSliderDown() && position != m_position) {
            seek(position);
        }
    });
    connect(m_timeline, &QSlider::sliderPressed, this, [this] {
        const bool wasPlaying = m_clock.isValid();
        pause();
        m_resumeAfterScrub = wasPlaying;
    });
    connect(m_timeline, &QSlider::sliderMoved, this, [this](int position) {
        m_time->setText(playbackTime(position) + QStringLiteral(" / ") + playbackTime(duration()));
        if (!m_scrubTimer->isActive()) {
            m_scrubTimer->start();
        }
    });
    connect(m_timeline, &QSlider::sliderReleased, this, [this] {
        m_scrubTimer->stop();
        const bool resume = m_resumeAfterScrub;
        m_resumeAfterScrub = false;
        seek(m_timeline->sliderPosition());
        if (resume && m_position < duration()) {
            startPlayback();
        }
    });
    connect(m_audioTrack, &QComboBox::currentIndexChanged, this, &VideoComparePanel::updateAudio);
    connect(m_volume, &QSlider::valueChanged, this, &VideoComparePanel::updateAudio);
    connect(m_speed, &QComboBox::currentIndexChanged, this, [this] {
        m_position = groupPosition();
        if (m_clock.isValid()) {
            m_clock.restart();
            m_lastSync.restart();
        }
        m_rate = m_speed->currentData().toDouble();
        for (const auto &track : m_tracks) {
            track.player->setPlaybackRate(m_rate);
        }
    });
    auto *playShortcut = new QShortcut(QKeySequence(Qt::Key_Space), this);
    playShortcut->setContext(Qt::WidgetWithChildrenShortcut);
    connect(playShortcut, &QShortcut::activated, this, &VideoComparePanel::togglePlayback);
    for (int key : {Qt::Key_Left, Qt::Key_Right}) {
        auto *shortcut = new QShortcut(QKeySequence(key), this);
        shortcut->setContext(Qt::WidgetWithChildrenShortcut);
        connect(shortcut, &QShortcut::activated, this, [this, key] {
            seek(groupPosition() + (key == Qt::Key_Left ? -5000 : 5000));
        });
    }
    updateControls();
}

VideoComparePanel::Track VideoComparePanel::createTrack(const VideoSelection &video)
{
    auto *card = new QWidget(this);
    card->setObjectName(QStringLiteral("videoCard"));
    auto *layout = new QGridLayout(card);
    layout->setContentsMargins(2, 2, 2, 2);
    layout->setRowStretch(1, 1);
    auto *header = new QWidget(card);
    header->setObjectName(QStringLiteral("videoCellHeader"));
    header->setStyleSheet(QStringLiteral("QWidget#videoCellHeader { background-color: palette(base); }"));
    auto *headerLayout = new QHBoxLayout(header);
    headerLayout->setContentsMargins(4, 0, 4, 0);
    auto *headerLabel = new QLabel(header);
    headerLabel->setTextFormat(Qt::PlainText);
    headerLabel->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    auto *rename = new QPushButton(header);
    rename->setObjectName(QStringLiteral("videoCellRenameButton"));
    rename->setIcon(FluentStyle::icon(FluentStyle::Icon::Edit));
    rename->setIconSize(QSize(14, 14));
    rename->setFixedSize(24, 24);
    rename->setAccessibleName(tr("Rename Comparison Grid"));
    rename->setToolTip(tr("Rename this comparison grid"));
    rename->setCursor(Qt::PointingHandCursor);
    rename->setStyleSheet(FluentStyle::compareHeaderIconButtonStyle());
    connect(rename, &QPushButton::clicked, this, [this, id = video.columnId] { renameTrack(id); });
    headerLayout->addWidget(headerLabel, 1);
    headerLayout->addWidget(rename);
    layout->addWidget(header, 0, 0);
    header->setVisible(!m_fullScreen);

    auto *player = new QMediaPlayer(card);
    auto *audio = new QAudioOutput(card);
    audio->setMuted(true);
    player->setAudioOutput(audio);
    player->setPlaybackRate(m_rate);
    auto *viewport = new VideoViewport(card, player, this);
    layout->addWidget(viewport, 1, 0);
    auto *overlay = new QWidget(card);
    overlay->setAttribute(Qt::WA_TransparentForMouseEvents);
    auto *annotationLayout = new QVBoxLayout(overlay);
    annotationLayout->setContentsMargins(12, 12, 12, 0);
    auto *title = new QLabel(overlay);
    title->setFixedHeight(52);
    title->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);
    title->setObjectName(QStringLiteral("compareImageNameOverlay"));
    FluentStyle::styleCompareNameLabel(title);
    annotationLayout->addWidget(title);
    annotationLayout->addStretch();
    layout->addWidget(overlay, 1, 0);
    title->setVisible(m_namesVisible);
    viewport->setInformationTopInset(m_namesVisible ? 64 : 0);
    viewport->setInformationVisible(m_informationVisible);
    viewport->setMagnifierEnabled(m_magnifierEnabled);
    viewport->setMagnifierParameters(m_magnification, m_magnifierSize);
    connect(viewport, &ZoomableImageWidget::magnifierAnchorChanged, this, [this, viewport](QPointF anchor, bool active) {
        if (active && m_magnifierEnabled) {
            m_magnifierSource = viewport;
            setMagnifierAnchor(anchor);
        } else if (!active && m_magnifierSource == viewport) {
            setMagnifierAnchor(std::nullopt);
        }
    });
    connect(viewport, &ZoomableImageWidget::magnifierParametersChanged, this, [this](double magnification, double size) {
        setMagnifierParameters(magnification, size);
        emit magnifierParametersChanged(magnification, size);
    });

    connect(viewport, &ZoomableImageWidget::zoomChanged, this, [this, viewport](double factor, QPointF anchor) {
        if (QApplication::keyboardModifiers().testFlag(Qt::ControlModifier)) {
            return;
        }
        for (const auto &track : std::as_const(m_tracks)) {
            if (track.viewport != viewport) {
                track.viewport->setZoomLevel(factor, anchor);
                track.viewport->setNormalizedPan(viewport->normalizedPan());
            }
        }
    });
    connect(viewport, &ZoomableImageWidget::panChanged, this, [this, viewport](QPointF offset) {
        if (QApplication::keyboardModifiers().testFlag(Qt::ControlModifier)) {
            return;
        }
        for (const auto &track : std::as_const(m_tracks)) {
            if (track.viewport != viewport) {
                track.viewport->setNormalizedPan(offset);
            }
        }
    });
    connect(viewport, &ZoomableImageWidget::viewReset, this, [this] {
        if (QApplication::keyboardModifiers().testFlag(Qt::ControlModifier)) {
            return;
        }
        for (const auto &track : std::as_const(m_tracks)) {
            track.viewport->resetView();
        }
    });
    connect(player, &QMediaPlayer::durationChanged, this, &VideoComparePanel::updateControls);
    connect(player, &QMediaPlayer::seekableChanged, this, &VideoComparePanel::updateControls);
    connect(player, &QMediaPlayer::mediaStatusChanged, this, [this, player](QMediaPlayer::MediaStatus state) {
        if (state == QMediaPlayer::LoadedMedia) {
            player->setPosition(qMin(groupPosition(), player->duration()));
            if (m_playOnLoad && duration() > 0) {
                startPlayback();
            } else if ((!m_solo || player == m_solo) && m_clock.isValid()) {
                tick();
            } else {
                player->pause();
            }
        }
        updateControls();
    });
    const QString folderName = QDir(video.folder).dirName();
    return {video.columnId, {}, folderName.isEmpty() ? video.folder : folderName, card, title,
            header, headerLabel, viewport, player, audio};
}

void VideoComparePanel::setVideos(const QList<VideoSelection> &videos)
{
    const bool same = videos.size() == m_tracks.size() &&
        std::equal(videos.cbegin(), videos.cend(), m_tracks.cbegin(),
                   [](const VideoSelection &video, const Track &track) {
        return video.columnId == track.columnId && video.path == track.path &&
               track.player->error() == QMediaPlayer::NoError;
    });
    if (same) {
        return;
    }

    setMagnifierAnchor(std::nullopt);
    const bool resume = m_clock.isValid() || m_playOnLoad;
    const int audioIndex = m_audioTrack->currentIndex() - 1;
    auto *audioPlayer = audioIndex >= 0 ? m_tracks.at(audioIndex).player : nullptr;
    const bool wasEmpty = m_tracks.isEmpty();
    pause();

    QList<Track> previous;
    previous.swap(m_tracks);
    for (const auto &video : videos) {
        const auto it = std::find_if(previous.begin(), previous.end(), [&video](const Track &track) {
            return track.columnId == video.columnId;
        });
        if (it == previous.end()) {
            m_tracks.append(createTrack(video));
        } else {
            m_tracks.append(*it);
            previous.erase(it);
        }
    }
    const bool leaveSolo = m_solo && std::any_of(previous.cbegin(), previous.cend(), [this](const Track &track) {
        return track.player == m_solo;
    });
    if (leaveSolo) {
        m_solo = nullptr;
    }
    for (const auto &track : std::as_const(previous)) {
        track.player->stop();
        track.card->hide();
        track.card->deleteLater();
    }

    const QSignalBlocker block(m_audioTrack);
    m_audioTrack->clear();
    m_audioTrack->addItem(tr("静音"));
    int newAudioIndex = wasEmpty && !m_tracks.isEmpty() ? 1 : 0;
    m_position = 0;
    for (int i = 0; i < m_tracks.size(); ++i) {
        auto &track = m_tracks[i];
        const auto &video = videos.at(i);
        m_audioTrack->addItem(QString());
        if (track.player == audioPlayer) {
            newAudioIndex = i + 1;
        }
        if (track.path != video.path || track.player->error() != QMediaPlayer::NoError) {
            track.path = video.path;
            track.viewport->setToolTip(video.path);
            if (track.player->source() == QUrl::fromLocalFile(video.path)) {
                track.player->setSource({});
            }
            track.player->setSource(QUrl::fromLocalFile(video.path));
        }
        updateTrackLabels(i);
    }
    m_audioTrack->setCurrentIndex(newAudioIndex);

    if (std::none_of(m_tracks.cbegin(), m_tracks.cend(), [this](const Track &track) {
            return track.player == m_selected;
        })) {
        m_selected = m_tracks.isEmpty() ? nullptr : m_tracks.first().player;
    }
    selectTrack(m_selected);
    rebuildGrid();
    updateAudio();
    seek(0);
    if (leaveSolo) {
        emit fullScreenRequested();
    }
    if (resume && !m_tracks.isEmpty()) {
        if (duration() > 0) {
            startPlayback();
        } else {
            m_playOnLoad = true;
        }
    }
}

QString VideoComparePanel::displayName(const Track &track) const
{
    return m_customNames.value(track.columnId, track.folderName);
}

void VideoComparePanel::updateTrackLabels(int index)
{
    const auto &track = m_tracks.at(index);
    const QString name = displayName(track);
    const auto fileName = QFileInfo(track.path).fileName();
    track.title->setText(name);
    track.headerLabel->setText(QStringLiteral("%1\n%2").arg(fileName, name));
    track.headerLabel->setToolTip(QStringLiteral("%1\n%2").arg(name, track.path));
    m_audioTrack->setItemText(index + 1, QStringLiteral("%1 · %2").arg(name, fileName));
}

void VideoComparePanel::renameTrack(quint64 columnId)
{
    QString currentName;
    for (const auto &track : std::as_const(m_tracks)) {
        if (track.columnId == columnId) {
            currentName = displayName(track);
            break;
        }
    }
    if (currentName.isEmpty()) {
        return;
    }

    bool accepted = false;
    const QString name = QInputDialog::getText(
        this, tr("Rename Comparison Grid"), tr("Grid name:"),
        QLineEdit::Normal, currentName, &accepted).trimmed();
    if (!accepted) {
        return;
    }

    for (int index = 0; index < m_tracks.size(); ++index) {
        if (m_tracks.at(index).columnId == columnId) {
            if (name.isEmpty()) {
                m_customNames.remove(columnId);
            } else {
                m_customNames.insert(columnId, name);
            }
            updateTrackLabels(index);
            return;
        }
    }
}

void VideoComparePanel::removeColumnName(quint64 columnId)
{
    m_customNames.remove(columnId);
}

void VideoComparePanel::setNamesVisible(bool visible)
{
    m_namesVisible = visible;
    for (const auto &track : std::as_const(m_tracks)) {
        track.title->setVisible(visible);
        track.viewport->setInformationTopInset(visible ? 64 : 0);
    }
}

void VideoComparePanel::setVideoInformationVisible(bool visible)
{
    m_informationVisible = visible;
    for (const auto &track : std::as_const(m_tracks)) {
        track.viewport->setInformationVisible(visible);
    }
}

void VideoComparePanel::setMagnifierEnabled(bool enabled)
{
    m_magnifierEnabled = enabled;
    if (!enabled) {
        setMagnifierAnchor(std::nullopt);
    }
    for (const auto &track : std::as_const(m_tracks)) {
        track.viewport->setMagnifierEnabled(enabled);
    }
}

void VideoComparePanel::setMagnifierParameters(double magnification, double size)
{
    m_magnification = magnification;
    m_magnifierSize = size;
    for (const auto &track : std::as_const(m_tracks)) {
        track.viewport->setMagnifierParameters(magnification, size);
    }
}

void VideoComparePanel::setMagnifierAnchor(std::optional<QPointF> anchor)
{
    if (!anchor) {
        m_magnifierSource = nullptr;
    }
    for (const auto &track : std::as_const(m_tracks)) {
        track.viewport->setMagnifierAnchor(anchor);
    }
}

void VideoComparePanel::selectTrack(QMediaPlayer *player)
{
    m_selected = player;
    for (const auto &track : std::as_const(m_tracks)) {
        track.card->setStyleSheet(track.player == player && m_tracks.size() > 1
            ? QStringLiteral("QWidget#videoCard { background-color: palette(link); }")
            : QString{});
    }
    updateControls();
}

quint64 VideoComparePanel::soloColumn() const
{
    for (const auto &track : std::as_const(m_tracks)) {
        if (track.player == m_solo) {
            return track.columnId;
        }
    }
    return 0;
}

void VideoComparePanel::setSoloTrack(QMediaPlayer *player)
{
    const qint64 position = groupPosition();
    setMagnifierAnchor(std::nullopt);
    m_solo = player;
    for (const auto &track : std::as_const(m_tracks)) {
        if (!isActive(track)) {
            track.player->pause();
        }
    }
    rebuildGrid();
    updateAudio();
    seek(position);
    if (m_clock.isValid()) {
        tick();
    }
}

bool VideoComparePanel::isActive(const Track &track) const
{
    return !m_solo || m_solo == track.player;
}

void VideoComparePanel::rebuildGrid()
{
    while (auto *item = m_grid->takeAt(0)) {
        delete item;
    }
    m_empty->setVisible(m_tracks.isEmpty());
    if (m_tracks.isEmpty()) {
        m_grid->addWidget(m_empty, 0, 0);
    }
    const int columns = m_solo ? 1 : qMax(1, int(std::ceil(std::sqrt(m_tracks.size()))));
    int cell = 0;
    for (const auto &track : std::as_const(m_tracks)) {
        const bool active = isActive(track);
        track.card->setVisible(active);
        if (active) {
            m_grid->addWidget(track.card, cell / columns, cell % columns);
            ++cell;
        }
    }
}

qint64 VideoComparePanel::duration() const
{
    qint64 end = 0;
    for (const auto &track : m_tracks) {
        if (isActive(track) && track.player->error() == QMediaPlayer::NoError) {
            end = qMax(end, track.player->duration());
        }
    }
    return end;
}

qint64 VideoComparePanel::groupPosition() const
{
    return qMin(duration(), m_position + (m_clock.isValid() ? qRound64(m_clock.elapsed() * m_rate) : 0));
}

void VideoComparePanel::pause()
{
    m_position = groupPosition();
    m_clock.invalidate();
    m_timer->stop();
    m_scrubTimer->stop();
    m_resumeAfterScrub = false;
    m_playOnLoad = false;
    for (const auto &track : m_tracks) {
        track.player->pause();
    }
    updateControls();
}

void VideoComparePanel::togglePlayback()
{
    if (m_clock.isValid()) {
        pause();
        return;
    }
    if (duration() <= 0) {
        return;
    }
    if (m_position >= duration()) {
        m_position = 0;
    }
    startPlayback();
}

void VideoComparePanel::startPlayback()
{
    m_playOnLoad = false;
    m_clock.start();
    seek(m_position);
    m_timer->start();
    tick();
}

void VideoComparePanel::seek(qint64 position)
{
    m_position = qBound(qint64(0), position, duration());
    if (m_clock.isValid()) {
        m_clock.restart();
        m_lastSync.start();
    }
    for (const auto &track : m_tracks) {
        if (isActive(track) && track.player->isSeekable()) {
            track.player->setPosition(qMin(m_position, track.player->duration()));
        }
    }
    updateControls();
}

void VideoComparePanel::tick()
{
    const qint64 position = groupPosition();
    if (position >= duration()) {
        pause();
        return;
    }
    // Seeking on every tick can starve a slow decoder. Only correct significant drift periodically.
    const bool checkDrift = m_lastSync.hasExpired(1000);
    if (checkDrift) {
        m_lastSync.restart();
    }
    for (const auto &track : m_tracks) {
        auto *player = track.player;
        if (!isActive(track) || player->error() != QMediaPlayer::NoError || player->duration() <= 0) {
            continue;
        }
        if (position >= player->duration() || player->mediaStatus() == QMediaPlayer::EndOfMedia) {
            player->pause();
        } else {
            if (checkDrift && player->mediaStatus() == QMediaPlayer::BufferedMedia &&
                player->isSeekable() && qAbs(player->position() - position) > 250) {
                player->setPosition(position);
            }
            if (player->playbackState() != QMediaPlayer::PlayingState) {
                player->play();
            }
        }
    }
    updateControls();
}

void VideoComparePanel::updateControls()
{
    const qint64 end = duration();
    const QSignalBlocker block(m_timeline);
    m_timeline->setRange(0, int(qMin(end, qint64(std::numeric_limits<int>::max()))));
    if (!m_timeline->isSliderDown()) {
        m_timeline->setValue(int(qMin(groupPosition(), qint64(m_timeline->maximum()))));
        m_time->setText(playbackTime(groupPosition()) + QStringLiteral(" / ") + playbackTime(end));
    }
    m_timeline->setEnabled(end > 0);
    m_play->setEnabled(end > 0);
    m_soloAction->setEnabled(m_selected != nullptr);
    m_soloAction->setText(m_solo ? tr("返回对比") : tr("单路全屏"));
    m_play->setText(m_clock.isValid() ? tr("暂停") : tr("播放"));
}

void VideoComparePanel::updateAudio()
{
    m_audioTrack->setEnabled(!m_solo);
    for (int i = 0; i < m_tracks.size(); ++i) {
        const auto &track = m_tracks[i];
        const bool audible = m_solo ? track.player == m_solo && m_audioTrack->currentIndex() != 0
                                    : m_audioTrack->currentIndex() == i + 1;
        track.audio->setMuted(!audible);
        track.audio->setVolume(m_volume->value() / 100.0f);
    }
}

void VideoComparePanel::setFullScreenControls(bool fullScreen)
{
    m_fullScreen = fullScreen;
    for (const auto &track : std::as_const(m_tracks)) {
        track.header->setVisible(!fullScreen);
    }
    const int margin = fullScreen ? 0 : 16;
    layout()->setContentsMargins(margin, margin, margin, margin);
    if (!fullScreen && m_solo) {
        setSoloTrack(nullptr);
    }
}
