/**
 * @file   TitleBarTabStrip.h
 * @brief  Netcatty 风格一体化 36px 顶部标题栏终端标签条（对齐 QML TitleBarTabs.qml）。
 *
 * 底部对齐、顶部圆角（bottom flush），选中标签使用容器背景色与下方工作区自然衔接；
 * 仅对实际标签与末尾“+”按钮拦截命中测试，顶部 8px 留白及右侧空白保持原生窗口拖拽
 * 与双击最大化能力。
 */
#pragma once

#include "session/SessionTypes.h"

#include <QElapsedTimer>
#include <QPointer>
#include <QRect>
#include <QRegion>
#include <QSet>
#include <QString>
#include <QTimer>
#include <QVector>
#include <QWidget>

class TitleBarTabStrip final : public QWidget
{
    Q_OBJECT
public:
    explicit TitleBarTabStrip(QWidget* parent = nullptr);
    ~TitleBarTabStrip() override;

    int addTab(QWidget* page, const QString& title, TransportKind kind = TransportKind::LocalShell);
    void removeTab(QWidget* page);
    void setCurrentPage(QWidget* page);
    [[nodiscard]] QWidget* currentPage() const noexcept;
    [[nodiscard]] int currentIndex() const noexcept { return _currentIndex; }
    [[nodiscard]] int count() const noexcept { return _tabs.size(); }
    [[nodiscard]] int indexOf(const QWidget* page) const noexcept;
    [[nodiscard]] QWidget* pageAt(int index) const noexcept;

    void setTabTitle(QWidget* page, const QString& title);
    void setTabTransportKind(QWidget* page, TransportKind kind);
    void setTabConnectionState(QWidget* page, bool connected, bool canReconnect);
    /** @brief 标记非当前标签有未读输出；切换到该标签时清除。page 必须非空。 */
    void markTabActivity(QWidget* page);
    void setWindowActive(bool active);

    [[nodiscard]] QString uniqueTabTitle(const QString& baseTitle,
                                         const QWidget* excludedPage = nullptr) const;

    /** @brief 返回全局坐标是否落在某个标签或“+”新建按钮上（供 ElaAppBar 命中测试排除）。 */
    [[nodiscard]] bool isInteractiveAt(const QPoint& globalPos) const;
    /** @brief 返回“+”按钮的左下角全局坐标，供弹出新建会话菜单定位。 */
    [[nodiscard]] QPoint newSessionMenuAnchor() const;
    [[nodiscard]] QRect newSessionButtonRect() const noexcept { return _newButtonRect; }

signals:
    void currentPageChanged(QWidget* page);
    void tabActivated(QWidget* page);
    void closeRequested(QWidget* page);
    void closeOthersRequested(QWidget* keepPage);
    void disconnectRequested(QWidget* page);
    void reconnectRequested(QWidget* page);
    void editSessionRequested(QWidget* page);
    void newSessionRequested(const QPoint& globalAnchor);

protected:
    void paintEvent(QPaintEvent* event) override;
    void resizeEvent(QResizeEvent* event) override;
    void mouseMoveEvent(QMouseEvent* event) override;
    void mousePressEvent(QMouseEvent* event) override;
    void mouseReleaseEvent(QMouseEvent* event) override;
    void leaveEvent(QEvent* event) override;
    void wheelEvent(QWheelEvent* event) override;
    bool event(QEvent* event) override;
    bool eventFilter(QObject* watched, QEvent* event) override;

private:
    struct TabItem
    {
        QPointer<QWidget> page;
        QString title;
        TransportKind kind{TransportKind::LocalShell};
        bool connected{true};
        bool canReconnect{false};
    };

    struct TabGeometry
    {
        QRect chipRect;
        QRect iconRect;
        QRect textRect;
        QRect dotRect;
        QRect reconnectRect;
        QRect closeRect;
        bool showReconnect{false};
    };

    static constexpr int BarHeight = 36;
    static constexpr int TabHeight = 28;
    static constexpr int TabTopMargin = BarHeight - TabHeight; // 8px 顶部拖拽区
    static constexpr int TabMinWidth = 136;
    static constexpr int TabMaxWidth = 240;
    static constexpr int TabSpacing = 2;
    static constexpr int NewButtonSize = 28;
    static constexpr int NewButtonGap = 4;

    void relayout();
    void ensureCurrentTabVisible();
    void updateActivityTimer();
    void showTabContextMenu(int index, const QPoint& globalPos);
    [[nodiscard]] int tabIndexAt(const QPoint& pos) const;
    [[nodiscard]] int tabWidthFor(const TabItem& item) const;

    QVector<TabItem> _tabs;
    QVector<TabGeometry> _geometries;
    QRect _stripClipRect;
    QRect _newButtonRect;
    int _currentIndex{-1};
    int _scrollOffset{0};
    int _totalContentWidth{0};
    int _hoveredTab{-1};
    bool _hoveredReconnect{false};
    bool _hoveredClose{false};
    bool _hoveredNewButton{false};
    bool _pressedNewButton{false};
    bool _windowActive{true};

    // 标签拖动重排状态
    int _dragIndex{-1};
    QPoint _dragStartPos;
    bool _dragging{false};

    // 非当前标签呼吸动画：仅当存在活跃非当前标签时运行，空闲时停止。
    QSet<QWidget*> _unreadPages;
    QRegion _pulseRegion;
    QTimer _pulseTimer;
    QElapsedTimer _pulseClock;
    /// 监听其最小化/还原的顶层窗口；子控件收不到 WindowStateChange。
    QPointer<QWidget> _watchedWindow;
};
