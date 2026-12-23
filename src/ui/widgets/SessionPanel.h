/**
 * @file   SessionPanel.h
 * @brief  快捷连接面板：新建会话与分组历史会话入口。
 *
 * 通过 SessionStore 持久化会话历史，ElaTreeWidget 按连接类型展示保存的会话。
 * 条目以图标和两行文本展示，支持名称/主机搜索。右键菜单支持编辑、删除，
 * 双击重连。标题栏按钮可将面板折叠为窄侧栏。
 */
#pragma once

#include "session/SessionTypes.h"
#include "ui/terminal/TerminalView.h"

#include <QByteArray>
#include <QWidget>
#include <memory>
#include <optional>
#include <variant>

class CredentialStore;
class ElaIconButton;
class ElaLineEdit;
class ElaPushButton;
class ElaText;
class ElaTreeWidget;
class QResizeEvent;
class QStackedWidget;
class QTreeWidgetItem;
class QVBoxLayout;
class SessionStore;
namespace NovaTerm::Ui { class EmptyStateWidget; }

/**
 * @brief 会话面板控件：历史会话树 + 重连/编辑。
 */
class SessionPanel final : public QWidget
{
    Q_OBJECT

public:
    /** @brief 历史路径可注入供隔离测试；空值使用用户数据目录。 */
    explicit SessionPanel(QWidget* parent = nullptr, const QString& historyPath = {});
    ~SessionPanel() override;

    /** 将本次创建的传输绑定到历史条目，换传输不继承。 */
    void bindHistory(QObject* transport, const SessionId& id);
    [[nodiscard]] SessionId boundHistoryId(QObject* transport) const { return _historyBindings.value(transport); }
    [[nodiscard]] bool relaxedPreference(QObject* transport) const;
    void setRelaxedPreference(QObject* transport, bool enabled);
    SessionId recordLocal(TerminalView::LocalShellType type,
                     const QString& wslDistribution,
                     const QString& label = {},
                     const QString& workingDirectory = {});
    SessionId recordSerial(const SerialConfig& config);
    SessionId recordSsh(const SshConfig& config);
    SessionId recordTelnet(const TelnetConfig& config);
    void updateLocal(const SessionId& id, TerminalView::LocalShellType type,
                     const QString& wslDistribution,
                     const QString& label,
                     const QString& workingDirectory);
    void updateSerial(const SessionId& id, const SerialConfig& config);
    void updateSsh(const SessionId& id, const SshConfig& config);
    void updateTelnet(const SessionId& id, const TelnetConfig& config);

    /** 折叠或展开快捷连接面板；折叠后保留标题栏展开按钮。 */
    void setCollapsed(bool collapsed);
    /** 按终端和会话栏合计宽度临时收起，手动切换优先。 */
    void adaptToAvailableWidth(int available);
    [[nodiscard]] bool userCollapsed() const noexcept { return _collapsed && !_autoCollapsed; }
    [[nodiscard]] bool isCollapsed() const noexcept { return _collapsed; }

    /** 设置面板展开时恢复的宽度。 */
    void setExpandedWidth(int width);
    [[nodiscard]] int expandedWidth() const noexcept { return _expandedWidth; }

    /** @brief 切换为标题栏触发的浮层模式（显示“历史会话”顶栏与关闭按钮，隐藏侧栏折叠按钮）。 */
    void setPopoverMode(bool enabled);
    [[nodiscard]] bool isPopoverMode() const noexcept { return _popoverMode; }
    /** @brief 将输入焦点移至搜索框。 */
    void focusSearch();

protected:
    bool eventFilter(QObject* watched, QEvent* event) override;
    void resizeEvent(QResizeEvent* event) override;

signals:
    void newSessionRequested();
    void closeRequested();
    void collapsedChanged(bool collapsed);
    void panelWidthChangeRequested(int width);
    void localReconnectRequested(TerminalView::LocalShellType type,
                                 const QString& wslDistribution,
                                 const QString& label,
                                 const QString& workingDirectory, SessionId id);
    void serialReconnectRequested(const SerialConfig& config, SessionId id);
    void sshReconnectRequested(const SshConfig& config, SessionId id);
    void telnetReconnectRequested(const TelnetConfig& config, SessionId id);
    void editSessionRequested(const SessionId& id,
                              const RuntimeConfig& runtime,
                              const QByteArray& secret);
    void reconnectUnavailable(const QString& message);

private:
    static constexpr int CollapsedWidth = 40;
    // 单列图标、标题和连接详情在常用桌面字体下保持可读所需的最小展开宽度。
    static constexpr int MinimumExpandedWidth = 190;

    void updateCollapsedUi();
    void retranslateUi();
    void rebuildTree();
    void showItemContextMenu(const QPoint& position);
    // 按稳定 SessionId 操作：非模态右键菜单弹出期间树可能被重建
    // （语言切换、其他会话活动触发 rebuildTree），菜单回调里捕获的
    // QTreeWidgetItem* 会悬垂，必须先取 ID 再查找。
    void editItem(const SessionId& id);
    void deleteItem(const SessionId& id);
    void deleteSessions(const QList<SessionId>& ids); ///< 一次确认删除历史快照
    [[nodiscard]] QList<SessionId> selectedSessionIds() const; ///< 按面板顺序选中项
    [[nodiscard]] std::optional<SerialConfig> restoreSerialConfig(const RuntimeConfig& runtime) const;
    [[nodiscard]] std::optional<SshConfig> restoreSshConfig(const RuntimeConfig& runtime, QString& reason) const;
    void reconnectSession(const SessionId& id); ///< 按稳定 ID 重连，允许树被重建
    void reconnectItem(QTreeWidgetItem* item);
    SessionId upsert(RuntimeConfig runtime, const QByteArray& secret = {});
    void replace(const SessionId& id, RuntimeConfig runtime,
                 const QByteArray& secret = {});
    bool saveHistory();
    void invalidateHistory(const SessionId& id);
    QHash<QObject*, SessionId> _historyBindings;
    [[nodiscard]] QString runtimeKey(const RuntimeConfig& runtime) const;

    QVBoxLayout* _rootLayout{nullptr};
    QWidget* _popoverHeader{nullptr};
    ElaText* _popoverTitle{nullptr};
    ElaIconButton* _popoverCloseButton{nullptr};
    ElaIconButton* _collapseButton{nullptr};
    ElaPushButton* _newSessionButton{nullptr};
    ElaLineEdit* _searchEdit{nullptr};
    QStackedWidget* _contentStack{nullptr};
    ElaTreeWidget* _tree{nullptr};
    NovaTerm::Ui::EmptyStateWidget* _emptyState{nullptr};
    bool _popoverMode{false};
    bool _collapsed{false};
    bool _autoCollapsed{false};
    bool _compact{false};
    int _expandedWidth{260};
    QList<SessionRestoreMetadata> _entries;
    std::unique_ptr<SessionStore> _store;
    std::unique_ptr<CredentialStore> _credentials;
};
