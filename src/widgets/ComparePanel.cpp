#include "ComparePanel.h"
#include "FlowLayout.h"
#include "ImageContextMenu.h"
#include "ZoomableImageWidget.h"
#include "services/ComparisonImageComposer.h"
#include "services/ImageComparer.h"
#include "services/ImageLoader.h"
#include "services/ImageMarkManager.h"
#include "services/SettingsManager.h"
#include "services/SshService.h"
#include "styles/FluentStyle.h"
#include "models/CompareSession.h"
#include "utils/ImageUtils.h"
#include "utils/SshTypes.h"

#include <QClipboard>
#include <QGridLayout>
#include <QGuiApplication>
#include <QVBoxLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QPainter>
#include <QSlider>
#include <QToolBar>
#include <QAction>
#include <QScrollArea>
#include <QDir>
#include <QFileInfo>
#include <QPushButton>
#include <QCheckBox>
#include <QDataStream>
#include <QDrag>
#include <QDragEnterEvent>
#include <QDragMoveEvent>
#include <QDropEvent>
#include <QEvent>
#include <QIODevice>
#include <QKeyEvent>
#include <QKeySequence>
#include <QApplication>
#include <QMimeData>
#include <QSet>
#include <QSizePolicy>
#include <QInputDialog>
#include <QLineEdit>
#include <QSignalBlocker>
#include <QTimer>
#include <QFutureWatcher>
#include <QFont>
#include <QPointer>
#include <QtConcurrent>
#include <cmath>
#include <utility>

namespace
{
const QColor kCompareColors[] = {
    QColor(0x18, 0x6F, 0xD7),
    QColor(0x22, 0x8A, 0x46),
    QColor(0xF7, 0x73, 0x13),
    QColor(0x74, 0x55, 0xC8),
    QColor(0x0F, 0x7B, 0x93),
    QColor(0xC5, 0x0F, 0x1F)
};
const int kCompareColorCount = sizeof(kCompareColors) / sizeof(kCompareColors[0]);
const char kFolderOrderMimeType[] = "application/x-eplayer-folder-index";

QColor compareColor(int index)
{
    return kCompareColors[qMax(0, index) % kCompareColorCount];
}

QString colorStyle(const QColor &color)
{
    return color.name(QColor::HexRgb);
}

QString compareCellContainerStyle(bool current)
{
    return QStringLiteral(
        "QWidget#compareCellContainer { background-color: palette(base); "
        "border: 2px solid %1; border-radius: 8px; }")
        .arg(current ? QStringLiteral("#0078D4") : QStringLiteral("transparent"));
}

QString headerIconButtonStyle()
{
    return QStringLiteral(
        "QPushButton {"
        "  border: 1px solid transparent;"
        "  border-radius: 5px;"
        "  background-color: transparent;"
        "  color: palette(button-text);"
        "  font-weight: 600;"
        "  padding: 0px;"
        "}"
        "QPushButton:hover {"
        "  background-color: palette(alternate-base);"
        "  border-color: palette(dark);"
        "  color: palette(window-text);"
        "}"
        "QPushButton:pressed {"
        "  background-color: palette(midlight);"
        "  border-color: #0078D4;"
        "  color: palette(link);"
        "}");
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

class ElidingTwoLineLabel final : public QLabel
{
public:
    explicit ElidingTwoLineLabel(const QString &text, QWidget *parent = nullptr)
        : QLabel(text, parent)
    {
        setTextFormat(Qt::PlainText);
        setMinimumWidth(0);
        setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);
    }

    QSize sizeHint() const override
    {
        const QFontMetrics fm(font());
        const QMargins m = contentsMargins();
        const int lineHeight = fm.height();
        return QSize(0, lineHeight * 2 + 2 + m.top() + m.bottom());
    }

    QSize minimumSizeHint() const override
    {
        return sizeHint();
    }

protected:
    void paintEvent(QPaintEvent * /*event*/) override
    {
        QPainter painter(this);
        painter.setRenderHint(QPainter::TextAntialiasing, true);

        const QRect r = contentsRect();
        if (r.width() <= 0 || r.height() <= 0) {
            return;
        }

        const QStringList lines = text().split(QLatin1Char('\n'));
        const QFontMetrics fm(font());
        const int lineHeight = fm.height();

        if (!lines.isEmpty()) {
            const QRect firstRect(r.x(), r.y(), r.width(), lineHeight);
            painter.setPen(palette().color(QPalette::WindowText));
            painter.setFont(font());
            painter.drawText(firstRect, Qt::AlignLeft | Qt::AlignVCenter,
                             fm.elidedText(lines.at(0), Qt::ElideMiddle, r.width()));
        }
        if (lines.size() > 1) {
            const QRect secondRect(r.x(), r.y() + lineHeight + 2, r.width(), lineHeight);
            painter.setPen(palette().color(QPalette::ButtonText));
            painter.setFont(font());
            painter.drawText(secondRect, Qt::AlignLeft | Qt::AlignVCenter,
                             fm.elidedText(lines.at(1), Qt::ElideRight, r.width()));
        }
    }
};

// Places compare target buttons on the left and mark buttons on the right on a
// single row when wide enough, and cleanly stacks them into two compact rows
// when narrow (instead of squeezing compare buttons into a tall 1-column stack).
class ResponsiveControlsLayout final : public QLayout
{
public:
    ResponsiveControlsLayout(QWidget *compareContainer,
                             QWidget *markContainer,
                             int hSpacing = 8,
                             int vSpacing = 4)
        : m_compareWidget(compareContainer)
        , m_markWidget(markContainer)
        , m_hSpace(hSpacing)
        , m_vSpace(vSpacing)
    {
        setContentsMargins(0, 0, 0, 0);
        if (compareContainer) {
            addWidget(compareContainer);
        }
        if (markContainer) {
            addWidget(markContainer);
        }
    }

    ~ResponsiveControlsLayout() override
    {
        while (QLayoutItem *item = takeAt(0)) {
            delete item;
        }
    }

    void addItem(QLayoutItem *item) override
    {
        if (item) {
            m_items.append(item);
        }
    }

    int count() const override { return m_items.size(); }

    QLayoutItem *itemAt(int index) const override
    {
        return m_items.value(index, nullptr);
    }

    QLayoutItem *takeAt(int index) override
    {
        if (index < 0 || index >= m_items.size()) {
            return nullptr;
        }
        return m_items.takeAt(index);
    }

    bool hasHeightForWidth() const override { return true; }
    int heightForWidth(int width) const override { return doLayout(QRect(0, 0, width, 0), true); }

    QSize sizeHint() const override
    {
        const QSize markSz = markSizeHint();
        const int compareW = compareSingleRowWidth();
        const int h = qMax(markSz.height(), compareSingleLineHeight());
        return QSize(compareW + (markSz.width() > 0 ? m_hSpace + markSz.width() : 0), h);
    }

    QSize minimumSize() const override
    {
        const QSize markSz = markSizeHint();
        return QSize(qMin(markSz.width(), 160), qMax(22, markSz.height()));
    }

    void setGeometry(const QRect &rect) override
    {
        QLayout::setGeometry(rect);
        doLayout(rect, false);
    }

private:
    QLayoutItem *itemFor(const QWidget *widget) const
    {
        if (!widget) {
            return nullptr;
        }
        for (QLayoutItem *item : m_items) {
            if (item && item->widget() == widget) {
                return item;
            }
        }
        return nullptr;
    }

    QSize markSizeHint() const
    {
        QLayoutItem *markItem = itemFor(m_markWidget);
        if (!markItem || !m_markWidget || m_markWidget->isHidden()) {
            return QSize(0, 0);
        }
        return markItem->sizeHint();
    }

    int compareSingleRowWidth() const
    {
        if (!itemFor(m_compareWidget) || !m_compareWidget) {
            return 0;
        }
        QLayout *inner = m_compareWidget->layout();
        if (!inner || inner->count() == 0) {
            return 0;
        }
        int total = 0;
        for (int i = 0; i < inner->count(); ++i) {
            if (QLayoutItem *child = inner->itemAt(i)) {
                total += child->sizeHint().width();
            }
        }
        total += qMax(0, inner->count() - 1) * 3;
        return total;
    }

    int compareSingleLineHeight() const
    {
        if (!itemFor(m_compareWidget) || !m_compareWidget) {
            return 0;
        }
        QLayout *inner = m_compareWidget->layout();
        if (!inner || inner->count() == 0) {
            return 0;
        }
        int maxH = 0;
        for (int i = 0; i < inner->count(); ++i) {
            if (QLayoutItem *child = inner->itemAt(i)) {
                maxH = qMax(maxH, child->sizeHint().height());
            }
        }
        return maxH;
    }

    int compareHeightForWidth(int width) const
    {
        QLayoutItem *compareItem = itemFor(m_compareWidget);
        if (!compareItem) {
            return 0;
        }
        if (compareItem->hasHeightForWidth()) {
            return compareItem->heightForWidth(qMax(1, width));
        }
        return compareItem->sizeHint().height();
    }

    int doLayout(const QRect &rect, bool testOnly) const
    {
        QLayoutItem *compareItem = itemFor(m_compareWidget);
        QLayoutItem *markItem = itemFor(m_markWidget);
        const QSize markSz = markSizeHint();
        const bool showMark = markItem != nullptr && markSz.width() > 0 && markSz.height() > 0;

        // Query FlowLayout directly for the candidate single-row width so the
        // outer layout's single-row vs stacked decision never disagrees with
        // FlowLayout's own wrapping threshold by even 1px.
        const int singleRowCompareWidth = showMark
            ? qMax(0, rect.width() - markSz.width() - m_hSpace)
            : rect.width();
        const int singleLineH = compareSingleLineHeight();
        const int compareHAtSingleRow = (singleRowCompareWidth > 0)
            ? compareHeightForWidth(singleRowCompareWidth)
            : (singleLineH + 1);
        const bool singleRow = !showMark
            || (singleLineH == 0)
            || (singleRowCompareWidth > 0 && compareHAtSingleRow <= singleLineH);

        if (singleRow) {
            const int compareH = (singleLineH > 0) ? compareHAtSingleRow : 0;
            const int rowH = qMax(compareH, markSz.height());
            if (!testOnly) {
                if (compareItem) {
                    compareItem->setGeometry(QRect(rect.x(), rect.y(), singleRowCompareWidth, rowH));
                }
                if (showMark) {
                    const int markY = rect.y() + (rowH - markSz.height()) / 2;
                    markItem->setGeometry(QRect(rect.right() - markSz.width() + 1, markY,
                                                markSz.width(), markSz.height()));
                }
            }
            return rowH;
        }

        // Stacked compact layout: compare buttons stay horizontal across full width,
        // mark buttons sit neatly right-aligned on the second row.
        const int compareH = compareHeightForWidth(rect.width());
        const int secondY = rect.y() + (compareH > 0 ? compareH + m_vSpace : 0);
        if (!testOnly) {
            if (compareItem) {
                compareItem->setGeometry(QRect(rect.x(), rect.y(), rect.width(), compareH));
            }
            if (showMark) {
                const int markX = rect.x() + qMax(0, rect.width() - markSz.width());
                markItem->setGeometry(QRect(markX, secondY, markSz.width(), markSz.height()));
            }
        }
        return (compareH > 0 ? compareH + m_vSpace : 0) + markSz.height();
    }

    QWidget *m_compareWidget = nullptr;
    QWidget *m_markWidget = nullptr;
    QList<QLayoutItem *> m_items;
    int m_hSpace = 8;
    int m_vSpace = 4;
};
}

ComparePanel::ComparePanel(CompareSession *session,
                           SettingsManager *settingsManager,
                           ImageLoader *imageLoader,
                           QWidget *parent)
    : QWidget(parent)
    , m_session(session)
    , m_imageLoader(imageLoader)
    , m_resizePool(std::make_unique<QThreadPool>())
    , m_settingsManager(settingsManager)
{
    if (m_settingsManager) {
        m_threshold = m_settingsManager->comparisonThreshold();
        m_resizeToFirstImageEnabled = m_settingsManager->resizeToFirstImageEnabled();
        m_reverseSwapDirectionEnabled = m_settingsManager->reverseSwapDirectionEnabled();
        m_imageNameOverlayEnabled = m_settingsManager->imageNameOverlayEnabled();
    }
    setupUi();

    // Smooth resize-to-largest resampling is CPU-heavy at 4K/8K. Two workers let
    // neighboring cells prepare in parallel without competing with the loader's
    // full-image pool or flooding memory with one task per comparison cell.
    m_resizePool->setMaxThreadCount(2);
    m_resizePool->setExpiryTimeout(30000);

    m_toleranceRefreshTimer = new QTimer(this);
    m_toleranceRefreshTimer->setSingleShot(true);
    m_toleranceRefreshTimer->setInterval(75);
    connect(m_toleranceRefreshTimer, &QTimer::timeout, this, [this]() {
        for (int i = 0; i < m_cells.size(); ++i) {
            if (m_cells[i].showingToleranceMap &&
                m_cells[i].toleranceSourceIndex >= 0) {
                showToleranceMap(m_cells[i].toleranceSourceIndex, i);
            }
        }
    });

    // Make the panel focusable for keyboard navigation
    setFocusPolicy(Qt::StrongFocus);

    connect(m_session, &CompareSession::folderAdded,
            this, &ComparePanel::onFolderAdded);
    connect(m_session, &CompareSession::folderRemoved,
            this, &ComparePanel::onFolderRemoved);
    connect(m_session, &CompareSession::foldersSwapped,
            this, &ComparePanel::onFoldersSwapped);
    connect(m_session, &CompareSession::cleared,
            this, &ComparePanel::onSessionCleared);

    if (m_imageLoader) {
        connect(m_imageLoader, &ImageLoader::imageReady,
                this, &ComparePanel::onImageReady);
        connect(m_imageLoader, &ImageLoader::thumbnailReady,
                this, &ComparePanel::onThumbnailReady);
    }
}

ComparePanel::~ComparePanel()
{
    if (m_toleranceRefreshTimer) {
        m_toleranceRefreshTimer->stop();
    }
    if (m_copyFeedbackTimer) {
        m_copyFeedbackTimer->stop();
    }
    for (ImageCell &cell : m_cells) {
        cancelToleranceWatcher(cell);
        cancelResizeWatcher(cell);
    }
    if (m_resizePool) {
        m_resizePool->clear();
        // Smooth scaling is CPU-local but can still take a long time for a
        // malformed/huge image. Tasks capture only QImage values and a shared
        // cancel flag, so keep panel teardown bounded if a worker cannot stop.
        if (!m_resizePool->waitForDone(2000)) {
            m_resizePool.release();
        }
    }
}

void ComparePanel::setImageMarkManager(ImageMarkManager *manager)
{
    if (m_markManager) {
        disconnect(m_markManager, nullptr, this, nullptr);
    }

    m_markManager = manager;

    if (m_markManager) {
        connect(m_markManager, &ImageMarkManager::markChanged,
                this, &ComparePanel::onMarkChanged);
        connect(m_markManager, &ImageMarkManager::folderLoaded,
                this, [this](const QString &folderPath) {
            for (int i = 0; i < m_cells.size(); ++i) {
                if (ImageMarkManager::normalizeFolderPath(m_cells[i].folderPath) == folderPath) {
                    updateMarkButtonsForCell(i);
                }
            }
        });
        for (const QString &folderPath : m_session->folders()) {
            m_markManager->loadFolderAsync(folderPath);
        }
    }

    for (int i = 0; i < m_cells.size(); ++i) {
        setupMarkButtonsForCell(i);
        updateMarkButtonsForCell(i);
    }
}

void ComparePanel::setSshService(SshService *sshService)
{
    m_sshService = sshService;
    const auto backend = m_sshService ? m_sshService->backend() : std::shared_ptr<SshBackend>{};
    for (auto &cell : m_cells) {
        if (cell.imageWidget) {
            cell.imageWidget->setSshBackend(backend);
        }
    }
}

void ComparePanel::setControlsVisible(bool visible)
{
    if (m_toolBar) {
        m_toolBar->setVisible(visible);
    }
}

void ComparePanel::setImageOnly(bool enabled)
{
    m_imageOnly = enabled;
    const int margin = enabled ? 0 : 16;
    layout()->setContentsMargins(margin, margin, margin, margin);
    m_gridLayout->setSpacing(enabled ? 4 : 8);
    for (int i = 0; i < m_cells.size(); ++i) {
        auto &cell = m_cells[i];
        cell.headerWidget->setVisible(!enabled);
        const int minimum = enabled ? 0 : 200;
        cell.imageContainer->setMinimumSize(minimum, minimum);
        cell.imageWidget->setMinimumSize(minimum, minimum);
        updateImageNameOverlay(i);
    }
}

void ComparePanel::setMagnifierEnabled(bool enabled)
{
    m_magnifierEnabled = enabled;
    if (!enabled) {
        clearMagnifierAnchor();
    }
    for (const auto &cell : m_cells) {
        cell.imageWidget->setMagnifierEnabled(enabled);
    }
}

void ComparePanel::setMagnifierParameters(double magnification, double size)
{
    m_magnification = magnification;
    m_magnifierSize = size;
    for (const auto &cell : m_cells) {
        cell.imageWidget->setMagnifierParameters(magnification, size);
    }
}

void ComparePanel::setMagnifierAnchor(std::optional<QPointF> anchor)
{
    if (anchor) {
        m_lastMagnifierAnchor = anchor;
    }
    if (m_magnifierAnchor == anchor) {
        return;
    }
    m_magnifierAnchor = anchor;
    for (const auto &cell : m_cells) {
        cell.imageWidget->setMagnifierAnchor(anchor);
    }
}

void ComparePanel::clearMagnifierAnchor()
{
    m_magnifierSource = nullptr;
    m_lastMagnifierAnchor.reset();
    setMagnifierAnchor(std::nullopt);
}

void ComparePanel::setImageInformationVisible(bool visible)
{
    m_imageInformationVisible = visible;
    for (const auto &cell : m_cells) {
        cell.imageWidget->setImageInformationVisible(visible);
    }
}

int ComparePanel::cellRotation(int cellIndex) const
{
    if (cellIndex < 0 || cellIndex >= m_cells.size()) {
        return 0;
    }
    return m_cells.at(cellIndex).rotationDegrees;
}

QImage ComparePanel::buildComparisonImage() const
{
    if (m_cells.isEmpty()) {
        return QImage();
    }

    QList<ComparisonImageComposer::CellItem> items;
    items.reserve(m_cells.size());

    for (int i = 0; i < m_cells.size(); ++i) {
        const ImageCell &cell = m_cells.at(i);
        ComparisonImageComposer::CellItem item;
        item.index = i + 1;
        item.badgeColor = compareColor(i);
        item.gridName = cellDisplayName(i);
        item.fileName = cell.imagePath.isEmpty()
            ? QString()
            : QFileInfo(cell.imagePath).fileName();
        item.placeholderText = tr("未选择图片");

        const QImage assignedImage = imageForCompare(i);
        const QImage displayedImage = cell.imageWidget ? cell.imageWidget->image() : QImage();
        // Use the tolerance map when actively displayed; otherwise always use
        // this cell's own assigned image so a transient swap preview never
        // pairs another cell's pixels with this cell's filename.
        if (cell.showingToleranceMap && !displayedImage.isNull()) {
            item.image = displayedImage;
        } else {
            item.image = assignedImage;
        }

        if (!item.image.isNull() && cell.imageWidget && !displayedImage.isNull()) {
            // Preserve the last inspected area when the mouse moves to the copy button.
            if (m_lastMagnifierAnchor) {
                item.magnifierImage = cell.imageWidget->renderMagnifier(
                    item.image, *m_lastMagnifierAnchor, item.magnifierFrame);
            }
            const QRectF widgetVisibleRect = cell.imageWidget->visibleImageRect();
            if (widgetVisibleRect.isValid() && !widgetVisibleRect.isEmpty()) {
                if (displayedImage.size() == item.image.size()) {
                    item.visibleSourceRect = widgetVisibleRect;
                } else if (displayedImage.width() > 0 && displayedImage.height() > 0) {
                    const double sx = static_cast<double>(item.image.width()) / displayedImage.width();
                    const double sy = static_cast<double>(item.image.height()) / displayedImage.height();
                    item.visibleSourceRect = QRectF(widgetVisibleRect.x() * sx,
                                                    widgetVisibleRect.y() * sy,
                                                    widgetVisibleRect.width() * sx,
                                                    widgetVisibleRect.height() * sy);
                }
            }
        }

        items.append(item);
    }

    return ComparisonImageComposer::compose(items);
}

bool ComparePanel::copyComparisonImageToClipboard()
{
    finishKeyboardComparePreview();

    const QImage composite = buildComparisonImage();
    bool copied = false;
    if (!composite.isNull()) {
        if (QClipboard *clipboard = QGuiApplication::clipboard()) {
            clipboard->setImage(composite);
            copied = true;
        }
    }

    if (m_copyComparisonAction) {
        m_copyComparisonAction->setText(
            copied ? tr("✓ 已复制") : tr("无可复制图片"));
        if (m_copyFeedbackTimer) {
            m_copyFeedbackTimer->start(1500);
        }
    }

    emit comparisonImageCopied(copied);
    return copied;
}

void ComparePanel::setCompareMode(CompareMode mode)
{
    if (m_compareMode == mode) {
        if (m_modeAction) {
            m_modeAction->setChecked(mode == ToleranceMode);
        }
        if (m_thresholdContainer) {
            m_thresholdContainer->setVisible(mode == ToleranceMode && m_toolBar && m_toolBar->isVisible());
        }
        return;
    }

    m_compareMode = mode;

    if (m_modeAction) {
        m_modeAction->setText(mode == ToleranceMode ? tr("容差图") : tr("交换"));
        m_modeAction->setChecked(mode == ToleranceMode);
    }
    if (m_thresholdContainer) {
        m_thresholdContainer->setVisible(mode == ToleranceMode && m_toolBar && m_toolBar->isVisible());
    }

    if (mode == SwapMode) {
        for (int i = 0; i < m_cells.size(); ++i) {
            if (m_cells[i].showingToleranceMap) {
                showOriginalImage(i);
            }
        }
    }

    emit compareModeChanged(mode);
}

void ComparePanel::setComparisonThreshold(int value)
{
    const int clamped = qBound(0, value, 255);
    if (m_threshold == clamped) {
        if (m_thresholdSlider && m_thresholdSlider->value() != clamped) {
            const QSignalBlocker blocker(m_thresholdSlider);
            m_thresholdSlider->setValue(clamped);
        }
        if (m_thresholdValueLabel) {
            m_thresholdValueLabel->setText(QString::number(clamped));
        }
        return;
    }

    m_threshold = clamped;

    if (m_thresholdSlider && m_thresholdSlider->value() != clamped) {
        const QSignalBlocker blocker(m_thresholdSlider);
        m_thresholdSlider->setValue(clamped);
    }
    if (m_thresholdValueLabel) {
        m_thresholdValueLabel->setText(QString::number(clamped));
    }

    if (m_settingsManager) {
        m_settingsManager->setComparisonThreshold(clamped);
    }

    // A slider drag can deliver dozens of values per second. Regenerate only for
    // the settled value; the label/settings still update immediately.
    if (m_toleranceRefreshTimer) {
        m_toleranceRefreshTimer->start();
    }

    emit comparisonThresholdChanged(clamped);
}

void ComparePanel::setResizeToFirstImageEnabled(bool enabled)
{
    if (m_resizeToFirstImageEnabled == enabled) {
        if (m_resizeToFirstImageCheckBox && m_resizeToFirstImageCheckBox->isChecked() != enabled) {
            const QSignalBlocker blocker(m_resizeToFirstImageCheckBox);
            m_resizeToFirstImageCheckBox->setChecked(enabled);
        }
        return;
    }

    m_resizeToFirstImageEnabled = enabled;

    if (m_resizeToFirstImageCheckBox && m_resizeToFirstImageCheckBox->isChecked() != enabled) {
        const QSignalBlocker blocker(m_resizeToFirstImageCheckBox);
        m_resizeToFirstImageCheckBox->setChecked(enabled);
    }

    if (m_settingsManager) {
        m_settingsManager->setResizeToFirstImageEnabled(enabled);
    }

    for (int i = 0; i < m_cells.size(); ++i) {
        cancelResizeWatcher(m_cells[i]);
        invalidateResizedCompareImage(m_cells[i]);
        m_cells[i].cachedToleranceImage = QImage();
        if (m_cells[i].showingToleranceMap && m_cells[i].toleranceSourceIndex >= 0) {
            showToleranceMap(m_cells[i].toleranceSourceIndex, i);
        } else if (m_cells[i].hasImage) {
            showOriginalImage(i);
        }
    }

    emit resizeToFirstImageChanged(enabled);
}

void ComparePanel::setReverseSwapDirectionEnabled(bool enabled)
{
    if (m_reverseSwapDirectionEnabled == enabled) {
        return;
    }

    finishKeyboardComparePreview();
    m_reverseSwapDirectionEnabled = enabled;

    if (m_settingsManager) {
        m_settingsManager->setReverseSwapDirectionEnabled(enabled);
    }

    emit reverseSwapDirectionChanged(enabled);
}

void ComparePanel::setImageNameOverlayEnabled(bool enabled)
{
    if (m_imageNameOverlayEnabled == enabled) {
        if (m_imageNameOverlayCheckBox &&
            m_imageNameOverlayCheckBox->isChecked() != enabled) {
            const QSignalBlocker blocker(m_imageNameOverlayCheckBox);
            m_imageNameOverlayCheckBox->setChecked(enabled);
        }
        return;
    }

    m_imageNameOverlayEnabled = enabled;

    if (m_imageNameOverlayCheckBox &&
        m_imageNameOverlayCheckBox->isChecked() != enabled) {
        const QSignalBlocker blocker(m_imageNameOverlayCheckBox);
        m_imageNameOverlayCheckBox->setChecked(enabled);
    }

    if (m_settingsManager) {
        m_settingsManager->setImageNameOverlayEnabled(enabled);
    }

    for (int i = 0; i < m_cells.size(); ++i) {
        updateImageNameOverlay(i);
    }

    emit imageNameOverlayChanged(enabled);
}

void ComparePanel::setupUi()
{
    setObjectName(QStringLiteral("comparePanelRoot"));
    setStyleSheet(
        "QWidget#comparePanelRoot { background-color: palette(base); border: 1px solid palette(mid); border-radius: 8px; }");
    auto *mainLayout = new QVBoxLayout(this);
    mainLayout->setContentsMargins(16, 16, 16, 16);
    mainLayout->setSpacing(0);

    // ---- Toolbar — Fluent 2 style ----
    m_toolBar = new QToolBar(this);
    m_toolBar->setIconSize(QSize(16, 16));
    m_toolBar->setStyleSheet(
        "QToolBar { background-color: palette(window); border: none; "
        "border-bottom: 1px solid palette(mid); padding: 4px 12px; spacing: 4px; }");

    // Navigation buttons — Fluent 2 style
    m_prevAction = m_toolBar->addAction(QStringLiteral("\u25B2"));  // ▲
    m_prevAction->setToolTip(tr("Previous image (Up arrow key)"));
    connect(m_prevAction, &QAction::triggered, this, [this]() {
        emit navigatePreviousRequested();
    });

    m_nextAction = m_toolBar->addAction(QStringLiteral("\u25BC"));  // ▼
    m_nextAction->setToolTip(tr("Next image (Down arrow key)"));
    connect(m_nextAction, &QAction::triggered, this, [this]() {
        emit navigateNextRequested();
    });

    m_toolBar->addSeparator();

    m_resizeToFirstImageCheckBox = new QCheckBox(tr("同步最大尺寸"), m_toolBar);
    m_resizeToFirstImageCheckBox->setChecked(m_resizeToFirstImageEnabled);
    m_resizeToFirstImageCheckBox->setToolTip(
        tr("When enabled, all images are resized to match the largest image size"));
    connect(m_resizeToFirstImageCheckBox, &QCheckBox::toggled,
            this, &ComparePanel::onResizeToFirstImageToggled);
    m_toolBar->addWidget(m_resizeToFirstImageCheckBox);

    m_imageNameOverlayCheckBox = new QCheckBox(tr("名称标注"), m_toolBar);
    m_imageNameOverlayCheckBox->setObjectName(QStringLiteral("imageNameOverlayCheckBox"));
    m_imageNameOverlayCheckBox->setChecked(m_imageNameOverlayEnabled);
    m_imageNameOverlayCheckBox->setToolTip(
        tr("开启后，在每张对比图片顶部用红色大字显示文件夹或自定义名称"));
    connect(m_imageNameOverlayCheckBox, &QCheckBox::toggled,
            this, &ComparePanel::setImageNameOverlayEnabled);
    m_toolBar->addWidget(m_imageNameOverlayCheckBox);

    m_copyComparisonAction = m_toolBar->addAction(tr("复制对比图"));
    m_copyComparisonAction->setObjectName(QStringLiteral("copyComparisonImageAction"));
    m_copyComparisonAction->setToolTip(
        tr("生成包含对比网格名称、图片文件名和网格图片的拼接图并复制到剪贴板"));
    if (QWidget *copyWidget = m_toolBar->widgetForAction(m_copyComparisonAction)) {
        copyWidget->setAccessibleName(tr("复制对比图"));
    }
    connect(m_copyComparisonAction, &QAction::triggered, this, [this]() {
        copyComparisonImageToClipboard();
    });

    m_copyFeedbackTimer = new QTimer(this);
    m_copyFeedbackTimer->setSingleShot(true);
    connect(m_copyFeedbackTimer, &QTimer::timeout, this, [this]() {
        if (m_copyComparisonAction) {
            m_copyComparisonAction->setText(tr("复制对比图"));
        }
    });

    m_toolBar->addSeparator();

    // Mode toggle button — Fluent 2 pill / toggle style
    m_modeAction = m_toolBar->addAction(tr("交换"));
    m_modeAction->setToolTip(tr("Click to switch between Swap and Tolerance mode"));
    m_modeAction->setCheckable(true);
    connect(m_modeAction, &QAction::triggered, this, &ComparePanel::onModeToggled);

    m_toolBar->addSeparator();

    // Threshold controls (only visible in Tolerance mode)
    m_thresholdContainer = new QWidget(m_toolBar);
    auto *thresholdLayout = new QHBoxLayout(m_thresholdContainer);
    thresholdLayout->setContentsMargins(0, 0, 0, 0);
    thresholdLayout->setSpacing(8);

    auto *thresholdLabel = new QLabel(tr("阈值"), m_thresholdContainer);
    thresholdLabel->setStyleSheet(
        "QLabel { color: palette(button-text); font-size: 12px; background: transparent; }");
    thresholdLayout->addWidget(thresholdLabel);

    m_thresholdSlider = new QSlider(Qt::Horizontal, m_thresholdContainer);
    m_thresholdSlider->setRange(0, 255);
    m_thresholdSlider->setValue(m_threshold);
    m_thresholdSlider->setFixedWidth(160);
    m_thresholdSlider->setToolTip(tr("Tolerance map threshold (0-255)"));
    thresholdLayout->addWidget(m_thresholdSlider);

    m_thresholdValueLabel = new QLabel(QString("%1").arg(m_threshold), m_thresholdContainer);
    m_thresholdValueLabel->setMinimumWidth(30);
    m_thresholdValueLabel->setStyleSheet(
        "QLabel { color: palette(window-text); font-size: 12px; font-weight: 600; "
        "background: transparent; }");
    thresholdLayout->addWidget(m_thresholdValueLabel);

    m_toolBar->addWidget(m_thresholdContainer);
    m_thresholdContainer->setVisible(false); // Hidden by default (Swap mode)

    connect(m_thresholdSlider, &QSlider::valueChanged,
            this, &ComparePanel::onThresholdChanged);

    mainLayout->addWidget(m_toolBar);

    // ---- Scroll area containing the grid ----
    auto *scrollArea = new QScrollArea(this);
    scrollArea->setWidgetResizable(true);
    scrollArea->setStyleSheet(
        "QScrollArea { background-color: palette(base); border: none; }");

    m_gridContainer = new QWidget(scrollArea);
    m_gridContainer->setStyleSheet("QWidget { background-color: palette(base); }");
    m_gridLayout = new QGridLayout(m_gridContainer);
    m_gridLayout->setContentsMargins(0, 0, 0, 0);
    m_gridLayout->setSpacing(8);

    scrollArea->setWidget(m_gridContainer);
    mainLayout->addWidget(scrollArea);

    for (const QString &category : ImageMarkManager::categories()) {
        auto *markCurrentAction = new QAction(this);
        markCurrentAction->setShortcut(QKeySequence(category));
        markCurrentAction->setShortcutContext(Qt::WidgetWithChildrenShortcut);
        markCurrentAction->setToolTip(tr("Mark current image as %1").arg(category));
        addAction(markCurrentAction);
        connect(markCurrentAction, &QAction::triggered, this, [this, category]() {
            markCurrentImage(category);
        });

        auto *markAllAction = new QAction(this);
        markAllAction->setShortcut(QKeySequence(QStringLiteral("Ctrl+%1").arg(category)));
        markAllAction->setShortcutContext(Qt::WidgetWithChildrenShortcut);
        markAllAction->setToolTip(tr("Mark all compared images as %1").arg(category));
        addAction(markAllAction);
        connect(markAllAction, &QAction::triggered, this, [this, category]() {
            markAllImagesFromShortcut(category);
        });
    }
}

// ---- Mode toggle ----

void ComparePanel::onModeToggled()
{
    setCompareMode(m_compareMode == SwapMode ? ToleranceMode : SwapMode);
}

// ---- Session change handlers ----

void ComparePanel::onFolderAdded(const QString &folderPath, int /*index*/)
{
    if (m_markManager) {
        m_markManager->loadFolderAsync(folderPath);
    }
    ImageCell cell = createCell(folderPath);
    m_cells.append(cell);
    setupMarkButtonsForCell(m_cells.size() - 1);
    rebuildGrid();
}

void ComparePanel::onFolderRemoved(const QString &folderPath, int index)
{
    int removeIndex = index;
    if (removeIndex < 0 || removeIndex >= m_cells.size() ||
        m_cells[removeIndex].folderPath != folderPath) {
        removeIndex = -1;
        for (int i = 0; i < m_cells.size(); ++i) {
            if (m_cells[i].folderPath == folderPath) {
                removeIndex = i;
                break;
            }
        }
    }

    if (removeIndex < 0 || removeIndex >= m_cells.size()) {
        return;
    }

    clearMagnifierAnchor();
    cancelToleranceWatcher(m_cells[removeIndex]);
    cancelResizeWatcher(m_cells[removeIndex]);
    if (m_cells[removeIndex].container) {
        m_cells[removeIndex].container->removeEventFilter(this);
    }
    if (m_cells[removeIndex].headerWidget) {
        m_cells[removeIndex].headerWidget->removeEventFilter(this);
    }
    if (m_cells[removeIndex].indexBadge) {
        m_cells[removeIndex].indexBadge->removeEventFilter(this);
    }
    if (m_cells[removeIndex].headerLabel) {
        m_cells[removeIndex].headerLabel->removeEventFilter(this);
    }
    if (m_cells[removeIndex].imageContainer) {
        m_cells[removeIndex].imageContainer->removeEventFilter(this);
    }
    if (m_cells[removeIndex].imageWidget) {
        m_cells[removeIndex].imageWidget->removeEventFilter(this);
    }

    m_gridLayout->removeWidget(m_cells[removeIndex].container);
    delete m_cells[removeIndex].container;
    m_cells.removeAt(removeIndex);

    // Removing a cell shifts every later cell down by one index. In-flight
    // tolerance jobs captured their source/target index by value, so those
    // captures are now stale: a result could be applied to the wrong cell, or
    // — worse — a surviving cell's toleranceWatcher is left dangling at a
    // watcher whose finished-lambda checks the *shifted* cell, fails its
    // identity guard, and deletes the watcher without clearing the real owner's
    // pointer (later cancel/load => use-after-free). Cancel every surviving
    // watcher and re-map toleranceSourceIndex, mirroring onFoldersSwapped.
    QList<int> revertToOriginal;
    for (int i = 0; i < m_cells.size(); ++i) {
        ImageCell &cell = m_cells[i];
        cancelToleranceWatcher(cell);
        cancelResizeWatcher(cell);
        if (cell.toleranceSourceIndex == removeIndex) {
            // The image this cell was diffing against is gone; drop the diff.
            cell.showingToleranceMap = false;
            cell.toleranceSourceIndex = -1;
            cell.cachedToleranceImage = QImage();
            cell.cachedToleranceThreshold = -1;
            if (cell.hasImage) {
                revertToOriginal.append(i);
            }
        } else if (cell.toleranceSourceIndex > removeIndex) {
            // Source still present, just shifted down one. The cached map was
            // computed from the same source pixels, so it stays valid.
            --cell.toleranceSourceIndex;
        }
    }

    if (m_currentCellIndex == removeIndex) {
        m_currentCellIndex = -1;
        setCurrentCellIndex(qMin(removeIndex, m_cells.size() - 1));
    } else if (m_currentCellIndex > removeIndex) {
        --m_currentCellIndex;
    }
    rebuildGrid();

    if (m_resizeToFirstImageEnabled) {
        // All resize watchers were cancelled because cell indices shifted.
        // Re-display every survivor so it uses the largest remaining image and
        // any unfinished aligned image is scheduled again.
        refreshCellsUsingLargestImage();
        return;
    }

    for (int i : revertToOriginal) {
        showOriginalImage(i);
    }
}

void ComparePanel::onFoldersSwapped(int firstIndex, int secondIndex)
{
    if (firstIndex < 0 || firstIndex >= m_cells.size() ||
        secondIndex < 0 || secondIndex >= m_cells.size() ||
        firstIndex == secondIndex) {
        return;
    }

    auto remapIndex = [firstIndex, secondIndex](int index) {
        if (index == firstIndex) {
            return secondIndex;
        }
        if (index == secondIndex) {
            return firstIndex;
        }
        return index;
    };

    m_cells.swapItemsAt(firstIndex, secondIndex);
    if (m_currentCellIndex == firstIndex) {
        m_currentCellIndex = secondIndex;
    } else if (m_currentCellIndex == secondIndex) {
        m_currentCellIndex = firstIndex;
    }

    for (auto &cell : m_cells) {
        // Any in-flight tolerance job was started against the pre-swap cell
        // ordering; cancel it so the result doesn't get applied to the wrong
        // cell index when it completes.
        cancelToleranceWatcher(cell);
        cancelResizeWatcher(cell);
        invalidateResizedCompareImage(cell);
        if (cell.toleranceSourceIndex >= 0) {
            cell.toleranceSourceIndex = remapIndex(cell.toleranceSourceIndex);
            cell.cachedToleranceImage = QImage();
            cell.cachedToleranceThreshold = -1;
        }
    }

    rebuildGrid();

    for (int i = 0; i < m_cells.size(); ++i) {
        updateCellHeader(i);
        updateMarkButtonsForCell(i);
        if (m_cells[i].showingToleranceMap && m_cells[i].toleranceSourceIndex >= 0) {
            showToleranceMap(m_cells[i].toleranceSourceIndex, i);
        } else if (m_resizeToFirstImageEnabled && m_cells[i].hasImage) {
            showOriginalImage(i);
        }
    }
}

void ComparePanel::onSessionCleared()
{
    clearCells();
}

// ---- Selection update ----

void ComparePanel::setSelectedImages(const QList<QPair<QString, QString>> &selectedImages)
{
    const QSize previousReferenceSize = resizeReferenceSize();
    QHash<QString, QStringList> selectionMap;
    for (const auto &pair : selectedImages) {
        selectionMap[pair.first].append(pair.second);
    }

    preloadImagesForSelection(selectedImages);

    for (int i = 0; i < m_cells.size(); ++i) {
        auto it = selectionMap.find(m_cells[i].folderPath);
        if (it == selectionMap.end() || it->isEmpty()) {
            continue;
        }

        const QString newImagePath = it->takeFirst();
        if (newImagePath != m_cells[i].imagePath) {
            clearMagnifierAnchor();
            m_cells[i].imagePath = newImagePath;
            m_cells[i].showingToleranceMap = false;
            m_cells[i].toleranceSourceIndex = -1;
            resetCellRotation(m_cells[i]);
            loadImage(i);
        } else if (!m_cells[i].hasImage && m_imageLoader) {
            // A repeated activation is a retry gesture after a failed full decode.
            // requestImage() deduplicates harmlessly if the original job is merely
            // still in flight.
            m_imageLoader->requestImage(newImagePath);
        }
        updateMarkButtonsForCell(i);
    }

    if (m_currentCellIndex < 0 ||
        m_currentCellIndex >= m_cells.size() ||
        m_cells[m_currentCellIndex].imagePath.isEmpty()) {
        setCurrentCellIndex(currentCellIndex());
    }

    if (previousReferenceSize != resizeReferenceSize()) {
        refreshCellsUsingLargestImage();
    }
}

void ComparePanel::clear()
{
    clearCells();
}

bool ComparePanel::eventFilter(QObject *watched, QEvent *event)
{
    if (event->type() == QEvent::Resize) {
        for (int i = 0; i < m_cells.size(); ++i) {
            if (m_cells[i].imageContainer == watched) {
                resizeImageCell(i);
                return false;
            }
        }
    }

    const int dragTargetIndex = findCellByDragObject(watched);
    if (dragTargetIndex >= 0 && event->type() == QEvent::MouseButtonPress) {
        setCurrentCellIndex(dragTargetIndex);
        setFocus(Qt::MouseFocusReason);
    }
    if (dragTargetIndex >= 0) {
        if (event->type() == QEvent::DragEnter) {
            auto *dragEvent = static_cast<QDragEnterEvent *>(event);
            int sourceIndex = -1;
            if (decodeFolderOrderDragIndex(dragEvent->mimeData(), &sourceIndex) &&
                sourceIndex >= 0 && sourceIndex != dragTargetIndex) {
                dragEvent->acceptProposedAction();
                return true;
            }
        } else if (event->type() == QEvent::DragMove) {
            auto *dragEvent = static_cast<QDragMoveEvent *>(event);
            int sourceIndex = -1;
            if (decodeFolderOrderDragIndex(dragEvent->mimeData(), &sourceIndex) &&
                sourceIndex >= 0 && sourceIndex != dragTargetIndex) {
                dragEvent->acceptProposedAction();
                return true;
            }
        } else if (event->type() == QEvent::Drop) {
            auto *dropEvent = static_cast<QDropEvent *>(event);
            int sourceIndex = -1;
            if (decodeFolderOrderDragIndex(dropEvent->mimeData(), &sourceIndex) &&
                sourceIndex >= 0 && sourceIndex != dragTargetIndex && m_session) {
                m_session->swapFolders(sourceIndex, dragTargetIndex);
                dropEvent->acceptProposedAction();
                return true;
            }
        } else if (isCellDragHandle(watched)) {
            if (event->type() == QEvent::MouseButtonPress) {
                auto *mouseEvent = static_cast<QMouseEvent *>(event);
                if (mouseEvent->button() == Qt::LeftButton) {
                    m_cellDragStartPos = mouseEvent->pos();
                    m_cellDragSourceObject = watched;
                    m_cellDragSourceIndex = dragTargetIndex;
                }
            } else if (event->type() == QEvent::MouseMove) {
                auto *mouseEvent = static_cast<QMouseEvent *>(event);
                if ((mouseEvent->buttons() & Qt::LeftButton) &&
                    m_cellDragSourceObject == watched &&
                    m_cellDragSourceIndex == dragTargetIndex &&
                    (mouseEvent->pos() - m_cellDragStartPos).manhattanLength() >=
                        QApplication::startDragDistance()) {
                    startCellDrag(dragTargetIndex);
                    mouseEvent->accept();
                    return true;
                }
            } else if (event->type() == QEvent::MouseButtonRelease) {
                auto *mouseEvent = static_cast<QMouseEvent *>(event);
                if (mouseEvent->button() == Qt::LeftButton &&
                    m_cellDragSourceObject == watched) {
                    m_cellDragSourceObject = nullptr;
                    m_cellDragSourceIndex = -1;
                }
            }
        }
    }
    return QWidget::eventFilter(watched, event);
}

void ComparePanel::keyPressEvent(QKeyEvent *event)
{
    if (handleNumberCompareKeyPress(event)) {
        return;
    }

    if (event->key() == Qt::Key_Up) {
        emit navigatePreviousRequested();
        event->accept();
        return;
    } else if (event->key() == Qt::Key_Down) {
        emit navigateNextRequested();
        event->accept();
        return;
    }

    const QString category = QKeySequence(event->key()).toString().toUpper();
    if (ImageMarkManager::isValidCategory(category)) {
        const Qt::KeyboardModifiers modifiers = event->modifiers();
        if (modifiers == Qt::NoModifier) {
            markCurrentImage(category);
            event->accept();
            return;
        }
        if (modifiers == Qt::ControlModifier) {
            markAllImagesFromShortcut(category);
            event->accept();
            return;
        }
    }
    QWidget::keyPressEvent(event);
}

void ComparePanel::keyReleaseEvent(QKeyEvent *event)
{
    if (handleNumberCompareKeyRelease(event)) {
        return;
    }

    QWidget::keyReleaseEvent(event);
}

// ---- Cell management ----

ComparePanel::ImageCell ComparePanel::createCell(const QString &folderPath)
{
    ImageCell cell;
    cell.folderPath = folderPath;
    cell.hasImage = false;

    // ---- Fluent 2 card container ----
    cell.container = new QWidget(m_gridContainer);
    cell.container->setObjectName("compareCellContainer");
    cell.container->setStyleSheet(compareCellContainerStyle(false));
    cell.container->setAcceptDrops(true);
    cell.container->installEventFilter(this);
    auto *cellLayout = new QVBoxLayout(cell.container);
    cellLayout->setContentsMargins(0, 0, 0, 0);
    cellLayout->setSpacing(0);

    // ---- Header — image identity, compare buttons, and mark buttons ----
    cell.headerWidget = new QWidget(cell.container);
    auto *headerWidget = cell.headerWidget;
    headerWidget->setMinimumHeight(72);
    headerWidget->setStyleSheet(
        "QWidget { background-color: palette(base); border: none; }");
    headerWidget->setAcceptDrops(true);
    headerWidget->setCursor(Qt::OpenHandCursor);
    headerWidget->installEventFilter(this);
    auto *headerLayout = new QVBoxLayout(headerWidget);
    headerLayout->setContentsMargins(0, 0, 0, 8);
    headerLayout->setSpacing(8);

    auto *identityRow = new QHBoxLayout();
    identityRow->setContentsMargins(0, 0, 0, 0);
    identityRow->setSpacing(8);

    cell.indexBadge = new QLabel(headerWidget);
    cell.indexBadge->setObjectName(QStringLiteral("compareCellIndexBadge"));
    cell.indexBadge->setAlignment(Qt::AlignCenter);
    cell.indexBadge->setFixedSize(22, 22);
    cell.indexBadge->setAcceptDrops(true);
    cell.indexBadge->setCursor(Qt::OpenHandCursor);
    cell.indexBadge->installEventFilter(this);
    identityRow->addWidget(cell.indexBadge, 0, Qt::AlignTop);

    const QString sshServerName = (SshPath::isSshPath(folderPath) && m_sshService)
        ? m_sshService->serverDisplayName(SshPath::serverId(folderPath))
        : QString();
    QString folderName = SshPath::isSshPath(folderPath)
        ? SshPath::displayName(folderPath, sshServerName)
        : QDir(folderPath).dirName();
    cell.headerLabel = new ElidingTwoLineLabel(
        QStringLiteral("%1\n%2").arg(tr("未选择图片"), folderName),
        headerWidget);
    cell.headerLabel->setObjectName(QStringLiteral("compareCellHeaderLabel"));
    cell.headerLabel->setAlignment(Qt::AlignLeft | Qt::AlignTop);
    cell.headerLabel->setMinimumWidth(0);
    cell.headerLabel->setToolTip(SshPath::isSshPath(folderPath)
                                     ? SshPath::displayLocation(folderPath, sshServerName)
                                     : folderName);
    cell.headerLabel->setStyleSheet(
        "QLabel { background-color: palette(base); color: palette(window-text); "
        "padding: 0px; border: none; font-size: 11px; font-weight: 500; }");
    cell.headerLabel->setAcceptDrops(true);
    cell.headerLabel->setCursor(Qt::OpenHandCursor);
    cell.headerLabel->installEventFilter(this);
    identityRow->addWidget(cell.headerLabel, 1);

    const QString iconButtonStyle = headerIconButtonStyle();
    QWidget *cellContainer = cell.container;

    auto createRotateButton = [this, headerWidget, cellContainer, &iconButtonStyle](
                                  const QString &objectName,
                                  FluentStyle::Icon iconKind,
                                  const QString &accessibleName,
                                  const QString &toolTip,
                                  int deltaDegrees) {
        auto *button = new QPushButton(headerWidget);
        button->setObjectName(objectName);
        button->setIcon(FluentStyle::icon(iconKind));
        button->setIconSize(QSize(14, 14));
        button->setFixedSize(24, 24);
        button->setAccessibleName(accessibleName);
        button->setToolTip(toolTip);
        button->setCursor(Qt::PointingHandCursor);
        button->setStyleSheet(iconButtonStyle);
        connect(button, &QPushButton::clicked, this, [this, cellContainer, deltaDegrees]() {
            int cellIndex = -1;
            for (int i = 0; i < m_cells.size(); ++i) {
                if (m_cells[i].container == cellContainer) {
                    cellIndex = i;
                    break;
                }
            }
            if (cellIndex < 0) {
                return;
            }
            setCurrentCellIndex(cellIndex);
            if ((QApplication::keyboardModifiers() & Qt::ControlModifier) != 0) {
                rotateAllCells(deltaDegrees);
                return;
            }
            rotateCell(cellIndex, deltaDegrees);
        });
        return button;
    };

    cell.rotateLeftButton = createRotateButton(
        QStringLiteral("compareCellRotateLeftButton"),
        FluentStyle::Icon::RotateLeft,
        tr("向左旋转 90°"),
        tr("向左旋转 90°（Ctrl+点击旋转所有网格）"),
        -90);
    cell.rotateRightButton = createRotateButton(
        QStringLiteral("compareCellRotateRightButton"),
        FluentStyle::Icon::RotateRight,
        tr("向右旋转 90°"),
        tr("向右旋转 90°（Ctrl+点击旋转所有网格）"),
        90);

    cell.renameButton = new QPushButton(headerWidget);
    cell.renameButton->setObjectName(QStringLiteral("compareCellRenameButton"));
    cell.renameButton->setIcon(FluentStyle::icon(FluentStyle::Icon::Edit));
    cell.renameButton->setIconSize(QSize(14, 14));
    cell.renameButton->setFixedSize(24, 24);
    cell.renameButton->setToolTip(tr("Rename this comparison grid"));
    cell.renameButton->setCursor(Qt::PointingHandCursor);
    cell.renameButton->setStyleSheet(iconButtonStyle);
    connect(cell.renameButton, &QPushButton::clicked, this, [this, cellContainer]() {
        for (int i = 0; i < m_cells.size(); ++i) {
            if (m_cells[i].container == cellContainer) {
                renameCell(i);
                return;
            }
        }
    });

    auto *headerActionsLayout = new QHBoxLayout();
    headerActionsLayout->setContentsMargins(0, 0, 0, 0);
    headerActionsLayout->setSpacing(2);
    headerActionsLayout->addWidget(cell.rotateLeftButton, 0, Qt::AlignTop);
    headerActionsLayout->addWidget(cell.rotateRightButton, 0, Qt::AlignTop);
    headerActionsLayout->addWidget(cell.renameButton, 0, Qt::AlignTop);
    identityRow->addLayout(headerActionsLayout, 0);
    headerLayout->addLayout(identityRow);

    cell.compareButtonsContainer = new QWidget(headerWidget);
    cell.compareButtonsContainer->setObjectName(QStringLiteral("compareCellButtons"));
    cell.compareButtonsLayout = new FlowLayout(cell.compareButtonsContainer, 0, 3, 3);
    cell.compareButtonsLayout->setContentsMargins(0, 0, 0, 0);
    cell.compareButtonsContainer->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);
    cell.compareButtonsContainer->setStyleSheet(
        "QWidget { background-color: palette(base); border: none; }");

    cell.markButtonsContainer = new QWidget(headerWidget);
    cell.markButtonsContainer->setObjectName(QStringLiteral("imageMarkButtons"));
    cell.markButtonsLayout = new QHBoxLayout(cell.markButtonsContainer);
    cell.markButtonsLayout->setContentsMargins(0, 0, 0, 0);
    cell.markButtonsLayout->setSpacing(3);
    cell.markButtonsContainer->setStyleSheet(
        "QWidget { background-color: transparent; border: none; }");

    auto *controlsRow = new ResponsiveControlsLayout(cell.compareButtonsContainer,
                                                     cell.markButtonsContainer,
                                                     8, 4);
    headerLayout->addLayout(controlsRow);
    cellLayout->addWidget(headerWidget);
    headerWidget->setVisible(!m_imageOnly);

    // ---- Image container ----
    cell.imageContainer = new QWidget(cell.container);
    cell.imageContainer->setMinimumSize(200, 200);
    cell.imageContainer->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);
    cell.imageContainer->setContextMenuPolicy(Qt::CustomContextMenu);
    cell.imageContainer->setAcceptDrops(true);
    cell.imageContainer->setStyleSheet(
        "QWidget { background-color: palette(alternate-base); border: 1px solid palette(mid); border-radius: 6px; }");

    cell.imageWidget = new ZoomableImageWidget(cell.imageContainer);
    cell.imageWidget->setSshBackend(m_sshService ? m_sshService->backend() : std::shared_ptr<SshBackend>{});
    cell.imageWidget->setMagnifierEnabled(m_magnifierEnabled);
    cell.imageWidget->setMagnifierAnchor(m_magnifierAnchor);
    cell.imageWidget->setMagnifierParameters(m_magnification, m_magnifierSize);
    cell.imageWidget->setImageInformationVisible(m_imageInformationVisible);
    if (m_imageOnly) {
        cell.imageContainer->setMinimumSize(0, 0);
        cell.imageWidget->setMinimumSize(0, 0);
    }
    cell.imageWidget->setText(tr("点击缩略图\n开始对比"));
    cell.imageWidget->setContextMenuPolicy(Qt::CustomContextMenu);
    cell.imageWidget->setAcceptDrops(true);

    cell.nameOverlayLabel = new QLabel(folderName, cell.imageContainer);
    cell.nameOverlayLabel->setObjectName(QStringLiteral("compareImageNameOverlay"));
    FluentStyle::styleCompareNameLabel(cell.nameOverlayLabel);
    cell.nameOverlayLabel->hide();

    cellLayout->addWidget(cell.imageContainer, 1);
    cell.imageContainer->installEventFilter(this);
    cell.imageWidget->installEventFilter(this);

    QWidget *cellContainerForMenu = cell.container;
    connect(cell.imageContainer,
            &QWidget::customContextMenuRequested,
            this,
            [this, cellContainerForMenu, sourceWidget = cell.imageContainer](const QPoint &pos) {
        showImageContextMenuForCell(cellContainerForMenu, sourceWidget, pos);
    });
    connect(cell.imageWidget,
            &QWidget::customContextMenuRequested,
            this,
            [this, cellContainerForMenu, sourceWidget = cell.imageWidget](const QPoint &pos) {
        showImageContextMenuForCell(cellContainerForMenu, sourceWidget, pos);
    });

    connect(cell.imageWidget, &ZoomableImageWidget::magnifierAnchorChanged, this,
            [this, widget = cell.imageWidget](QPointF anchor, bool active) {
        if (active && m_magnifierEnabled) {
            m_magnifierSource = widget;
            setMagnifierAnchor(anchor);
        } else if (!active && m_magnifierSource == widget) {
            m_magnifierSource = nullptr;
            setMagnifierAnchor(std::nullopt);
        }
    });
    connect(cell.imageWidget, &ZoomableImageWidget::magnifierParametersChanged, this,
            [this](double magnification, double size) {
        setMagnifierParameters(magnification, size);
        emit magnifierParametersChanged(magnification, size);
    });

    // Connect zoom/pan signals for linked view
    connect(cell.imageWidget, &ZoomableImageWidget::zoomChanged,
            this, &ComparePanel::onCellZoomChanged);
    connect(cell.imageWidget, &ZoomableImageWidget::panChanged,
            this, &ComparePanel::onCellPanChanged);
    connect(cell.imageWidget, &ZoomableImageWidget::viewReset,
            this, &ComparePanel::onCellViewReset);

    return cell;
}

void ComparePanel::clearCells()
{
    clearMagnifierAnchor();
    m_keyboardComparePreviewIndex = -1;
    m_keyboardCompareKey = 0;

    for (auto &cell : m_cells) {
        cancelToleranceWatcher(cell);
        cancelResizeWatcher(cell);
        if (cell.container) {
            cell.container->removeEventFilter(this);
        }
        if (cell.headerWidget) {
            cell.headerWidget->removeEventFilter(this);
        }
        if (cell.indexBadge) {
            cell.indexBadge->removeEventFilter(this);
        }
        if (cell.headerLabel) {
            cell.headerLabel->removeEventFilter(this);
        }
        if (cell.imageContainer) {
            cell.imageContainer->removeEventFilter(this);
        }
        if (cell.imageWidget) {
            cell.imageWidget->removeEventFilter(this);
        }
        if (cell.container) {
            m_gridLayout->removeWidget(cell.container);
            delete cell.container;
        }
    }
    m_cells.clear();
}

void ComparePanel::rebuildGrid()
{
    const int previousRows = m_gridLayout->rowCount();
    const int previousColumns = m_gridLayout->columnCount();

    while (m_gridLayout->count() > 0) {
        m_gridLayout->takeAt(0);
    }

    int count = m_cells.size();
    if (count == 0) return;

    int cols = (count <= 3)
        ? count
        : static_cast<int>(std::ceil(std::sqrt(static_cast<double>(count))));
    int rows = (count + cols - 1) / cols;

    // Reset historical stretch factors, otherwise a previous wider layout can
    // keep occupying space after switching to 1x2 / 2x2.
    for (int r = 0; r < previousRows; ++r) {
        m_gridLayout->setRowStretch(r, 0);
    }
    for (int c = 0; c < previousColumns; ++c) {
        m_gridLayout->setColumnStretch(c, 0);
    }

    for (int i = 0; i < count; ++i) {
        int row = i / cols;
        int col = i % cols;
        const QColor color = compareColor(i);
        if (m_cells[i].indexBadge) {
            m_cells[i].indexBadge->setText(QString::number(i + 1));
            m_cells[i].indexBadge->setStyleSheet(
                QStringLiteral("QLabel { background: %1; color: #FFFFFF; "
                               "border: none; border-radius: 5px; font-size: 12px; "
                               "font-weight: 700; }")
                    .arg(colorStyle(color)));
        }
        m_gridLayout->addWidget(m_cells[i].container, row, col);
    }

    for (int r = 0; r < rows; ++r) {
        m_gridLayout->setRowStretch(r, 1);
    }
    for (int c = 0; c < cols; ++c) {
        m_gridLayout->setColumnStretch(c, 1);
    }

    rebuildCompareButtons();
}

void ComparePanel::rebuildCompareButtons()
{
    for (int i = 0; i < m_cells.size(); ++i) {
        setupCompareButtonsForCell(i);
    }
}

int ComparePanel::compareTargetIndexForNumberKey(int key) const
{
    if (key >= Qt::Key_1 && key <= Qt::Key_9) {
        return key - Qt::Key_1;
    }
    if (key == Qt::Key_0) {
        return 9;
    }
    return -1;
}

bool ComparePanel::canHandleNumberCompareShortcut(const QKeyEvent *event) const
{
    if (!event) {
        return false;
    }

    const int targetIndex = compareTargetIndexForNumberKey(event->key());
    if (targetIndex < 0) {
        return false;
    }

    const Qt::KeyboardModifiers modifiers =
        event->modifiers() & ~Qt::KeypadModifier;
    return modifiers == Qt::NoModifier;
}

bool ComparePanel::handleNumberCompareKeyPress(QKeyEvent *event)
{
    if (!canHandleNumberCompareShortcut(event)) {
        return false;
    }

    if (event->isAutoRepeat()) {
        event->accept();
        return true;
    }

    const int targetIndex = compareTargetIndexForNumberKey(event->key());
    if (targetIndex < 0 || targetIndex >= m_cells.size()) {
        event->accept();
        return true;
    }

    const int sourceIndex = currentCellIndex();
    if (sourceIndex < 0 || sourceIndex == targetIndex) {
        event->accept();
        return true;
    }

    if (m_compareMode == SwapMode) {
        finishKeyboardComparePreview();
        m_keyboardComparePreviewIndex = swapPreviewCellIndex(sourceIndex, targetIndex);
        m_keyboardCompareKey = event->key();
        onComparePressed(sourceIndex, targetIndex);
    } else {
        onCompareClicked(sourceIndex, targetIndex);
    }

    event->accept();
    return true;
}

bool ComparePanel::handleNumberCompareKeyRelease(QKeyEvent *event)
{
    if (!canHandleNumberCompareShortcut(event)) {
        return false;
    }

    if (event->isAutoRepeat()) {
        event->accept();
        return true;
    }

    if (m_keyboardCompareKey == event->key()) {
        finishKeyboardComparePreview();
    }

    event->accept();
    return true;
}

void ComparePanel::finishKeyboardComparePreview()
{
    if (m_keyboardComparePreviewIndex >= 0 &&
        m_keyboardComparePreviewIndex < m_cells.size()) {
        showOriginalImage(m_keyboardComparePreviewIndex);
    }

    m_keyboardComparePreviewIndex = -1;
    m_keyboardCompareKey = 0;
}

void ComparePanel::setupCompareButtonsForCell(int cellIndex)
{
    if (cellIndex < 0 || cellIndex >= m_cells.size()) return;

    ImageCell &cell = m_cells[cellIndex];
    while (cell.compareButtonsLayout && cell.compareButtonsLayout->count() > 0) {
        QLayoutItem *item = cell.compareButtonsLayout->takeAt(0);
        delete item->widget();
        delete item;
    }
    cell.compareButtons.clear();

    const int count = m_cells.size();
    for (int targetIndex = 0; targetIndex < count; ++targetIndex) {
        if (targetIndex == cellIndex) {
            continue;
        }

        auto *button = new QPushButton(
            QString::number(targetIndex + 1), cell.compareButtonsContainer);
        button->setObjectName(QStringLiteral("compareTargetButton"));
        button->setToolTip(tr("使用当前图片与“%1”列对比").arg(cellDisplayName(targetIndex)));
        button->setFixedSize(24, 22);
        button->setCursor(Qt::PointingHandCursor);
        button->setStyleSheet(
            "QPushButton {"
            "  border: 1px solid palette(mid);"
            "  border-radius: 4px;"
            "  background-color: palette(base);"
            "  color: palette(window-text);"
            "  font-weight: 600;"
            "  font-size: 11px;"
            "  padding: 0px;"
            "}"
            "QPushButton:hover {"
            "  background-color: palette(midlight);"
            "  border-color: #0078D4;"
            "  color: palette(link);"
            "}"
            "QPushButton:pressed {"
            "  background-color: #0078D4;"
            "  border-color: #0078D4;"
            "  color: #FFFFFF;"
            "}");

        connect(button, &QPushButton::pressed, this, [this, cellIndex, targetIndex]() {
            setCurrentCellIndex(cellIndex);
            onComparePressed(cellIndex, targetIndex);
        });
        connect(button, &QPushButton::released, this, [this, cellIndex, targetIndex]() {
            onCompareReleased(cellIndex, targetIndex);
        });
        connect(button, &QPushButton::clicked, this, [this, cellIndex, targetIndex]() {
            setCurrentCellIndex(cellIndex);
            onCompareClicked(cellIndex, targetIndex);
        });

        cell.compareButtonsLayout->addWidget(button);
        cell.compareButtons.append(button);
    }
}

void ComparePanel::setupMarkButtonsForCell(int cellIndex)
{
    if (cellIndex < 0 || cellIndex >= m_cells.size()) return;

    ImageCell &cell = m_cells[cellIndex];
    cell.markButtons.clear();

    while (cell.markButtonsLayout && cell.markButtonsLayout->count() > 0) {
        QLayoutItem *item = cell.markButtonsLayout->takeAt(0);
        delete item->widget();
        delete item;
    }

    if (!cell.markButtonsContainer || !cell.markButtonsLayout) {
        return;
    }

    cell.markButtonsContainer->setVisible(m_markManager != nullptr);
    if (!m_markManager) {
        return;
    }

    QWidget *cellContainer = cell.container;
    for (const QString &category : ImageMarkManager::categories()) {
        auto *button = new QPushButton(category, cell.markButtonsContainer);
        button->setObjectName(QStringLiteral("imageMarkButton_%1").arg(category));
        button->setProperty("markCategory", category);
        button->setToolTip(tr("Mark as %1. Ctrl+click marks all compared images.").arg(category));
        button->setFixedSize(24, 22);
        button->setCursor(Qt::PointingHandCursor);
        connect(button, &QPushButton::clicked, this, [this, cellContainer, category]() {
            int cellIndex = -1;
            for (int i = 0; i < m_cells.size(); ++i) {
                if (m_cells[i].container == cellContainer) {
                    cellIndex = i;
                    break;
                }
            }

            if (cellIndex < 0) {
                return;
            }

            setCurrentCellIndex(cellIndex);

            const QString targetCategory = (markForCell(cellIndex) == category)
                ? QString()
                : category;

            if ((QApplication::keyboardModifiers() & Qt::ControlModifier) != 0) {
                markAllCurrentImages(targetCategory);
                return;
            }

            markCell(cellIndex, targetCategory);
        });
        cell.markButtonsLayout->addWidget(button);
        cell.markButtons.append(button);
    }

    cell.markButtonsContainer->adjustSize();
    positionMarkButtonsForCell(cellIndex);
    updateMarkButtonsForCell(cellIndex);
}

void ComparePanel::positionMarkButtonsForCell(int cellIndex)
{
    if (cellIndex < 0 || cellIndex >= m_cells.size()) return;

    ImageCell &cell = m_cells[cellIndex];
    if (!cell.imageContainer || !cell.markButtonsContainer) {
        return;
    }

    if (cell.markButtonsContainer->parentWidget() != cell.imageContainer) {
        cell.markButtonsContainer->adjustSize();
        return;
    }

    cell.markButtonsContainer->adjustSize();
    const QSize buttonSize = cell.markButtonsContainer->sizeHint();
    const int x = qMax(8, cell.imageContainer->width() - buttonSize.width() - 10);
    const int y = 10;
    cell.markButtonsContainer->setGeometry(QRect(QPoint(x, y), buttonSize));
    cell.markButtonsContainer->raise();
}

void ComparePanel::updateMarkButtonsForCell(int cellIndex)
{
    if (cellIndex < 0 || cellIndex >= m_cells.size()) return;

    ImageCell &cell = m_cells[cellIndex];
    const QString currentMark = markForCell(cellIndex);
    ImageMarkManager::MarkMetadata metadata;
    if (m_markManager && !cell.folderPath.isEmpty() && !cell.imagePath.isEmpty()) {
        metadata = m_markManager->markMetadataForImage(cell.folderPath, cell.imagePath);
    }
    const bool currentMarkByVlm = metadata.category == currentMark &&
                                  metadata.source == ImageMarkManager::vlmSource();
    for (QPushButton *button : cell.markButtons) {
        const QString category = button->property("markCategory").toString().isEmpty()
            ? button->text()
            : button->property("markCategory").toString();
        const bool active = (category == currentMark);
        const bool aiActive = active && currentMarkByVlm;
        button->setText(aiActive ? category + QStringLiteral("*") : category);
        button->setToolTip(aiActive && !metadata.reason.isEmpty()
            ? metadata.reason
            : tr("Mark as %1. Ctrl+click marks all compared images.").arg(category));
        button->setStyleSheet(aiActive
            ? QStringLiteral(
                  "QPushButton { border: 2px solid #0F7B93; border-radius: 4px; "
                  "background-color: palette(alternate-base); color: palette(link); font-weight: 800; "
                  "font-size: 11px; padding: 0px; }"
                  "QPushButton:hover { background-color: palette(light); }")
            : (active
                ? QStringLiteral(
                  "QPushButton { border: 1px solid #0078D4; border-radius: 4px; "
                  "background-color: palette(midlight); color: palette(link); font-weight: 700; "
                  "font-size: 11px; padding: 0px; }"
                  "QPushButton:hover { background-color: palette(midlight); }")
                : QStringLiteral(
                  "QPushButton { border: 1px solid palette(mid); border-radius: 4px; "
                  "background-color: palette(base); color: palette(window-text); font-weight: 600; "
                  "font-size: 11px; padding: 0px; }"
                  "QPushButton:hover { background-color: palette(light); border-color: palette(dark); }"
                  "QPushButton:pressed { background-color: palette(midlight); border-color: #0078D4; }")));
    }
}

void ComparePanel::updateAllMarkButtons()
{
    for (int i = 0; i < m_cells.size(); ++i) {
        updateMarkButtonsForCell(i);
    }
}

void ComparePanel::markCell(int cellIndex, const QString &category)
{
    if (!m_markManager || (!category.isEmpty() && !ImageMarkManager::isValidCategory(category))) {
        return;
    }
    if (cellIndex < 0 || cellIndex >= m_cells.size()) {
        return;
    }

    const ImageCell &cell = m_cells[cellIndex];
    if (cell.folderPath.isEmpty() || cell.imagePath.isEmpty()) {
        return;
    }

    m_markManager->setMarkForImage(cell.folderPath, cell.imagePath, category);
}

void ComparePanel::markCurrentImage(const QString &category)
{
    const int cellIndex = currentCellIndex();
    if (cellIndex < 0) {
        return;
    }

    const QString targetCategory = (markForCell(cellIndex) == category)
        ? QString()
        : category;
    markCell(cellIndex, targetCategory);
}

void ComparePanel::markAllImagesFromShortcut(const QString &category)
{
    const int cellIndex = currentCellIndex();
    const QString targetCategory = (cellIndex >= 0 && markForCell(cellIndex) == category)
        ? QString()
        : category;
    markAllCurrentImages(targetCategory);
}

void ComparePanel::markAllCurrentImages(const QString &category)
{
    if (!m_markManager || (!category.isEmpty() && !ImageMarkManager::isValidCategory(category))) {
        return;
    }

    for (int i = 0; i < m_cells.size(); ++i) {
        markCell(i, category);
    }
}

QString ComparePanel::markForCell(int cellIndex) const
{
    if (!m_markManager || cellIndex < 0 || cellIndex >= m_cells.size()) {
        return QString();
    }

    const ImageCell &cell = m_cells[cellIndex];
    if (cell.folderPath.isEmpty() || cell.imagePath.isEmpty()) {
        return QString();
    }

    return m_markManager->markForImage(cell.folderPath, cell.imagePath);
}

int ComparePanel::currentCellIndex() const
{
    if (m_currentCellIndex >= 0 &&
        m_currentCellIndex < m_cells.size() &&
        !m_cells[m_currentCellIndex].imagePath.isEmpty()) {
        return m_currentCellIndex;
    }

    for (int i = 0; i < m_cells.size(); ++i) {
        if (!m_cells[i].imagePath.isEmpty()) {
            return i;
        }
    }

    return -1;
}

void ComparePanel::setCurrentCellIndex(int cellIndex)
{
    if (cellIndex < 0 || cellIndex >= m_cells.size()) {
        cellIndex = -1;
    }

    if (m_currentCellIndex == cellIndex) {
        return;
    }

    const int previousIndex = m_currentCellIndex;
    m_currentCellIndex = cellIndex;
    updateCurrentCellVisual(previousIndex);
    updateCurrentCellVisual(m_currentCellIndex);
}

void ComparePanel::updateCurrentCellVisual(int cellIndex)
{
    if (cellIndex < 0 || cellIndex >= m_cells.size() || !m_cells[cellIndex].container) {
        return;
    }

    m_cells[cellIndex].container->setStyleSheet(
        compareCellContainerStyle(cellIndex == m_currentCellIndex));
}

void ComparePanel::loadImage(int cellIndex)
{
    if (cellIndex < 0 || cellIndex >= m_cells.size()) return;

    ImageCell &cell = m_cells[cellIndex];
    cancelToleranceJobsDependingOn(cellIndex);
    markResizeWorkStale(cell);
    invalidateResizedCompareImage(cell);
    cell.previewImage = QImage();
    cell.rotatedPreviewImage = QImage();
    cell.showingPreview = false;
    if (m_imageLoader) {
        cell.originalImage = m_imageLoader->getCachedImage(cell.imagePath);
        if (cell.originalImage.isNull()) {
            cell.rotatedOriginalImage = QImage();
            const bool remote = SshPath::isSshPath(cell.imagePath);
            const QImage cachedPreview = m_imageLoader->getCachedThumbnail(cell.imagePath);
            if (!cachedPreview.isNull()) {
                showPreviewImage(cellIndex, cachedPreview, true);
            } else {
                cell.imageWidget->setText(remote ? tr("正在下载远程原图…") : tr("Loading image..."));
            }
            // A browse thumbnail is enough for an immediate preview. Avoid a
            // second 960px decode competing with the full-image request unless
            // no preview at all is cached for this path.
            if (cachedPreview.isNull() && !remote) {
                m_imageLoader->requestThumbnail(cell.imagePath, QSize(960, 960));
            }
            m_imageLoader->requestImage(cell.imagePath);
            cell.hasImage = false;
            cell.cachedToleranceImage = QImage();
            cell.cachedToleranceThreshold = -1;
            updateCellHeader(cellIndex);
            return;
        }
    } else {
        cell.originalImage = QImage(cell.imagePath);
    }
    updateRotatedImages(cell);
    cell.hasImage = !cell.originalImage.isNull();
    cell.showingPreview = false;
    cell.cachedToleranceImage = QImage();     // Invalidate tolerance cache
    cell.cachedToleranceThreshold = -1;

    // Update geometry
    QRect r = cell.imageContainer->rect();
    cell.imageWidget->setGeometry(r);
    positionImageNameOverlay(cellIndex);

    showOriginalImage(cellIndex, true);  // resetView on initial load
    updateCellHeader(cellIndex);
    refreshToleranceJobsDependingOn(cellIndex);
}

void ComparePanel::preloadImagesForSelection(const QList<QPair<QString, QString>> &selectedImages)
{
    if (!m_imageLoader) {
        return;
    }

    QStringList uniquePaths;
    QSet<QString> seen;
    uniquePaths.reserve(selectedImages.size());
    for (const auto &pair : selectedImages) {
        if (!pair.second.isEmpty() && !seen.contains(pair.second)) {
            seen.insert(pair.second);
            uniquePaths.append(pair.second);
        }
    }

    if (!uniquePaths.isEmpty()) {
        m_imageLoader->cancelImageRequestsExcept(seen);
    }
}

void ComparePanel::reloadAllImages()
{
    const QSize previousReferenceSize = resizeReferenceSize();
    // Walk the cell list and re-issue loadImage for every cell that still
    // holds a path. loadImage already drops the cached original and asks the
    // ImageLoader for a fresh copy — exactly what we need after an upstream
    // setting (e.g. ICC strip) invalidated the loader cache.
    for (int i = 0; i < m_cells.size(); ++i) {
        if (!m_cells[i].imagePath.isEmpty()) {
            loadImage(i);
        }
    }
    if (previousReferenceSize != resizeReferenceSize()) {
        refreshCellsUsingLargestImage();
    }
}

void ComparePanel::clearImage(int cellIndex)
{
    if (cellIndex < 0 || cellIndex >= m_cells.size()) return;

    const QSize previousReferenceSize = resizeReferenceSize();
    ImageCell &cell = m_cells[cellIndex];
    cancelToleranceJobsDependingOn(cellIndex);
    cancelResizeWatcher(cell);
    invalidateResizedCompareImage(cell);
    clearMagnifierAnchor();
    cell.imagePath.clear();
    cell.originalImage = QImage();
    cell.previewImage = QImage();
    resetCellRotation(cell);
    cell.cachedToleranceImage = QImage();
    cell.cachedToleranceThreshold = -1;
    cell.hasImage = false;
    cell.showingPreview = false;
    cell.showingToleranceMap = false;
    cell.toleranceSourceIndex = -1;
    cell.imageWidget->setText(tr("Click a thumbnail\nto compare"));

    if (previousReferenceSize != resizeReferenceSize()) {
        refreshCellsUsingLargestImage();
    }

    updateCellHeader(cellIndex);
    updateMarkButtonsForCell(cellIndex);
}

void ComparePanel::resizeImageCell(int cellIndex)
{
    if (cellIndex < 0 || cellIndex >= m_cells.size()) return;

    ImageCell &cell = m_cells[cellIndex];
    if (!cell.imageContainer) return;

    QRect r = cell.imageContainer->rect();
    cell.imageWidget->setGeometry(r);
    positionImageNameOverlay(cellIndex);
    positionMarkButtonsForCell(cellIndex);

    // ZoomableImageWidget handles redraw internally on resize
}

void ComparePanel::showPreviewImage(int cellIndex, const QImage &preview, bool resetView)
{
    if (cellIndex < 0 || cellIndex >= m_cells.size() || preview.isNull()) return;

    const QSize previousReferenceSize = resizeReferenceSize();
    cancelToleranceJobsDependingOn(cellIndex);
    ImageCell &cell = m_cells[cellIndex];
    markResizeWorkStale(cell);
    invalidateResizedCompareImage(cell);
    cell.previewImage = preview;
    updateRotatedImages(cell);
    cell.showingPreview = true;
    ensureResizedCompareImage(cellIndex);
    cell.imageWidget->setImage(imageForCompare(cellIndex), resetView);

    if (previousReferenceSize != resizeReferenceSize()) {
        refreshCellsUsingLargestImage();
        return;
    }
    refreshToleranceJobsDependingOn(cellIndex);
}

void ComparePanel::showOriginalImage(int cellIndex, bool resetView)
{
    if (cellIndex < 0 || cellIndex >= m_cells.size()) return;

    ImageCell &cell = m_cells[cellIndex];
    markToleranceWorkStale(cell, false);
    ensureResizedCompareImage(cellIndex);
    const QImage displayImage = imageForCompare(cellIndex);
    if (displayImage.isNull()) {
        cell.imageWidget->setText(tr("Failed to load image"));
        return;
    }

    cell.imageWidget->setImage(displayImage, resetView);
    cell.showingPreview = cell.originalImage.isNull() && !cell.previewImage.isNull();
    cell.showingToleranceMap = false;
    cell.toleranceSourceIndex = -1;
}

void ComparePanel::cancelToleranceJobsDependingOn(int cellIndex)
{
    for (int i = 0; i < m_cells.size(); ++i) {
        ImageCell &cell = m_cells[i];
        if (i == cellIndex || cell.toleranceSourceIndex == cellIndex) {
            markToleranceWorkStale(cell, cell.showingToleranceMap);
            cell.cachedToleranceImage = QImage();
            cell.cachedToleranceThreshold = -1;
            // A source change should never leave an old diff on screen. Preserve
            // the target's tolerance intent/source index so a preview/full-image
            // arrival can regenerate it, but show its own base pixels meanwhile.
            if (i != cellIndex && cell.showingToleranceMap && cell.imageWidget) {
                ensureResizedCompareImage(i);
                const QImage base = imageForCompare(i);
                if (!base.isNull()) {
                    cell.imageWidget->setImage(base, false);
                }
            }
        }
    }
}

void ComparePanel::refreshToleranceJobsDependingOn(int cellIndex)
{
    for (int targetIndex = 0; targetIndex < m_cells.size(); ++targetIndex) {
        const ImageCell &target = m_cells.at(targetIndex);
        if (!target.showingToleranceMap || target.toleranceSourceIndex < 0) {
            continue;
        }
        if (targetIndex == cellIndex || target.toleranceSourceIndex == cellIndex) {
            showToleranceMap(target.toleranceSourceIndex, targetIndex);
        }
    }
}

void ComparePanel::cancelToleranceWatcher(ImageCell &cell)
{
    // Bumping the generation makes any in-flight result get dropped when the
    // watcher's finished slot fires. We also detach the watcher so we don't
    // try to apply its result; QtConcurrent::run itself isn't cancellable, so
    // the work keeps running but its output is discarded.
    ++cell.toleranceGeneration;
    cell.pendingToleranceSourceKey = 0;
    cell.pendingToleranceTargetKey = 0;
    cell.pendingToleranceThreshold = -1;
    cell.pendingToleranceSourceIndex = -1;
    cell.toleranceRerunRequested = false;
    if (cell.toleranceCancel) {
        cell.toleranceCancel->store(true, std::memory_order_relaxed);
        cell.toleranceCancel.reset();
    }
    if (cell.toleranceWatcher) {
        cell.toleranceWatcher->disconnect();
        cell.toleranceWatcher->deleteLater();
        cell.toleranceWatcher = nullptr;
    }
}

void ComparePanel::markToleranceWorkStale(ImageCell &cell, bool rerunLatest)
{
    if (!cell.toleranceWatcher) {
        return;
    }
    if (cell.toleranceCancel) {
        cell.toleranceCancel->store(true, std::memory_order_relaxed);
    }
    cell.toleranceRerunRequested = rerunLatest;
}

void ComparePanel::cancelResizeWatcher(ImageCell &cell)
{
    ++cell.resizeGeneration;
    cell.pendingResizeSrcKey = 0;
    cell.pendingResizeRefSize = QSize();
    cell.resizeRerunRequested = false;
    if (cell.resizeCancel) {
        cell.resizeCancel->store(true, std::memory_order_relaxed);
        cell.resizeCancel.reset();
    }
    if (cell.resizeWatcher) {
        cell.resizeWatcher->disconnect();
        cell.resizeWatcher->deleteLater();
        cell.resizeWatcher = nullptr;
    }
}

void ComparePanel::markResizeWorkStale(ImageCell &cell)
{
    // Keep the watcher connected so its completion can schedule the latest
    // desired source/reference. This guarantees at most one queued/active
    // worker per cell during rapid image or reference changes.
    cell.resizeRerunRequested = false;
    if (cell.resizeCancel) {
        cell.resizeCancel->store(true, std::memory_order_relaxed);
    }
}

void ComparePanel::invalidateResizedCompareImage(ImageCell &cell)
{
    cell.resizedCompareImage = QImage();
    cell.resizedCompareSrcKey = 0;
    cell.resizedCompareRefSize = QSize();
}

void ComparePanel::ensureResizedCompareImage(int cellIndex)
{
    if (cellIndex < 0 || cellIndex >= m_cells.size()) {
        return;
    }

    ImageCell &cell = m_cells[cellIndex];
    const QImage baseImage = baseImageForCell(cellIndex);
    const QSize referenceSize = resizeReferenceSize();
    if (!m_resizeToFirstImageEnabled || baseImage.isNull() ||
        !referenceSize.isValid() || baseImage.size() == referenceSize) {
        markResizeWorkStale(cell);
        invalidateResizedCompareImage(cell);
        return;
    }

    const qint64 srcKey = baseImage.cacheKey();
    if (cell.resizedCompareSrcKey == srcKey &&
        cell.resizedCompareRefSize == referenceSize &&
        !cell.resizedCompareImage.isNull()) {
        return;
    }
    scheduleResizedCompareImage(cellIndex, baseImage, referenceSize);
}

void ComparePanel::scheduleResizedCompareImage(int cellIndex,
                                               const QImage &baseImage,
                                               const QSize &referenceSize)
{
    if (cellIndex < 0 || cellIndex >= m_cells.size() || baseImage.isNull() ||
        !referenceSize.isValid() || baseImage.size() == referenceSize) {
        return;
    }

    ImageCell &cell = m_cells[cellIndex];
    const qint64 srcKey = baseImage.cacheKey();
    if (cell.resizeWatcher && cell.pendingResizeSrcKey == srcKey &&
        cell.pendingResizeRefSize == referenceSize) {
        if (cell.resizeCancel &&
            cell.resizeCancel->load(std::memory_order_relaxed)) {
            cell.resizeRerunRequested = true;
        }
        return;
    }

    if (cell.resizeWatcher) {
        if (cell.resizeCancel) {
            cell.resizeCancel->store(true, std::memory_order_relaxed);
        }
        cell.resizeRerunRequested = true;
        return;
    }

    cancelResizeWatcher(cell);
    const quint64 generation = ++cell.resizeGeneration;
    cell.pendingResizeSrcKey = srcKey;
    cell.pendingResizeRefSize = referenceSize;
    auto *watcher = new QFutureWatcher<QImage>(this);
    cell.resizeWatcher = watcher;
    cell.resizeCancel = std::make_shared<std::atomic_bool>(false);
    const auto cancelFlag = cell.resizeCancel;
    QPointer<ComparePanel> guard(this);
    QPointer<QWidget> cellIdentity(cell.container);
    connect(watcher, &QFutureWatcher<QImage>::finished,
            this, [this, guard, watcher, cellIdentity, generation, srcKey, referenceSize]() {
        watcher->deleteLater();
        if (!guard || !cellIdentity) {
            return;
        }

        int cellIndex = -1;
        for (int i = 0; i < m_cells.size(); ++i) {
            if (m_cells[i].container == cellIdentity) {
                cellIndex = i;
                break;
            }
        }
        if (cellIndex < 0) {
            return;
        }

        ImageCell &cell = m_cells[cellIndex];
        if (cell.resizeWatcher != watcher || cell.resizeGeneration != generation) {
            return;
        }
        const bool rerunRequested = cell.resizeRerunRequested;
        cell.resizeWatcher = nullptr;
        cell.resizeCancel.reset();
        cell.pendingResizeSrcKey = 0;
        cell.pendingResizeRefSize = QSize();
        cell.resizeRerunRequested = false;

        if (rerunRequested) {
            ensureResizedCompareImage(cellIndex);
            return;
        }

        const QImage currentBase = baseImageForCell(cellIndex);
        if (currentBase.isNull() || currentBase.cacheKey() != srcKey ||
            resizeReferenceSize() != referenceSize) {
            return;
        }

        const QImage resized = watcher->result();
        if (resized.isNull()) {
            return;
        }
        cell.resizedCompareImage = resized;
        cell.resizedCompareSrcKey = srcKey;
        cell.resizedCompareRefSize = referenceSize;

        // Replace the temporary base-image display only if the user has not
        // switched this cell into a swap/tolerance preview in the meantime.
        if (!cell.showingToleranceMap && cell.imageWidget &&
            cell.imageWidget->image().cacheKey() == currentBase.cacheKey()) {
            cell.imageWidget->setImage(cell.resizedCompareImage, false);
        }
        refreshToleranceJobsDependingOn(cellIndex);
    });

    watcher->setFuture(QtConcurrent::run(m_resizePool.get(),
                                         [baseImage, referenceSize, cancelFlag]() {
        if (cancelFlag->load(std::memory_order_relaxed)) {
            return QImage();
        }
        QImage resized = baseImage.scaled(referenceSize,
                                          Qt::IgnoreAspectRatio,
                                          Qt::SmoothTransformation);
        if (cancelFlag->load(std::memory_order_relaxed)) {
            return QImage();
        }
        return resized;
    }));
}

void ComparePanel::showToleranceMap(int sourceIndex, int targetIndex)
{
    if (sourceIndex < 0 || sourceIndex >= m_cells.size()) return;
    if (targetIndex < 0 || targetIndex >= m_cells.size()) return;

    ImageCell &target = m_cells[targetIndex];
    ensureResizedCompareImage(sourceIndex);
    ensureResizedCompareImage(targetIndex);
    const QImage sourceImage = imageForCompare(sourceIndex);
    const QImage targetImage = imageForCompare(targetIndex);
    if (sourceImage.isNull() || targetImage.isNull()) return;

    // Preserve the user's intent while an async resize-to-largest job prepares the
    // exact aligned pixels. Its completion calls refreshToleranceJobsDependingOn
    // and starts the map once both inputs are ready.
    const bool sourceResizePending = m_cells[sourceIndex].resizeWatcher;
    const bool targetResizePending = m_cells[targetIndex].resizeWatcher;
    if (sourceResizePending || targetResizePending) {
        target.showingToleranceMap = true;
        target.toleranceSourceIndex = sourceIndex;
        markToleranceWorkStale(target, true);
        return;
    }

    // Fast path: cache is valid for this source/threshold — display immediately
    // without re-running the comparer.
    const bool cacheUsable = !target.cachedToleranceImage.isNull()
                             && target.toleranceSourceIndex == sourceIndex
                             && target.cachedToleranceThreshold == m_threshold;

    if (cacheUsable) {
        // A newer in-flight threshold job may still exist while the user slides
        // back to this cached value. Cancel it before returning, otherwise its
        // later completion could overwrite the now-current cached map.
        markToleranceWorkStale(target, false);
        target.imageWidget->setImage(target.cachedToleranceImage, false);
        target.showingToleranceMap = true;
        target.toleranceSourceIndex = sourceIndex;
        return;
    }

    // Mark the intent immediately so click-to-toggle works while the async job
    // is still running, then dispatch the heavy work off the GUI thread.
    target.showingToleranceMap = true;
    target.toleranceSourceIndex = sourceIndex;

    const int threshold = m_threshold;
    const qint64 sourceKey = sourceImage.cacheKey();
    const qint64 targetKey = targetImage.cacheKey();
    if (target.toleranceWatcher) {
        if (target.pendingToleranceSourceIndex == sourceIndex &&
            target.pendingToleranceSourceKey == sourceKey &&
            target.pendingToleranceTargetKey == targetKey &&
            target.pendingToleranceThreshold == threshold &&
            target.toleranceCancel &&
            !target.toleranceCancel->load(std::memory_order_relaxed)) {
            return;
        }
        // Keep only one active/queued job per target. Its completion discards
        // the cancelled generation and submits the then-latest descriptor,
        // rather than retaining a full-resolution QImage pair per slider tick.
        markToleranceWorkStale(target, true);
        return;
    }

    const quint64 generation = ++target.toleranceGeneration;
    auto *watcher = new QFutureWatcher<QImage>(this);
    target.toleranceWatcher = watcher;
    target.toleranceCancel = std::make_shared<std::atomic_bool>(false);
    target.pendingToleranceSourceIndex = sourceIndex;
    target.pendingToleranceSourceKey = sourceKey;
    target.pendingToleranceTargetKey = targetKey;
    target.pendingToleranceThreshold = threshold;
    target.toleranceRerunRequested = false;
    const auto cancelFlag = target.toleranceCancel;

    QPointer<ComparePanel> guard(this);
    connect(watcher, &QFutureWatcher<QImage>::finished,
            this, [this, guard, watcher, generation, sourceIndex, targetIndex, threshold,
                   sourceKey, targetKey]() {
        watcher->deleteLater();
        if (!guard) return;
        if (targetIndex < 0 || targetIndex >= m_cells.size()) return;

        ImageCell &cell = m_cells[targetIndex];
        // Drop stale results — a newer threshold change or source change has
        // already superseded this job. The generation token is the single
        // source of truth for "is this watcher still current".
        if (cell.toleranceWatcher != watcher) return;
        if (cell.toleranceGeneration != generation) return;
        const bool rerunRequested = cell.toleranceRerunRequested;
        cell.toleranceWatcher = nullptr;
        cell.toleranceCancel.reset();
        cell.pendingToleranceSourceKey = 0;
        cell.pendingToleranceTargetKey = 0;
        cell.pendingToleranceThreshold = -1;
        cell.pendingToleranceSourceIndex = -1;
        cell.toleranceRerunRequested = false;
        if (rerunRequested) {
            if (cell.showingToleranceMap && cell.toleranceSourceIndex >= 0) {
                showToleranceMap(cell.toleranceSourceIndex, targetIndex);
            }
            return;
        }
        if (threshold != m_threshold) return;
        if (imageForCompare(sourceIndex).cacheKey() != sourceKey ||
            imageForCompare(targetIndex).cacheKey() != targetKey) {
            return;
        }

        const QImage result = watcher->result();
        if (result.isNull()) return;

        cell.cachedToleranceImage = result;
        cell.cachedToleranceThreshold = threshold;
        cell.toleranceSourceIndex = sourceIndex;

        if (cell.showingToleranceMap && cell.toleranceSourceIndex == sourceIndex) {
            cell.imageWidget->setImage(cell.cachedToleranceImage, false);
        }
    });

    watcher->setFuture(
        ImageComparer::generateToleranceMapAsync(sourceImage, targetImage,
                                                 threshold, cancelFlag));
}

void ComparePanel::showSourceOnTarget(int sourceIndex, int targetIndex)
{
    if (sourceIndex < 0 || sourceIndex >= m_cells.size()) return;
    if (targetIndex < 0 || targetIndex >= m_cells.size()) return;

    ensureResizedCompareImage(sourceIndex);
    const QImage sourceImage = imageForCompare(sourceIndex);
    if (sourceImage.isNull()) return;
    m_cells[targetIndex].imageWidget->setImage(sourceImage, false);
}

int ComparePanel::swapPreviewCellIndex(int sourceIndex, int targetIndex) const
{
    return m_reverseSwapDirectionEnabled ? sourceIndex : targetIndex;
}

void ComparePanel::refreshCellsUsingLargestImage()
{
    if (!m_resizeToFirstImageEnabled || m_cells.isEmpty()) {
        return;
    }

    const QSize referenceSize = resizeReferenceSize();
    for (int i = 0; i < m_cells.size(); ++i) {
        ImageCell &cell = m_cells[i];
        markResizeWorkStale(cell);
        invalidateResizedCompareImage(cell);
        markToleranceWorkStale(cell, cell.showingToleranceMap);
        cell.cachedToleranceImage = QImage();
        cell.cachedToleranceThreshold = -1;
    }

    for (int i = 0; i < m_cells.size(); ++i) {
        ImageCell &cell = m_cells[i];
        const QImage baseImage = baseImageForCell(i);
        if (baseImage.isNull()) {
            continue;
        }

        // If every image is temporarily unavailable (for example while new
        // network files are loading), immediately release the old full-size
        // resample and show the cell's own pixels. Keep tolerance intent so it
        // can regenerate when a new reference arrives.
        if (!referenceSize.isValid()) {
            if (cell.imageWidget) {
                cell.imageWidget->setImage(baseImage, false);
            }
            continue;
        }

        if (cell.showingToleranceMap && cell.toleranceSourceIndex >= 0) {
            showToleranceMap(cell.toleranceSourceIndex, i);
        } else {
            showOriginalImage(i, false);
        }
    }
}

// ---- Compare interaction (mode-dependent) ----

void ComparePanel::onComparePressed(int sourceIndex, int targetIndex)
{
    if (m_compareMode == SwapMode) {
        if (m_reverseSwapDirectionEnabled) {
            showSourceOnTarget(targetIndex, sourceIndex);
        } else {
            showSourceOnTarget(sourceIndex, targetIndex);
        }
    }
    // In ToleranceMode, press does nothing
}

void ComparePanel::onCompareReleased(int sourceIndex, int targetIndex)
{
    if (m_compareMode == SwapMode) {
        const int previewIndex = swapPreviewCellIndex(sourceIndex, targetIndex);
        if (previewIndex >= 0 && previewIndex < m_cells.size()) {
            showOriginalImage(previewIndex);
        }
    }
    // In ToleranceMode, release does nothing
}

void ComparePanel::onCompareClicked(int sourceIndex, int targetIndex)
{
    if (m_compareMode == ToleranceMode) {
        if (targetIndex < 0 || targetIndex >= m_cells.size()) return;

        ImageCell &target = m_cells[targetIndex];
        if (target.showingToleranceMap && target.toleranceSourceIndex == sourceIndex) {
            showOriginalImage(targetIndex);
        } else {
            showToleranceMap(sourceIndex, targetIndex);
        }
    }
    // In SwapMode, click does nothing
}

void ComparePanel::onThresholdChanged(int value)
{
    setComparisonThreshold(value);
}

void ComparePanel::onResizeToFirstImageToggled(bool enabled)
{
    setResizeToFirstImageEnabled(enabled);
}

void ComparePanel::renameCell(int cellIndex)
{
    if (cellIndex < 0 || cellIndex >= m_cells.size()) {
        return;
    }

    bool accepted = false;
    const QString newName = QInputDialog::getText(
        this,
        tr("Rename Comparison Grid"),
        tr("Grid name:"),
        QLineEdit::Normal,
        cellDisplayName(cellIndex),
        &accepted);

    if (!accepted) {
        return;
    }

    m_cells[cellIndex].customDisplayName = newName.trimmed();
    updateCellHeader(cellIndex);
    rebuildCompareButtons();
}

void ComparePanel::rotateCell(int cellIndex, int deltaDegrees)
{
    rotateCells({cellIndex}, deltaDegrees);
}

void ComparePanel::rotateAllCells(int deltaDegrees)
{
    QList<int> indices;
    indices.reserve(m_cells.size());
    for (int i = 0; i < m_cells.size(); ++i) {
        indices.append(i);
    }
    rotateCells(indices, deltaDegrees);
}

void ComparePanel::rotateCells(const QList<int> &cellIndices, int deltaDegrees)
{
    const int normalizedDelta = ImageUtils::normalizeRotationDegrees(deltaDegrees);
    if (normalizedDelta == 0 || cellIndices.isEmpty()) {
        return;
    }

    finishKeyboardComparePreview();

    const QSize previousReferenceSize = resizeReferenceSize();
    QList<int> rotatedIndices;
    rotatedIndices.reserve(cellIndices.size());

    // Pass 1a: update rotation state and invalidate per-cell resize caches across
    // every targeted cell before touching shared reference sizes or dependent jobs.
    for (int cellIndex : cellIndices) {
        if (cellIndex < 0 || cellIndex >= m_cells.size()) {
            continue;
        }
        ImageCell &cell = m_cells[cellIndex];
        if (cell.imagePath.isEmpty() && cell.originalImage.isNull() && cell.previewImage.isNull()) {
            continue;
        }

        cell.rotationDegrees = ImageUtils::normalizeRotationDegrees(
            cell.rotationDegrees + normalizedDelta);
        updateRotatedImages(cell);
        markResizeWorkStale(cell);
        invalidateResizedCompareImage(cell);
        rotatedIndices.append(cellIndex);
    }

    if (rotatedIndices.isEmpty()) {
        return;
    }

    // Pass 1b: invalidate tolerance caches/jobs now that all rotated cells have
    // their updated base geometry.
    for (int cellIndex : std::as_const(rotatedIndices)) {
        cancelToleranceJobsDependingOn(cellIndex);
        ImageCell &cell = m_cells[cellIndex];
        // Never leave a pre-rotation tolerance map visible while the updated
        // async tolerance map (or resized input) is being computed.
        if (cell.showingToleranceMap && cell.imageWidget) {
            const QImage base = baseImageForCell(cellIndex);
            if (!base.isNull()) {
                cell.imageWidget->setImage(base, false);
            }
        }
    }

    for (int cellIndex : std::as_const(rotatedIndices)) {
        updateCellHeader(cellIndex);
    }

    const bool referenceSizeChanged = previousReferenceSize != resizeReferenceSize();
    if (referenceSizeChanged && m_resizeToFirstImageEnabled) {
        refreshCellsUsingLargestImage();
        return;
    }

    // Pass 2: refresh rotated cells and regenerate any dependent tolerance maps.
    QSet<int> refreshedToleranceTargets;
    for (int cellIndex : std::as_const(rotatedIndices)) {
        ImageCell &cell = m_cells[cellIndex];
        if (cell.showingToleranceMap && cell.toleranceSourceIndex >= 0) {
            showToleranceMap(cell.toleranceSourceIndex, cellIndex);
            refreshedToleranceTargets.insert(cellIndex);
        } else if (!baseImageForCell(cellIndex).isNull()) {
            showOriginalImage(cellIndex, false);
        }
    }

    for (int targetIndex = 0; targetIndex < m_cells.size(); ++targetIndex) {
        if (refreshedToleranceTargets.contains(targetIndex)) {
            continue;
        }
        const ImageCell &target = m_cells.at(targetIndex);
        if (!target.showingToleranceMap || target.toleranceSourceIndex < 0) {
            continue;
        }
        if (rotatedIndices.contains(target.toleranceSourceIndex)) {
            showToleranceMap(target.toleranceSourceIndex, targetIndex);
        }
    }
}

void ComparePanel::updateRotatedImages(ImageCell &cell)
{
    cell.rotationDegrees = ImageUtils::normalizeRotationDegrees(cell.rotationDegrees);
    if (cell.rotationDegrees == 0) {
        cell.rotatedOriginalImage = QImage();
        cell.rotatedPreviewImage = QImage();
        return;
    }

    cell.rotatedOriginalImage = cell.originalImage.isNull()
        ? QImage()
        : ImageUtils::rotateByRightAngle(cell.originalImage, cell.rotationDegrees);
    cell.rotatedPreviewImage = (cell.originalImage.isNull() && !cell.previewImage.isNull())
        ? ImageUtils::rotateByRightAngle(cell.previewImage, cell.rotationDegrees)
        : QImage();
}

void ComparePanel::resetCellRotation(ImageCell &cell)
{
    cell.rotationDegrees = 0;
    cell.rotatedOriginalImage = QImage();
    cell.rotatedPreviewImage = QImage();
}

void ComparePanel::updateCellHeader(int cellIndex)
{
    if (cellIndex < 0 || cellIndex >= m_cells.size()) {
        return;
    }

    ImageCell &cell = m_cells[cellIndex];
    cell.imageWidget->setImageInformationSource(cell.imagePath, cell.originalImage);
    if (!cell.headerLabel) {
        updateImageNameOverlay(cellIndex);
        return;
    }

    const QString displayName = cellDisplayName(cellIndex);
    const QString sshServerName = (SshPath::isSshPath(cell.folderPath) && m_sshService)
        ? m_sshService->serverDisplayName(SshPath::serverId(cell.folderPath))
        : QString();
    const QString folderLocation = SshPath::isSshPath(cell.folderPath)
        ? SshPath::displayLocation(cell.folderPath, sshServerName)
        : cell.folderPath;
    if (cell.imagePath.isEmpty()) {
        cell.headerLabel->setText(
            QStringLiteral("%1\n%2").arg(tr("未选择图片"), displayName));
        cell.headerLabel->setToolTip(QStringLiteral("%1\n%2")
                                         .arg(displayName, folderLocation));
        updateImageNameOverlay(cellIndex);
        return;
    }

    QString imageLabel = SshPath::isSshPath(cell.imagePath)
        ? SshPath::fileName(cell.imagePath)
        : QFileInfo(cell.imagePath).fileName();
    const QString imageLocation = SshPath::isSshPath(cell.imagePath)
        ? SshPath::displayLocation(cell.imagePath, sshServerName)
        : cell.imagePath;
    if (!cell.originalImage.isNull()) {
        const QImage &effectiveOriginal =
            (cell.rotationDegrees != 0 && !cell.rotatedOriginalImage.isNull())
                ? cell.rotatedOriginalImage
                : cell.originalImage;
        imageLabel += QStringLiteral("  ·  %1 × %2")
                          .arg(effectiveOriginal.width()).arg(effectiveOriginal.height());
    }
    if (cell.rotationDegrees != 0) {
        imageLabel += QStringLiteral("  ·  %1°").arg(cell.rotationDegrees);
    }
    cell.headerLabel->setText(QStringLiteral("%1\n%2").arg(imageLabel, displayName));
    cell.headerLabel->setToolTip(QStringLiteral("%1\n%2\n%3")
                                     .arg(displayName, imageLabel, imageLocation));
    updateImageNameOverlay(cellIndex);
}

void ComparePanel::updateImageNameOverlay(int cellIndex)
{
    if (cellIndex < 0 || cellIndex >= m_cells.size()) {
        return;
    }

    ImageCell &cell = m_cells[cellIndex];
    if (!cell.nameOverlayLabel) {
        return;
    }

    const QString displayName = cellDisplayName(cellIndex);
    cell.nameOverlayLabel->setText(displayName);
    cell.nameOverlayLabel->setToolTip(
        QStringLiteral("%1\n%2").arg(displayName, cell.folderPath));
    const bool showName = m_imageNameOverlayEnabled && !cell.imagePath.isEmpty();
    cell.nameOverlayLabel->setVisible(showName);
    cell.imageWidget->setInformationTopInset(showName ? 64 : 0);
    positionImageNameOverlay(cellIndex);
}

void ComparePanel::positionImageNameOverlay(int cellIndex)
{
    if (cellIndex < 0 || cellIndex >= m_cells.size()) {
        return;
    }

    ImageCell &cell = m_cells[cellIndex];
    if (!cell.imageContainer || !cell.nameOverlayLabel) {
        return;
    }

    constexpr int margin = 12;
    constexpr int overlayHeight = 52;
    const int width = qMax(0, cell.imageContainer->width() - margin * 2);
    cell.nameOverlayLabel->setGeometry(margin, margin, width, overlayHeight);
    cell.nameOverlayLabel->raise();
}

QString ComparePanel::cellDisplayName(int cellIndex) const
{
    if (cellIndex < 0 || cellIndex >= m_cells.size()) {
        return QString();
    }

    const ImageCell &cell = m_cells[cellIndex];
    if (!cell.customDisplayName.isEmpty()) {
        return cell.customDisplayName;
    }

    if (SshPath::isSshPath(cell.folderPath)) {
        const QString serverName = m_sshService
            ? m_sshService->serverDisplayName(SshPath::serverId(cell.folderPath))
            : QString();
        const QString name = SshPath::displayName(cell.folderPath, serverName);
        if (!name.isEmpty()) {
            return name;
        }
    }

    const QString folderName = QDir(cell.folderPath).dirName();
    if (!folderName.isEmpty()) {
        return folderName;
    }

    return cell.folderPath;
}

QImage ComparePanel::baseImageForCell(int cellIndex) const
{
    if (cellIndex < 0 || cellIndex >= m_cells.size()) return QImage();

    const ImageCell &cell = m_cells[cellIndex];
    if (cell.rotationDegrees != 0) {
        if (!cell.rotatedOriginalImage.isNull()) {
            return cell.rotatedOriginalImage;
        }
        if (!cell.rotatedPreviewImage.isNull()) {
            return cell.rotatedPreviewImage;
        }
    }
    const QImage &original = cell.originalImage;
    const QImage &preview = cell.previewImage;
    return original.isNull() ? preview : original;
}

QSize ComparePanel::resizeReferenceSize() const
{
    if (!m_resizeToFirstImageEnabled || m_cells.isEmpty()) {
        return QSize();
    }

    QSize largestSize;
    qint64 largestPixelCount = -1;
    for (int i = 0; i < m_cells.size(); ++i) {
        const QSize candidate = baseImageForCell(i).size();
        if (!candidate.isValid()) {
            continue;
        }

        const qint64 pixelCount = qint64(candidate.width()) * candidate.height();
        // "Largest" means the greatest pixel area. Width then height provide a
        // deterministic tie-break for differently-shaped images of equal area.
        const bool winsArea = pixelCount > largestPixelCount;
        const bool winsTie = pixelCount == largestPixelCount &&
            (candidate.width() > largestSize.width() ||
             (candidate.width() == largestSize.width() &&
              candidate.height() > largestSize.height()));
        if (winsArea || winsTie) {
            largestSize = candidate;
            largestPixelCount = pixelCount;
        }
    }
    return largestSize;
}

QImage ComparePanel::imageForCompare(int cellIndex) const
{
    const QImage baseImage = baseImageForCell(cellIndex);
    if (baseImage.isNull()) return QImage();

    if (!m_resizeToFirstImageEnabled || m_cells.isEmpty()) {
        return baseImage;
    }

    const QSize referenceSize = resizeReferenceSize();
    if (!referenceSize.isValid()) {
        return baseImage;
    }

    if (baseImage.size() == referenceSize) {
        return baseImage;
    }

    // Pure cache read: scheduling is kept in ensureResizedCompareImage() so
    // result-validation and paint paths cannot mutate async state re-entrantly.
    const ImageCell &cell = m_cells.at(cellIndex);
    const qint64 srcKey = baseImage.cacheKey();
    if (cell.resizedCompareSrcKey == srcKey
        && cell.resizedCompareRefSize == referenceSize
        && !cell.resizedCompareImage.isNull()) {
        return cell.resizedCompareImage;
    }

    // Keep interaction immediate while the smooth aligned version is prepared.
    return baseImage;
}

void ComparePanel::showImageContextMenuForCell(QWidget *cellContainer,
                                               QWidget *sourceWidget,
                                               const QPoint &pos)
{
    if (!cellContainer || !sourceWidget) {
        return;
    }

    for (int i = 0; i < m_cells.size(); ++i) {
        if (m_cells[i].container != cellContainer) {
            continue;
        }

        ImageContextMenu::showMenu(m_cells[i].imagePath,
                                   sourceWidget->mapToGlobal(pos),
                                   this);
        return;
    }
}

void ComparePanel::startCellDrag(int cellIndex)
{
    if (cellIndex < 0 || cellIndex >= m_cells.size() || !m_cells[cellIndex].container) {
        return;
    }

    auto *mimeData = new QMimeData();
    mimeData->setData(QString::fromLatin1(kFolderOrderMimeType),
                      encodeFolderOrderDragIndex(cellIndex));

    auto *drag = new QDrag(this);
    drag->setMimeData(mimeData);

    QPixmap pixmap = m_cells[cellIndex].container->grab();
    if (!pixmap.isNull()) {
        const QSize maxDragPreviewSize(220, 160);
        if (pixmap.width() > maxDragPreviewSize.width() ||
            pixmap.height() > maxDragPreviewSize.height()) {
            pixmap = pixmap.scaled(maxDragPreviewSize,
                                   Qt::KeepAspectRatio,
                                   Qt::SmoothTransformation);
        }
        drag->setPixmap(pixmap);
        drag->setHotSpot(QPoint(pixmap.width() / 2, qMin(36, pixmap.height() / 2)));
    }

    m_cellDragSourceObject = nullptr;
    m_cellDragSourceIndex = -1;
    drag->exec(Qt::MoveAction);
}

int ComparePanel::findCellByDragObject(QObject *object) const
{
    for (int i = 0; i < m_cells.size(); ++i) {
        const ImageCell &cell = m_cells[i];
        if (object == cell.container ||
            object == cell.headerWidget ||
            object == cell.indexBadge ||
            object == cell.headerLabel ||
            object == cell.imageContainer ||
            object == cell.imageWidget) {
            return i;
        }
    }
    return -1;
}

bool ComparePanel::isCellDragHandle(QObject *object) const
{
    for (const ImageCell &cell : m_cells) {
        if (object == cell.container ||
            object == cell.headerWidget ||
            object == cell.indexBadge ||
            object == cell.headerLabel) {
            return true;
        }
    }
    return false;
}

// ---- Zoom/pan synchronization ----

int ComparePanel::findCellByWidget(QObject *widget) const
{
    for (int i = 0; i < m_cells.size(); ++i) {
        if (m_cells[i].imageWidget == widget) {
            return i;
        }
    }
    return -1;
}

void ComparePanel::onCellZoomChanged(double zoomLevel, QPointF focalPoint)
{
    if (m_syncingViews) return; // Prevent recursive sync
    m_syncingViews = true;

    int sourceIdx = findCellByWidget(sender());

    // Check if Ctrl is held — if so, only zoom this cell (independent mode)
    bool ctrlHeld = QApplication::keyboardModifiers() & Qt::ControlModifier;

    if (!ctrlHeld) {
        // Linked mode: sync all other cells. setZoomLevel anchors focalPoint
        // (in normalized image coords) so each cell zooms about the same
        // image-relative point even though their widget sizes may differ.
        // Then sync pan in normalized units so cells with differently-sized
        // images stay aligned on the same image region.
        QPointF normalizedPan;
        if (sourceIdx >= 0 && m_cells[sourceIdx].imageWidget) {
            normalizedPan = m_cells[sourceIdx].imageWidget->normalizedPan();
        }
        for (int i = 0; i < m_cells.size(); ++i) {
            if (i != sourceIdx && m_cells[i].imageWidget) {
                m_cells[i].imageWidget->setZoomLevel(zoomLevel, focalPoint, false);
                if (sourceIdx >= 0) {
                    m_cells[i].imageWidget->setNormalizedPan(normalizedPan, false);
                }
            }
        }
    }

    m_syncingViews = false;
}

void ComparePanel::onCellPanChanged(QPointF normalizedOffset)
{
    if (m_syncingViews) return;
    m_syncingViews = true;

    int sourceIdx = findCellByWidget(sender());

    bool ctrlHeld = QApplication::keyboardModifiers() & Qt::ControlModifier;

    if (!ctrlHeld) {
        // panChanged carries normalized pan, image-size independent.
        for (int i = 0; i < m_cells.size(); ++i) {
            if (i != sourceIdx && m_cells[i].imageWidget) {
                m_cells[i].imageWidget->setNormalizedPan(normalizedOffset, false);
            }
        }
    }

    m_syncingViews = false;
}

void ComparePanel::onCellViewReset()
{
    if (m_syncingViews) return;
    m_syncingViews = true;

    int sourceIdx = findCellByWidget(sender());

    bool ctrlHeld = QApplication::keyboardModifiers() & Qt::ControlModifier;

    if (!ctrlHeld) {
        for (int i = 0; i < m_cells.size(); ++i) {
            if (i != sourceIdx && m_cells[i].imageWidget) {
                m_cells[i].imageWidget->resetView(false);
            }
        }
    }

    m_syncingViews = false;
}

void ComparePanel::onImageReady(const QString &imagePath, const QImage &image)
{
    if (image.isNull()) {
        return;
    }

    const QSize previousReferenceSize = resizeReferenceSize();
    QList<int> changedCells;
    for (int i = 0; i < m_cells.size(); ++i) {
        if (m_cells[i].imagePath != imagePath) {
            continue;
        }

        const bool wantsTolerance = m_cells[i].showingToleranceMap;
        const int toleranceSource = m_cells[i].toleranceSourceIndex;
        cancelToleranceJobsDependingOn(i);
        markResizeWorkStale(m_cells[i]);
        invalidateResizedCompareImage(m_cells[i]);
        // If the full-resolution image is merely replacing a low-res preview that
        // the user has already zoomed into, keep their zoom/pan instead of
        // snapping back to fit. zoom is a fit-relative factor and pan is a
        // normalized offset, so they carry across the resolution change without
        // shifting the visible region. A fresh selection still resets to fit
        // (its preview, or the "Loading" placeholder, leaves zoom at 1.0).
        const bool wasShowingZoomedPreview = m_cells[i].showingPreview
            && m_cells[i].imageWidget
            && !qFuzzyCompare(m_cells[i].imageWidget->zoomLevel(), 1.0);
        m_cells[i].originalImage = image;
        m_cells[i].hasImage = true;
        m_cells[i].showingPreview = false;
        m_cells[i].previewImage = QImage();
        updateRotatedImages(m_cells[i]);
        m_cells[i].cachedToleranceImage = QImage();
        showOriginalImage(i, /*resetView=*/!wasShowingZoomedPreview);
        updateCellHeader(i);
        if (wantsTolerance && toleranceSource >= 0) {
            m_cells[i].showingToleranceMap = true;
            m_cells[i].toleranceSourceIndex = toleranceSource;
        }
        changedCells.append(i);
    }

    const bool referenceSizeChanged = previousReferenceSize != resizeReferenceSize();
    if (referenceSizeChanged) {
        refreshCellsUsingLargestImage();
    }
    for (int changedCell : std::as_const(changedCells)) {
        if (referenceSizeChanged && m_resizeToFirstImageEnabled) {
            // refreshCellsUsingLargestImage already regenerated every cell and
            // every active tolerance map against the new reference size.
            continue;
        }
        refreshToleranceJobsDependingOn(changedCell);
    }
}

void ComparePanel::onThumbnailReady(const QString &imagePath, const QImage &thumbnail)
{
    if (thumbnail.isNull()) {
        return;
    }

    for (int i = 0; i < m_cells.size(); ++i) {
        ImageCell &cell = m_cells[i];
        if (cell.imagePath != imagePath || cell.hasImage) {
            continue;
        }

        const QImage currentPreview = cell.previewImage;
        if (!currentPreview.isNull() &&
            currentPreview.width() * currentPreview.height() >=
                thumbnail.width() * thumbnail.height()) {
            continue;
        }

        showPreviewImage(i, thumbnail, currentPreview.isNull());
    }
}

void ComparePanel::onMarkChanged(const QString &folderPath,
                                 const QString &imagePath,
                                 const QString &category)
{
    Q_UNUSED(category);

    const QString changedFolder = ImageMarkManager::normalizeFolderPath(folderPath);
    const QString changedImage = ImageMarkManager::normalizeImagePath(imagePath);

    for (int i = 0; i < m_cells.size(); ++i) {
        const QString cellFolder = ImageMarkManager::normalizeFolderPath(m_cells[i].folderPath);
        const QString cellImage = ImageMarkManager::normalizeImagePath(m_cells[i].imagePath);
        if (cellFolder == changedFolder && cellImage == changedImage) {
            updateMarkButtonsForCell(i);
        }
    }
}
