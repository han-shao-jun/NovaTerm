/**
 * @file TerminalItem.h
 * @brief 终端 Qt Quick 视图项（QQuickItem），通过 QSGRenderNode 直接参与 Scene Graph。
 *
 * 负责 GUI 线程的键鼠/IME 输入转发、本地选区、滚轮回看、尺寸换算、
 * FrameHandoffCoordinator 不可变帧同步与非阻塞回执消费；不直接持有 Session 所有权。
 *
 * 线程约束：updatePaintNode() 在渲染线程、GUI 阻塞期间执行；渲染线程回调
 * （帧回执、补帧请求）只投递到 QCoreApplication，再在 GUI 线程判断视图是否存活。
 */
#pragma once

#include "renderer/TerminalColorScheme.h"
#include "renderer/HistoryLayout.h"
#include "renderer/engine/FrameHandoffCoordinator.h"

#include <QColor>
#include <QFuture>
#include <QFont>
#include <QPointer>
#include <QQuickItem>
#include <QtQml/qqmlregistration.h>
#include <functional>
#include <memory>

class TerminalCore;
class QScreen;
class QTimer;

namespace NovaTerm {
struct SearchBatch;
struct TerminalHighlightRule;
namespace Ui { class TerminalPaneController; }
class RenderScheduler;
struct TerminalSgSharedCounters;
}

class TerminalItem : public QQuickItem
{
    Q_OBJECT
    QML_ELEMENT
    Q_PROPERTY(QColor backgroundColor READ backgroundColor WRITE setBackgroundColor NOTIFY backgroundColorChanged)
    Q_PROPERTY(QString preeditText READ preeditText NOTIFY preeditTextChanged)
    Q_PROPERTY(QRectF preeditCursorRect READ cursorCellRect NOTIFY preeditCursorRectChanged)
    Q_PROPERTY(int scrollOffset READ scrollOffset NOTIFY scrollStateChanged)
    Q_PROPERTY(int maximumScrollOffset READ maximumScrollOffset NOTIFY scrollStateChanged)
    Q_PROPERTY(int gridColumns READ gridColumns NOTIFY terminalSizeChanged)
    Q_PROPERTY(int gridRows READ gridRows NOTIFY terminalSizeChanged)
    Q_PROPERTY(bool copyOnDoubleClick MEMBER _copyOnDoubleClick NOTIFY copyOnDoubleClickChanged)
    Q_PROPERTY(qreal hoveredLinkBottom READ hoveredLinkBottom NOTIFY hoveredLinkChanged)
    Q_PROPERTY(QString hoveredLink READ hoveredLink NOTIFY hoveredLinkChanged)
    Q_PROPERTY(int searchMatchCount READ searchMatchCount NOTIFY searchStateChanged)
    Q_PROPERTY(int searchCurrentIndex READ searchCurrentIndex NOTIFY searchStateChanged)
    Q_PROPERTY(bool searchActive READ searchActive WRITE setSearchActive NOTIFY searchActiveChanged)

public:
    explicit TerminalItem(QQuickItem* parent = nullptr);
    ~TerminalItem() override;

    void setCore(TerminalCore* core);
    [[nodiscard]] TerminalCore* core() const noexcept;

    void setInputGate(std::function<bool()> isBlocked);
    void setColorScheme(const TerminalColorScheme& scheme);
    void setFont(const QFont& font);

    [[nodiscard]] QColor backgroundColor() const { return _backgroundColor; }
    void setBackgroundColor(const QColor& color);

    [[nodiscard]] QString preeditText() const { return _preeditText; }
    /** @brief 与系统输入法共用的光标格，坐标相对于终端视口，仅在预编辑期间通知变化。 */
    [[nodiscard]] QRectF cursorCellRect() const;
    [[nodiscard]] int scrollOffset() const noexcept { return _scrollOffset; }
    /** @brief 缓存的最大回看偏移；在历史变化、切换核心或滚动时刷新，读取不加锁。 */
    [[nodiscard]] int maximumScrollOffset() const noexcept { return _maximumScrollOffset; }
    [[nodiscard]] int gridColumns() const noexcept { return _gridColumns; }
    [[nodiscard]] int gridRows() const noexcept { return _gridRows; }

    Q_INVOKABLE void scrollToLine(int line);
    Q_INVOKABLE void scrollLines(int delta);
    Q_INVOKABLE void scrollToTop();
    Q_INVOKABLE void scrollToBottom();
    Q_INVOKABLE void copySelection();
    Q_INVOKABLE void pasteFromClipboard();
    Q_INVOKABLE void clearSelection();
    Q_INVOKABLE void selectAll();
    Q_INVOKABLE bool clearScrollback();
    Q_INVOKABLE bool clearAll();
    Q_INVOKABLE void pasteText(const QString& text);
    Q_INVOKABLE void submitText(const QString& command);
    Q_INVOKABLE void zoomIn();
    Q_INVOKABLE void zoomOut();
    Q_INVOKABLE void zoomReset();
    Q_INVOKABLE QString linkAt(qreal x, qreal y) const;
    Q_INVOKABLE bool openLink(const QString& url) const;
    Q_INVOKABLE void copyText(const QString& text) const;
    /**
     * @brief 开始查找（输入去抖后提交）。当前屏同步扫描，滚动历史交给
     *        TerminalCore::searchScrollback 异步分批返回，不阻塞 GUI 线程。
     */
    Q_INVOKABLE void findText(const QString& query, bool caseSensitive = false);
    /** @brief 立即提交查找（不等待去抖），用于重新打开搜索栏时恢复匹配。 */
    Q_INVOKABLE void findTextNow(const QString& query, bool caseSensitive = false, int preferredIndex = 0);
    Q_INVOKABLE void findNext();
    Q_INVOKABLE void findPrevious();
    Q_INVOKABLE void clearSearch();
    Q_INVOKABLE bool isInputBlocked() const;

    [[nodiscard]] qreal hoveredLinkBottom() const { return (_linkHoverCell.y() + 1) * _cellHeight; }
    [[nodiscard]] QString hoveredLink() const { return _hoveredLink; }
    [[nodiscard]] int searchMatchCount() const noexcept { return static_cast<int>(_searchMatches.size()); }
    [[nodiscard]] int searchCurrentIndex() const noexcept { return _searchCurrentIndex; }
    [[nodiscard]] bool searchActive() const noexcept { return _searchActive; }
    void setSearchActive(bool active);

    /** @brief GUI 线程收到渲染回执的最新内容版本。 */
    [[nodiscard]] quint64 lastRenderedRevision() const noexcept { return _handoff.baseRevision(); }
    [[nodiscard]] quint64 framesRendered() const noexcept;
    [[nodiscard]] quint64 resourceGeneration() const noexcept;
    [[nodiscard]] quint64 releaseCount() const noexcept;
    [[nodiscard]] quint64 lastInstanceCount() const noexcept;

signals:
    void backgroundColorChanged();
    void preeditTextChanged();
    void preeditCursorRectChanged();
    void scrollStateChanged(int maximumOffset, int offset);
    void terminalSizeChanged(int columns, int rows);
    void copyOnDoubleClickChanged();
    void hoveredLinkChanged();
    void searchStateChanged();
    void searchActiveChanged();
    void findRequested();
    void contextMenuRequested(qreal x, qreal y, const QString& linkUrl);
    void clearAllFailed();

protected:
    QSGNode* updatePaintNode(QSGNode* oldNode, UpdatePaintNodeData* data) override;
    void geometryChange(const QRectF& newGeometry, const QRectF& oldGeometry) override;
    void itemChange(ItemChange change, const ItemChangeData& value) override;
    bool event(QEvent* event) override;
    void keyPressEvent(QKeyEvent* event) override;
    void keyReleaseEvent(QKeyEvent* event) override;
    void inputMethodEvent(QInputMethodEvent* event) override;
    QVariant inputMethodQuery(Qt::InputMethodQuery query) const override;
    void mouseDoubleClickEvent(QMouseEvent* event) override;
    void mousePressEvent(QMouseEvent* event) override;
    void mouseMoveEvent(QMouseEvent* event) override;
    void mouseReleaseEvent(QMouseEvent* event) override;
    void hoverMoveEvent(QHoverEvent* event) override;
    void hoverLeaveEvent(QHoverEvent* event) override;
    void wheelEvent(QWheelEvent* event) override;
    void focusInEvent(QFocusEvent* event) override;
    void focusOutEvent(QFocusEvent* event) override;

private:
    void followWindow(QQuickWindow* window);
    void followScreen(QScreen* screen);
    [[nodiscard]] bool canBlinkCursor() const;
    void syncBlinkTimer(bool resetPhase);
    void updateImeCursor();
    void updatePaintingActive();
    void adjustZoom(int steps);
    void applyEffectiveFont();
    void refreshMaximumScrollOffset();
    void emitScrollStateIfChanged();
    void submitSearch();
    void handleSearchBatch(const NovaTerm::SearchBatch& batch);
    void invalidateLinkHoverCache();
    void clearLinkHover();
    void updateLinkHover(const QPointF& position, Qt::KeyboardModifiers modifiers);
    void recalculateCellMetrics();
    void updateGridDimensions(bool restored = false);
    void handleReceipt(const NovaTerm::SgFrameReceipt& receipt);
    void requestScheduledFrame();
    QPoint itemPosToCell(const QPointF& pos) const;
    void projectSelection();
    void refreshLayout();
    void applyScroll(int offset);
    void acceptReflow(const NovaTerm::ReflowBatch& batch);
    bool jumpToSearchMatch(int matchIndex);

    /**
     * @brief 查找命中。历史命中以逻辑行 ID 定位（跳转时再换算行号，
     *        淘汰的命中会被跳过）；屏幕命中以提交查找时的文档行号定位。
     */
    struct SearchHit
    {
        NovaTerm::LineId lineId{0}; ///< 非 0 表示滚动历史命中
        int docLine{0};             ///< 屏幕命中的文档行（0 = 最旧历史行）
        int startCol{0};
        int endCol{0};              ///< 闭区间
    };

    // 同一个视图只能由一个窗格接管输入、尺寸和终端核心。
    friend class NovaTerm::Ui::TerminalPaneController;
    QPointer<NovaTerm::Ui::TerminalPaneController> _paneOwner;
    const QVector<NovaTerm::TerminalHighlightRule>* _highlightRules{nullptr};
    QPointer<TerminalCore> _core;
    std::function<bool()> _inputBlockedCheck;
    NovaTerm::RenderScheduler* _scheduler{nullptr};
    QTimer* _blinkTimer{nullptr};
    bool _cursorBlinkVisible{true};
    bool _paintingActive{true};

    QMetaObject::Connection _screenChanged;
    QMetaObject::Connection _windowVisibilityChanged;
    QMetaObject::Connection _logicalDpiChanged;
    QFont _baseFont;   ///< 外观配置给出的基准字体
    int _zoomSteps{0}; ///< 相对基准字号的缩放步数
    QFont _font;       ///< 实际使用的字体（基准 + 缩放）
    qreal _cellWidth{9.0};
    qreal _cellHeight{18.0};
    int _gridColumns{80};
    int _gridRows{24};

    TerminalColorScheme _scheme{TerminalColorScheme::defaultDark()};
    QColor _backgroundColor{QColor(0x16, 0x19, 0x20)};
    quint64 _frameSequence{1};
    quint64 _fontGeneration{1};
    quint64 _schemeGeneration{1};

    HistoryLayout _layout;
    QVector<NovaTerm::DisplayLine> _pendingLayout;
    NovaTerm::u64 _reflowGeneration{0};
    bool _reflowPending{false};
    bool _layoutQueued{false};
    int _layoutColumns{0};
    NovaTerm::isize _anchorCell{0};
    bool _selectAllPending{false};
    bool _copyPending{false};
    QFuture<QPair<QString, QString>> _copyFuture;
    int _scrollOffset{0};
    int _maximumScrollOffset{0};
    int _emittedMaximumScrollOffset{-1};
    int _emittedScrollOffset{-1};
    /// 回看时锁定的首个可见历史行；0 表示按偏移定位（等待回执后锁定）。
    NovaTerm::LineId _scrollAnchorLine{0};
    int _wheelAccum{0};
    bool _wheelZooming{false};
    QString _preeditText;
    bool _copyOnDoubleClick{true};
    bool _selecting{false};
    Qt::MouseButtons _vtMouseButtons{};
    NovaTerm::SgSelectionRange _selection; ///< 文档坐标，历史显示行以活动屏首行为零点。
    QString _hoveredLink;
    QPoint _linkHoverCell{-1, -1};
    bool _linkHoverCacheValid{false};
    bool _pointerInside{false};
    QPointF _lastPointerPos;
    QVector<SearchHit> _searchMatches; ///< 历史命中（按行 ID 升序）在前，屏幕命中在后
    int _historyMatchCount{0};
    int _searchCurrentIndex{-1};
    int _preferredSearchIndex{0};
    QString _searchQuery;
    bool _searchCaseSensitive{false};
    bool _searchActive{false};
    bool _searchBackwardsOnFirstMatch{false};
    bool _searchJumpPending{false};
    NovaTerm::u64 _searchGeneration{0};
    QTimer* _searchDebounce{nullptr};

    NovaTerm::FrameHandoffCoordinator _handoff;
    NovaTerm::u64 _nodeGeneration{0};
    std::function<void(const NovaTerm::SgFrameReceipt&)> _receiptSink;
    std::function<void()> _frameRequestSink;
    std::shared_ptr<NovaTerm::TerminalSgSharedCounters> _counters;
    QVector<QMetaObject::Connection> _coreConnections;
};
