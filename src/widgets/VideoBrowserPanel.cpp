#include "VideoBrowserPanel.h"
#include "BrowsePanel.h"
#include "models/ImageListModel.h"
#include "utils/FileUtils.h"

#include <QDir>
#include <QFileInfo>
#include <QFutureWatcher>
#include <QLabel>
#include <QListWidget>
#include <QMediaPlayer>
#include <QMouseEvent>
#include <QScrollArea>
#include <QScrollBar>
#include <QStyle>
#include <QTimer>
#include <QPushButton>
#include <QVBoxLayout>
#include <QVideoFrame>
#include <QVideoSink>
#include <QtConcurrentRun>

#include <algorithm>
#include <limits>
#include <utility>

namespace
{
constexpr int pathRole = ImageListModel::FilePathRole;
constexpr int posterDoneRole = ImageListModel::MarkReasonRole + 1;

class VideoThumbnailList : public QListWidget
{
public:
    using QListWidget::QListWidget;
    Qt::KeyboardModifiers clickModifiers() const { return m_modifiers; }

protected:
    void mouseReleaseEvent(QMouseEvent *event) override
    {
        m_modifiers = event->modifiers();
        QListWidget::mouseReleaseEvent(event);
    }

private:
    Qt::KeyboardModifiers m_modifiers = Qt::NoModifier;
};
}

VideoBrowserPanel::VideoBrowserPanel(QWidget *parent)
    : QWidget(parent)
{
    setObjectName(QStringLiteral("videoBrowserPanel"));
    setStyleSheet(
        "QWidget#videoBrowserPanel { background-color: palette(base); border: 1px solid palette(mid); border-radius: 8px; }"
        "QScrollArea#videoFolderColumns, QWidget#compareColumnWidget { background-color: palette(base); border: none; }"
        "QWidget#compareColumnHeader { background-color: palette(base); border-bottom: 1px solid palette(mid); }"
        "QLabel#compareColumnHeaderLabel { color: palette(window-text); background: transparent; border: none; }"
        "QListView#videoFolderList { background-color: palette(base); border: none; outline: none; }");
    auto *layout = new QVBoxLayout(this);
    m_scroll = new QScrollArea(this);
    m_scroll->setObjectName(QStringLiteral("videoFolderColumns"));
    m_scroll->setFrameShape(QFrame::NoFrame);
    m_scroll->setWidgetResizable(true);
    m_scroll->setVerticalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    auto *container = new QWidget(m_scroll);
    m_layout = new QHBoxLayout(container);
    m_layout->setContentsMargins(0, 0, 0, 0);
    m_layout->setSpacing(8);
    m_scroll->setWidget(container);
    layout->addWidget(m_scroll, 1);
    m_status = new QLabel(tr("在左侧添加本地文件夹，再单击视频"), this);
    m_status->setWordWrap(true);
    layout->addWidget(m_status);

    m_sampler = new QMediaPlayer(this);
    auto *sink = new QVideoSink(this);
    m_sampler->setVideoSink(sink);
    connect(sink, &QVideoSink::videoFrameChanged, this, [this](const QVideoFrame &frame) {
        if (frame.isValid()) {
            finishPoster(frame);
        }
    });
    m_timeout = new QTimer(this);
    m_timeout->setSingleShot(true);
    m_timeout->setInterval(3000);
    connect(m_timeout, &QTimer::timeout, this, [this] { finishPoster({}); });
    connect(m_sampler, &QMediaPlayer::errorOccurred, this, [this] {
        if (m_poster) {
            m_timeout->start(0);
        }
    });
    m_posterTimer = new QTimer(this);
    m_posterTimer->setInterval(200);
    connect(m_posterTimer, &QTimer::timeout, this, &VideoBrowserPanel::loadNextPoster);
}

void VideoBrowserPanel::addFolder(const QString &path)
{
    const QFileInfo directory(path);
    if (!directory.isDir()) {
        m_status->setText(tr("视频对比目前支持本地文件夹"));
        return;
    }
    const QString folder = QDir::cleanPath(directory.absoluteFilePath());
    auto *widget = new QWidget(m_scroll->widget());
    widget->setObjectName(QStringLiteral("compareColumnWidget"));
    widget->setMinimumWidth(150);
    auto *columnLayout = new QVBoxLayout(widget);
    columnLayout->setContentsMargins(0, 0, 0, 0);
    columnLayout->setSpacing(8);
    auto *headerWidget = new QWidget(widget);
    headerWidget->setObjectName(QStringLiteral("compareColumnHeader"));
    auto *header = new QHBoxLayout(headerWidget);
    header->setContentsMargins(2, 0, 0, 10);
    auto *color = new QLabel(headerWidget);
    color->setFixedSize(12, 12);
    color->setStyleSheet(QStringLiteral("background: %1; border-radius: 3px; border: none;")
                            .arg(BrowsePanel::columnAccent(m_columns.size()).name()));
    header->addWidget(color);
    auto *title = new QLabel(directory.fileName().isEmpty() ? folder : directory.fileName(), headerWidget);
    title->setObjectName(QStringLiteral("compareColumnHeaderLabel"));
    title->setTextFormat(Qt::PlainText);
    auto font = title->font();
    font.setPointSize(12);
    font.setWeight(QFont::DemiBold);
    title->setFont(font);
    title->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    title->setToolTip(folder);
    header->addWidget(title, 1);
    auto *remove = new QPushButton(QStringLiteral("×"), headerWidget);
    remove->setObjectName(QStringLiteral("compareColumnCloseButton"));
    remove->setFixedSize(28, 28);
    remove->setCursor(Qt::PointingHandCursor);
    remove->setToolTip(tr("Remove from comparison"));
    remove->setStyleSheet(
        "QPushButton { background: transparent; border: none; padding: 0; "
        "min-height: 0; font-size: 16px; font-weight: bold; color: palette(button-text); border-radius: 14px; }"
        "QPushButton:hover { background: palette(mid); color: palette(window-text); }"
        "QPushButton:pressed { background: palette(dark); color: palette(window-text); }");
    header->addWidget(remove);
    columnLayout->addWidget(headerWidget);

    auto *list = new VideoThumbnailList(widget);
    list->setObjectName(QStringLiteral("videoFolderList"));
    list->setItemDelegate(BrowsePanel::createVideoThumbnailDelegate(m_columns.size(), list));
    list->setSelectionMode(QAbstractItemView::NoSelection);
    list->setMouseTracking(true);
    list->setResizeMode(QListView::Adjust);
    list->setSpacing(4);
    list->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    list->setVerticalScrollMode(QAbstractItemView::ScrollPerPixel);
    columnLayout->addWidget(list, 1);
    m_layout->addWidget(widget, 1);
    m_columns.append({++m_nextColumn, folder, widget, list, {}});
    m_status->setText(tr("正在扫描视频…"));

    connect(remove, &QPushButton::clicked, this, [this, widget] { removeFolder(widget); });
    connect(list, &QListWidget::itemClicked, this, [this, list](QListWidgetItem *item) {
        select(list, list->row(item), list->clickModifiers());
    });

    auto *watcher = new QFutureWatcher<QStringList>(list);
    connect(watcher, &QFutureWatcher<QStringList>::finished, list, [this, watcher, list] {
        const QStringList paths = watcher->result();
        watcher->deleteLater();
        auto column = std::find_if(m_columns.begin(), m_columns.end(), [list](const Column &entry) {
            return entry.list == list;
        });
        if (column == m_columns.end()) {
            return;
        }
        column->paths = paths;
        list->clear();
        for (const auto &video : paths) {
            const QString name = QFileInfo(video).fileName();
            auto *item = new QListWidgetItem(name, list);
            item->setData(pathRole, video);
            item->setData(ImageListModel::FileNameRole, name);
            item->setToolTip(video);
        }
        m_status->setText(paths.isEmpty() ? tr("文件夹中没有 MP4 或 M4V 视频") : tr("单击缩略图开始对比"));
    });
    watcher->setFuture(QtConcurrent::run([folder] {
        return FileUtils::scanForImages(folder, true, {QStringLiteral("mp4"), QStringLiteral("m4v")});
    }));
}

void VideoBrowserPanel::select(QListWidget *list, int row, Qt::KeyboardModifiers modifiers)
{
    for (auto &column : m_columns) {
        if (column.list != list || row < 0 || row >= column.paths.size()) {
            continue;
        }
        if (modifiers.testFlag(Qt::ControlModifier)) {
            applyMatch(column.id, row, false);
        } else if (modifiers.testFlag(Qt::AltModifier)) {
            applyMatch(column.id, row, true);
        } else {
            m_nameAnchor = 0;
            selectRow(column, row, false);
        }
        emitSelection();
        return;
    }
}

void VideoBrowserPanel::applyMatch(quint64 anchor, int row, bool byName)
{
    const auto source = std::find_if(m_columns.cbegin(), m_columns.cend(), [anchor](const Column &column) {
        return column.id == anchor;
    });
    const QString name = QFileInfo(source->paths.at(row)).fileName();
    const int anchorY = source->list->visualItemRect(source->list->item(row)).top();
    m_nameAnchor = byName ? anchor : 0;
    for (auto &column : m_columns) {
        const int target = byName && column.id != anchor ? matchName(column, name) : row;
        selectRow(column, target < column.paths.size() ? target : -1, false);
        if (column.id != anchor && column.selected >= 0) {
            auto *item = column.list->item(column.selected);
            if (!column.list->visualItemRect(item).isValid()) {
                column.list->scrollToItem(item, QAbstractItemView::PositionAtCenter);
            }
            auto *scroll = column.list->verticalScrollBar();
            scroll->setValue(scroll->value() + column.list->visualItemRect(item).top() - anchorY);
        }
    }
}

int VideoBrowserPanel::matchName(const Column &column, const QString &name) const
{
    int closest = -1;
    int bestDistance = std::numeric_limits<int>::max();
    for (int row = 0; row < column.paths.size(); ++row) {
        const QString candidate = QFileInfo(column.paths.at(row)).fileName();
        if (candidate == name) {
            return row;
        }
        if (m_fuzzyMatch) {
            const int distance = BrowsePanel::fileNameMatchDistance(name, candidate);
            if (distance < bestDistance) {
                closest = row;
                bestDistance = distance;
            }
        }
    }
    return closest;
}

void VideoBrowserPanel::selectRow(Column &column, int row, bool scroll)
{
    if (auto *old = column.list->item(column.selected)) {
        old->setData(ImageListModel::IsSelectedRole, false);
    }
    column.selected = row;
    if (auto *item = column.list->item(row)) {
        item->setData(ImageListModel::IsSelectedRole, true);
        column.list->setCurrentItem(item);
        if (scroll) {
            column.list->scrollToItem(item, QAbstractItemView::PositionAtCenter);
        }
    }
}

void VideoBrowserPanel::navigate(int step, quint64 onlyColumn)
{
    if (!onlyColumn && m_nameAnchor) {
        for (auto &column : m_columns) {
            if (column.id == m_nameAnchor) {
                const int row = column.selected + step;
                if (row >= 0 && row < column.paths.size()) {
                    column.list->scrollToItem(column.list->item(row), QAbstractItemView::PositionAtCenter);
                    applyMatch(column.id, row, true);
                    emitSelection();
                }
                return;
            }
        }
    }
    bool changed = false;
    for (auto &column : m_columns) {
        if ((onlyColumn && column.id != onlyColumn) || column.selected < 0) {
            continue;
        }
        const int row = column.selected + step;
        if (row >= 0 && row < column.paths.size()) {
            selectRow(column, row, true);
            changed = true;
        }
    }
    if (changed) {
        if (onlyColumn) {
            m_nameAnchor = 0;
        }
        emitSelection();
    }
}

void VideoBrowserPanel::setFuzzyFileNameMatchEnabled(bool enabled)
{
    m_fuzzyMatch = enabled;
}

void VideoBrowserPanel::emitSelection()
{
    QList<VideoSelection> videos;
    for (const auto &column : std::as_const(m_columns)) {
        if (column.selected >= 0) {
            videos.append({column.id, column.folder, column.paths.at(column.selected)});
        }
    }
    emit selectionChanged(videos);
}

void VideoBrowserPanel::setActive(bool active)
{
    m_active = active;
    if (active) {
        m_posterTimer->start();
    } else {
        m_posterTimer->stop();
        resetSampler();
    }
}

void VideoBrowserPanel::loadNextPoster()
{
    if (!m_active || m_poster || !m_scroll->isVisible()) {
        return;
    }
    auto *viewport = m_scroll->viewport();
    for (const auto &column : m_columns) {
        const QRect rect(column.widget->mapTo(viewport, QPoint()), column.widget->size());
        if (!viewport->rect().intersects(rect)) {
            continue;
        }
        auto *list = column.list;
        auto *first = list->itemAt(1, 0);
        for (int row = first ? list->row(first) : 0; row < list->count(); ++row) {
            auto *item = list->item(row);
            const QRect itemRect = list->visualItemRect(item);
            if (itemRect.top() >= list->viewport()->height()) {
                break;
            }
            const QString path = item->data(pathRole).toString();
            if (itemRect.bottom() >= 0 && !path.isEmpty() && !item->data(posterDoneRole).toBool()) {
                m_poster = item;
                m_timeout->start();
                m_sampler->setSource(QUrl::fromLocalFile(path));
                m_sampler->play();
                return;
            }
        }
    }
}

void VideoBrowserPanel::finishPoster(const QVideoFrame &frame)
{
    if (!m_poster) {
        return;
    }
    auto *item = m_poster;
    m_poster = nullptr;
    m_timeout->stop();
    item->setData(posterDoneRole, true);
    const QImage image = frame.toImage();
    if (!image.isNull()) {
        item->setData(ImageListModel::ThumbnailRole, image.scaled(QSize(320, 200), Qt::KeepAspectRatio, Qt::SmoothTransformation));
    }
    const qint64 duration = m_sampler->duration();
    if (duration > 0) {
        const qint64 seconds = duration / 1000;
        const QString text = QStringLiteral("%1   %2:%3")
            .arg(item->text()).arg(seconds / 60).arg(seconds % 60, 2, 10, QLatin1Char('0'));
        item->setData(ImageListModel::FileNameRole, text);
        item->setText(text);
    }
    QTimer::singleShot(0, this, [this] {
        if (!m_poster) {
            resetSampler();
        }
    });
}

void VideoBrowserPanel::resetSampler()
{
    m_poster = nullptr;
    m_timeout->stop();
    m_sampler->setSource({});
}

void VideoBrowserPanel::removeFolder(QWidget *widget)
{
    const auto column = std::find_if(m_columns.begin(), m_columns.end(), [widget](const Column &entry) {
        return entry.widget == widget;
    });
    if (column == m_columns.end()) {
        return;
    }
    if (m_poster && m_poster->listWidget() == column->list) {
        resetSampler();
    }
    if (m_nameAnchor == column->id) {
        m_nameAnchor = 0;
    }
    const auto id = column->id;
    m_columns.erase(column);
    m_layout->removeWidget(widget);
    widget->hide();
    widget->deleteLater();
    emit columnRemoved(id);
    emitSelection();
}
