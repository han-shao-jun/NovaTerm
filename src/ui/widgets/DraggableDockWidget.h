/**
 * @file   DraggableDockWidget.h
 * @brief  支持自定义四边停靠提示、折叠收起与标题栏拖动锚点的停靠面板组件。
 */
#pragma once

#include "ElaDef.h"

#include <QDockWidget>
#include <QPointer>
#include <QWidget>

class ElaIconButton;
class ElaText;
class QMainWindow;
class QPaintEvent;
class QResizeEvent;
class QTimerEvent;

/** @brief 停靠分隔条悬停强调高亮覆盖层。 */
class DockResizeHighlight final : public QWidget
{
public:
    explicit DockResizeHighlight(QWidget* parent);

protected:
    void paintEvent(QPaintEvent* event) override;
};

/** @brief 拖动可停靠面板时的主窗口四边停靠命中区提示层。 */
class DockDropOverlay final : public QWidget
{
    Q_OBJECT
public:
    explicit DockDropOverlay(QWidget* parent);

    void begin(Qt::DockWidgetAreas allowedAreas, const QString& panelTitle = {});
    void updateTarget(const QPoint& globalPosition);
    void finish();
    [[nodiscard]] Qt::DockWidgetArea activeArea() const noexcept { return _activeArea; }

protected:
    void paintEvent(QPaintEvent* event) override;

private:
    [[nodiscard]] int targetWidth() const noexcept;
    [[nodiscard]] QRect leftTargetRect() const noexcept;
    [[nodiscard]] QRect rightTargetRect() const noexcept;
    [[nodiscard]] int targetHeight() const noexcept;
    [[nodiscard]] QRect topTargetRect() const noexcept;
    [[nodiscard]] QRect bottomTargetRect() const noexcept;
    void syncGeometry();
    void paintTarget(QPainter& painter, const QRect& target,
                     Qt::DockWidgetArea area, const QColor& accent);
    void paintDragGhost(QPainter& painter, const QColor& accent);

    Qt::DockWidgetAreas _allowedAreas{Qt::NoDockWidgetArea};
    Qt::DockWidgetArea _activeArea{Qt::NoDockWidgetArea};
    QString _panelTitle;
    QPoint _pointerPos{-1, -1};
};

/** @brief 支持自定义标题栏拖动、收起/展开与四边停靠提示的工具面板。 */
class DraggableDockWidget final : public QDockWidget
{
    Q_OBJECT
public:
    explicit DraggableDockWidget(const QString& title, QWidget* parent = nullptr);

    /** 收起时隐藏内容区，展开时恢复收起前的尺寸。 */
    void setCollapsed(bool collapsed);
    [[nodiscard]] bool isCollapsed() const noexcept { return _collapsed; }

    void setExpandedSize(int width, int height) noexcept;

    /** @brief 展开时按完整标题和按钮布局限制最小宽度。 */
    void setFitTitleWidth(bool enabled);

    [[nodiscard]] int expandedWidth() const noexcept { return _expandedWidth; }
    [[nodiscard]] int expandedHeight() const noexcept { return _expandedHeight; }

protected:
    bool eventFilter(QObject* watched, QEvent* event) override;
    bool event(QEvent* event) override;
    void timerEvent(QTimerEvent* event) override;
    void resizeEvent(QResizeEvent* event) override;

private:
    static constexpr int CollapsedExtent = 40;
    static constexpr int MinimumExpandedExtent = 160;

    [[nodiscard]] Qt::DockWidgetArea currentDockArea() const;
    [[nodiscard]] Qt::Orientation resizeOrientation() const;
    [[nodiscard]] ElaIconType::IconName collapseIcon() const;
    void retranslateUi();
    void updateTitleBarControls();
    void updateTitleMinimumWidth();
    void applyCollapsedState(bool resizeDock);
    [[nodiscard]] bool isDragAnchorPosition(const QPoint& position) const;
    [[nodiscard]] bool isTitleBarPosition(const QPoint& position) const;
    void beginDockDrag();
    void endDockDrag();

    QPointer<DockDropOverlay> _dropOverlay;
    QPointer<QMainWindow> _dockHost;
    QWidget* _titleBar{nullptr};
    ElaIconButton* _titleDragHandle{nullptr};
    ElaText* _titleLabel{nullptr};
    ElaIconButton* _titleCollapseButton{nullptr};
    ElaIconButton* _titleCloseButton{nullptr};
    Qt::DockWidgetAreas _managedDockAreas{Qt::NoDockWidgetArea};
    int _dragTimerId{0};
    Qt::DockWidgetArea _lastDockArea{Qt::NoDockWidgetArea};
    int _expandedWidth{260};
    int _expandedHeight{480};
    bool _collapsed{false};
    bool _fitTitleWidth{false};
    bool _dragPending{false};
    bool _dragging{false};
};
