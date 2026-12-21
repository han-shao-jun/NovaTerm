#include "TitleBarTabStrip.h"

#include "ElaDef.h"
#include "ElaMenu.h"
#include "ElaTheme.h"
#include "ui/app/UiThemeApplier.h"
#include "ui/widgets/DialogThemeHelper.h"

#include <QApplication>
#include <QFontMetrics>
#include <QHelpEvent>
#include <QLinearGradient>
#include <QMouseEvent>
#include <QPaintEvent>
#include <QPainter>
#include <QPainterPath>
#include <QToolTip>
#include <QWheelEvent>

#include <algorithm>
#include <cmath>

namespace {

constexpr double kPi = 3.14159265358979323846;

QFont iconFont(int pixelSize)
{
    QFont f(QStringLiteral("ElaAwesome"));
    f.setPixelSize(pixelSize);
    return f;
}

QString iconGlyph(ElaIconType::IconName icon)
{
    return QChar(static_cast<ushort>(icon));
}

QPainterPath topRoundedRectPath(const QRectF& rect, qreal radius)
{
    const qreal r = std::min({radius, rect.width() / 2.0, rect.height()});
    QPainterPath path;
    path.moveTo(rect.left(), rect.bottom());
    path.lineTo(rect.left(), rect.top() + r);
    path.quadTo(rect.left(), rect.top(), rect.left() + r, rect.top());
    path.lineTo(rect.right() - r, rect.top());
    path.quadTo(rect.right(), rect.top(), rect.right(), rect.top() + r);
    path.lineTo(rect.right(), rect.bottom());
    path.closeSubpath();
    return path;
}

} // namespace

TitleBarTabStrip::TitleBarTabStrip(QWidget* parent)
    : QWidget(parent)
{
    setFixedHeight(BarHeight);
    setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    setMouseTracking(true);
    setAttribute(Qt::WA_Hover, true);

    _pulseTimer.setInterval(50);
    connect(&_pulseTimer, &QTimer::timeout, this, [this]() {
        update(_pulseRegion);
    });

    connect(eTheme, &ElaTheme::themeModeChanged, this, [this](ElaThemeType::ThemeMode) {
        update();
    });
    connect(&NovaTerm::Ui::UiThemeApplier::instance(),
            &NovaTerm::Ui::UiThemeApplier::themeChanged,
            this, [this](const NovaTerm::Ui::ResolvedUiTheme&) {
                update();
            });
}

TitleBarTabStrip::~TitleBarTabStrip() = default;

int TitleBarTabStrip::addTab(QWidget* page, const QString& title, TransportKind kind)
{
    if (!page)
        return -1;
    const int existing = indexOf(page);
    if (existing >= 0) {
        _tabs[existing].title = title;
        _tabs[existing].kind = kind;
        relayout();
        update();
        return existing;
    }

    TabItem item;
    item.page = page;
    item.title = title;
    item.kind = kind;
    item.connected = true;
    item.canReconnect = false;
    _tabs.append(std::move(item));
    connect(page, &QObject::destroyed, this, [this, page] {
        if (_unreadPages.remove(page))
            updateActivityTimer();
    });
    const int newIndex = _tabs.size() - 1;
    if (_currentIndex < 0)
        _currentIndex = newIndex;
    relayout();
    ensureCurrentTabVisible();
    update();
    return newIndex;
}

void TitleBarTabStrip::removeTab(QWidget* page)
{
    const int idx = indexOf(page);
    if (idx < 0)
        return;
    _unreadPages.remove(page);
    _tabs.removeAt(idx);
    if (_tabs.isEmpty()) {
        _currentIndex = -1;
    } else if (_currentIndex >= _tabs.size()) {
        _currentIndex = _tabs.size() - 1;
    } else if (_currentIndex > idx) {
        --_currentIndex;
    }
    _unreadPages.remove(currentPage());
    if (_hoveredTab >= _tabs.size())
        _hoveredTab = -1;
    _dragIndex = -1;
    _dragging = false;
    relayout();
    ensureCurrentTabVisible();
    update();
    emit currentPageChanged(currentPage());
}

void TitleBarTabStrip::setCurrentPage(QWidget* page)
{
    const int idx = indexOf(page);
    if (idx < 0)
        return;
    const bool changed = (_currentIndex != idx);
    _currentIndex = idx;
    _unreadPages.remove(page);
    relayout();
    ensureCurrentTabVisible();
    update();
    if (changed)
        emit currentPageChanged(page);
}

QWidget* TitleBarTabStrip::currentPage() const noexcept
{
    if (_currentIndex < 0 || _currentIndex >= _tabs.size())
        return nullptr;
    return _tabs.at(_currentIndex).page.data();
}

int TitleBarTabStrip::indexOf(const QWidget* page) const noexcept
{
    if (!page)
        return -1;
    for (int i = 0; i < _tabs.size(); ++i) {
        if (_tabs.at(i).page.data() == page)
            return i;
    }
    return -1;
}

QWidget* TitleBarTabStrip::pageAt(int index) const noexcept
{
    if (index < 0 || index >= _tabs.size())
        return nullptr;
    return _tabs.at(index).page.data();
}

void TitleBarTabStrip::setTabTitle(QWidget* page, const QString& title)
{
    const int idx = indexOf(page);
    if (idx < 0 || _tabs[idx].title == title)
        return;
    _tabs[idx].title = title;
    relayout();
    update();
}

void TitleBarTabStrip::setTabTransportKind(QWidget* page, TransportKind kind)
{
    const int idx = indexOf(page);
    if (idx < 0 || _tabs[idx].kind == kind)
        return;
    _tabs[idx].kind = kind;
    update();
}

void TitleBarTabStrip::setTabConnectionState(QWidget* page, bool connected, bool canReconnect)
{
    const int idx = indexOf(page);
    if (idx < 0)
        return;
    if (_tabs[idx].connected == connected && _tabs[idx].canReconnect == canReconnect)
        return;
    _tabs[idx].connected = connected;
    _tabs[idx].canReconnect = canReconnect;
    relayout();
    update();
}

void TitleBarTabStrip::markTabActivity(QWidget* page)
{
    Q_ASSERT(page);
    if (page == currentPage() || _unreadPages.contains(page))
        return;
    const int idx = indexOf(page);
    if (idx < 0)
        return;
    _unreadPages.insert(page);
    updateActivityTimer();
    update(_geometries.at(idx).dotRect.adjusted(-2, -2, 2, 2));
}

void TitleBarTabStrip::setWindowActive(bool active)
{
    if (_windowActive == active)
        return;
    _windowActive = active;
    update();
}

QString TitleBarTabStrip::uniqueTabTitle(const QString& baseTitle,
                                         const QWidget* excludedPage) const
{
    const QString trimmed = baseTitle.trimmed();
    if (trimmed.isEmpty())
        return baseTitle;

    auto titleInUse = [this, excludedPage](const QString& candidate) {
        for (const TabItem& item : _tabs) {
            if (item.page.data() == excludedPage)
                continue;
            if (item.title == candidate)
                return true;
        }
        return false;
    };

    if (!titleInUse(trimmed))
        return trimmed;
    for (int suffix = 2;; ++suffix) {
        const QString candidate = QStringLiteral("%1:%2").arg(trimmed).arg(suffix);
        if (!titleInUse(candidate))
            return candidate;
    }
}

bool TitleBarTabStrip::isInteractiveAt(const QPoint& globalPos) const
{
    if (!isVisible())
        return false;
    const QPoint local = mapFromGlobal(globalPos);
    if (!rect().contains(local))
        return false;
    if (_newButtonRect.contains(local))
        return true;
    return _stripClipRect.contains(local) && tabIndexAt(local) >= 0;
}

QPoint TitleBarTabStrip::newSessionMenuAnchor() const
{
    return mapToGlobal(QPoint(_newButtonRect.left(), _newButtonRect.bottom() + 2));
}

int TitleBarTabStrip::tabWidthFor(const TabItem& item) const
{
    QFont textFont = font();
    textFont.setPixelSize(12);
    textFont.setWeight(QFont::DemiBold);
    const QFontMetrics fm(textFont);
    const bool showReconnect = !item.connected && item.canReconnect;
    const int chrome = showReconnect ? 107 : 81;
    return std::clamp(fm.horizontalAdvance(item.title) + chrome, TabMinWidth, TabMaxWidth);
}

void TitleBarTabStrip::relayout()
{
    _geometries.resize(_tabs.size());
    const int availForTabs = std::max(0, width() - NewButtonSize - (_tabs.isEmpty() ? 0 : NewButtonGap));

    int x = 0;
    for (int i = 0; i < _tabs.size(); ++i) {
        const int w = tabWidthFor(_tabs.at(i));
        if (i > 0)
            x += TabSpacing;
        x += w;
    }
    _totalContentWidth = x;

    const int visibleStripWidth = _tabs.isEmpty() ? 0 : std::min(availForTabs, _totalContentWidth);
    const int maxScroll = std::max(0, _totalContentWidth - visibleStripWidth);
    _scrollOffset = std::clamp(_scrollOffset, 0, maxScroll);

    _stripClipRect = QRect(0, TabTopMargin, visibleStripWidth, TabHeight);
    const int newBtnX = _tabs.isEmpty() ? 0 : (visibleStripWidth + NewButtonGap);
    _newButtonRect = QRect(newBtnX, TabTopMargin, NewButtonSize, NewButtonSize);

    int cursorX = -_scrollOffset;
    for (int i = 0; i < _tabs.size(); ++i) {
        const TabItem& item = _tabs.at(i);
        const int w = tabWidthFor(item);
        const QRect chip(cursorX, TabTopMargin, w, TabHeight);
        cursorX += w + TabSpacing;

        TabGeometry g;
        g.chipRect = chip;
        g.showReconnect = !item.connected && item.canReconnect;

        const int centerY = chip.top() + chip.height() / 2;
        g.iconRect = QRect(chip.left() + 10, centerY - 7, 14, 14);
        g.closeRect = QRect(chip.right() - 6 - 20, centerY - 10, 20, 20);
        int rightBound = g.closeRect.left() - 4;
        if (g.showReconnect) {
            g.reconnectRect = QRect(g.closeRect.left() - 4 - 20, centerY - 10, 20, 20);
            rightBound = g.reconnectRect.left() - 4;
        }

        const int textLeft = g.iconRect.right() + 7;
        const int maxTextW = std::max(20, rightBound - textLeft - 14);
        QFont textFont = font();
        textFont.setPixelSize(12);
        textFont.setWeight(i == _currentIndex ? QFont::DemiBold : QFont::Medium);
        const QFontMetrics fm(textFont);
        const int actualTextW = std::min(maxTextW, fm.horizontalAdvance(item.title));
        g.textRect = QRect(textLeft, chip.top(), actualTextW, chip.height());
        g.dotRect = QRect(g.textRect.right() + 6, centerY - 4, 8, 8);
        _geometries[i] = g;
    }
    updateActivityTimer();
}

void TitleBarTabStrip::ensureCurrentTabVisible()
{
    if (_currentIndex < 0 || _currentIndex >= _geometries.size())
        return;
    const QRect chip = _geometries.at(_currentIndex).chipRect;
    if (chip.left() < _stripClipRect.left()) {
        _scrollOffset = std::max(0, _scrollOffset + chip.left() - _stripClipRect.left());
        relayout();
    } else if (chip.right() > _stripClipRect.right()) {
        _scrollOffset += chip.right() - _stripClipRect.right();
        relayout();
    }
}

void TitleBarTabStrip::updateActivityTimer()
{
    // 布局、可见性或未读状态变化时重算圆点区域，动画帧直接复用。
    _pulseRegion = {};
    if (isVisible() && !window()->isMinimized() && !_unreadPages.isEmpty()) {
        for (int i = 0; i < _tabs.size(); ++i) {
            const auto& tab = _tabs.at(i);
            if (tab.connected && _unreadPages.contains(tab.page.data())) {
                const QRect dot = _geometries.at(i).dotRect.adjusted(-2, -2, 2, 2);
                _pulseRegion += dot.intersected(_stripClipRect);
            }
        }
    }
    if (_pulseRegion.isEmpty()) {
        _pulseTimer.stop();
    } else if (!_pulseTimer.isActive()) {
        _pulseClock.start();
        _pulseTimer.start();
    }
}

int TitleBarTabStrip::tabIndexAt(const QPoint& pos) const
{
    if (!_stripClipRect.contains(pos))
        return -1;
    for (int i = 0; i < _geometries.size(); ++i) {
        if (_geometries.at(i).chipRect.contains(pos))
            return i;
    }
    return -1;
}

void TitleBarTabStrip::paintEvent(QPaintEvent* event)
{
    const auto& dirty = event->region();
    const double wave = _pulseTimer.isActive()
        ? 0.5 - 0.5 * std::cos((_pulseClock.elapsed() % 1400) * (2.0 * kPi / 1400.0)) : 0.0;
    QPainter painter(this);
    painter.setRenderHint(QPainter::Antialiasing, true);

    const auto mode = eTheme->getThemeMode();
    const bool isDark = (mode == ElaThemeType::Dark);
    const QColor titleBarBg = ElaThemeColor(mode, BasicBaseDeep);
    const QColor activeTabBg = ElaThemeColor(mode, WindowBase);
    const QColor inactiveHoverBg = NovaTerm::Ui::withAlpha(activeTabBg, isDark ? 0.45 : 0.55);
    const QColor primaryText = ElaThemeColor(mode, BasicText);
    const QColor secondaryText = ElaThemeColor(mode, BasicDetailsText);
    const QColor activeFg = _windowActive ? primaryText : secondaryText;
    const QColor mutedFg = _windowActive ? secondaryText : NovaTerm::Ui::withAlpha(secondaryText, 0.60);
    const QColor toolHoverBg = NovaTerm::Ui::withAlpha(activeFg, isDark ? 0.10 : 0.08);
    const QColor dangerColor = ElaThemeColor(mode, StatusDanger);
    const QColor closeHoverBg = NovaTerm::Ui::withAlpha(dangerColor, 0.16);
    const QColor successBase = NovaTerm::Ui::successColor(mode);
    const QColor connectedActive = _windowActive ? successBase : NovaTerm::Ui::withAlpha(successBase, 0.55);
    const QColor connectedInactive = NovaTerm::Ui::withAlpha(connectedActive, isDark ? 0.65 : 0.72);

    if (!_tabs.isEmpty()) {
        painter.save();
        painter.setClipRect(_stripClipRect);

        for (int i = 0; i < _tabs.size(); ++i) {
            const TabItem& item = _tabs.at(i);
            const TabGeometry& g = _geometries.at(i);
            if (!g.chipRect.intersects(_stripClipRect) || !dirty.intersects(g.chipRect))
                continue;

            const bool isActive = (i == _currentIndex);
            const bool isHovered = (i == _hoveredTab);
            const bool highlighted = isActive || isHovered;
            const QColor fg = highlighted ? activeFg : mutedFg;

            // 1. 顶部圆角、底部平齐标签底色
            if (isActive || isHovered) {
                painter.setPen(Qt::NoPen);
                painter.setBrush(isActive ? activeTabBg : inactiveHoverBg);
                painter.drawPath(topRoundedRectPath(g.chipRect, 7.0));
            }

            if (dirty.intersects(g.iconRect) || dirty.intersects(g.textRect)) {
                // 2. 协议图标
                painter.setFont(iconFont(13));
                painter.setPen(fg);
                painter.drawText(
                    g.iconRect, Qt::AlignCenter,
                    iconGlyph(NovaTerm::Ui::protocolIcon(static_cast<int>(item.kind), true)));

                // 3. 标题（ElideRight）
                QFont titleFont = font();
                titleFont.setPixelSize(12);
                titleFont.setWeight(isActive ? QFont::DemiBold : QFont::Medium);
                painter.setFont(titleFont);
                painter.setPen(fg);
                const QString elided = QFontMetrics(titleFont).elidedText(
                    item.title, Qt::ElideRight, g.textRect.width());
                painter.drawText(g.textRect, Qt::AlignLeft | Qt::AlignVCenter, elided);
            }
            // 4. 8×8 状态圆点（非当前标签有新输出时呼吸闪烁）
            const bool pulse = item.connected && _unreadPages.contains(item.page.data());
            QColor dotColor = item.connected
                ? ((isActive || pulse) ? connectedActive : connectedInactive) : dangerColor;
            if (pulse)
                dotColor.setAlphaF(dotColor.alphaF() * (1.0 - 0.82 * wave));
            const qreal dotScale = pulse ? 1.0 + 0.12 * wave : 1.0;
            painter.setPen(Qt::NoPen);
            painter.setBrush(dotColor);
            const QPointF dotCenter = QRectF(g.dotRect).center();
            const qreal r = 4.0 * dotScale;
            painter.drawEllipse(dotCenter, r, r);

            // 5. 断连重连按钮（仅 !connected && canReconnect 时显示）
            if (g.showReconnect && dirty.intersects(g.reconnectRect)) {
                const bool recHover = isHovered && _hoveredReconnect;
                if (recHover) {
                    painter.setPen(Qt::NoPen);
                    painter.setBrush(toolHoverBg);
                    painter.drawEllipse(g.reconnectRect);
                }
                painter.setFont(iconFont(11));
                painter.setPen(recHover ? activeFg : fg);
                painter.drawText(g.reconnectRect, Qt::AlignCenter,
                                 iconGlyph(ElaIconType::ArrowRotateRight));
            }

            // 6. 关闭按钮（×）
            if (!dirty.intersects(g.closeRect))
                continue;
            const bool closeHover = isHovered && _hoveredClose;
            if (closeHover) {
                painter.setPen(Qt::NoPen);
                painter.setBrush(closeHoverBg);
                painter.drawEllipse(g.closeRect);
            }
            painter.setFont(iconFont(10));
            painter.setPen(closeHover ? dangerColor : fg);
            painter.drawText(g.closeRect, Qt::AlignCenter, iconGlyph(ElaIconType::Xmark));
        }

        // 左右滚动渐隐遮罩（对齐 TitleBarTabs.qml）
        const bool canScrollLeft = _scrollOffset > 1;
        const bool canScrollRight = (_totalContentWidth > _stripClipRect.width() + 1)
            && (_scrollOffset < _totalContentWidth - _stripClipRect.width() - 1);
        if (canScrollLeft) {
            QRect fadeRect(_stripClipRect.left(), _stripClipRect.top(), 24, _stripClipRect.height());
            QLinearGradient grad(fadeRect.left(), 0, fadeRect.right(), 0);
            grad.setColorAt(0.0, titleBarBg);
            grad.setColorAt(1.0, NovaTerm::Ui::withAlpha(titleBarBg, 0.0));
            painter.fillRect(fadeRect, grad);
        }
        if (canScrollRight) {
            QRect fadeRect(_stripClipRect.right() - 23, _stripClipRect.top(), 24, _stripClipRect.height());
            QLinearGradient grad(fadeRect.left(), 0, fadeRect.right(), 0);
            grad.setColorAt(0.0, NovaTerm::Ui::withAlpha(titleBarBg, 0.0));
            grad.setColorAt(1.0, titleBarBg);
            painter.fillRect(fadeRect, grad);
        }
        painter.restore();
    }

    // 紧跟标签条末尾的“+”新建按钮（28×28 圆角 6px）
    if (!dirty.intersects(_newButtonRect))
        return;
    if (_hoveredNewButton || _pressedNewButton) {
        painter.setPen(Qt::NoPen);
        painter.setBrush(toolHoverBg);
        painter.drawRoundedRect(_newButtonRect, 6, 6);
    }
    painter.setFont(iconFont(13));
    painter.setPen(_hoveredNewButton ? activeFg : mutedFg);
    painter.drawText(_newButtonRect, Qt::AlignCenter, iconGlyph(ElaIconType::Plus));
}

void TitleBarTabStrip::resizeEvent(QResizeEvent* event)
{
    QWidget::resizeEvent(event);
    relayout();
}

void TitleBarTabStrip::mouseMoveEvent(QMouseEvent* event)
{
    const QPoint pos = event->position().toPoint();

    // 拖动重排标签
    if (_dragIndex >= 0 && (event->buttons() & Qt::LeftButton)) {
        if (!_dragging && (pos - _dragStartPos).manhattanLength() >= QApplication::startDragDistance()) {
            _dragging = true;
        }
        if (_dragging) {
            const int target = tabIndexAt(pos);
            if (target >= 0 && target != _dragIndex) {
                const TabItem moved = _tabs.takeAt(_dragIndex);
                _tabs.insert(target, moved);
                if (_currentIndex == _dragIndex) {
                    _currentIndex = target;
                } else if (_dragIndex < _currentIndex && target >= _currentIndex) {
                    --_currentIndex;
                } else if (_dragIndex > _currentIndex && target <= _currentIndex) {
                    ++_currentIndex;
                }
                _dragIndex = target;
                _hoveredTab = target;
                relayout();
                update();
            }
            return;
        }
    }

    const bool newHover = _newButtonRect.contains(pos);
    const int tabIdx = newHover ? -1 : tabIndexAt(pos);
    bool recHover = false;
    bool closeHover = false;
    if (tabIdx >= 0) {
        const TabGeometry& g = _geometries.at(tabIdx);
        recHover = g.showReconnect && g.reconnectRect.contains(pos);
        closeHover = g.closeRect.contains(pos);
    }

    if (newHover != _hoveredNewButton || tabIdx != _hoveredTab
        || recHover != _hoveredReconnect || closeHover != _hoveredClose) {
        _hoveredNewButton = newHover;
        _hoveredTab = tabIdx;
        _hoveredReconnect = recHover;
        _hoveredClose = closeHover;
        setCursor((newHover || tabIdx >= 0) ? Qt::PointingHandCursor : Qt::ArrowCursor);
        update();
    }
}

void TitleBarTabStrip::mousePressEvent(QMouseEvent* event)
{
    const QPoint pos = event->position().toPoint();
    if (event->button() == Qt::LeftButton && _newButtonRect.contains(pos)) {
        _pressedNewButton = true;
        update();
        event->accept();
        return;
    }

    const int idx = tabIndexAt(pos);
    if (idx < 0) {
        QWidget::mousePressEvent(event);
        return;
    }

    if (event->button() == Qt::MiddleButton) {
        emit closeRequested(_tabs.at(idx).page.data());
        event->accept();
        return;
    }

    if (event->button() == Qt::RightButton) {
        showTabContextMenu(idx, event->globalPosition().toPoint());
        event->accept();
        return;
    }

    if (event->button() == Qt::LeftButton) {
        const TabGeometry& g = _geometries.at(idx);
        if (g.closeRect.contains(pos)) {
            emit closeRequested(_tabs.at(idx).page.data());
            event->accept();
            return;
        }
        if (g.showReconnect && g.reconnectRect.contains(pos)) {
            emit reconnectRequested(_tabs.at(idx).page.data());
            event->accept();
            return;
        }
        _dragIndex = idx;
        _dragStartPos = pos;
        _dragging = false;
        QWidget* page = _tabs.at(idx).page.data();
        if (idx == _currentIndex) {
            emit tabActivated(page);
        } else {
            setCurrentPage(page);
            emit tabActivated(page);
        }
        event->accept();
    }
}

void TitleBarTabStrip::mouseReleaseEvent(QMouseEvent* event)
{
    const QPoint pos = event->position().toPoint();
    if (_pressedNewButton) {
        _pressedNewButton = false;
        update();
        if (event->button() == Qt::LeftButton && _newButtonRect.contains(pos)) {
            emit newSessionRequested(newSessionMenuAnchor());
        }
    }
    _dragIndex = -1;
    _dragging = false;
    QWidget::mouseReleaseEvent(event);
}

void TitleBarTabStrip::leaveEvent(QEvent* event)
{
    QWidget::leaveEvent(event);
    if (_hoveredTab >= 0 || _hoveredNewButton || _hoveredReconnect || _hoveredClose) {
        _hoveredTab = -1;
        _hoveredNewButton = false;
        _hoveredReconnect = false;
        _hoveredClose = false;
        setCursor(Qt::ArrowCursor);
        update();
    }
}

void TitleBarTabStrip::wheelEvent(QWheelEvent* event)
{
    if (_totalContentWidth <= _stripClipRect.width()) {
        QWidget::wheelEvent(event);
        return;
    }
    const int delta = event->angleDelta().y() != 0 ? event->angleDelta().y() : event->angleDelta().x();
    const int maxScroll = std::max(0, _totalContentWidth - _stripClipRect.width());
    _scrollOffset = std::clamp(_scrollOffset - delta / 2, 0, maxScroll);
    relayout();
    update();
    event->accept();
}

bool TitleBarTabStrip::eventFilter(QObject* watched, QEvent* event)
{
    if (watched == _watchedWindow && event->type() == QEvent::WindowStateChange)
        updateActivityTimer();
    return QWidget::eventFilter(watched, event);
}

bool TitleBarTabStrip::event(QEvent* event)
{
    if (event->type() == QEvent::Hide) {
        _pulseTimer.stop();
    } else if (event->type() == QEvent::Show) {
        // 最小化/还原只通知顶层窗口，显示时挂到当前顶层窗口上监听。
        QWidget* top = window();
        if (top != this && top != _watchedWindow) {
            if (_watchedWindow)
                _watchedWindow->removeEventFilter(this);
            _watchedWindow = top;
            top->installEventFilter(this);
        }
        updateActivityTimer();
    }
    if (event->type() == QEvent::ToolTip) {
        const auto* help = static_cast<const QHelpEvent*>(event);
        const QPoint pos = help->pos();
        if (_newButtonRect.contains(pos)) {
            QToolTip::showText(help->globalPos(), tr("New session"), this);
            return true;
        }
        const int idx = tabIndexAt(pos);
        if (idx >= 0) {
            const TabGeometry& g = _geometries.at(idx);
            if (g.closeRect.contains(pos)) {
                QToolTip::showText(help->globalPos(), tr("Close"), this);
            } else if (g.showReconnect && g.reconnectRect.contains(pos)) {
                QToolTip::showText(help->globalPos(), tr("Reconnect"), this);
            } else {
                QToolTip::showText(help->globalPos(), _tabs.at(idx).title, this);
            }
            return true;
        }
        QToolTip::hideText();
        return true;
    }
    return QWidget::event(event);
}

void TitleBarTabStrip::showTabContextMenu(int index, const QPoint& globalPos)
{
    if (index < 0 || index >= _tabs.size())
        return;
    const TabItem item = _tabs.at(index);
    const QPointer<QWidget> targetPage = item.page;

    ElaMenu menu(this);
    menu.setMenuItemHeight(30);

    if (item.connected && item.canReconnect) {
        QAction* disconnectAct = menu.addElaIconAction(ElaIconType::PowerOff, tr("Disconnect"));
        connect(disconnectAct, &QAction::triggered, this, [this, targetPage]() {
            if (targetPage)
                emit disconnectRequested(targetPage.data());
        });
    } else if (!item.connected && item.canReconnect) {
        QAction* reconnectAct = menu.addElaIconAction(ElaIconType::ArrowRotateRight, tr("Reconnect"));
        connect(reconnectAct, &QAction::triggered, this, [this, targetPage]() {
            if (targetPage)
                emit reconnectRequested(targetPage.data());
        });
    }

    QAction* editAct = menu.addElaIconAction(ElaIconType::PenToSquare, tr("Edit"));
    connect(editAct, &QAction::triggered, this, [this, targetPage]() {
        if (targetPage)
            emit editSessionRequested(targetPage.data());
    });

    menu.addSeparator();

    QAction* closeAct = menu.addElaIconAction(ElaIconType::Xmark, tr("Close"));
    connect(closeAct, &QAction::triggered, this, [this, targetPage]() {
        if (targetPage)
            emit closeRequested(targetPage.data());
    });

    if (_tabs.size() > 1) {
        QAction* closeOthersAct = menu.addElaIconAction(ElaIconType::Xmark, tr("Close Others"));
        connect(closeOthersAct, &QAction::triggered, this, [this, targetPage]() {
            if (targetPage)
                emit closeOthersRequested(targetPage.data());
        });
    }

    menu.exec(globalPos);
}
