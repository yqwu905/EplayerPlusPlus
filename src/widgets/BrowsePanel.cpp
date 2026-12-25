#include "BrowsePanel.h"
#include "FlowLayout.h"
#include "ImageContextMenu.h"
#include "models/CompareSession.h"
#include "models/ImageListModel.h"
#include "services/ImageContentMatcher.h"
#include "services/ImageLoader.h"
#include "services/ImageMarkManager.h"
#include "services/SshService.h"
#include "styles/FluentStyle.h"
#include "utils/SshTypes.h"

#include <QAbstractItemView>
#include <QApplication>
#include <QColorSpace>
#include <QComboBox>
#include <QContextMenuEvent>
#include <QDataStream>
#include <QDir>
#include <QDrag>
#include <QDragEnterEvent>
#include <QDragMoveEvent>
#include <QDropEvent>
#include <QFontMetrics>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QIODevice>
#include <QKeyEvent>
#include <QLabel>
#include <QLineEdit>
#include <QListView>
#include <QMargins>
#include <QMenu>
#include <QMimeData>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
#include <QPushButton>
#include <QScrollBar>
#include <QScrollArea>
#include <QSignalBlocker>
#include <QSizePolicy>
#include <QStyledItemDelegate>
#include <QStyle>
#include <QStyleOption>
#include <QTimer>
#include <QToolButton>
#include <QVBoxLayout>

#include <algorithm>
#include <functional>
#include <limits>
#include <memory>
#include <utility>
#include <vector>

namespace
{
// Baseline thumbnail geometry. These are now the *minimum* / aspect-ratio basis:
// the live size scales up from here as the browse column is widened.
constexpr int kThumbnailCardWidth = 166;
constexpr int kThumbnailImageWidth = 154;
constexpr int kThumbnailImageHeight = 96;
constexpr int kThumbnailItemHeight = 142;
// Fixed chrome around the scalable image area, derived from the baseline so the
// card padding and the (non-scaling) filename row keep their original sizes.
constexpr int kHorizontalChrome = kThumbnailCardWidth - kThumbnailImageWidth;   // 12
constexpr int kVerticalChrome = kThumbnailItemHeight - kThumbnailImageHeight;   // 46
// Keep thumbnails clearly readable in a narrow panel (and keep column headers
// and filenames legible); extra columns scroll horizontally once this floor is
// reached.
constexpr int kMinImageWidth = 80;
constexpr int kMaxImageWidth = 460;
// Decode "buckets": thumbnails are decoded at a quantized size and painted scaled
// to the exact rect. Quantizing keeps the number of distinct cached sizes (and the
// re-decode rate during a drag) small; the cap bounds per-image memory.
constexpr int kDecodeBucketStep = 64;
constexpr int kMinDecodeBucket = 128;
constexpr int kMaxDecodeBucket = 320;
constexpr int kFilterEditMinWidth = 140;
constexpr int kFilterTextPadding = 8;
constexpr int kFilterRowSpacing = 8;
constexpr int kPrefetchMinimumRows = 32;
constexpr int kThumbnailSpacing = 6;
constexpr int kThumbnailImageInset = 6;
constexpr int kThumbnailTextGap = 3;
constexpr int kThumbnailTextHeight = 26;
constexpr int kMarkButtonSize = 18;
constexpr int kMarkButtonGap = 2;
constexpr int kMarkButtonMargin = 3;
constexpr int kMaxAutoFitColumns = 6;
const char kFolderOrderMimeType[] = "application/x-eplayer-folder-index";
const QString kUnmarkedCategoryFilter = QStringLiteral("__unmarked__");

// Defined on BrowsePanel so it can be a member; the delegate, the list view and
// the free helpers below all share it (by pointer) so paint and hit-testing can
// never disagree about where the card, image and mark buttons are.
using ThumbMetrics = BrowsePanel::ThumbMetrics;

int markButtonSize(int cardWidth)
{
    // Leave room for at least three buttons, even on the smallest card.
    return qMin(kMarkButtonSize, (cardWidth - 2 * kMarkButtonMargin - 2 * kMarkButtonGap) / 3);
}

int markButtonsPerRow(int cardWidth, int buttonSize)
{
    static const int categoryCount = ImageMarkManager::categories().size();
    const int availableWidth = cardWidth - 2 * kMarkButtonMargin;
    return qMin(categoryCount, (availableWidth + kMarkButtonGap) / (buttonSize + kMarkButtonGap));
}

// Build metrics for a target on-screen image width, preserving the image aspect
// ratio and snapping the decode size to a bucket.
ThumbMetrics metricsForImageWidth(int targetImageWidth, bool showMarks = true)
{
    ThumbMetrics m;
    m.imageWidth = qBound(kMinImageWidth, targetImageWidth, kMaxImageWidth);
    m.imageHeight = qRound(double(m.imageWidth) * kThumbnailImageHeight / kThumbnailImageWidth);
    m.cardWidth = m.imageWidth + kHorizontalChrome;
    const int buttonSize = markButtonSize(m.cardWidth);
    const int buttonsPerRow = markButtonsPerRow(m.cardWidth, buttonSize);
    const int markRows = (ImageMarkManager::categories().size() + buttonsPerRow - 1)
                         / buttonsPerRow;
    m.itemHeight = m.imageHeight + kVerticalChrome
                   + (showMarks ? markRows * (buttonSize + kMarkButtonGap) : 0);
    const int longSide = qMax(m.imageWidth, m.imageHeight);
    const int bucket = ((longSide + kDecodeBucketStep - 1) / kDecodeBucketStep) * kDecodeBucketStep;
    m.decodeExtent = qBound(kMinDecodeBucket, bucket, kMaxDecodeBucket);
    return m;
}

const QColor kBrowseColors[] = {
    QColor(0x18, 0x6F, 0xD7),
    QColor(0x22, 0x8A, 0x46),
    QColor(0xF7, 0x73, 0x13),
    QColor(0x74, 0x55, 0xC8),
    QColor(0x0F, 0x7B, 0x93),
    QColor(0xC5, 0x0F, 0x1F)
};
const int kBrowseColorCount = sizeof(kBrowseColors) / sizeof(kBrowseColors[0]);

QColor browseColor(int index)
{
    return kBrowseColors[qMax(0, index) % kBrowseColorCount];
}

int primarySelectedIndex(const ImageListModel *model)
{
    if (!model) {
        return -1;
    }

    QList<int> selected = model->selectedIndices();
    if (selected.isEmpty()) {
        return -1;
    }

    std::sort(selected.begin(), selected.end());
    return selected.first();
}

QByteArray encodeFolderOrderDragIndex(int index)
{
    QByteArray payload;
    QDataStream stream(&payload, QIODevice::WriteOnly);
    stream << index;
    return payload;
}

bool decodeFolderOrderDragIndex(const QMimeData *mimeData, int *index)
{
    if (!mimeData || !index ||
        !mimeData->hasFormat(QString::fromLatin1(kFolderOrderMimeType))) {
        return false;
    }

    QByteArray payload = mimeData->data(QString::fromLatin1(kFolderOrderMimeType));
    QDataStream stream(&payload, QIODevice::ReadOnly);
    stream >> *index;
    return stream.status() == QDataStream::Ok;
}

} // namespace

QRect BrowsePanel::ThumbMetrics::thumbnailCardRect(const QRect &itemRect) const
{
    const int cardX = itemRect.x() + qMax(0, (itemRect.width() - cardWidth) / 2);
    return QRect(cardX, itemRect.y() + 2, cardWidth, itemHeight - 4);
}

QRect BrowsePanel::ThumbMetrics::thumbnailImageRect(const QRect &itemRect) const
{
    const QRect cardRect = thumbnailCardRect(itemRect);
    return QRect(cardRect.x() + kThumbnailImageInset, cardRect.y() + kThumbnailImageInset,
                 imageWidth, imageHeight);
}

QRect BrowsePanel::ThumbMetrics::markButtonRect(const QRect &itemRect, int categoryIndex) const
{
    const QRect cardRect = thumbnailCardRect(itemRect);
    const QRect imageRect = thumbnailImageRect(itemRect);
    const int buttonSize = markButtonSize(cardWidth);
    const int buttonsPerRow = markButtonsPerRow(cardWidth, buttonSize);
    const int step = buttonSize + kMarkButtonGap;
    const int rowWidth = buttonsPerRow * step - kMarkButtonGap;
    const int x = cardRect.x() + (cardWidth - rowWidth) / 2
                  + (categoryIndex % buttonsPerRow) * step;
    const int y = imageRect.bottom() + 1 + kThumbnailTextGap + kThumbnailTextHeight
                  + (categoryIndex / buttonsPerRow) * step;
    return QRect(x, y, buttonSize, buttonSize);
}

namespace
{
QString markCategoryAtPosition(const QRect &itemRect, const QPoint &pos, const ThumbMetrics &m)
{
    const QStringList categories = ImageMarkManager::categories();
    for (int i = 0; i < categories.size(); ++i) {
        if (m.markButtonRect(itemRect, i).contains(pos)) {
            return categories.at(i);
        }
    }
    return QString();
}

void paintMarkButtons(QPainter *painter,
                      const QPalette &palette,
                      const QRect &itemRect,
                      const QString &currentMark,
                      bool currentMarkByVlm,
                      bool hovered,
                      const ThumbMetrics &m)
{
    const bool subtleResting = currentMark.isEmpty() && !hovered;

    const QStringList categories = ImageMarkManager::categories();
    QFont buttonFont = painter->font();
    buttonFont.setPointSize(8);
    if (markButtonSize(m.cardWidth) < kMarkButtonSize) {
        buttonFont.setPixelSize(9);
    }
    buttonFont.setWeight(subtleResting ? QFont::Medium : QFont::DemiBold);
    painter->setFont(buttonFont);

    for (int i = 0; i < categories.size(); ++i) {
        const QString category = categories.at(i);
        const QRect rect = m.markButtonRect(itemRect, i);
        const bool active = (category == currentMark);
        const bool aiActive = active && currentMarkByVlm;

        if (subtleResting) {
            painter->setPen(QPen(palette.mid().color(), 1));
            painter->setBrush(palette.alternateBase().color());
            painter->drawRoundedRect(rect, 4, 4);
            painter->setPen(palette.buttonText().color());
            painter->drawText(rect, Qt::AlignCenter, category);
            continue;
        }

        painter->setPen(QPen(aiActive ? QColor(0x0F, 0x7B, 0x93)
                                      : (active ? QColor(0x00, 0x78, 0xD4)
                                                : palette.dark().color()),
                             aiActive ? 2 : 1));
        painter->setBrush(aiActive ? QColor(0xE6, 0xF6, 0xFA)
                                   : (active ? QColor(0x00, 0x78, 0xD4)
                                             : palette.base().color()));
        painter->drawRoundedRect(rect, 4, 4);
        painter->setPen(aiActive ? QColor(0x0B, 0x5E, 0x70)
                                 : (active ? Qt::white : palette.windowText().color()));
        painter->drawText(rect, Qt::AlignCenter, aiActive ? category + QStringLiteral("*")
                                                          : category);
    }
}

// Allow several columns to be toggled in one visit to the menu. Enter and
// Escape retain their usual QMenu behaviour.
class SearchColumnMenu final : public QMenu
{
public:
    using QMenu::QMenu;

protected:
    void mousePressEvent(QMouseEvent *event) override
    {
        QAction *action = actionAt(event->pos());
        if (event->button() == Qt::LeftButton && isColumn(action)) {
            setActiveAction(action);
            return;
        }
        QMenu::mousePressEvent(event);
    }

    void mouseReleaseEvent(QMouseEvent *event) override
    {
        QAction *action = actionAt(event->pos());
        if (event->button() == Qt::LeftButton && isColumn(action)) {
            action->toggle();
            return;
        }
        QMenu::mouseReleaseEvent(event);
    }

    void keyPressEvent(QKeyEvent *event) override
    {
        if (event->key() == Qt::Key_Space && isColumn(activeAction())) {
            activeAction()->toggle();
            return;
        }
        QMenu::keyPressEvent(event);
    }

private:
    bool isColumn(QAction *action) const
    {
        return action && action->isCheckable() && action != actions().first();
    }
};

int filterHeight(const QWidget *widget)
{
    return qMax(32, widget->fontMetrics().height() + 12);
}

void setFilterActive(QWidget *widget, bool active)
{
    if (widget->property("filterActive").toBool() == active)
        return;
    widget->setProperty("filterActive", active);
    widget->style()->unpolish(widget);
    widget->style()->polish(widget);
    widget->update();
}

// Use the current palette on both dropdowns, even on builds without Qt SVG.
void paintFilterChevron(QWidget *widget)
{
    QPainter painter(widget);
    painter.setRenderHint(QPainter::Antialiasing);
    painter.setPen(QPen(widget->palette().buttonText(), 1.5, Qt::SolidLine,
                        Qt::RoundCap, Qt::RoundJoin));
    painter.translate(widget->width() - 15, widget->height() / 2.0);
    painter.drawPolyline(QPolygonF{{-4, -2}, {0, 2}, {4, -2}});
}

class SearchScopeButton final : public QToolButton
{
public:
    using QToolButton::QToolButton;

    QSize sizeHint() const override
    {
        const QFontMetrics fm = fontMetrics();
        const int width = qMax(fm.horizontalAdvance(text()), fm.horizontalAdvance(tr("已选 9 列")));
        return QSize(width + 38, filterHeight(this));
    }

protected:
    void paintEvent(QPaintEvent *event) override
    {
        QToolButton::paintEvent(event);
        paintFilterChevron(this);
    }
};

class CategoryFilterComboBox final : public QComboBox
{
public:
    using QComboBox::QComboBox;

    QSize sizeHint() const override
    {
        QSize hint = QComboBox::sizeHint();
        QStyleOptionComboBox option;
        initStyleOption(&option);
        option.rect.setSize(hint);
        const QRect editField = style()->subControlRect(QStyle::CC_ComboBox, &option,
                                                        QStyle::SC_ComboBoxEditField, this);
        const QFontMetrics fm = fontMetrics();
        int textWidth = 0;
        for (int i = 0; i < count(); ++i) {
            textWidth = qMax(textWidth, fm.horizontalAdvance(itemText(i)));
        }
        hint.rwidth() += qMax(0, textWidth + kFilterTextPadding - editField.width());
        hint.setHeight(filterHeight(this));
        return hint;
    }

    QSize minimumSizeHint() const override { return sizeHint(); }

protected:
    void paintEvent(QPaintEvent *event) override
    {
        QComboBox::paintEvent(event);
        paintFilterChevron(this);
    }
};

class FileNameFilterEdit final : public QLineEdit
{
public:
    using QLineEdit::QLineEdit;

    QSize sizeHint() const override
    {
        QSize hint = QLineEdit::sizeHint();
        QStyleOptionFrame option;
        initStyleOption(&option);
        option.rect.setSize(hint);
        const QRect contents = style()->subElementRect(QStyle::SE_LineEditContents, &option, this);
        const int chromeWidth = hint.width() - contents.width();
        const int placeholderWidth = fontMetrics().horizontalAdvance(placeholderText());
        const int iconWidth = style()->pixelMetric(QStyle::PM_SmallIconSize, nullptr, this);
        hint.setWidth(qMax(kFilterEditMinWidth, placeholderWidth + chromeWidth
                           + iconWidth + 2 * kFilterTextPadding));
        hint.setHeight(filterHeight(this));
        return hint;
    }

    QSize minimumSizeHint() const override { return sizeHint(); }
};

class ElidingLabel final : public QLabel
{
public:
    explicit ElidingLabel(QWidget *parent)
        : QLabel(parent)
    {
        setTextFormat(Qt::PlainText);
        setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    }

protected:
    void paintEvent(QPaintEvent *event) override
    {
        QFrame::paintEvent(event);
        QPainter painter(this);
        const QRect area = contentsRect();
        const QString elided = fontMetrics().elidedText(text(), Qt::ElideRight, area.width());
        style()->drawItemText(&painter, area, Qt::AlignLeading | Qt::AlignVCenter,
                              palette(), isEnabled(), elided, foregroundRole());
    }
};

class ThumbnailListView final : public QListView
{
public:
    using MarkCallback = std::function<void(const QModelIndex &,
                                            const QString &,
                                            Qt::KeyboardModifiers)>;
    using ContextMenuCallback = std::function<void(const QModelIndex &, const QPoint &)>;
    using BlankContextMenuCallback = std::function<void(const QPoint &)>;
    using ColumnIndexCallback = std::function<int()>;
    using SwapCallback = std::function<void(int, int)>;

    explicit ThumbnailListView(QWidget *parent = nullptr)
        : QListView(parent)
    {
        setAcceptDrops(true);
    }

    void setMarkCallback(MarkCallback callback)
    {
        m_markCallback = std::move(callback);
    }

    void setContextMenuCallback(ContextMenuCallback callback)
    {
        m_contextMenuCallback = std::move(callback);
    }

    void setBlankContextMenuCallback(BlankContextMenuCallback callback)
    {
        m_blankContextMenuCallback = std::move(callback);
    }

    void setColumnIndexCallback(ColumnIndexCallback callback)
    {
        m_columnIndexCallback = std::move(callback);
    }

    void setSwapCallback(SwapCallback callback)
    {
        m_swapCallback = std::move(callback);
    }

    // Live thumbnail geometry, owned by BrowsePanel; used so hit-testing matches
    // exactly what the delegate paints.
    void setMetrics(const ThumbMetrics *metrics)
    {
        m_metrics = metrics;
    }

protected:
    void mousePressEvent(QMouseEvent *event) override
    {
        if (event->button() == Qt::LeftButton) {
            const QModelIndex modelIndex = indexAt(event->pos());
            if (modelIndex.isValid()) {
                const QString category = markCategoryAtPosition(visualRect(modelIndex),
                                                                event->pos(), metrics());
                if (!category.isEmpty()) {
                    m_dragCandidateIndex = QModelIndex();
                    if (m_markCallback) {
                        m_markCallback(modelIndex, category, event->modifiers());
                    }
                    event->accept();
                    return;
                }

                m_dragStartPos = event->pos();
                m_dragCandidateIndex = modelIndex;
            } else {
                m_dragCandidateIndex = QModelIndex();
            }
        }

        QListView::mousePressEvent(event);
    }

    void mouseMoveEvent(QMouseEvent *event) override
    {
        if ((event->buttons() & Qt::LeftButton) &&
            m_dragCandidateIndex.isValid() &&
            (event->pos() - m_dragStartPos).manhattanLength() >= QApplication::startDragDistance()) {
            startFolderDrag();
            event->accept();
            return;
        }

        QListView::mouseMoveEvent(event);
    }

    void mouseReleaseEvent(QMouseEvent *event) override
    {
        if (event->button() == Qt::LeftButton) {
            m_dragCandidateIndex = QModelIndex();
        }
        QListView::mouseReleaseEvent(event);
    }

    void dragEnterEvent(QDragEnterEvent *event) override
    {
        if (canAcceptFolderDrop(event->mimeData())) {
            event->acceptProposedAction();
            return;
        }
        QListView::dragEnterEvent(event);
    }

    void dragMoveEvent(QDragMoveEvent *event) override
    {
        if (canAcceptFolderDrop(event->mimeData())) {
            event->acceptProposedAction();
            return;
        }
        QListView::dragMoveEvent(event);
    }

    void dropEvent(QDropEvent *event) override
    {
        int sourceIndex = -1;
        if (!decodeFolderOrderDragIndex(event->mimeData(), &sourceIndex) ||
            !m_columnIndexCallback || !m_swapCallback) {
            QListView::dropEvent(event);
            return;
        }

        const int targetIndex = m_columnIndexCallback();
        if (sourceIndex >= 0 && targetIndex >= 0 && sourceIndex != targetIndex) {
            m_swapCallback(sourceIndex, targetIndex);
            event->acceptProposedAction();
            return;
        }

        QListView::dropEvent(event);
    }

    void contextMenuEvent(QContextMenuEvent *event) override
    {
        if (showContextMenu(event)) {
            return;
        }

        QListView::contextMenuEvent(event);
    }

    bool viewportEvent(QEvent *event) override
    {
        if (event->type() == QEvent::ContextMenu &&
            showContextMenu(static_cast<QContextMenuEvent *>(event))) {
            return true;
        }

        return QListView::viewportEvent(event);
    }

private:
    bool canAcceptFolderDrop(const QMimeData *mimeData) const
    {
        int sourceIndex = -1;
        if (!decodeFolderOrderDragIndex(mimeData, &sourceIndex) || !m_columnIndexCallback) {
            return false;
        }

        const int targetIndex = m_columnIndexCallback();
        return sourceIndex >= 0 && targetIndex >= 0 && sourceIndex != targetIndex;
    }

    void startFolderDrag()
    {
        if (!m_columnIndexCallback) {
            return;
        }

        const int sourceIndex = m_columnIndexCallback();
        if (sourceIndex < 0) {
            return;
        }

        auto *mimeData = new QMimeData();
        mimeData->setData(QString::fromLatin1(kFolderOrderMimeType),
                          encodeFolderOrderDragIndex(sourceIndex));

        auto *drag = new QDrag(this);
        drag->setMimeData(mimeData);

        const QRect rect = visualRect(m_dragCandidateIndex);
        if (rect.isValid()) {
            QPixmap pixmap = viewport()->grab(rect);
            if (!pixmap.isNull()) {
                drag->setPixmap(pixmap);
                drag->setHotSpot(QPoint(pixmap.width() / 2, pixmap.height() / 2));
            }
        }

        m_dragCandidateIndex = QModelIndex();
        drag->exec(Qt::MoveAction);
    }

    bool showContextMenu(QContextMenuEvent *event)
    {
        const QModelIndex modelIndex = indexAt(event->pos());
        // A right-click counts as "on the image" only when it lands on the
        // actual thumbnail picture; everywhere else in the column (card padding,
        // text, gaps, empty space) is treated as non-image → folder menu.
        const bool onImage = modelIndex.isValid()
            && metrics().thumbnailImageRect(visualRect(modelIndex)).contains(event->pos());

        if (onImage && m_contextMenuCallback) {
            m_contextMenuCallback(modelIndex, event->globalPos());
            event->accept();
            return true;
        }
        if (m_blankContextMenuCallback) {
            m_blankContextMenuCallback(event->globalPos());
            event->accept();
            return true;
        }
        return false;
    }

    // Returns the live metrics, or sensible defaults if not yet wired.
    ThumbMetrics metrics() const
    {
        return m_metrics ? *m_metrics : ThumbMetrics{};
    }

    MarkCallback m_markCallback;
    ContextMenuCallback m_contextMenuCallback;
    BlankContextMenuCallback m_blankContextMenuCallback;
    ColumnIndexCallback m_columnIndexCallback;
    SwapCallback m_swapCallback;
    const ThumbMetrics *m_metrics = nullptr;
    QPoint m_dragStartPos;
    QModelIndex m_dragCandidateIndex;
};

class ThumbnailDelegate final : public QStyledItemDelegate
{
public:
    explicit ThumbnailDelegate(int colorIndex, const ThumbMetrics *metrics, QObject *parent = nullptr, bool showMarks = true)
        : QStyledItemDelegate(parent)
        , m_accentColor(browseColor(colorIndex))
        , m_metrics(metrics)
        , m_showMarks(showMarks)
    {
    }

    QSize sizeHint(const QStyleOptionViewItem &option,
                   const QModelIndex & /*index*/) const override
    {
        const ThumbMetrics m = metrics(option);
        return QSize(m.cardWidth, m.itemHeight);
    }

    void clearCoverCache()
    {
        m_coverCache.clear();
        m_coverLru.clear();
        m_coverTargetSize = QSize();
        m_coverBytes = 0;
    }

    void paint(QPainter *painter,
               const QStyleOptionViewItem &option,
               const QModelIndex &index) const override
    {
        painter->save();
        painter->setRenderHint(QPainter::Antialiasing);

        const ThumbMetrics m = metrics(option);
        const bool selected = index.data(ImageListModel::IsSelectedRole).toBool();
        const QString currentMark = index.data(ImageListModel::MarkRole).toString();
        const bool currentMarkByVlm =
            index.data(ImageListModel::MarkSourceRole).toString() == ImageMarkManager::vlmSource();
        const bool hovered = option.state & QStyle::State_MouseOver;
        const QRect cardRect = m.thumbnailCardRect(option.rect);

        if (selected) {
            painter->setPen(QPen(m_accentColor, 2));
            painter->setBrush(option.palette.base().color());
        } else if (hovered) {
            painter->setPen(QPen(option.palette.dark().color(), 1));
            painter->setBrush(option.palette.base().color());
        } else {
            painter->setPen(QPen(option.palette.mid().color(), 1));
            painter->setBrush(option.palette.base().color());
        }
        painter->drawRoundedRect(cardRect.adjusted(1, 1, -1, -1), 8, 8);

        const QRect thumbArea = m.thumbnailImageRect(option.rect);

        painter->save();
        QPainterPath clipPath;
        clipPath.addRoundedRect(thumbArea, 6, 6);
        painter->setClipPath(clipPath, Qt::IntersectClip);
        painter->setPen(Qt::NoPen);
        painter->setBrush(option.palette.alternateBase().color());
        painter->drawRect(thumbArea);

        const QVariant thumbVar = index.data(ImageListModel::ThumbnailRole);
        const QImage thumbnail = thumbVar.canConvert<QImage>() ? thumbVar.value<QImage>() : QImage();
        if (!thumbnail.isNull()) {
            const QImage cover = coverFor(thumbnail, thumbArea.size());
            const int x = thumbArea.x() + (thumbArea.width() - cover.width()) / 2;
            const int y = thumbArea.y() + (thumbArea.height() - cover.height()) / 2;
            painter->drawImage(QPoint(x, y), cover);
        } else {
            painter->setPen(option.palette.color(QPalette::PlaceholderText));
            QFont placeholderFont = painter->font();
            placeholderFont.setPointSize(10);
            painter->setFont(placeholderFont);
            const QFontMetrics fm(placeholderFont);
            painter->drawText(thumbArea, Qt::AlignCenter,
                              fm.elidedText(QObject::tr("Loading..."), Qt::ElideRight, thumbArea.width()));
        }
        painter->restore();

        if (selected) {
            const QRect checkRect(cardRect.right() - 25, cardRect.top() + 7, 18, 18);
            painter->setPen(Qt::NoPen);
            painter->setBrush(m_accentColor);
            painter->drawEllipse(checkRect);
            painter->setPen(QPen(Qt::white, 2));
            painter->drawLine(QPointF(checkRect.left() + 5, checkRect.center().y()),
                              QPointF(checkRect.left() + 8, checkRect.bottom() - 5));
            painter->drawLine(QPointF(checkRect.left() + 8, checkRect.bottom() - 5),
                              QPointF(checkRect.right() - 4, checkRect.top() + 5));
        }

        const QRect textArea(thumbArea.x(), thumbArea.bottom() + 1 + kThumbnailTextGap,
                             thumbArea.width(), kThumbnailTextHeight);
        painter->setPen(option.palette.buttonText().color());
        QFont font = painter->font();
        font.setPointSize(10);
        painter->setFont(font);
        QFontMetrics fm(font);
        const QString fileName = index.data(ImageListModel::FileNameRole).toString();
        painter->drawText(textArea,
                          Qt::AlignCenter,
                          fm.elidedText(fileName, Qt::ElideMiddle, textArea.width()));

        if (m_showMarks) {
            paintMarkButtons(painter, option.palette, option.rect, currentMark, currentMarkByVlm, hovered, m);
        }

        painter->restore();
    }

private:
    ThumbMetrics metrics(const QStyleOptionViewItem &option) const
    {
        if (m_metrics) {
            return *m_metrics;
        }
        const auto *view = qobject_cast<const QAbstractItemView *>(option.widget);
        const int width = view ? view->viewport()->width() : 150;
        return metricsForImageWidth(width - kHorizontalChrome - 8, m_showMarks);
    }

    // A smooth (bilinear) full rescale of every visible thumbnail ran on every
    // paint event — and ScrollPerPixel + hover repaint each card many times per
    // gesture across multiple columns. Cache the scaled cover keyed by the
    // source thumbnail's identity (QImage::cacheKey() changes when the model
    // swaps in an upgraded decode) so repeated paints at the same geometry reuse
    // it. The painted pixels are identical; only the redundant resamples go away.
    QImage coverFor(const QImage &src, const QSize &target) const
    {
        if (target != m_coverTargetSize) {
            // Every visible item shares one target size; a column resize changes
            // it for all of them, so the whole cache is stale at once.
            m_coverCache.clear();
            m_coverLru.clear();
            m_coverBytes = 0;
            m_coverTargetSize = target;
        }
        const qint64 key = src.cacheKey();
        auto it = m_coverCache.find(key);
        if (it != m_coverCache.end()) {
            m_coverLru.removeOne(key);
            m_coverLru.prepend(key);
            return it.value();
        }
        // Draw from the centered source crop directly into a target-sized
        // buffer. KeepAspectRatioByExpanding first created the entire expanded
        // image and relied on the delegate clip, which could make an extreme
        // panorama/portrait consume several MiB for a 460x287 card.
        QRect sourceRect = src.rect();
        const double sourceAspect = double(src.width()) / qMax(1, src.height());
        const double targetAspect = double(target.width()) / qMax(1, target.height());
        if (sourceAspect > targetAspect) {
            const int cropWidth = qBound(1,
                                         qRound(src.height() * targetAspect),
                                         src.width());
            sourceRect.setLeft((src.width() - cropWidth) / 2);
            sourceRect.setWidth(cropWidth);
        } else if (sourceAspect < targetAspect) {
            const int cropHeight = qBound(1,
                                          qRound(src.width() / targetAspect),
                                          src.height());
            sourceRect.setTop((src.height() - cropHeight) / 2);
            sourceRect.setHeight(cropHeight);
        }

        QImage cover(target, QImage::Format_ARGB32_Premultiplied);
        cover.fill(Qt::transparent);
        QPainter coverPainter(&cover);
        coverPainter.setRenderHint(QPainter::SmoothPixmapTransform);
        coverPainter.drawImage(cover.rect(), src, sourceRect);
        coverPainter.end();
        cover.setColorSpace(src.colorSpace());
        m_coverCache.insert(key, cover);
        m_coverLru.prepend(key);
        m_coverBytes += cover.sizeInBytes();
        while (m_coverLru.size() > kCoverCacheCap ||
               m_coverBytes > kCoverCacheByteCap) {
            const qint64 victim = m_coverLru.takeLast();
            const auto victimIt = m_coverCache.constFind(victim);
            if (victimIt != m_coverCache.constEnd()) {
                m_coverBytes -= victimIt->sizeInBytes();
            }
            m_coverCache.remove(victim);
        }
        return cover;
    }

    static constexpr int kCoverCacheCap = 64;
    static constexpr qsizetype kCoverCacheByteCap = 24 * 1024 * 1024;

    QColor m_accentColor;
    const ThumbMetrics *m_metrics = nullptr;
    bool m_showMarks;
    mutable QHash<qint64, QImage> m_coverCache;
    mutable QList<qint64> m_coverLru; // front = most-recently used
    mutable QSize m_coverTargetSize;
    mutable qsizetype m_coverBytes = 0;
};

int rowExtent(const QListView *view, const ThumbMetrics &m)
{
    // QListView's list layout adds spacing on both sides of the row.
    return m.itemHeight + 2 * view->spacing();
}
}

BrowsePanel::BrowsePanel(CompareSession *session, ImageLoader *imageLoader,
                         QWidget *parent)
    : QWidget(parent)
    , m_session(session)
    , m_imageLoader(imageLoader)
    , m_contentMatcher(new ImageContentMatcher(this))
{
    setupUi();

    connect(m_contentMatcher, &ImageContentMatcher::progressChanged, this,
            [this](int processed, int total) {
        m_contentMatchStatus = tr("正在按内容匹配 %1 / %2 张图片").arg(processed).arg(total);
        updateGlobalScanStatus();
    });
    connect(m_contentMatcher, &ImageContentMatcher::finished,
            this, &BrowsePanel::applyContentMatches);
    connect(m_contentMatcher, &ImageContentMatcher::prefetchReady, this,
            [this](const QStringList &paths) {
        if (m_imageLoader)
            m_imageLoader->prefetchImages(paths);
    });

    // A warm match generally takes less than a frame. Publish it as a group
    // so ComparePanel keeps the predicted downloads alive. On a long search
    // the reference still appears promptly, with empty target cells.
    m_contentSelectionTimer.setSingleShot(true);
    m_contentSelectionTimer.setInterval(50);
    connect(&m_contentSelectionTimer, &QTimer::timeout, this, [this] {
        emitSelectionChanged();
    });

    m_remotePrefetchTimer.setSingleShot(true);
    m_remotePrefetchTimer.setInterval(200);
    connect(&m_remotePrefetchTimer, &QTimer::timeout, this, [this] {
        if (!m_imageLoader)
            return;
        if (isContentMatching()) {
            const auto &anchor = m_columns.at(m_navigationAnchorColumn);
            if (!anchor.scrollIdle || anchor.scrollIdle->isActive())
                return;
            const int row = primarySelectedIndex(anchor.model);
            const int next = row + m_remoteDirection;
            if (row < 0 || next < 0 || next >= anchor.model->imageCount())
                return;
            const auto path = anchor.model->imagePathAt(next);
            m_imageLoader->prefetchImages({path});
            m_contentMatcher->prepareNext(path, remoteMatchImages(path));
            return;
        }
        QString nextName;
        const bool matched = m_selectionNavigationMode == SelectionNavigationMode::FileNameMatch
            && m_navigationAnchorColumn >= 0 && m_navigationAnchorColumn < m_columns.size();
        if (matched) {
            const auto *anchor = m_columns[m_navigationAnchorColumn].model;
            const int current = primarySelectedIndex(anchor);
            const int next = current + m_remoteDirection;
            if (current < 0 || next < 0 || next >= anchor->imageCount())
                return;
            nextName = anchor->fileNameAt(next);
        }
        QStringList paths;
        for (int i = 0; i < m_columns.size(); ++i) {
            const auto &col = m_columns[i];
            if (!col.scrollIdle || col.scrollIdle->isActive())
                continue;
            const int row = primarySelectedIndex(col.model);
            if (!matched && row < 0)
                continue;
            const int next = matched ? findFileNameMatchIndex(i, nextName) : row + m_remoteDirection;
            if (next >= 0 && next < col.model->imageCount())
                paths.append(col.model->imagePathAt(next));
        }
        m_imageLoader->prefetchImages(paths);
    });

    // Coalesce splitter drags into a single re-decode once the size settles.
    m_decodeReloadTimer = new QTimer(this);
    m_decodeReloadTimer->setSingleShot(true);
    m_decodeReloadTimer->setInterval(150);
    connect(m_decodeReloadTimer, &QTimer::timeout,
            this, &BrowsePanel::onDecodeReloadTimeout);

    m_filterDebounceTimer = new QTimer(this);
    m_filterDebounceTimer->setSingleShot(true);
    m_filterDebounceTimer->setInterval(120);
    connect(m_filterDebounceTimer, &QTimer::timeout,
            this, &BrowsePanel::applyCurrentFilters);

    m_anchorFilterRefreshTimer = new QTimer(this);
    m_anchorFilterRefreshTimer->setSingleShot(true);
    m_anchorFilterRefreshTimer->setInterval(25);
    connect(m_anchorFilterRefreshTimer, &QTimer::timeout, this, [this]() {
        const int fallbackColumn = columnIndexForModel(m_pendingAnchorFallbackModel);
        const int fallbackRow = m_pendingAnchorFallbackRow;
        m_pendingAnchorFallbackModel.clear();
        m_pendingAnchorFallbackRow = -1;
        m_suppressSelectionEmission = fallbackColumn >= 0 && fallbackRow >= 0;
        applyCurrentFilters();
        m_suppressSelectionEmission = false;
        if (fallbackColumn >= 0 && fallbackRow >= 0) {
            if (!selectFallbackAfterFilteredRemoval(fallbackColumn, fallbackRow)) {
                emitSelectionChanged();
            }
        }
    });

    connect(m_session, &CompareSession::folderAdded,
            this, &BrowsePanel::onFolderAdded);
    connect(m_session, &CompareSession::folderRemoved,
            this, &BrowsePanel::onFolderRemoved);
    connect(m_session, &CompareSession::foldersSwapped,
            this, &BrowsePanel::onFoldersSwapped);
    connect(m_session, &CompareSession::cleared,
            this, &BrowsePanel::onSessionCleared);
    connect(m_session, &CompareSession::sessionChanged,
            this, &BrowsePanel::startContentMatch);
}

BrowsePanel::~BrowsePanel()
{
    stopInterleavedLoading();
}

void BrowsePanel::setImageMarkManager(ImageMarkManager *manager)
{
    m_markManager = manager;
    for (auto &column : m_columns) {
        if (column.model) {
            column.model->setImageMarkManager(m_markManager);
        }
    }
}

void BrowsePanel::setSshService(SshService *sshService)
{
    m_sshService = sshService;
    for (auto &column : m_columns) {
        if (column.model) {
            column.model->setSshService(m_sshService);
        }
    }
}

void BrowsePanel::setFuzzyFileNameMatchEnabled(bool enabled)
{
    m_fuzzyFileNameMatch = enabled;
}

bool BrowsePanel::isContentMatching() const
{
    return m_selectionNavigationMode == SelectionNavigationMode::ContentMatch;
}

void BrowsePanel::setImageMatchStrategy(ImageMatchStrategy strategy)
{
    if (m_contentMatcher->strategy() == strategy)
        return;
    m_contentMatcher->setStrategy(strategy);
    startContentMatch();
}

void BrowsePanel::openComparison(const QList<ComparisonLink::Column> &columns)
{
    m_session->clear();
    const QSignalBlocker blockName(m_fileNameFilterEdit);
    const QSignalBlocker blockCategory(m_categoryFilterCombo);
    m_fileNameFilterEdit->clear();
    m_categoryFilterCombo->setCurrentIndex(0);
    setFilterActive(m_categoryFilterCombo, false);
    m_columnsScrollArea->horizontalScrollBar()->setValue(0);
    for (const auto &column : columns) {
        // folderAdded creates the column synchronously. Keep its request with
        // the model across reordering, removal and asynchronous SSH scans.
        m_session->addFolder(column.folderPath);
        m_columns.last().requestedFileName = column.fileName;
    }
}

QList<ComparisonLink::Column> BrowsePanel::comparisonColumns() const
{
    QList<ComparisonLink::Column> columns;
    for (const auto &col : m_columns) {
        const auto rows = col.model->selectedIndices();
        columns.append({col.model->folderPath(), rows.isEmpty()
                            ? col.requestedFileName : col.model->fileNameAt(rows.first())});
    }
    return columns;
}

QList<VlmAnnotationService::ColumnSnapshot> BrowsePanel::currentColumnSnapshots() const
{
    QList<VlmAnnotationService::ColumnSnapshot> snapshots;
    snapshots.reserve(m_columns.size());

    for (int columnIndex = 0; columnIndex < m_columns.size(); ++columnIndex) {
        const ColumnInfo &column = m_columns.at(columnIndex);
        if (!column.model) {
            continue;
        }

        VlmAnnotationService::ColumnSnapshot snapshot;
        snapshot.columnIndex = columnIndex;
        snapshot.folderPath = column.model->folderPath();
        snapshot.columnName = column.model->folderName();

        const int count = column.model->imageCount();
        snapshot.images.reserve(count);
        for (int row = 0; row < count; ++row) {
            VlmAnnotationService::ImageItem item;
            item.columnIndex = columnIndex;
            item.row = row;
            item.folderPath = snapshot.folderPath;
            item.columnName = snapshot.columnName;
            item.imagePath = column.model->imagePathAt(row);
            item.fileName = column.model->fileNameAt(row);
            item.mark = column.model->markAt(row);
            snapshot.images.append(item);
        }

        snapshots.append(snapshot);
    }

    return snapshots;
}

bool BrowsePanel::eventFilter(QObject *watched, QEvent *event)
{
    if (watched == m_columnsScrollArea->viewport()
        && (event->type() == QEvent::Resize || event->type() == QEvent::Show)) {
        recomputeThumbnailMetrics();
        startInterleavedLoading();
    } else if (watched == m_columnsContainer && event->type() == QEvent::Resize) {
        startInterleavedLoading();
    }
    return QWidget::eventFilter(watched, event);
}

void BrowsePanel::setupUi()
{
    m_rootLayout = new QVBoxLayout(this);
    m_rootLayout->setContentsMargins(14, 14, 14, 8);
    m_rootLayout->setSpacing(8);
    setObjectName(QStringLiteral("browsePanelRoot"));

    // Let the styled controls keep their text widths and wrap at narrow widths.
    auto *optionsRow = new FlowLayout(0, kFilterRowSpacing, 6);

    m_fileNameFilterEdit = new FileNameFilterEdit(this);
    m_fileNameFilterEdit->setObjectName(QStringLiteral("fileNameFilterEdit"));
    m_fileNameFilterEdit->setPlaceholderText(tr("搜索文件名"));
    m_fileNameFilterEdit->setAccessibleName(tr("搜索文件名"));
    m_fileNameFilterEdit->setClearButtonEnabled(true);
    auto *search = m_fileNameFilterEdit->addAction(FluentStyle::icon(FluentStyle::Icon::Search),
                                                   QLineEdit::LeadingPosition);
    connect(search, &QAction::triggered, this, [this] {
        m_fileNameFilterEdit->setFocus();
        m_fileNameFilterEdit->selectAll();
    });
    optionsRow->addWidget(m_fileNameFilterEdit);

    m_searchScopeButton = new SearchScopeButton(this);
    m_searchScopeButton->setObjectName(QStringLiteral("searchScopeButton"));
    m_searchScopeButton->setAccessibleName(tr("文件名搜索范围"));
    m_searchScopeButton->setPopupMode(QToolButton::InstantPopup);
    m_searchScopeButton->setCursor(Qt::PointingHandCursor);
    auto *scopeMenu = new SearchColumnMenu(m_searchScopeButton);
    scopeMenu->setObjectName(QStringLiteral("searchColumnMenu"));
    scopeMenu->setToolTipsVisible(true);
    m_searchScopeButton->setMenu(scopeMenu);
    m_allColumnsAction = scopeMenu->addAction(tr("全部列"));
    m_allColumnsAction->setCheckable(true);
    scopeMenu->addSeparator();
    connect(m_allColumnsAction, &QAction::triggered, this, [this] {
        for (const auto &col : m_columns) {
            const QSignalBlocker blocker(col.searchAction);
            col.searchAction->setChecked(false);
        }
        onSearchScopeChanged();
    });
    updateSearchScope();
    optionsRow->addWidget(m_searchScopeButton);

    m_categoryFilterCombo = new CategoryFilterComboBox(this);
    m_categoryFilterCombo->setObjectName(QStringLiteral("categoryFilterComboBox"));
    m_categoryFilterCombo->setAccessibleName(tr("按分类筛选"));
    m_categoryFilterCombo->setToolTip(tr("按分类筛选所有列"));
    m_categoryFilterCombo->setCursor(Qt::PointingHandCursor);
    m_categoryFilterCombo->setView(new QListView(m_categoryFilterCombo));
    m_categoryFilterCombo->addItem(tr("全部分类"), QString());
    m_categoryFilterCombo->addItem(tr("未分类"), kUnmarkedCategoryFilter);
    const QStringList categories = ImageMarkManager::categories();
    for (const QString &category : categories) {
        m_categoryFilterCombo->addItem(category, category);
    }
    m_categoryFilterCombo->setSizeAdjustPolicy(QComboBox::AdjustToContents);
    optionsRow->addWidget(m_categoryFilterCombo);

    connect(m_fileNameFilterEdit, &QLineEdit::textChanged,
            this, [this](const QString &) {
        if (isContentMatching()) {
            m_contentMatcher->cancel();
            m_contentSelectionTimer.stop();
            m_remotePrefetchTimer.stop();
        }
        if (m_filterDebounceTimer) {
            m_filterDebounceTimer->start();
        }
    });
    connect(m_categoryFilterCombo, QOverload<int>::of(&QComboBox::currentIndexChanged),
            this, [this](int index) {
        setFilterActive(m_categoryFilterCombo, index > 0);
        applyCurrentFilters();
    });

    m_scanStatusLabel = new ElidingLabel(this);
    m_scanStatusLabel->setText(tr("等待添加文件夹"));
    m_scanStatusLabel->setStyleSheet(
        "QLabel { color: palette(button-text); padding-left: 2px; font-size: 11px; background: transparent; border: none; }");

    m_columnsScrollArea = new QScrollArea(this);
    m_columnsScrollArea->setObjectName(QStringLiteral("compareColumnsScrollArea"));
    m_columnsScrollArea->setWidgetResizable(true);
    m_columnsScrollArea->setHorizontalScrollBarPolicy(Qt::ScrollBarAsNeeded);
    m_columnsScrollArea->setVerticalScrollBarPolicy(Qt::ScrollBarAlwaysOff);

    m_columnsContainer = new QWidget(m_columnsScrollArea);
    m_columnsContainer->setObjectName(QStringLiteral("compareColumnsContainer"));

    m_columnsLayout = new QHBoxLayout(m_columnsContainer);
    m_columnsLayout->setContentsMargins(0, 0, 0, 0);
    m_columnsLayout->setSpacing(8);
    m_columnsScrollArea->setWidget(m_columnsContainer);
    connect(m_columnsScrollArea->horizontalScrollBar(), &QScrollBar::valueChanged,
            this, [this](int) {
        // Coalesce the many pixel updates from a horizontal drag/wheel gesture.
        // The next event-loop tick activates the newly-near columns and releases
        // caches belonging to columns now far outside the viewport.
        startInterleavedLoading();
    });
    connect(m_columnsScrollArea->horizontalScrollBar(), &QScrollBar::rangeChanged,
            this, [this](int, int) {
        startInterleavedLoading();
    });
    m_rootLayout->addLayout(optionsRow);
    m_rootLayout->addWidget(m_columnsScrollArea, 1);
    m_rootLayout->addWidget(m_scanStatusLabel);

    setStyleSheet(
        "QWidget#browsePanelRoot { background-color: palette(base); border: 1px solid palette(mid); border-radius: 8px; }"
        "QScrollArea#compareColumnsScrollArea { background-color: palette(base); border: none; }"
        "QWidget#compareColumnsContainer { background-color: palette(base); }"
        "QWidget#compareColumnWidget { background-color: palette(base); }"
        "QWidget#compareColumnHeader { background-color: palette(base); border: none; border-bottom: 1px solid palette(mid); }"
        "QLabel#compareColumnHeaderLabel { color: palette(window-text); background: transparent; border: none; }"
        "QLabel#compareColumnProgressLabel { color: palette(button-text); font-size: 11px; background: transparent; border: none; }"
        "QListView#compareColumnListView { background-color: palette(base); border: none; outline: none; }");

    m_columnsScrollArea->viewport()->installEventFilter(this);
    m_columnsContainer->installEventFilter(this);
}

void BrowsePanel::onFolderAdded(const QString &folderPath, int index)
{
    Q_UNUSED(index);

    ColumnInfo col;
    col.model = new ImageListModel(this);
    col.model->setImageLoader(m_imageLoader);
    col.model->setImageMarkManager(m_markManager);
    col.model->setSshService(m_sshService);

    col.columnWidget = new QWidget(this);
    col.columnWidget->setObjectName(QStringLiteral("compareColumnWidget"));
    col.columnWidget->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);

    // The action travels with the column, including duplicate folder paths.
    col.searchAction = new QAction(col.columnWidget);
    col.searchAction->setCheckable(true);
    connect(col.searchAction, &QAction::toggled, this, &BrowsePanel::onSearchScopeChanged);
    m_searchScopeButton->menu()->addAction(col.searchAction);
    col.model->setFilters(fileNameFilterFor(col), currentCategoryFilter());

    col.containerLayout = new QVBoxLayout(col.columnWidget);
    col.containerLayout->setContentsMargins(0, 0, 0, 0);
    col.containerLayout->setSpacing(8);

    auto *headerWidget = new QWidget(col.columnWidget);
    headerWidget->setObjectName(QStringLiteral("compareColumnHeader"));
    auto *headerLayout = new QGridLayout(headerWidget);
    headerLayout->setContentsMargins(2, 0, 0, 10);
    headerLayout->setHorizontalSpacing(4);
    headerLayout->setVerticalSpacing(2);
    headerLayout->setColumnStretch(1, 1);

    auto *colorSwatch = new QLabel(headerWidget);
    col.colorSwatch = colorSwatch;
    colorSwatch->setFixedSize(12, 12);
    colorSwatch->setStyleSheet(
        QStringLiteral("QLabel { background: %1; border-radius: 3px; border: none; }")
            .arg(browseColor(m_columns.size()).name(QColor::HexRgb)));
    headerLayout->addWidget(colorSwatch, 0, 0, Qt::AlignVCenter);

    const QString sshServerName = (SshPath::isSshPath(folderPath) && m_sshService)
        ? m_sshService->serverDisplayName(SshPath::serverId(folderPath))
        : QString();
    const QString displayName = SshPath::isSshPath(folderPath)
        ? SshPath::displayName(folderPath, sshServerName)
        : QDir(folderPath).dirName();
    const QString headerToolTip = SshPath::isSshPath(folderPath)
        ? SshPath::displayLocation(folderPath, sshServerName)
        : displayName;
    col.searchAction->setToolTip(SshPath::isSshPath(folderPath) ? headerToolTip : folderPath);
    col.searchAction->setData(displayName.isEmpty() ? folderPath : displayName);
    auto *headerLabel = new ElidingLabel(headerWidget);
    headerLabel->setObjectName(QStringLiteral("compareColumnHeaderLabel"));
    QFont headerFont = headerLabel->font();
    headerFont.setWeight(QFont::DemiBold);
    headerFont.setPointSize(12);
    headerLabel->setFont(headerFont);
    headerLabel->setText(displayName);
    headerLabel->setToolTip(headerToolTip);
    headerLayout->addWidget(headerLabel, 0, 1);

    col.progressLabel = new ElidingLabel(headerWidget);
    col.progressLabel->setObjectName(QStringLiteral("compareColumnProgressLabel"));
    headerLayout->addWidget(col.progressLabel, 1, 0, 1, 3);

    auto *closeBtn = new QPushButton(QStringLiteral("\u00D7"), headerWidget);
    closeBtn->setObjectName(QStringLiteral("compareColumnCloseButton"));
    closeBtn->setFixedSize(28, 28);
    closeBtn->setToolTip(tr("Remove from comparison"));
    closeBtn->setCursor(Qt::PointingHandCursor);
    closeBtn->setStyleSheet(
        "QPushButton { background-color: transparent; border: none; "
        "padding: 0px; min-height: 0px; "
        "font-size: 16px; font-weight: bold; color: palette(button-text); border-radius: 14px; }"
        "QPushButton:hover { background-color: palette(mid); color: palette(window-text); }"
        "QPushButton:pressed { background-color: palette(dark); color: palette(window-text); }");
    headerLayout->addWidget(closeBtn, 0, 2);

    QWidget *columnWidgetPtr = col.columnWidget;
    connect(closeBtn, &QPushButton::clicked, this, [this, columnWidgetPtr]() {
        for (int i = 0; i < m_columns.size(); ++i) {
            if (m_columns[i].columnWidget == columnWidgetPtr) {
                m_session->removeFolderAt(i);
                return;
            }
        }
    });

    col.containerLayout->addWidget(headerWidget);

    auto *thumbnailView = new ThumbnailListView(col.columnWidget);
    col.view = thumbnailView;
    col.view->setObjectName(QStringLiteral("compareColumnListView"));
    col.view->setToolTip(tr("Ctrl+单击匹配同行，Alt+单击匹配文件名，Shift+单击按图片内容匹配"));
    col.view->setModel(col.model);
    col.view->setItemDelegate(new ThumbnailDelegate(m_columns.size(), &m_metrics, col.view));
    thumbnailView->setMetrics(&m_metrics);
    col.model->setThumbnailSize(QSize(m_metrics.decodeExtent, m_metrics.decodeExtent));
    col.view->setMouseTracking(true);
    col.view->setSelectionMode(QAbstractItemView::NoSelection);
    col.view->setEditTriggers(QAbstractItemView::NoEditTriggers);
    col.view->setFrameShape(QFrame::NoFrame);
    col.view->setVerticalScrollMode(QAbstractItemView::ScrollPerPixel);
    col.view->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    col.view->setVerticalScrollBarPolicy(Qt::ScrollBarAsNeeded);
    col.view->setUniformItemSizes(true);
    col.view->setSpacing(kThumbnailSpacing);
    col.view->setFlow(QListView::TopToBottom);
    col.view->setWrapping(false);
    col.view->setResizeMode(QListView::Adjust);
    col.view->setMovement(QListView::Static);
    col.containerLayout->addWidget(col.view, 1);

    // Append at the end (no trailing stretch to insert before any more).
    m_columnsLayout->addWidget(col.columnWidget, 1);

    ImageListModel *modelPtr = col.model;
    if (SshPath::isSshPath(folderPath)) {
        col.scrollIdle = new QTimer(col.view);
        col.scrollIdle->setSingleShot(true);
        col.scrollIdle->setInterval(150);
        connect(col.scrollIdle, &QTimer::timeout, this, [this, modelPtr] {
            scheduleThumbnailRequest(columnIndexForModel(modelPtr), 0);
        });
    }
    m_columns.append(col);
    thumbnailView->setColumnIndexCallback([this, modelPtr]() {
        return columnIndexForModel(modelPtr);
    });
    thumbnailView->setSwapCallback([this](int sourceIndex, int targetIndex) {
        if (m_session) {
            m_session->swapFolders(sourceIndex, targetIndex);
        }
    });
    thumbnailView->setMarkCallback([this, modelPtr](const QModelIndex &modelIndex,
                                                    const QString &category,
                                                    Qt::KeyboardModifiers modifiers) {
        const int currentIndex = columnIndexForModel(modelPtr);
        if (currentIndex >= 0 && modelIndex.isValid()) {
            onThumbnailMarkRequested(currentIndex,
                                     modelIndex.row(),
                                     category,
                                     modifiers);
        }
    });
    thumbnailView->setContextMenuCallback([this, modelPtr](const QModelIndex &modelIndex,
                                                           const QPoint &globalPos) {
        if (columnIndexForModel(modelPtr) < 0 || !modelIndex.isValid()) {
            return;
        }

        const QString imagePath = modelIndex.data(ImageListModel::FilePathRole).toString();
        std::unique_ptr<QMenu> menu(ImageContextMenu::createMenu(imagePath, this));
        menu->addSeparator();
        auto *match = menu->addAction(tr("按图片内容匹配其他列\tShift+单击"));
        match->setObjectName(QStringLiteral("matchImageContentAction"));
        match->setEnabled(m_columns.size() > 1);
        connect(match, &QAction::triggered, modelPtr, [this, modelPtr, imagePath] {
            // The menu runs a nested event loop. A scan may have reordered rows.
            const int column = columnIndexForModel(modelPtr);
            if (column >= 0)
                onThumbnailActivated(column, modelPtr->indexOfImagePath(imagePath), Qt::ShiftModifier);
        });
        menu->exec(globalPos);
    });
    thumbnailView->setBlankContextMenuCallback([this, modelPtr](const QPoint &globalPos) {
        const int currentIndex = columnIndexForModel(modelPtr);
        if (currentIndex < 0 || !modelPtr) {
            return;
        }
        const QString folderPath = modelPtr->folderPath();
        if (folderPath.isEmpty()) {
            return;
        }
        QMenu menu(this);
        QAction *exportAction = menu.addAction(tr("导出分类…"));
        connect(exportAction, &QAction::triggered, this, [this, folderPath]() {
            emit exportCategoriesRequested(folderPath);
        });
        menu.exec(globalPos);
    });

    connect(col.model, &QAbstractItemModel::rowsInserted,
            this, [this, modelPtr](const QModelIndex &parent, int /*first*/, int last) {
        if (parent.isValid()) {
            return;
        }
        const int currentIndex = columnIndexForModel(modelPtr);
        if (currentIndex < 0) {
            return;
        }

        auto &column = m_columns[currentIndex];
        const bool sourceRowsChanged =
            column.sourceFileNameMatchIndex.indexedRowCount >= 0 &&
            column.model &&
            column.sourceFileNameMatchIndex.indexedRowCount !=
                column.model->unfilteredImageCount();
        invalidateFileNameMatchIndexes(currentIndex, sourceRowsChanged);
        column.discoveredCount = qMax(column.discoveredCount,
                                      column.model ? column.model->imageCount() : last + 1);
        updateColumnProgressLabel(currentIndex);
        updateGlobalScanStatus();
        scheduleThumbnailRequest(currentIndex, 0);
        if (!modelPtr->isLoading())
            startContentMatch();
        if (hasActiveCategoryFilterAnchor() &&
            currentIndex == m_categoryFilterAnchorColumn) {
            scheduleAnchorFilterRefresh();
        }
    });

    connect(col.model, &QAbstractItemModel::rowsAboutToBeRemoved,
            this, [this, modelPtr](const QModelIndex &parent, int first, int last) {
        if (parent.isValid() || currentCategoryFilter().isEmpty()) {
            return;
        }
        const int currentIndex = columnIndexForModel(modelPtr);
        if (currentIndex < 0) {
            return;
        }

        auto &column = m_columns[currentIndex];
        column.pendingAutoSelectRow = -1;
        if (!column.model || !column.model->hasActiveFilters()) {
            return;
        }

        const QList<int> selectedRows = column.model->selectedIndices();
        for (int selectedRow : selectedRows) {
            if (selectedRow >= first && selectedRow <= last) {
                column.pendingAutoSelectRow = first;
                return;
            }
        }
    });

    connect(col.model, &QAbstractItemModel::rowsRemoved,
            this, [this, modelPtr](const QModelIndex &parent, int /*first*/, int /*last*/) {
        if (parent.isValid()) {
            return;
        }
        const int currentIndex = columnIndexForModel(modelPtr);
        if (currentIndex < 0) {
            return;
        }

        invalidateFileNameMatchIndexes(currentIndex, false);
        const int pendingAutoSelectRow = m_columns[currentIndex].pendingAutoSelectRow;
        m_columns[currentIndex].pendingAutoSelectRow = -1;

        updateColumnProgressLabel(currentIndex);
        updateGlobalScanStatus();
        if (m_selectionNavigationMode == SelectionNavigationMode::ContentMatch) {
            if (currentIndex == m_navigationAnchorColumn && pendingAutoSelectRow >= 0) {
                clearSelection();
                const int next = qMin(pendingAutoSelectRow, modelPtr->imageCount() - 1);
                if (next >= 0)
                    modelPtr->setSelected(next, true);
            }
            emitSelectionChanged();
            startContentMatch();
            return;
        }
        if (hasActiveCategoryFilterAnchor() &&
            currentIndex == m_categoryFilterAnchorColumn) {
            scheduleAnchorFilterRefresh(currentIndex, pendingAutoSelectRow);
            return;
        }
        if (pendingAutoSelectRow >= 0) {
            selectFallbackAfterFilteredRemoval(currentIndex, pendingAutoSelectRow);
        }
    });

    connect(col.model, &QAbstractItemModel::modelReset,
            this, [this, modelPtr]() {
        const int currentIndex = columnIndexForModel(modelPtr);
        if (currentIndex < 0) {
            return;
        }

        // Filters and final source sorting both reset the visible row mapping.
        // Source rows are invalidated separately on insertion/folderReady so an
        // ordinary filter reset does not throw away the reusable full-list trie.
        invalidateFileNameMatchIndexes(currentIndex, false);
        updateColumnProgressLabel(currentIndex);
        updateGlobalScanStatus();
        requestThumbnailsForColumn(currentIndex);
    });

    connect(col.model, &ImageListModel::folderReady,
            this, [this, modelPtr]() {
        const int currentIndex = columnIndexForModel(modelPtr);
        if (currentIndex >= 0) {
            onFolderReady(currentIndex);
        }
    });

    connect(col.model, &ImageListModel::scanProgressChanged,
            this, [this, modelPtr](int discoveredCount, bool finished) {
        const int currentIndex = columnIndexForModel(modelPtr);
        if (currentIndex < 0) {
            return;
        }
        auto &column = m_columns[currentIndex];
        column.discoveredCount = discoveredCount;
        column.scanFinished = finished;
        updateColumnProgressLabel(currentIndex);
        updateGlobalScanStatus();
    });

    connect(col.view->verticalScrollBar(), &QScrollBar::valueChanged,
            this, [this, modelPtr](int value) {
        const int colIdx = columnIndexForModel(modelPtr);
        if (colIdx < 0) {
            return;
        }
        auto &c = m_columns[colIdx];
        if (!c.view || !c.model) {
            return;
        }
        if (c.scrollIdle) {
            const int distance = qAbs(value - c.scrollPosition);
            c.scrollPosition = value;
            const bool rapid = c.lastScroll.isValid() && c.lastScroll.elapsed() < 60;
            c.lastScroll.start();
            if (rapid || c.scrollIdle->isActive() || c.view->verticalScrollBar()->isSliderDown()
                || distance >= c.view->viewport()->height()) {
                const bool starting = !c.scrollIdle->isActive();
                c.scrollIdle->start();
                if (starting)
                    cancelStaleThumbnailRequests();
                return;
            }
        }

        const int delayMs = c.view->verticalScrollBar()->isSliderDown() ? 80 : 20;
        scheduleThumbnailRequest(colIdx, delayMs);
    });

    connect(col.view, &QListView::clicked,
            this, [this, modelPtr](const QModelIndex &modelIndex) {
        const int currentIndex = columnIndexForModel(modelPtr);
        if (currentIndex >= 0 && modelIndex.isValid()) {
            onThumbnailActivated(currentIndex,
                                 modelIndex.row(),
                                 QApplication::keyboardModifiers());
        }
    });

    col.model->setFolder(folderPath);
    updateSearchScope();
    // A new column narrows every column → rescale all thumbnails to the new width.
    recomputeThumbnailMetrics();
    startInterleavedLoading();
    updateGlobalScanStatus();
}

void BrowsePanel::onFolderReady(int columnIndex)
{
    if (columnIndex < 0 || columnIndex >= m_columns.size()) {
        return;
    }

    auto &col = m_columns[columnIndex];
    col.scanFinished = true;
    col.discoveredCount = col.model ? col.model->unfilteredImageCount() : col.discoveredCount;
    // finalizeScan may have reordered source rows without changing their count.
    invalidateFileNameMatchIndexes(columnIndex, true);
    if (SshPath::isSshPath(col.model->folderPath()))
        m_contentMatcher->clearCache();

    if (!col.requestedFileName.isEmpty()) {
        const int row = col.model->indexOfFileName(col.requestedFileName);
        if (row >= 0) {
            col.model->setSelected(row, true);
            col.view->scrollTo(col.model->index(row), QAbstractItemView::PositionAtCenter);
            emitSelectionChanged();
        }
    }

    updateColumnProgressLabel(columnIndex);
    updateGlobalScanStatus();
    startContentMatch();
    if (hasActiveCategoryFilterAnchor()) {
        applyCurrentFilters();
        return;
    }
    scheduleThumbnailRequest(columnIndex, 0);
}

void BrowsePanel::onFolderRemoved(const QString &folderPath, int index)
{
    Q_UNUSED(folderPath);

    if (index < 0 || index >= m_columns.size()) {
        return;
    }

    // A delayed mark-filter fallback is tied to a specific model. Structural
    // changes apply their own filter refresh below, so discard the stale timer.
    if (m_anchorFilterRefreshTimer) {
        m_anchorFilterRefreshTimer->stop();
    }
    m_pendingAnchorFallbackModel.clear();
    m_pendingAnchorFallbackRow = -1;

    ColumnInfo &col = m_columns[index];
    m_columnsLayout->removeWidget(col.columnWidget);
    delete col.columnWidget;
    delete col.model;

    m_columns.removeAt(index);
    const bool wasSearchingAll = m_allColumnsAction->isChecked();
    updateSearchScope();
    const bool revertedToAll = !wasSearchingAll && m_allColumnsAction->isChecked();

    if (m_columns.isEmpty()) {
        stopInterleavedLoading();
        resetSelectionNavigationMode();
        resetCategoryFilterAnchor();
    } else if (m_navigationAnchorColumn == index) {
        resetSelectionNavigationMode();
    } else if (m_navigationAnchorColumn > index) {
        --m_navigationAnchorColumn;
    }
    if (m_categoryFilterAnchorColumn == index) {
        resetCategoryFilterAnchor();
    } else if (m_categoryFilterAnchorColumn > index) {
        --m_categoryFilterAnchorColumn;
    }

    for (int i = index; i < m_columns.size(); ++i) {
        updateColumnVisuals(i);
    }

    // Removing a column widens the survivors → rescale their thumbnails.
    recomputeThumbnailMetrics();
    startInterleavedLoading();
    if (!m_columns.isEmpty() && (revertedToAll || !currentCategoryFilter().isEmpty())) {
        applyCurrentFilters();
        return;
    }
    updateGlobalScanStatus();
    emitSelectionChanged();
}

void BrowsePanel::onFoldersSwapped(int firstIndex, int secondIndex)
{
    if (firstIndex < 0 || firstIndex >= m_columns.size() ||
        secondIndex < 0 || secondIndex >= m_columns.size() ||
        firstIndex == secondIndex) {
        return;
    }

    if (m_anchorFilterRefreshTimer) {
        m_anchorFilterRefreshTimer->stop();
    }
    m_pendingAnchorFallbackModel.clear();
    m_pendingAnchorFallbackRow = -1;

    m_columns.swapItemsAt(firstIndex, secondIndex);
    if (m_navigationAnchorColumn == firstIndex) {
        m_navigationAnchorColumn = secondIndex;
    } else if (m_navigationAnchorColumn == secondIndex) {
        m_navigationAnchorColumn = firstIndex;
    }
    if (m_categoryFilterAnchorColumn == firstIndex) {
        m_categoryFilterAnchorColumn = secondIndex;
    } else if (m_categoryFilterAnchorColumn == secondIndex) {
        m_categoryFilterAnchorColumn = firstIndex;
    }
    rebuildColumnLayout();
    updateSearchScope();
    if (hasActiveCategoryFilterAnchor()) {
        applyCurrentFilters();
        return;
    }
    requestVisibleThumbnailsForAllColumns();
    updateGlobalScanStatus();
    emitSelectionChanged();
}

void BrowsePanel::onSessionCleared()
{
    if (m_filterDebounceTimer) {
        m_filterDebounceTimer->stop();
    }
    if (m_anchorFilterRefreshTimer) {
        m_anchorFilterRefreshTimer->stop();
    }
    m_pendingAnchorFallbackModel.clear();
    m_pendingAnchorFallbackRow = -1;
    stopInterleavedLoading();
    m_contentMatcher->clearCache();
    clearAllColumns();
    resetSelectionNavigationMode();
    resetCategoryFilterAnchor();
    updateGlobalScanStatus();
    emitSelectionChanged();
}

void BrowsePanel::onThumbnailActivated(int clickedCol,
                                       int clickedIdx,
                                       Qt::KeyboardModifiers modifiers)
{
    if (clickedCol < 0 || clickedCol >= m_columns.size()) {
        return;
    }
    if (!m_columns[clickedCol].model ||
        clickedIdx < 0 ||
        clickedIdx >= m_columns[clickedCol].model->imageCount()) {
        return;
    }

    const bool ctrlHeld = (modifiers & Qt::ControlModifier) != 0;
    const bool altHeld = (modifiers & Qt::AltModifier) != 0;
    if (ctrlHeld || altHeld) {
        const QString clickedPath = m_columns[clickedCol].model->imagePathAt(clickedIdx);
        setCategoryFilterAnchor(clickedCol,
                                altHeld ? FilterMatchMode::FileName
                                        : FilterMatchMode::SameIndex);
        if (!currentCategoryFilter().isEmpty()) {
            applyCurrentFilters();
            ImageListModel *clickedModel = m_columns[clickedCol].model;
            clickedIdx = clickedModel ? clickedModel->indexOfImagePath(clickedPath) : -1;
            if (clickedIdx < 0) {
                return;
            }
        }
    }

    if (ctrlHeld) {
        setSelectionNavigationMode(SelectionNavigationMode::Independent, clickedCol);
        clearSelection();
        QList<int> matchedIndices(m_columns.size(), -1);
        // In a category-linked comparison the same source row can have
        // different visible indices after searching only some columns.
        const int sourceRow = hasActiveCategoryFilterAnchor()
            ? m_columns[clickedCol].model->sourceRowForRow(clickedIdx) : -1;
        for (int c = 0; c < m_columns.size(); ++c) {
            auto *model = m_columns[c].model;
            const int row = sourceRow < 0 ? clickedIdx
                : model->indexOfImagePath(model->imagePathAtSourceRow(sourceRow));
            if (row >= 0 && row < model->imageCount()) {
                matchedIndices[c] = row;
                model->setSelected(row, true);
            }
        }
        alignColumnsToAnchor(clickedCol, clickedIdx, matchedIndices);
    } else if (altHeld) {
        setSelectionNavigationMode(SelectionNavigationMode::FileNameMatch, clickedCol);
        clearSelection();
        const QString fileName = m_columns[clickedCol].model->fileNameAt(clickedIdx);
        QList<int> matchedIndices(m_columns.size(), -1);

        for (int c = 0; c < m_columns.size(); ++c) {
            // The clicked column must select exactly the row the user clicked.
            // Resolving it by filename would pick the *first* row with that name,
            // selecting the wrong thumbnail when the column has duplicate
            // filenames (and, under fuzzy matching, possibly a different file).
            const int matchIdx = (c == clickedCol)
                ? clickedIdx
                : findFileNameMatchIndex(c, fileName);
            if (matchIdx >= 0) {
                matchedIndices[c] = matchIdx;
                m_columns[c].model->setSelected(matchIdx, true);
            }
        }
        alignColumnsToAnchor(clickedCol, clickedIdx, matchedIndices);
    } else if ((modifiers & Qt::ShiftModifier) && m_columns.size() > 1) {
        // A click can beat the search debounce. Resolve the clicked file in
        // the filtered rows before taking the candidate snapshot.
        const bool refresh = m_filterDebounceTimer->isActive() || hasActiveCategoryFilterAnchor();
        resetCategoryFilterAnchor();
        if (refresh) {
            auto *model = m_columns[clickedCol].model;
            const auto path = model->imagePathAt(clickedIdx);
            applyCurrentFilters();
            clickedIdx = model->indexOfImagePath(path);
            if (clickedIdx < 0)
                return;
        }
        setSelectionNavigationMode(SelectionNavigationMode::ContentMatch, clickedCol);
        clearSelection();
        for (auto &col : m_columns)
            col.requestedFileName.clear();
        updateAllColumnProgressLabels();
        m_columns[clickedCol].model->setSelected(clickedIdx, true);
        startContentMatch();
    } else {
        setSelectionNavigationMode(SelectionNavigationMode::Independent, clickedCol);
        clearColumnSelection(clickedCol);
        m_columns[clickedCol].model->setSelected(clickedIdx, true);
    }

    // A repeated explicit activation is also the user's retry gesture when a
    // full-image decode failed; let ComparePanel see it even if selection is
    // otherwise identical.
    emitSelectionChanged(true);
}

void BrowsePanel::onThumbnailMarkRequested(int column,
                                           int row,
                                           const QString &category,
                                           Qt::KeyboardModifiers modifiers)
{
    if (column < 0 || column >= m_columns.size() || category.isEmpty()) {
        return;
    }

    ImageListModel *clickedModel = m_columns[column].model;
    if (!clickedModel || row < 0 || row >= clickedModel->imageCount()) {
        return;
    }

    const QString targetCategory = (clickedModel->markAt(row) == category)
        ? QString()
        : category;
    auto refreshAfterMarkChange = [this]() {
        if (hasActiveCategoryFilterAnchor()) {
            scheduleAnchorFilterRefresh();
            return;
        }
        updateAllColumnProgressLabels();
        updateGlobalScanStatus();
        requestVisibleThumbnailsForAllColumns();
        emitSelectionChanged();
    };

    if ((modifiers & Qt::ControlModifier) != 0) {
        bool markedSelection = false;
        for (auto &col : m_columns) {
            if (!col.model) {
                continue;
            }

            const QList<int> selected = col.model->selectedIndices();
            for (int selectedIndex : selected) {
                col.model->setMarkAt(selectedIndex, targetCategory);
                markedSelection = true;
            }
        }

        if (markedSelection) {
            refreshAfterMarkChange();
            return;
        }

        for (auto &col : m_columns) {
            if (col.model && row >= 0 && row < col.model->imageCount()) {
                col.model->setMarkAt(row, targetCategory);
            }
        }
        refreshAfterMarkChange();
        return;
    }

    clickedModel->setMarkAt(row, targetCategory);
    refreshAfterMarkChange();
}

void BrowsePanel::alignColumnsToAnchor(int anchorColumn,
                                       int anchorIndex,
                                       const QList<int> &matchedIndices)
{
    if (anchorColumn < 0 || anchorColumn >= m_columns.size()) {
        return;
    }

    const auto &anchorCol = m_columns[anchorColumn];
    if (!anchorCol.view || !anchorCol.model || anchorIndex < 0 ||
        anchorIndex >= anchorCol.model->imageCount()) {
        return;
    }

    const QModelIndex anchorModelIndex = anchorCol.model->index(anchorIndex);
    QRect anchorRect = anchorCol.view->visualRect(anchorModelIndex);
    if (!anchorRect.isValid()) {
        anchorCol.view->scrollTo(anchorModelIndex, QAbstractItemView::PositionAtCenter);
        anchorRect = anchorCol.view->visualRect(anchorModelIndex);
    }
    const int anchorYInViewport = anchorRect.isValid()
        ? anchorRect.top()
        : anchorIndex * rowExtent(anchorCol.view, m_metrics) - anchorCol.view->verticalScrollBar()->value();

    for (int c = 0; c < m_columns.size(); ++c) {
        if (c == anchorColumn || c >= matchedIndices.size()) {
            continue;
        }

        const int targetIndex = matchedIndices[c];
        auto &targetCol = m_columns[c];
        if (!targetCol.view || !targetCol.model || targetIndex < 0 ||
            targetIndex >= targetCol.model->imageCount()) {
            continue;
        }

        auto *targetScrollBar = targetCol.view->verticalScrollBar();
        const int desiredScroll = qBound(targetScrollBar->minimum(),
                                         targetIndex * rowExtent(targetCol.view, m_metrics) - anchorYInViewport,
                                         targetScrollBar->maximum());
        targetScrollBar->setValue(desiredScroll);
        const QModelIndex targetModelIndex = targetCol.model->index(targetIndex);
        for (int attempt = 0; attempt < 3; ++attempt) {
            const QRect targetRect = targetCol.view->visualRect(targetModelIndex);
            if (!targetRect.isValid()) {
                targetCol.view->scrollTo(targetModelIndex, QAbstractItemView::PositionAtCenter);
                continue;
            }
            const int delta = targetRect.top() - anchorYInViewport;
            if (qAbs(delta) <= 2) {
                break;
            }
            targetScrollBar->setValue(qBound(targetScrollBar->minimum(),
                                             targetScrollBar->value() + delta,
                                             targetScrollBar->maximum()));
        }
        targetCol.model->loadThumbnailsForRange(targetIndex, targetIndex);
    }
}

void BrowsePanel::clearAllColumns()
{
    for (auto &col : m_columns) {
        m_columnsLayout->removeWidget(col.columnWidget);
        delete col.columnWidget;
        delete col.model;
    }
    m_columns.clear();
    updateSearchScope();
}

void BrowsePanel::recomputeThumbnailMetrics()
{
    if (m_columns.isEmpty()) {
        return;
    }

    const QListView *view = m_columns.first().view;
    // List mode reserves spacing on both sides of each item. Reserve the styled
    // vertical scrollbar too, so a longer folder cannot clip its cards.
    const int listChrome = 2 * view->spacing() + view->verticalScrollBar()->sizeHint().width();
    const int minColumnWidth = kMinImageWidth + kHorizontalChrome + listChrome;
    const int spacing = m_columnsLayout->spacing();
    const int viewportWidth = m_columnsScrollArea->viewport()->width();
    const int sizingColumnCount = qMin(m_columns.size(), kMaxAutoFitColumns);
    const int columnWidth = (viewportWidth + spacing) / sizingColumnCount - spacing;
    const int targetImageWidth = columnWidth - listChrome - kHorizontalChrome;

    const ThumbMetrics next = metricsForImageWidth(targetImageWidth);
    const bool displayChanged = next.imageWidth != m_metrics.imageWidth
        || next.itemHeight != m_metrics.itemHeight;
    const bool bucketChanged = next.decodeExtent != m_metrics.decodeExtent;
    const bool scrollsHorizontally = m_columns.size() > sizingColumnCount
        || columnWidth < minColumnWidth;
    const int minWidth = scrollsHorizontally ? next.cardWidth + listChrome : minColumnWidth;
    const int maxWidth = scrollsHorizontally ? minWidth : QWIDGETSIZE_MAX;
    for (auto &col : m_columns) {
        col.columnWidget->setMinimumWidth(minWidth);
        col.columnWidget->setMaximumWidth(maxWidth);
    }

    m_metrics = next;

    if (displayChanged) {
        for (auto &col : m_columns) {
            applyMetricsToView(col);
        }
    }

    if (bucketChanged && m_decodeReloadTimer) {
        // Defer the re-decode until the size settles; the live relayout above
        // already rescales the cached pixmaps for instant visual feedback.
        m_decodeReloadTimer->start();
    }
}

void BrowsePanel::applyMetricsToView(ColumnInfo &col)
{
    if (!col.view) {
        return;
    }

    // Keep the row currently at the top of the viewport anchored across the
    // relayout so the content does not jump as the item height changes.
    const int inset = col.view->spacing();
    QModelIndex topIndex = col.view->indexAt(QPoint(inset, 0));
    if (!topIndex.isValid()) {
        topIndex = col.view->indexAt(QPoint(inset, inset));
    }

    col.view->doItemsLayout();

    if (topIndex.isValid()) {
        col.view->scrollTo(topIndex, QAbstractItemView::PositionAtTop);
    }
    col.view->viewport()->update();
}

void BrowsePanel::onDecodeReloadTimeout()
{
    const QSize bucket(m_metrics.decodeExtent, m_metrics.decodeExtent);
    for (auto &col : m_columns) {
        if (col.model) {
            col.model->setThumbnailSize(bucket);
        }
    }
    // Re-request visible thumbnails at the new bucket; this also cancels stale
    // in-flight work for anything no longer on screen.
    requestVisibleThumbnailsForAllColumns();
}

void BrowsePanel::rebuildColumnLayout()
{
    if (!m_columnsLayout) {
        return;
    }

    while (QLayoutItem *item = m_columnsLayout->takeAt(0)) {
        delete item;
    }

    for (int i = 0; i < m_columns.size(); ++i) {
        updateColumnVisuals(i);
        m_searchScopeButton->menu()->addAction(m_columns[i].searchAction);
        if (m_columns[i].columnWidget) {
            m_columnsLayout->addWidget(m_columns[i].columnWidget, 1);
        }
    }
    // No trailing stretch: columns fill the panel width (see setupUi).
}

void BrowsePanel::updateColumnVisuals(int columnIndex)
{
    if (columnIndex < 0 || columnIndex >= m_columns.size()) {
        return;
    }

    ColumnInfo &col = m_columns[columnIndex];
    const QColor color = browseColor(columnIndex);
    if (col.colorSwatch) {
        col.colorSwatch->setStyleSheet(
            QStringLiteral("QLabel { background: %1; border-radius: 3px; border: none; }")
                .arg(color.name(QColor::HexRgb)));
    }

    if (col.view) {
        QAbstractItemDelegate *oldDelegate = col.view->itemDelegate();
        auto *newDelegate = new ThumbnailDelegate(columnIndex, &m_metrics, col.view);
        col.view->setItemDelegate(newDelegate);
        if (oldDelegate && oldDelegate->parent() == col.view) {
            oldDelegate->deleteLater();
        }
        col.view->viewport()->update();
    }
}

void BrowsePanel::clearSelection()
{
    for (auto &col : m_columns) {
        col.model->clearSelection();
    }
}

bool BrowsePanel::selectFallbackAfterFilteredRemoval(int column, int preferredRow)
{
    if (column < 0 || column >= m_columns.size()) {
        return false;
    }

    ColumnInfo &anchorColumn = m_columns[column];
    ImageListModel *anchorModel = anchorColumn.model;
    if (!anchorModel || anchorModel->imageCount() <= 0 ||
        !anchorModel->selectedIndices().isEmpty()) {
        return false;
    }

    const int nextRow = qBound(0, preferredRow, anchorModel->imageCount() - 1);
    QList<int> matchedIndices(m_columns.size(), -1);
    matchedIndices[column] = nextRow;

    if (hasActiveCategoryFilterAnchor() && column == m_categoryFilterAnchorColumn) {
        for (int c = 0; c < m_columns.size(); ++c) {
            if (c == column || !m_columns[c].model) {
                continue;
            }

            if (m_categoryFilterMatchMode == FilterMatchMode::SameIndex) {
                const int targetSourceRow = anchorModel->sourceRowForRow(nextRow);
                const QString targetPath =
                    m_columns[c].model->imagePathAtSourceRow(targetSourceRow);
                matchedIndices[c] = m_columns[c].model->indexOfImagePath(targetPath);
            } else {
                matchedIndices[c] = findFileNameMatchIndex(c, anchorModel->fileNameAt(nextRow));
            }
        }
        if (m_categoryFilterMatchMode == FilterMatchMode::FileName) {
            setSelectionNavigationMode(SelectionNavigationMode::FileNameMatch, column);
        }
    }

    clearSelection();
    for (int c = 0; c < m_columns.size(); ++c) {
        const int row = matchedIndices.value(c, -1);
        if (m_columns[c].model && row >= 0 && row < m_columns[c].model->imageCount()) {
            m_columns[c].model->setSelected(row, true);
        }
    }

    if (anchorColumn.view) {
        anchorColumn.view->scrollTo(anchorModel->index(nextRow),
                                    QAbstractItemView::PositionAtCenter);
    }
    if (hasActiveCategoryFilterAnchor() && column == m_categoryFilterAnchorColumn) {
        alignColumnsToAnchor(column, nextRow, matchedIndices);
    }

    requestVisibleThumbnailsForAllColumns();
    emitSelectionChanged();
    return true;
}

void BrowsePanel::clearColumnSelection(int column)
{
    if (column < 0 || column >= m_columns.size()) {
        return;
    }

    m_columns[column].model->clearSelection();
}

void BrowsePanel::emitSelectionChanged(bool force)
{
    if (m_suppressSelectionEmission) {
        return;
    }
    QList<QPair<QString, QString>> selected;

    QHash<QString, int> skipped;
    for (int i = 0; i < m_columns.size(); ++i) {
        auto &col = m_columns[i];
        const auto indices = col.model->selectedIndices();
        const QString folder = col.model->folderPath();
        if (indices.isEmpty() && m_selectionNavigationMode == SelectionNavigationMode::ContentMatch) {
            selected.append({folder, QString()});
            continue;
        }
        if (indices.isEmpty()) {
            ++skipped[folder];
            continue;
        }
        // A manual pick during a scan takes priority over the link.
        if (!col.requestedFileName.isEmpty()) {
            col.requestedFileName.clear();
            updateColumnProgressLabel(i);
        }
        // ComparePanel consumes selections in occurrence order per folder.
        // A later copy can finish scanning before the first one.
        for (int n = skipped.take(folder); n > 0; --n) {
            selected.append({folder, QString()});
        }
        for (int idx : indices) {
            selected.append({folder, col.model->imagePathAt(idx)});
        }
    }

    if (!force && selected == m_lastEmittedSelection) {
        return;
    }
    m_lastEmittedSelection = selected;
    emit selectionChanged(selected);
    preloadNeighborImagesForSelection();
}

void BrowsePanel::scheduleAnchorFilterRefresh(int fallbackColumn, int fallbackRow)
{
    if (!m_anchorFilterRefreshTimer) {
        applyCurrentFilters();
        if (fallbackColumn >= 0 && fallbackRow >= 0) {
            selectFallbackAfterFilteredRemoval(fallbackColumn, fallbackRow);
        }
        return;
    }

    if (fallbackColumn >= 0 && fallbackRow >= 0) {
        m_pendingAnchorFallbackModel = fallbackColumn < m_columns.size()
            ? m_columns[fallbackColumn].model
            : nullptr;
        m_pendingAnchorFallbackRow = fallbackRow;
    }
    m_anchorFilterRefreshTimer->start();
}

void BrowsePanel::preloadNeighborImagesForSelection()
{
    if (!m_imageLoader) {
        return;
    }

    m_remotePrefetchTimer.start();
    QSet<QString> seen;
    QStringList preloadPaths;
    // Preserve distance order so the single prefetch slot always works on the
    // nearest useful neighbor first. QSet::values() previously randomized ±1…3.
    for (int offset = 1; offset <= 3; ++offset) {
        for (const auto &col : m_columns) {
            if (!col.model) {
                continue;
            }

            // Only the anchor advances in row order during content navigation.
            if (m_selectionNavigationMode == SelectionNavigationMode::ContentMatch
                && col.model != m_columns[m_navigationAnchorColumn].model)
                continue;
            if (col.scrollIdle)
                continue;
            const QList<int> selectedIndices = col.model->selectedIndices();
            for (int currentIdx : selectedIndices) {
                const int prevIdx = currentIdx - offset;
                const int nextIdx = currentIdx + offset;

                if (nextIdx < col.model->imageCount()) {
                    const QString nextPath = col.model->imagePathAt(nextIdx);
                    if (!nextPath.isEmpty() && !seen.contains(nextPath)) {
                        seen.insert(nextPath);
                        preloadPaths.append(nextPath);
                    }
                }

                if (prevIdx >= 0) {
                    const QString prevPath = col.model->imagePathAt(prevIdx);
                    if (!prevPath.isEmpty() && !seen.contains(prevPath)) {
                        seen.insert(prevPath);
                        preloadPaths.append(prevPath);
                    }
                }
            }
        }
    }

    if (!preloadPaths.isEmpty()) {
        m_imageLoader->prefetchImages(preloadPaths);
    }
}

void BrowsePanel::onSearchScopeChanged()
{
    updateSearchScope();
    if (!m_fileNameFilterEdit->text().trimmed().isEmpty() || m_filterDebounceTimer->isActive()) {
        applyCurrentFilters();
    }
}

void BrowsePanel::updateSearchScope()
{
    QStringList names;
    int selectedColumn = 0;
    for (int i = 0; i < m_columns.size(); ++i) {
        const auto &col = m_columns.at(i);
        const QString name = tr("#%1   %2").arg(i + 1).arg(col.searchAction->data().toString());
        QString label = m_searchScopeButton->fontMetrics().elidedText(name, Qt::ElideMiddle, 300);
        col.searchAction->setText(label.replace('&', "&&"));
        if (col.searchAction->isChecked()) {
            selectedColumn = i + 1;
            names.append(name);
        }
    }

    m_allColumnsAction->setChecked(names.isEmpty());
    setFilterActive(m_searchScopeButton, !names.isEmpty());
    m_searchScopeButton->setEnabled(!m_columns.isEmpty());
    m_searchScopeButton->setText(names.isEmpty() ? tr("全部列")
        : names.size() == 1 ? tr("第 %1 列").arg(selectedColumn)
                            : tr("已选 %1 列").arg(names.size()));
    m_searchScopeButton->setToolTip(names.isEmpty() ? tr("选择要搜索文件名的列，可多选")
        : tr("在以下列中搜索文件名\n%1").arg(names.join('\n')));
}

QString BrowsePanel::fileNameFilterFor(const ColumnInfo &column) const
{
    return m_allColumnsAction->isChecked() || column.searchAction->isChecked()
        ? m_fileNameFilterEdit->text().trimmed() : QString();
}

void BrowsePanel::applyCurrentFilters()
{
    // Synchronous callers (category change, folder-ready, structural updates)
    // apply the current filename text too. Stop its pending timeout so it cannot
    // run a second identical pass and clear a selection made in the meantime.
    if (m_filterDebounceTimer) {
        m_filterDebounceTimer->stop();
    }
    if (m_anchorFilterRefreshTimer) {
        m_anchorFilterRefreshTimer->stop();
    }
    m_pendingAnchorFallbackModel.clear();
    m_pendingAnchorFallbackRow = -1;
    // Keep the current reference by path when refining a scoped search.
    // Filtering can change its row, or remove it altogether.
    const int anchorColumn = isContentMatching() && !hasActiveCategoryFilterAnchor()
        ? m_navigationAnchorColumn : -1;
    auto *referenceModel = anchorColumn >= 0 ? m_columns.at(anchorColumn).model : nullptr;
    const QString reference = referenceModel
        ? referenceModel->imagePathAt(primarySelectedIndex(referenceModel)) : QString();
    resetSelectionNavigationMode();

    const QString categoryFilter = currentCategoryFilter();
    if (hasActiveCategoryFilterAnchor()) {
        const auto &anchor = m_columns.at(m_categoryFilterAnchorColumn);
        anchor.model->setFilters(fileNameFilterFor(anchor), categoryFilter);

        // The all-column mode follows the visible anchor rows as before.
        // A scoped query must not hide matches in other columns via the anchor.
        const bool searchAll = m_allColumnsAction->isChecked();
        const auto anchorRows = anchor.model->matchingSourceRows(searchAll);

        for (int column = 0; column < m_columns.size(); ++column) {
            if (column == m_categoryFilterAnchorColumn) {
                continue;
            }
            const auto &col = m_columns.at(column);
            col.model->setFilters(searchAll ? QString() : fileNameFilterFor(col), QString(),
                                  matchedImagePathsForColumn(column, anchorRows), true);
        }
    } else {
        for (const auto &col : m_columns) {
            col.model->setFilters(fileNameFilterFor(col), categoryFilter);
        }
    }

    updateAllColumnProgressLabels();
    updateGlobalScanStatus();
    requestVisibleThumbnailsForAllColumns();
    if (referenceModel) {
        setSelectionNavigationMode(SelectionNavigationMode::ContentMatch, anchorColumn);
        clearSelection();
        const int row = referenceModel->indexOfImagePath(reference);
        if (row >= 0) {
            referenceModel->setSelected(row, true);
            startContentMatch();
            m_contentSelectionTimer.start();
        } else {
            emitSelectionChanged();
            resetSelectionNavigationMode();
        }
        return;
    }
    emitSelectionChanged();
}

QString BrowsePanel::currentCategoryFilter() const
{
    if (!m_categoryFilterCombo) {
        return QString();
    }

    return m_categoryFilterCombo->currentData().toString();
}

void BrowsePanel::updateAllColumnProgressLabels()
{
    for (int i = 0; i < m_columns.size(); ++i) {
        updateColumnProgressLabel(i);
    }
}

void BrowsePanel::setCategoryFilterAnchor(int column, FilterMatchMode mode)
{
    if (column < 0 || column >= m_columns.size()) {
        return;
    }

    m_categoryFilterAnchorColumn = column;
    m_categoryFilterMatchMode = mode;
}

void BrowsePanel::resetCategoryFilterAnchor()
{
    m_categoryFilterAnchorColumn = -1;
    m_categoryFilterMatchMode = FilterMatchMode::SameIndex;
}

bool BrowsePanel::hasActiveCategoryFilterAnchor() const
{
    return !currentCategoryFilter().isEmpty() &&
        m_categoryFilterAnchorColumn >= 0 &&
        m_categoryFilterAnchorColumn < m_columns.size() &&
        m_columns[m_categoryFilterAnchorColumn].model;
}

QSet<QString> BrowsePanel::matchedImagePathsForColumn(int column,
                                                      const QList<int> &anchorRows) const
{
    QSet<QString> paths;
    const ImageListModel *anchorModel = m_columns[m_categoryFilterAnchorColumn].model;
    const ImageListModel *targetModel = m_columns[column].model;

    paths.reserve(anchorRows.size());
    for (int sourceRow : anchorRows) {
        int targetSourceRow = sourceRow;
        if (m_categoryFilterMatchMode == FilterMatchMode::FileName) {
            targetSourceRow = findFileNameMatchSourceRow(column,
                                                         anchorModel->fileNameAtSourceRow(sourceRow));
        }

        const QString path = targetModel->imagePathAtSourceRow(targetSourceRow);
        if (!path.isEmpty()) {
            paths.insert(path);
        }
    }

    return paths;
}

int BrowsePanel::findFileNameMatchSourceRow(int column, const QString &targetFileName) const
{
    if (column < 0 || column >= m_columns.size() || !m_columns[column].model) {
        return -1;
    }

    const auto *model = m_columns[column].model;
    if (!m_fuzzyFileNameMatch) {
        return model->sourceIndexOfFileName(targetFileName);
    }

    // Exact matches dominate every fuzzy metric and are overwhelmingly common
    // across comparison folders. Take the O(1) index path before allocating the
    // dynamic-programming rows for a fuzzy search.
    const int exact = model->sourceIndexOfFileName(targetFileName);
    if (exact >= 0) {
        return exact;
    }

    ensureFileNameMatchIndex(column, true);
    return nearestFileNameMatch(m_columns[column].sourceFileNameMatchIndex,
                                targetFileName);
}

int BrowsePanel::findFileNameMatchIndex(int column, const QString &targetFileName) const
{
    if (column < 0 || column >= m_columns.size() || !m_columns[column].model) {
        return -1;
    }

    const auto *model = m_columns[column].model;
    if (!m_fuzzyFileNameMatch) {
        return model->indexOfFileName(targetFileName);
    }

    const int exact = model->indexOfFileName(targetFileName);
    if (exact >= 0) {
        return exact;
    }

    if (!model->hasActiveFilters()) {
        ensureFileNameMatchIndex(column, true);
        return nearestFileNameMatch(m_columns[column].sourceFileNameMatchIndex,
                                    targetFileName);
    }

    ensureFileNameMatchIndex(column, false);
    return nearestFileNameMatch(m_columns[column].visibleFileNameMatchIndex,
                                targetFileName);
}

void BrowsePanel::ensureFileNameMatchIndex(int column, bool sourceRows) const
{
    if (column < 0 || column >= m_columns.size() || !m_columns[column].model) {
        return;
    }

    const ImageListModel *model = m_columns[column].model;
    FileNameMatchIndex &index = sourceRows
        ? m_columns[column].sourceFileNameMatchIndex
        : m_columns[column].visibleFileNameMatchIndex;
    const int rowCount = sourceRows ? model->unfilteredImageCount()
                                    : model->imageCount();
    if (index.indexedRowCount == rowCount) {
        return;
    }

    index.nodes.clear();
    index.rowNames.clear();
    index.cachedRows.clear();
    index.maxDepth = 0;
    index.indexedRowCount = rowCount;
    if (rowCount <= 0) {
        return;
    }

    qsizetype characterCount = 0;
    index.rowNames.reserve(rowCount);
    for (int row = 0; row < rowCount; ++row) {
        const QString fileName = sourceRows ? model->fileNameAtSourceRow(row)
                                            : model->fileNameAt(row);
        characterCount += fileName.size();
        index.maxDepth = qMax(index.maxDepth, fileName.size());
        index.rowNames.append(fileName);
    }

    // One node per unique prefix is the upper bound. QString copies above are
    // implicit shares of the model strings, so the index owns no second copy of
    // the filename payloads.
    // Shared prefixes make the real node count far smaller than characterCount
    // for camera/export sequences. Reserve conservatively so a 100k-file folder
    // does not commit the theoretical worst case before we know it is needed.
    index.nodes.reserve(qMin(characterCount + 1,
                             qsizetype(rowCount) * 4 + 1));
    index.nodes.append(FileNameMatchIndex::Node{}); // root

    for (int row = 0; row < index.rowNames.size(); ++row) {
        int nodeIndex = 0;
        const QString &fileName = index.rowNames.at(row);
        for (const QChar character : fileName) {
            auto &node = index.nodes[nodeIndex];
            if (node.minTerminalRow < 0 || row < node.minTerminalRow) {
                node.minTerminalRow = row;
            }

            const auto edgeIt = std::lower_bound(
                node.children.cbegin(), node.children.cend(), character,
                [](const FileNameMatchIndex::Edge &edge, QChar value) {
                    return edge.character.unicode() < value.unicode();
                });
            const int edgePosition = static_cast<int>(
                std::distance(node.children.cbegin(), edgeIt));
            if (edgeIt != node.children.cend() &&
                edgeIt->character == character) {
                nodeIndex = edgeIt->child;
                continue;
            }

            const int childIndex = index.nodes.size();
            index.nodes.append(FileNameMatchIndex::Node{});
            // append() may reallocate the node vector, so reacquire the parent.
            index.nodes[nodeIndex].children.insert(
                edgePosition, FileNameMatchIndex::Edge{character, childIndex});
            nodeIndex = childIndex;
        }

        auto &terminal = index.nodes[nodeIndex];
        if (terminal.minTerminalRow < 0 || row < terminal.minTerminalRow) {
            terminal.minTerminalRow = row;
        }
        if (terminal.terminalRow < 0 || row < terminal.terminalRow) {
            terminal.terminalRow = row;
        }
    }

    index.cachedRows.reserve(qMin(rowCount, 8192));
}

int BrowsePanel::nearestFileNameMatch(FileNameMatchIndex &index,
                                      const QString &targetFileName) const
{
    const auto cached = index.cachedRows.constFind(targetFileName);
    if (cached != index.cachedRows.cend()) {
        return cached.value();
    }
    if (index.nodes.isEmpty() || index.rowNames.isEmpty()) {
        return -1;
    }

    // Seed the bound with a filename under the longest exact target prefix. The
    // subsequent trie walk is still exhaustive under the Levenshtein lower bound,
    // so this only changes speed, never the chosen row.
    int seedNode = 0;
    for (const QChar character : targetFileName) {
        const auto &children = index.nodes.at(seedNode).children;
        const auto edgeIt = std::lower_bound(
            children.cbegin(), children.cend(), character,
            [](const FileNameMatchIndex::Edge &edge, QChar value) {
                return edge.character.unicode() < value.unicode();
            });
        if (edgeIt == children.cend() || edgeIt->character != character) {
            break;
        }
        seedNode = edgeIt->child;
    }

    int bestRow = index.nodes.at(seedNode).minTerminalRow;
    if (bestRow < 0 || bestRow >= index.rowNames.size()) {
        bestRow = 0;
    }
    int bestDistance = levenshteinDistance(targetFileName,
                                           index.rowNames.at(bestRow));

    const int targetLength = targetFileName.size();
    const int requiredRows = index.maxDepth + 1;
    if (index.distanceRows.size() < requiredRows) {
        index.distanceRows.resize(requiredRows);
    }
    for (int depth = 0; depth < requiredRows; ++depth) {
        index.distanceRows[depth].resize(targetLength + 1);
    }
    auto &rootRow = index.distanceRows[0];
    for (int column = 0; column <= targetLength; ++column) {
        rootRow[column] = column;
    }

    auto visit = [&](auto &&self, int nodeIndex, int depth) -> void {
        const auto &node = index.nodes.at(nodeIndex);
        const auto &previous = index.distanceRows.at(depth);
        if (node.terminalRow >= 0) {
            const int distance = previous.at(targetLength);
            if (distance < bestDistance ||
                (distance == bestDistance && node.terminalRow < bestRow)) {
                bestDistance = distance;
                bestRow = node.terminalRow;
            }
        }

        auto visitEdge = [&](const FileNameMatchIndex::Edge &edge) {
            auto &current = index.distanceRows[depth + 1];
            current[0] = previous.at(0) + 1;
            int rowMinimum = current.at(0);
            for (int column = 1; column <= targetLength; ++column) {
                const int substitutionCost =
                    targetFileName.at(column - 1) == edge.character ? 0 : 1;
                current[column] = qMin(
                    qMin(current.at(column - 1) + 1,
                         previous.at(column) + 1),
                    previous.at(column - 1) + substitutionCost);
                rowMinimum = qMin(rowMinimum, current.at(column));
            }

            const int subtreeFirstRow = index.nodes.at(edge.child).minTerminalRow;
            if (rowMinimum < bestDistance ||
                (rowMinimum == bestDistance && subtreeFirstRow >= 0 &&
                 subtreeFirstRow < bestRow)) {
                self(self, edge.child, depth + 1);
            }
        };

        // Following the same-position character first usually establishes the
        // tight distance bound before visiting sibling branches.
        int matchingEdge = -1;
        if (depth < targetLength) {
            const QChar wanted = targetFileName.at(depth);
            const auto edgeIt = std::lower_bound(
                node.children.cbegin(), node.children.cend(), wanted,
                [](const FileNameMatchIndex::Edge &edge, QChar value) {
                    return edge.character.unicode() < value.unicode();
                });
            if (edgeIt != node.children.cend() && edgeIt->character == wanted) {
                matchingEdge = static_cast<int>(
                    std::distance(node.children.cbegin(), edgeIt));
                visitEdge(*edgeIt);
            }
        }
        for (int edgeIndex = 0; edgeIndex < node.children.size(); ++edgeIndex) {
            if (edgeIndex != matchingEdge) {
                visitEdge(node.children.at(edgeIndex));
            }
        }
    };

    visit(visit, 0, 0);

    // Repeated filter refreshes and navigation reuse results, but keep the cache
    // bounded independently of folder size.
    constexpr int kMaxCachedMatches = 8192;
    if (index.cachedRows.size() >= kMaxCachedMatches) {
        index.cachedRows.clear();
    }
    index.cachedRows.insert(targetFileName, bestRow);
    return bestRow;
}

void BrowsePanel::invalidateFileNameMatchIndexes(int column, bool sourceRowsChanged)
{
    if (column < 0 || column >= m_columns.size()) {
        return;
    }

    auto clearIndex = [](FileNameMatchIndex &index) {
        index.nodes.clear();
        index.rowNames.clear();
        index.cachedRows.clear();
        index.indexedRowCount = -1;
        index.maxDepth = 0;
    };

    clearIndex(m_columns[column].visibleFileNameMatchIndex);
    if (sourceRowsChanged) {
        clearIndex(m_columns[column].sourceFileNameMatchIndex);
    }
}

int BrowsePanel::levenshteinDistance(const QString &a, const QString &b)
{
    const int n = a.size();
    const int m = b.size();

    // Reuse the DP rows across candidate comparisons. Fuzzy matching scans many
    // filenames; allocating two vectors for every candidate dominated short-name
    // comparisons even when the edit-distance math itself was tiny.
    thread_local std::vector<int> prev;
    thread_local std::vector<int> curr;
    prev.resize(m + 1);
    curr.resize(m + 1);

    for (int j = 0; j <= m; ++j) {
        prev[j] = j;
    }

    for (int i = 1; i <= n; ++i) {
        curr[0] = i;
        for (int j = 1; j <= m; ++j) {
            const int cost = (a.at(i - 1) == b.at(j - 1)) ? 0 : 1;
            curr[j] = qMin(qMin(prev[j] + 1, curr[j - 1] + 1), prev[j - 1] + cost);
        }
        std::swap(prev, curr);
    }

    return prev[m];
}

int BrowsePanel::columnIndexForModel(const ImageListModel *model) const
{
    if (!model) {
        return -1;
    }

    for (int i = 0; i < m_columns.size(); ++i) {
        if (m_columns[i].model == model) {
            return i;
        }
    }

    return -1;
}

QAbstractItemDelegate *BrowsePanel::createVideoThumbnailDelegate(int colorIndex, QWidget *view)
{
    return new ThumbnailDelegate(colorIndex, nullptr, view, false);
}

QColor BrowsePanel::columnAccent(int index)
{
    return browseColor(index);
}

int BrowsePanel::fileNameMatchDistance(const QString &name, const QString &candidate)
{
    return levenshteinDistance(name, candidate);
}

void BrowsePanel::navigateNext()
{
    navigateSelection(+1);
}

void BrowsePanel::navigatePrevious()
{
    navigateSelection(-1);
}

void BrowsePanel::navigateSelection(int delta)
{
    m_remoteDirection = delta;
    bool anyChanged = false;
    if (m_selectionNavigationMode != SelectionNavigationMode::Independent) {
        anyChanged = navigateMatchedSelection(delta);
    } else {
        anyChanged = navigateIndependentSelection(delta);
    }

    if (anyChanged) {
        requestVisibleThumbnailsForAllColumns();
        if (isContentMatching())
            m_contentSelectionTimer.start();
        else
            emitSelectionChanged();
    }
}

bool BrowsePanel::navigateMatchedSelection(int delta)
{
    if (m_navigationAnchorColumn < 0 ||
        m_navigationAnchorColumn >= m_columns.size()) {
        resetSelectionNavigationMode();
        return navigateIndependentSelection(delta);
    }

    ColumnInfo &anchorCol = m_columns[m_navigationAnchorColumn];
    if (!anchorCol.model) {
        resetSelectionNavigationMode();
        return navigateIndependentSelection(delta);
    }

    const int currentIdx = primarySelectedIndex(anchorCol.model);
    if (currentIdx < 0) {
        resetSelectionNavigationMode();
        return navigateIndependentSelection(delta);
    }

    const int newAnchorIdx = currentIdx + delta;
    if (newAnchorIdx < 0 || newAnchorIdx >= anchorCol.model->imageCount()) {
        return false;
    }

    if (anchorCol.view) {
        anchorCol.view->scrollTo(anchorCol.model->index(newAnchorIdx),
                                 QAbstractItemView::PositionAtCenter);
    }
    if (m_selectionNavigationMode == SelectionNavigationMode::ContentMatch) {
        clearSelection();
        anchorCol.model->setSelected(newAnchorIdx, true);
        startContentMatch();
        return true;
    }

    const QString targetFileName = anchorCol.model->fileNameAt(newAnchorIdx);
    QList<int> matchedIndices(m_columns.size(), -1);
    matchedIndices[m_navigationAnchorColumn] = newAnchorIdx;

    for (int c = 0; c < m_columns.size(); ++c) {
        if (c == m_navigationAnchorColumn || !m_columns[c].model) {
            continue;
        }

        matchedIndices[c] = findFileNameMatchIndex(c, targetFileName);
    }

    clearSelection();
    for (int c = 0; c < m_columns.size(); ++c) {
        const int targetIdx = matchedIndices.value(c, -1);
        if (m_columns[c].model && targetIdx >= 0 &&
            targetIdx < m_columns[c].model->imageCount()) {
            m_columns[c].model->setSelected(targetIdx, true);
        }
    }

    alignColumnsToAnchor(m_navigationAnchorColumn, newAnchorIdx, matchedIndices);
    return true;
}

void BrowsePanel::startContentMatch()
{
    if (!isContentMatching() || m_filterDebounceTimer->isActive())
        return;

    m_remotePrefetchTimer.stop();
    const int anchor = m_navigationAnchorColumn;
    if (m_columns.size() < 2 || anchor < 0 || anchor >= m_columns.size()) {
        resetSelectionNavigationMode();
        return;
    }
    auto *model = m_columns[anchor].model;
    const int row = primarySelectedIndex(model);
    if (row < 0) {
        resetSelectionNavigationMode();
        return;
    }

    // A scan delivers rows in batches and sorts them at the end. folderReady
    // retries this search once all columns have their final candidate sets.
    for (const auto &col : std::as_const(m_columns)) {
        if (col.model->isLoading()) {
            m_contentMatcher->cancel();
            m_contentMatchStatus = tr("等待文件夹扫描完成后按内容匹配");
            updateGlobalScanStatus();
            return;
        }
    }

    QList<QStringList> candidates(m_columns.size());
    for (int i = 0; i < m_columns.size(); ++i) {
        if (i != anchor)
            candidates[i] = m_columns.at(i).model->imagePaths();
    }
    const QString reference = model->imagePathAt(row);
    m_contentMatchStatus = tr("正在按图片内容匹配…");
    updateGlobalScanStatus();
    m_contentMatcher->start(reference, candidates,
                            m_sshService ? m_sshService->backend() : nullptr,
                            remoteMatchImages(reference));
}

QHash<QString, QImage> BrowsePanel::remoteMatchImages(const QString &reference) const
{
    QHash<QString, QImage> remoteThumbnails;
    for (const auto &col : m_columns) {
        const auto *column = col.model;
        // Reuse the model's bounded display cache even when SSH original
        // caching is turned off. Workers never touch a live model or loader.
        if (SshPath::isSshPath(column->folderPath()))
            remoteThumbnails.insert(column->cachedThumbnails());
    }
    if (m_imageLoader && SshPath::isSshPath(reference) && !remoteThumbnails.contains(reference)) {
        auto image = m_imageLoader->getCachedThumbnail(reference);
        if (image.isNull())
            image = m_imageLoader->getCachedImage(reference);
        if (!image.isNull())
            remoteThumbnails.insert(reference, image);
    }
    return remoteThumbnails;
}

void BrowsePanel::applyContentMatches(const QStringList &matches)
{
    m_contentSelectionTimer.stop();
    const int anchor = m_navigationAnchorColumn;
    const int row = primarySelectedIndex(m_columns[anchor].model);
    QList<int> matchedIndices(m_columns.size(), -1);
    matchedIndices[anchor] = row;
    int count = 0;
    for (int i = 0; i < m_columns.size(); ++i) {
        if (i == anchor)
            continue;
        auto *model = m_columns[i].model;
        model->clearSelection();
        const int index = model->indexOfImagePath(matches.value(i));
        if (index >= 0) {
            model->setSelected(index, true);
            matchedIndices[i] = index;
            ++count;
        }
    }
    alignColumnsToAnchor(anchor, row, matchedIndices);
    const auto name = m_contentMatcher->strategy() == ImageMatchStrategy::ColorHistogram
        ? tr("颜色直方图") : tr("颜色与结构");
    m_contentMatchStatus = matches.isEmpty()
        ? tr("无法读取基准图，内容匹配失败")
        : tr("%1匹配完成，已匹配 %2 / %3 列").arg(name).arg(count).arg(m_columns.size() - 1);
    updateGlobalScanStatus();
    emitSelectionChanged();
    if (!matches.isEmpty())
        m_remotePrefetchTimer.start();
}

bool BrowsePanel::navigateIndependentSelection(int delta)
{
    bool anyChanged = false;
    for (int c = 0; c < m_columns.size(); ++c) {
        auto &col = m_columns[c];
        if (!col.model) {
            continue;
        }

        const int currentIdx = primarySelectedIndex(col.model);
        if (currentIdx < 0) {
            continue;
        }

        const int newIdx = currentIdx + delta;

        if (newIdx < 0 || newIdx >= col.model->imageCount()) {
            continue;
        }

        col.model->clearSelection();
        col.model->setSelected(newIdx, true);
        if (col.view) {
            col.view->scrollTo(col.model->index(newIdx), QAbstractItemView::PositionAtCenter);
        }
        anyChanged = true;
    }

    return anyChanged;
}

void BrowsePanel::setSelectionNavigationMode(SelectionNavigationMode mode, int anchorColumn)
{
    if (m_selectionNavigationMode == SelectionNavigationMode::ContentMatch) {
        m_contentMatcher->cancel();
        m_contentSelectionTimer.stop();
        m_remotePrefetchTimer.stop();
        m_contentMatchStatus.clear();
        updateGlobalScanStatus();
    }
    m_selectionNavigationMode = mode;
    m_navigationAnchorColumn = anchorColumn;
}

void BrowsePanel::resetSelectionNavigationMode()
{
    setSelectionNavigationMode(SelectionNavigationMode::Independent, -1);
}

void BrowsePanel::startInterleavedLoading()
{
    if (m_interleavedLoadTimer && m_interleavedLoadTimer->isActive()) {
        return;
    }

    if (!m_interleavedLoadTimer) {
        m_interleavedLoadTimer = new QTimer(this);
        m_interleavedLoadTimer->setInterval(0);
        connect(m_interleavedLoadTimer, &QTimer::timeout,
                this, &BrowsePanel::onInterleavedLoadTick);
    }

    m_interleavedLoadTimer->start();
}

void BrowsePanel::stopInterleavedLoading()
{
    if (m_interleavedLoadTimer) {
        m_interleavedLoadTimer->stop();
    }
}

void BrowsePanel::onInterleavedLoadTick()
{
    stopInterleavedLoading();
    m_columnsLayout->activate();
    requestVisibleThumbnailsForAllColumns();
}

QPair<int, int> BrowsePanel::visibleRangeForColumn(const ColumnInfo &column) const
{
    if (!column.view || !column.model || column.model->imageCount() <= 0) {
        return {0, -1};
    }

    const int scrollY = column.view->verticalScrollBar()->value();
    const int viewportH = column.view->viewport()->height();
    const int extent = qMax(1, rowExtent(column.view, m_metrics));
    const int firstVisible = qMax(0, scrollY / extent - 2);
    const int lastVisible = qMin(column.model->imageCount() - 1,
                                 (scrollY + viewportH) / extent + 3);
    return {firstVisible, lastVisible};
}

QPair<int, int> BrowsePanel::prefetchRangeForColumn(const ColumnInfo &column) const
{
    auto [firstVisible, lastVisible] = visibleRangeForColumn(column);
    if (lastVisible < firstVisible || !column.model) {
        return {0, -1};
    }

    const int visibleRows = lastVisible - firstVisible + 1;
    const int margin = column.scrollIdle ? 1 : qMax(kPrefetchMinimumRows, visibleRows * 3);
    return {
        qMax(0, firstVisible - margin),
        qMin(column.model->imageCount() - 1, lastVisible + margin)
    };
}

bool BrowsePanel::isColumnNearHorizontalViewport(const ColumnInfo &column) const
{
    if (!m_columnsScrollArea || !m_columnsScrollArea->viewport() ||
        !column.columnWidget || !column.columnWidget->isVisible()) {
        return false;
    }

    QWidget *viewport = m_columnsScrollArea->viewport();
    if (viewport->width() <= 0 || column.columnWidget->width() <= 0) {
        // Geometry has not settled yet (folder just added / headless test). Let
        // the first request through; a later layout/scroll pass will classify it.
        return true;
    }

    QRect nearRect = viewport->rect();
    // Retain one neighboring column on each side for instant horizontal scroll.
    const int margin = qMax(1, column.columnWidget->width());
    nearRect.adjust(-margin, 0, margin, 0);
    const QRect columnRect(column.columnWidget->mapTo(viewport, QPoint(0, 0)),
                           column.columnWidget->size());
    return nearRect.intersects(columnRect);
}

void BrowsePanel::refreshAllVisibleThumbnails()
{
    for (auto &column : m_columns) {
        if (column.model) {
            column.model->invalidateThumbnailCache();
        }
    }
    requestVisibleThumbnailsForAllColumns();
}

void BrowsePanel::requestVisibleThumbnailsForAllColumns()
{
    for (int i = 0; i < m_columns.size(); ++i) {
        ColumnInfo &column = m_columns[i];
        const bool active = isColumnNearHorizontalViewport(column);
        if (active) {
            if (column.model) {
                column.model->setThumbnailDeliveryEnabled(true);
            }
            column.horizontallyActive = true;
            requestThumbnailsForColumn(i);
            continue;
        }

        if (column.model) {
            // Also gate initial far columns: shared-loader broadcasts (including
            // duplicate folders/paths) must not repopulate a cache that this
            // horizontal virtualization pass just released.
            column.model->setThumbnailDeliveryEnabled(false);
        }
        if (column.horizontallyActive) {
            // Models own their display LRU in addition to ImageLoader's shared
            // cache. Release both it and the delegate's scaled-cover cache once a
            // column moves more than one column beyond the horizontal viewport.
            if (column.view) {
                if (auto *delegate = dynamic_cast<ThumbnailDelegate *>(
                        column.view->itemDelegate())) {
                    delegate->clearCoverCache();
                }
            }
            column.horizontallyActive = false;
        }
    }

    cancelStaleThumbnailRequests();
}

void BrowsePanel::cancelStaleThumbnailRequests()
{
    if (!m_imageLoader) {
        return;
    }
    QSet<QString> keep = aggregateVisiblePaths();
    if (keep == m_lastCancelKeepSet) {
        // Same visible+prefetch set as last time: re-filtering the loader's
        // queues would keep exactly the same entries and only churn the
        // cancellation generation (forcing in-flight workers to re-check the
        // identical keep-set under a mutex). Skip it.
        return;
    }
    m_lastCancelKeepSet = keep;
    m_imageLoader->cancelThumbnailRequestsExcept(keep);
}

void BrowsePanel::scheduleThumbnailRequest(int columnIndex, int delayMs)
{
    if (columnIndex < 0 || columnIndex >= m_columns.size()) {
        return;
    }

    auto &col = m_columns[columnIndex];
    if (!col.model || !col.view || col.thumbnailRequestScheduled) {
        return;
    }

    col.thumbnailRequestScheduled = true;
    QPointer<ImageListModel> modelPtr = col.model;
    QTimer::singleShot(qMax(0, delayMs), this, [this, modelPtr]() {
        if (!modelPtr) {
            return;
        }
        const int currentIndex = columnIndexForModel(modelPtr);
        if (currentIndex < 0) {
            return;
        }
        m_columns[currentIndex].thumbnailRequestScheduled = false;
        requestThumbnailsForColumn(currentIndex);
        cancelStaleThumbnailRequests();
    });
}

void BrowsePanel::requestThumbnailsForColumn(int columnIndex)
{
    if (columnIndex < 0 || columnIndex >= m_columns.size()) {
        return;
    }

    auto &col = m_columns[columnIndex];
    if (!col.model || !col.view || col.model->imageCount() <= 0) {
        return;
    }
    if (!isColumnNearHorizontalViewport(col)) {
        return;
    }

    if (col.scrollIdle && col.scrollIdle->isActive())
        return;
    auto [firstVisible, lastVisible] = visibleRangeForColumn(col);
    if (lastVisible < firstVisible) {
        return;
    }
    auto [firstPrefetch, lastPrefetch] = prefetchRangeForColumn(col);

    // On-screen rows at visible priority so they win the bounded decode pool;
    // the off-screen prefetch margins at prefetch priority so a large margin
    // (or a fast scroll) can't starve what the user is actually looking at.
    // The same set of thumbnails is still requested — only their priority
    // differs — and an item bumped from prefetch into view is re-requested at
    // visible priority (ImageLoader upgrades the pending entry).
    col.model->loadThumbnailsForRange(firstVisible, lastVisible, /*prefetchPriority=*/false);
    if (firstPrefetch < firstVisible) {
        col.model->loadThumbnailsForRange(firstPrefetch, firstVisible - 1, /*prefetchPriority=*/true);
    }
    if (lastPrefetch > lastVisible) {
        col.model->loadThumbnailsForRange(lastVisible + 1, lastPrefetch, /*prefetchPriority=*/true);
    }
}

QSet<QString> BrowsePanel::aggregateVisiblePaths() const
{
    QSet<QString> visiblePaths;
    for (const auto &col : m_columns) {
        if (!col.model || !col.view || col.model->imageCount() <= 0) {
            continue;
        }
        if (!isColumnNearHorizontalViewport(col)) {
            continue;
        }
        if (col.scrollIdle && col.scrollIdle->isActive())
            continue;
        auto [firstVisible, lastVisible] = prefetchRangeForColumn(col);
        for (int i = firstVisible; i <= lastVisible; ++i) {
            const QString path = col.model->imagePathAt(i);
            if (!path.isEmpty()) {
                visiblePaths.insert(path);
            }
        }
    }
    return visiblePaths;
}

void BrowsePanel::updateColumnProgressLabel(int columnIndex)
{
    if (columnIndex < 0 || columnIndex >= m_columns.size()) {
        return;
    }

    auto &col = m_columns[columnIndex];
    if (!col.progressLabel) {
        return;
    }

    if (col.scanFinished && col.model && !col.model->lastScanError().isEmpty()) {
        const QString errText = tr("读取失败：%1").arg(col.model->lastScanError());
        col.progressLabel->setText(errText);
        col.progressLabel->setToolTip(errText);
        return;
    }
    if (col.scanFinished && !col.requestedFileName.isEmpty()) {
        const QString missing = tr("未找到图片 %1").arg(col.requestedFileName);
        col.progressLabel->setText(missing);
        col.progressLabel->setToolTip(missing);
        return;
    }

    const int visibleCount = col.model ? col.model->imageCount() : col.discoveredCount;
    const int totalCount = col.model
        ? qMax(col.discoveredCount, col.model->unfilteredImageCount())
        : col.discoveredCount;
    const bool filtered = col.model && col.model->hasActiveFilters();
    const QString countText = filtered
        ? tr("%1 / %2 个文件").arg(visibleCount).arg(totalCount)
        : tr("%1 个文件").arg(totalCount);

    const QString progressText = col.scanFinished ? countText : tr("%1，扫描中").arg(countText);
    col.progressLabel->setText(progressText);
    col.progressLabel->setToolTip(progressText);
}

void BrowsePanel::updateGlobalScanStatus()
{
    int discoveredTotal = 0;
    int visibleTotal = 0;
    int scanningCount = 0;
    bool filtersActive = false;
    for (const auto &col : m_columns) {
        const int totalCount = col.model
            ? qMax(col.discoveredCount, col.model->unfilteredImageCount())
            : col.discoveredCount;
        discoveredTotal += totalCount;
        visibleTotal += col.model ? col.model->imageCount() : totalCount;
        filtersActive = filtersActive || (col.model && col.model->hasActiveFilters());
        if (!col.scanFinished) {
            ++scanningCount;
        }
    }

    QString statusText;
    if (!m_contentMatchStatus.isEmpty()) {
        statusText = m_contentMatchStatus;
    } else if (m_columns.isEmpty()) {
        statusText = tr("等待添加文件夹");
    } else if (scanningCount > 0) {
        statusText = tr("正在扫描 %1 个文件夹，已找到 %2 张图片")
                         .arg(scanningCount).arg(discoveredTotal);
    } else if (filtersActive) {
        statusText = tr("筛选后显示 %1 / %2 张图片")
                         .arg(visibleTotal).arg(discoveredTotal);
    } else {
        statusText = tr("扫描完成，共 %1 张图片").arg(discoveredTotal);
    }

    if (m_scanStatusLabel) {
        m_scanStatusLabel->setText(statusText);
        m_scanStatusLabel->setToolTip(statusText);
    }
    emit scanStatusChanged(statusText);
}
