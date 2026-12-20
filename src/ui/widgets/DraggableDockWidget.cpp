/**
 * @file   DraggableDockWidget.cpp
 * @brief  停靠分隔条高亮、四边停靠覆盖层与可折叠拖动停靠面板实现。
 */
#include "DraggableDockWidget.h"

#include "ElaIconButton.h"
#include "ElaText.h"
#include "ElaTheme.h"
#include "service/LanguageManager.h"

#include <QApplication>
#include <QCursor>
#include <QHBoxLayout>
#include <QMainWindow>
#include <QMouseEvent>
#include <QPainter>
#include <QPen>
#include <QPolygon>
#include <QPushButton>
#include <QResizeEvent>
#include <QStyle>
#include <QTimerEvent>

#include <algorithm>

DockResizeHighlight::DockResizeHighlight(QWidget* parent)
    : QWidget(parent)
{
    setAttribute(Qt::WA_TransparentForMouseEvents);
    setAttribute(Qt::WA_NoSystemBackground);
    setFocusPolicy(Qt::NoFocus);
    hide();
}

void DockResizeHighlight::paintEvent(QPaintEvent* event)
{
    Q_UNUSED(event);

    QPainter painter(this);
    painter.fillRect(rect(), ElaThemeColor(eTheme->getThemeMode(), PrimaryNormal));
}

DockDropOverlay::DockDropOverlay(QWidget* parent)
    : QWidget(parent)
{
    setAttribute(Qt::WA_TransparentForMouseEvents);
    setAttribute(Qt::WA_NoSystemBackground);
    setFocusPolicy(Qt::NoFocus);
    hide();
}

void DockDropOverlay::begin(Qt::DockWidgetAreas allowedAreas, const QString& panelTitle)
{
    _allowedAreas = allowedAreas;
    _activeArea = Qt::NoDockWidgetArea;
    _panelTitle = panelTitle;
    _pointerPos = QPoint(-1, -1);
    syncGeometry();
    show();
    raise();
    update();
}

void DockDropOverlay::updateTarget(const QPoint& globalPosition)
{
    syncGeometry();
    raise();

    // 将主窗口四条边划为停靠命中区。左右区域优先，避免鼠标位于
    // 窗口角落时同时命中横向和纵向区域而产生抖动。
    Qt::DockWidgetArea area = Qt::NoDockWidgetArea;
    const QPoint position = mapFromGlobal(globalPosition);
    const bool pointerMoved = (_pointerPos != position);
    _pointerPos = position;
    if (rect().contains(position)) {
        if (_allowedAreas.testFlag(Qt::LeftDockWidgetArea)
            && leftTargetRect().contains(position)) {
            area = Qt::LeftDockWidgetArea;
        } else if (_allowedAreas.testFlag(Qt::RightDockWidgetArea)
                   && rightTargetRect().contains(position)) {
            area = Qt::RightDockWidgetArea;
        } else if (_allowedAreas.testFlag(Qt::TopDockWidgetArea)
                   && topTargetRect().contains(position)) {
            area = Qt::TopDockWidgetArea;
        } else if (_allowedAreas.testFlag(Qt::BottomDockWidgetArea)
                   && bottomTargetRect().contains(position)) {
            area = Qt::BottomDockWidgetArea;
        }
    }

    if (_activeArea == area && !pointerMoved)
        return;

    _activeArea = area;
    update();
}

void DockDropOverlay::finish()
{
    _activeArea = Qt::NoDockWidgetArea;
    _panelTitle.clear();
    _pointerPos = QPoint(-1, -1);
    hide();
}

void DockDropOverlay::paintEvent(QPaintEvent* event)
{
    Q_UNUSED(event);

    QPainter painter(this);
    painter.setRenderHint(QPainter::Antialiasing);
    painter.fillRect(rect(), QColor(0, 0, 0, 42));

    QColor accent = ElaThemeColor(eTheme->getThemeMode(), PrimaryNormal);
    if (!accent.isValid())
        accent = QColor(0, 120, 212);

    if (_allowedAreas.testFlag(Qt::LeftDockWidgetArea))
        paintTarget(painter, leftTargetRect(), Qt::LeftDockWidgetArea, accent);
    if (_allowedAreas.testFlag(Qt::RightDockWidgetArea))
        paintTarget(painter, rightTargetRect(), Qt::RightDockWidgetArea, accent);
    if (_allowedAreas.testFlag(Qt::TopDockWidgetArea))
        paintTarget(painter, topTargetRect(), Qt::TopDockWidgetArea, accent);
    if (_allowedAreas.testFlag(Qt::BottomDockWidgetArea))
        paintTarget(painter, bottomTargetRect(), Qt::BottomDockWidgetArea, accent);

    if (!_panelTitle.isEmpty() && _pointerPos.x() >= 0 && _pointerPos.y() >= 0)
        paintDragGhost(painter, accent);
}

int DockDropOverlay::targetWidth() const noexcept
{
    constexpr int minimumTargetWidth = 96;
    constexpr int maximumTargetWidth = 360;
    return std::clamp(width() / 4, minimumTargetWidth, maximumTargetWidth);
}

QRect DockDropOverlay::leftTargetRect() const noexcept
{
    return QRect(0, 0, targetWidth(), height());
}

QRect DockDropOverlay::rightTargetRect() const noexcept
{
    const int zoneWidth = targetWidth();
    return QRect(width() - zoneWidth, 0, zoneWidth, height());
}

int DockDropOverlay::targetHeight() const noexcept
{
    // 上下停靠提示随窗口高度缩放，同时限制尺寸，避免过小难以命中
    // 或过大遮挡中央终端内容。
    constexpr int minimumTargetHeight = 72;
    constexpr int maximumTargetHeight = 240;
    return std::clamp(height() / 4, minimumTargetHeight, maximumTargetHeight);
}

QRect DockDropOverlay::topTargetRect() const noexcept
{
    return QRect(0, 0, width(), targetHeight());
}

QRect DockDropOverlay::bottomTargetRect() const noexcept
{
    const int zoneHeight = targetHeight();
    return QRect(0, height() - zoneHeight, width(), zoneHeight);
}

void DockDropOverlay::syncGeometry()
{
    if (const QWidget* const host = parentWidget())
        setGeometry(host->contentsRect());
}

void DockDropOverlay::paintTarget(QPainter& painter, const QRect& target,
                                  Qt::DockWidgetArea area,
                                  const QColor& accent)
{
    const bool active = _activeArea == area;
    const QRect card = target.adjusted(8, 8, -8, -8);

    QColor fill = accent;
    fill.setAlpha(active ? 86 : 30);
    QColor outline = accent;
    outline.setAlpha(active ? 235 : 115);

    painter.setPen(QPen(outline, active ? 2.0 : 1.0));
    painter.setBrush(fill);
    painter.drawRoundedRect(card, 8, 8);

    const QPoint center = card.center();
    const QPoint iconCenter(center.x(), center.y() - 10);
    constexpr int arrowHalfHeight = 10;
    constexpr int arrowWidth = 7;
    QPolygon chevron;
    QString label;
    if (area == Qt::LeftDockWidgetArea || area == Qt::RightDockWidgetArea) {
        const int direction = area == Qt::LeftDockWidgetArea ? -1 : 1;
        label = area == Qt::LeftDockWidgetArea ? tr("Left") : tr("Right");
        chevron = QPolygon({
            QPoint(iconCenter.x() - direction * arrowWidth,
                   iconCenter.y() - arrowHalfHeight),
            iconCenter,
            QPoint(iconCenter.x() - direction * arrowWidth,
                   iconCenter.y() + arrowHalfHeight)});
    } else {
        const int direction = area == Qt::TopDockWidgetArea ? -1 : 1;
        label = area == Qt::TopDockWidgetArea ? tr("Top") : tr("Bottom");
        chevron = QPolygon({
            QPoint(iconCenter.x() - arrowHalfHeight,
                   iconCenter.y() - direction * arrowWidth),
            iconCenter,
            QPoint(iconCenter.x() + arrowHalfHeight,
                   iconCenter.y() - direction * arrowWidth)});
    }
    painter.setPen(QPen(outline, active ? 2.6 : 2.0,
                        Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
    painter.drawPolyline(chevron);

    QFont labelFont = font();
    labelFont.setPixelSize(12);
    labelFont.setWeight(active ? QFont::DemiBold : QFont::Medium);
    painter.setFont(labelFont);
    painter.setPen(active ? ElaThemeColor(eTheme->getThemeMode(), BasicText) : outline);
    const QRect textRect(card.left() + 8, iconCenter.y() + 14, card.width() - 16, 20);
    painter.drawText(textRect, Qt::AlignHCenter | Qt::AlignTop, label);
}

void DockDropOverlay::paintDragGhost(QPainter& painter, const QColor& accent)
{
    const auto mode = eTheme->getThemeMode();
    QFont ghostFont = font();
    ghostFont.setPixelSize(12);
    ghostFont.setWeight(QFont::DemiBold);
    const QFontMetrics fm(ghostFont);
    const QString text = fm.elidedText(_panelTitle, Qt::ElideRight, 220);
    const int pillW = std::min(256, fm.horizontalAdvance(text) + 28);
    constexpr int pillH = 30;
    const int x = std::clamp(_pointerPos.x() + 14, 8, std::max(8, width() - pillW - 8));
    const int y = std::clamp(_pointerPos.y() + 14, 8, std::max(8, height() - pillH - 8));
    const QRectF pill(x, y, pillW, pillH);

    painter.setPen(QPen(accent, 1.5));
    painter.setBrush(ElaThemeColor(mode, PopupBase));
    painter.drawRoundedRect(pill, 8, 8);

    painter.setFont(ghostFont);
    painter.setPen(ElaThemeColor(mode, BasicText));
    painter.drawText(pill.adjusted(12, 0, -12, 0), Qt::AlignLeft | Qt::AlignVCenter, text);
}

DraggableDockWidget::DraggableDockWidget(const QString& title, QWidget* parent)
    : QDockWidget(title, parent)
    , _dropOverlay(new DockDropOverlay(parent))
    , _dockHost(qobject_cast<QMainWindow*>(parent))
{
    _titleBar = new QWidget(this);
    _titleBar->setCursor(Qt::SizeAllCursor);
    _titleBar->setFocusPolicy(Qt::NoFocus);
    _titleBar->setMouseTracking(true);
    _titleBar->setFixedHeight(32);
    _titleBar->installEventFilter(this);

    auto* titleLayout = new QHBoxLayout(_titleBar);
    titleLayout->setContentsMargins(4, 0, 8, 0);
    titleLayout->setSpacing(4);

    _titleDragHandle = new ElaIconButton(
        ElaIconType::GripVertical, 12, 16, 16, _titleBar);
    _titleDragHandle->setAttribute(Qt::WA_TransparentForMouseEvents);
    _titleDragHandle->setFocusPolicy(Qt::NoFocus);
    _titleDragHandle->setOpacity(0.65);
    _titleDragHandle->setAccessibleName(title);
    titleLayout->addWidget(_titleDragHandle, 0, Qt::AlignVCenter);

    // 标题用 ElaText：自订阅 themeModeChanged 并在 paintEvent 里自愈，避免主题切换残留旧字色。
    _titleLabel = new ElaText(title, _titleBar);
    _titleLabel->setTextFormat(Qt::PlainText);
    _titleLabel->setTextStyle(ElaTextType::Body);
    _titleLabel->setWordWrap(false);
    _titleLabel->setAttribute(Qt::WA_TransparentForMouseEvents);
    _titleLabel->setAlignment(Qt::AlignLeft | Qt::AlignVCenter);
    titleLayout->addWidget(_titleLabel, 1);

    // 收起按钮属于所有可拖动工具面板的统一标题栏交互，并固定在关闭按钮左侧。
    _titleCollapseButton = new ElaIconButton(
        ElaIconType::AngleLeft, 11, 24, 24, _titleBar);
    _titleCollapseButton->setObjectName(QStringLiteral("dockCollapseButton"));
    _titleCollapseButton->setCursor(Qt::ArrowCursor);
    titleLayout->addWidget(_titleCollapseButton, 0, Qt::AlignVCenter);

    // 使用自定义标题栏后，QDockWidget 不再自动绘制关闭按钮，
    // 因此在标题栏中补回关闭入口，并随 DockWidgetClosable 同步显隐。
    _titleCloseButton = new ElaIconButton(
        ElaIconType::Xmark, 11, 24, 24, _titleBar);
    _titleCloseButton->setObjectName(QStringLiteral("dockCloseButton"));
    _titleCloseButton->setAccessibleName(tr("Close panel"));
    _titleCloseButton->setToolTip(tr("Close panel"));
    _titleCloseButton->setCursor(Qt::ArrowCursor);
    titleLayout->addWidget(_titleCloseButton, 0, Qt::AlignVCenter);
    setTitleBarWidget(_titleBar);

    connect(_titleCloseButton, &QPushButton::clicked,
            this, &QDockWidget::close);
    connect(_titleCollapseButton, &QPushButton::clicked,
            this, [this]() { setCollapsed(!_collapsed); });
    connect(this, &QDockWidget::featuresChanged, this,
            [this](QDockWidget::DockWidgetFeatures) {
        updateTitleBarControls();
    });
    connect(this, &QDockWidget::dockLocationChanged, this,
            [this](Qt::DockWidgetArea area) {
        _lastDockArea = area;
        if (_collapsed)
            applyCollapsedState(true);
        else
            updateTitleBarControls();
    });
    connect(this, &QDockWidget::topLevelChanged, this, [this](bool) {
        if (_collapsed)
            applyCollapsedState(true);
        else
            updateTitleBarControls();
    });
    connect(this, &QDockWidget::windowTitleChanged, this,
            [this](const QString& windowTitle) {
        _titleDragHandle->setAccessibleName(windowTitle);
        _titleLabel->setText(windowTitle);
        updateTitleBarControls();
    });
    connect(&LanguageManager::instance(), &LanguageManager::languageChanged,
            this, [this](const QString&) { retranslateUi(); });
    retranslateUi();
    setMouseTracking(true);
}

void DraggableDockWidget::setCollapsed(bool collapsed)
{
    if (_collapsed == collapsed) {
        updateTitleBarControls();
        return;
    }

    if (collapsed) {
        if (width() >= MinimumExpandedExtent)
            _expandedWidth = width();
        if (height() >= MinimumExpandedExtent)
            _expandedHeight = height();
    }
    _collapsed = collapsed;
    applyCollapsedState(true);
}

void DraggableDockWidget::setExpandedSize(int width, int height) noexcept
{
    _expandedWidth = std::max(MinimumExpandedExtent, width);
    _expandedHeight = std::max(MinimumExpandedExtent, height);
}

void DraggableDockWidget::setFitTitleWidth(bool enabled)
{
    _fitTitleWidth = enabled;
    updateTitleBarControls();
}

bool DraggableDockWidget::eventFilter(QObject* watched, QEvent* event)
{
    if (watched != _titleBar)
        return QDockWidget::eventFilter(watched, event);

    switch (event->type()) {
    case QEvent::MouseButtonPress:
    case QEvent::MouseMove:
    case QEvent::MouseButtonRelease:
    case QEvent::MouseButtonDblClick: {
        const auto* const mouseEvent = static_cast<QMouseEvent*>(event);
        const bool continuesDrag =
            (event->type() == QEvent::MouseMove
             || event->type() == QEvent::MouseButtonRelease)
            && (_dragPending || _dragging);

        // 只有左侧拖动图标和标题文字属于拖动锚点。按钮及其周围区域
        // 不再向 QDockWidget 转发鼠标事件，避免收起、关闭操作触发拖动。
        if (!continuesDrag
            && !isDragAnchorPosition(mouseEvent->position().toPoint())) {
            return QDockWidget::eventFilter(watched, event);
        }

        const QPoint dockPosition = _titleBar->mapTo(
            this, mouseEvent->position().toPoint());
        QMouseEvent forwardedEvent(
            mouseEvent->type(), QPointF(dockPosition),
            mouseEvent->globalPosition(), mouseEvent->button(),
            mouseEvent->buttons(), mouseEvent->modifiers(),
            mouseEvent->pointingDevice());
        QApplication::sendEvent(this, &forwardedEvent);
        return true;
    }
    default:
        return QDockWidget::eventFilter(watched, event);
    }
}

bool DraggableDockWidget::event(QEvent* event)
{
    bool finishDragAfterDispatch = false;
    switch (event->type()) {
    case QEvent::MouseButtonPress: {
        const auto* const mouseEvent = static_cast<QMouseEvent*>(event);
        _dragPending = mouseEvent->button() == Qt::LeftButton
            && isTitleBarPosition(mouseEvent->position().toPoint());
        break;
    }
    case QEvent::MouseMove: {
        const auto* const mouseEvent = static_cast<QMouseEvent*>(event);
        if (_dragPending && mouseEvent->buttons().testFlag(Qt::LeftButton))
            beginDockDrag();
        if (_dragging && _dropOverlay)
            _dropOverlay->updateTarget(mouseEvent->globalPosition().toPoint());
        break;
    }
    case QEvent::MouseButtonRelease: {
        const auto* const mouseEvent = static_cast<QMouseEvent*>(event);
        finishDragAfterDispatch = mouseEvent->button() == Qt::LeftButton;
        break;
    }
    default:
        break;
    }

    const bool handled = QDockWidget::event(event);
    if (_fitTitleWidth && _titleCloseButton
        && (event->type() == QEvent::LayoutRequest
            || event->type() == QEvent::FontChange
            || event->type() == QEvent::StyleChange)) {
        updateTitleMinimumWidth();
    }
    if (finishDragAfterDispatch) {
        endDockDrag();
    } else if (_dragging && _dropOverlay) {
        // Qt may re-stack the main-window children while unplugging the
        // dock. Re-raise the visual hint after native dock processing.
        _dropOverlay->updateTarget(QCursor::pos());
    }
    return handled;
}

void DraggableDockWidget::timerEvent(QTimerEvent* event)
{
    if (event->timerId() != _dragTimerId) {
        QDockWidget::timerEvent(event);
        return;
    }

    if (!QApplication::mouseButtons().testFlag(Qt::LeftButton)) {
        endDockDrag();
        return;
    }

    if (_dropOverlay)
        _dropOverlay->updateTarget(QCursor::pos());
}

void DraggableDockWidget::resizeEvent(QResizeEvent* event)
{
    QDockWidget::resizeEvent(event);
    if (_collapsed)
        return;
    if (event->size().width() >= MinimumExpandedExtent)
        _expandedWidth = event->size().width();
    if (event->size().height() >= MinimumExpandedExtent)
        _expandedHeight = event->size().height();
}

Qt::DockWidgetArea DraggableDockWidget::currentDockArea() const
{
    if (_dockHost) {
        const Qt::DockWidgetArea area = _dockHost->dockWidgetArea(
            const_cast<DraggableDockWidget*>(this));
        if (area != Qt::NoDockWidgetArea)
            return area;
    }
    return _lastDockArea;
}

Qt::Orientation DraggableDockWidget::resizeOrientation() const
{
    const Qt::DockWidgetArea area = currentDockArea();
    return area == Qt::TopDockWidgetArea || area == Qt::BottomDockWidgetArea
        ? Qt::Vertical : Qt::Horizontal;
}

ElaIconType::IconName DraggableDockWidget::collapseIcon() const
{
    switch (currentDockArea()) {
    case Qt::RightDockWidgetArea:
        return _collapsed ? ElaIconType::AngleLeft : ElaIconType::AngleRight;
    case Qt::TopDockWidgetArea:
        return _collapsed ? ElaIconType::AngleDown : ElaIconType::AngleUp;
    case Qt::BottomDockWidgetArea:
        return _collapsed ? ElaIconType::AngleUp : ElaIconType::AngleDown;
    case Qt::LeftDockWidgetArea:
    case Qt::NoDockWidgetArea:
    default:
        return _collapsed ? ElaIconType::AngleRight : ElaIconType::AngleLeft;
    }
}

void DraggableDockWidget::retranslateUi()
{
    if (_titleCloseButton) {
        _titleCloseButton->setAccessibleName(tr("Close panel"));
        _titleCloseButton->setToolTip(tr("Close panel"));
    }
    updateTitleBarControls();
}

void DraggableDockWidget::updateTitleBarControls()
{
    const bool narrow = _collapsed && resizeOrientation() == Qt::Horizontal;
    _titleDragHandle->setVisible(!narrow);
    _titleLabel->setVisible(!narrow);
    _titleCloseButton->setVisible(
        !narrow && features().testFlag(QDockWidget::DockWidgetClosable));
    _titleCollapseButton->setAwesome(collapseIcon());
    const QString actionText = _collapsed
        ? tr("Expand panel") : tr("Collapse panel");
    _titleCollapseButton->setAccessibleName(actionText);
    _titleCollapseButton->setToolTip(actionText);
    updateTitleMinimumWidth();
}

void DraggableDockWidget::updateTitleMinimumWidth()
{
    if (!_fitTitleWidth)
        return;
    // 左右折叠时隐藏标题，仍允许收窄到 40；其他状态保留完整标题宽度。
    if (_collapsed && resizeOrientation() == Qt::Horizontal)
        return;
    const QMargins margins = contentsMargins();
    const int titleWidth = _titleBar->layout()->sizeHint().width()
        + margins.left() + margins.right();
    const int requiredWidth = std::max(MinimumExpandedExtent, titleWidth);
    if (minimumWidth() != requiredWidth)
        setMinimumWidth(requiredWidth);
}

void DraggableDockWidget::applyCollapsedState(bool resizeDock)
{
    // 先解除另一方向可能遗留的限制，再根据当前停靠边设置宽或高。
    setMinimumWidth(0);
    setMaximumWidth(QWIDGETSIZE_MAX);
    setMinimumHeight(0);
    setMaximumHeight(QWIDGETSIZE_MAX);

    if (QWidget* content = widget())
        content->setVisible(!_collapsed);

    const Qt::Orientation orientation = resizeOrientation();
    if (_collapsed) {
        if (orientation == Qt::Horizontal) {
            setMinimumWidth(CollapsedExtent);
            setMaximumWidth(CollapsedExtent);
        } else {
            setMinimumHeight(CollapsedExtent);
            setMaximumHeight(CollapsedExtent);
        }
    }
    updateTitleBarControls();

    if (!resizeDock)
        return;
    const int extent = _collapsed
        ? CollapsedExtent
        : (orientation == Qt::Horizontal ? _expandedWidth : _expandedHeight);
    if (_dockHost && !isFloating()) {
        _dockHost->resizeDocks({this}, {extent}, orientation);
    } else if (isFloating()) {
        resize(orientation == Qt::Horizontal ? extent : width(),
               orientation == Qt::Vertical ? extent : height());
    }
}

bool DraggableDockWidget::isDragAnchorPosition(const QPoint& position) const
{
    const auto containsPosition = [&position](const QWidget* widget) {
        return widget && widget->isVisible()
            && widget->geometry().contains(position);
    };
    return containsPosition(_titleDragHandle) || containsPosition(_titleLabel);
}

bool DraggableDockWidget::isTitleBarPosition(const QPoint& position) const
{
    if (!_titleBar || !_titleBar->isVisible())
        return false;

    // Dock 层再次按精确锚点校验，确保按钮事件即使传播到父控件，
    // 也不会被识别为拖动起点。
    const QPoint titleBarPosition = _titleBar->mapFrom(this, position);
    return isDragAnchorPosition(titleBarPosition);
}

void DraggableDockWidget::beginDockDrag()
{
    if (_dragging || !_dropOverlay)
        return;

    _dragging = true;
    _managedDockAreas = allowedAreas();

    // QMainWindow normally paints and applies its own dock preview. Keep
    // QDockWidget for the final layout, but suspend native drop targets
    // while dragging so the custom overlay is the single source of truth.
    setAllowedAreas(Qt::NoDockWidgetArea);
    _dropOverlay->begin(_managedDockAreas, windowTitle());
    _dropOverlay->updateTarget(QCursor::pos());
    _dragTimerId = startTimer(16, Qt::PreciseTimer);
}

void DraggableDockWidget::endDockDrag()
{
    _dragPending = false;
    if (!_dragging)
        return;

    _dragging = false;
    if (_dragTimerId != 0) {
        killTimer(_dragTimerId);
        _dragTimerId = 0;
    }

    const Qt::DockWidgetArea targetArea = _dropOverlay
        ? _dropOverlay->activeArea()
        : Qt::NoDockWidgetArea;
    setAllowedAreas(_managedDockAreas);

    if (_dropOverlay)
        _dropOverlay->finish();

    if (_dockHost && targetArea != Qt::NoDockWidgetArea
        && _managedDockAreas.testFlag(targetArea)) {
        _dockHost->addDockWidget(targetArea, this);
        setFloating(false);
    }
}
