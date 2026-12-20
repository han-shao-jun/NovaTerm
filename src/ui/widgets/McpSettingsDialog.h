/** @file McpSettingsDialog.h
 *  @brief MCP 接入配置、会话共享与受限命令授权。
 */
#pragma once
#include "ElaDialog.h"
#include "mcp/contracts/Permissions.h"
#include "ui/models/SessionPermissionModel.h"
#include <QPointer>
#include <memory>
#include <optional>
namespace NovaTerm::Mcp { class Service; }
namespace NovaTerm::Ui { class SettingsController; }
class ElaCheckBox;
class ElaComboBox;
class ElaPushButton;
class ElaText;
class ElaTreeWidget;
class QTreeWidgetItem;

class McpSettingsDialog final : public ElaDialog
{
    Q_OBJECT
public:
    explicit McpSettingsDialog(NovaTerm::Mcp::Service* service, QWidget* parent);
    ~McpSettingsDialog() override;
private:
    void refresh();
    void retranslateUi();
    void updateTakeOverState();
    /** @brief 按当前主题为阻止实际提权的状态单元格设置警示色图标。 */
    void updateElevationWarningIcons();
    /** @brief 提权列标记“需要警示图标”的数据角色；Qt::UserRole 已用于可编辑标记。 */
    static constexpr int ElevationWarningRole = Qt::UserRole + 1;
    void reportFailure();
    /** @brief 将 HTTP 启动失败状态转换为可操作提示；无启动失败返回空串。 */
    [[nodiscard]] QString serviceStartupFailureText() const;
    /** @brief 复制配置失败时说明是服务未就绪还是令牌不可读。 */
    void reportConfigurationFailure();
    void applyListenAddress(const QString& address);
    void editElevationCredentials(const QString& sessionId);
    /** @brief 提交一项授权并回写服务端级联结果；失败时由调用方排队刷新。 */
    bool applyPermission(QTreeWidgetItem* root,
                         const NovaTerm::Ui::SessionPermissionRow& row,
                         NovaTerm::Mcp::PermissionKind kind,
                         bool selected);
    QPointer<NovaTerm::Mcp::Service> _service;
    std::unique_ptr<NovaTerm::Ui::SessionPermissionModel> _model;
    std::unique_ptr<NovaTerm::Ui::SettingsController> _controller;
    ElaCheckBox* _enabled{nullptr};
    ElaCheckBox* _lanAccess{nullptr};
    ElaComboBox* _listenAddress{nullptr};
    ElaPushButton* _copy{nullptr};
    ElaPushButton* _copyForCcSwitch{nullptr};
    ElaPushButton* _rotate{nullptr};
    ElaPushButton* _forgetUploads{nullptr};
    ElaText* _sessionsTitle{nullptr};
    ElaPushButton* _takeOver{nullptr};
    ElaText* _status{nullptr};
    ElaTreeWidget* _sessions{nullptr};
    quint64 _accessIdentity{0};
    bool _refreshing{false};
};
