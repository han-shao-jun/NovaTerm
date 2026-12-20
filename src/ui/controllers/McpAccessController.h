/**
 * @file McpAccessController.h
 * @brief M4 AI MCP 访问设置与会话授权 QML 控制器（NTQ-404）。
 *
 * 直接复用既有的 NovaTerm::Mcp::Service、SettingsController 与 SessionPermissionModel，
 * 完整保持原 McpSettingsDialog 的安全边界：默认仅回环 127.0.0.1、显式局域网开关、
 * Bearer Token 复制/重置、清除上传确认记忆、接管会话及 10 列会话授权表。
 */
#pragma once

#include "mcp/McpService.h"
#include "ui/models/SessionPermissionModel.h"
#include "ui/models/SettingsController.h"

#include <QAbstractListModel>
#include <QObject>
#include <QPointer>
#include <QString>
#include <QStringList>
#include <memory>

namespace NovaTerm::Ui {

class McpSessionsListModel final : public QAbstractListModel
{
    Q_OBJECT
    Q_PROPERTY(int count READ rowCount NOTIFY countChanged)

public:
    enum Roles
    {
        SessionIdRole = Qt::UserRole + 1,
        TitleRole,
        StateRole,
        ReadOutputRole,
        FileTransferRole,
        FileTransferEnabledRole,
        TerminalInputRole,
        ElevationRole,
        ElevationEnabledRole,
        ClearTerminalRole,
        ClearTerminalEnabledRole,
        RelaxedPermissionsRole,
        RelaxedPermissionsEnabledRole,
        CredentialsTextRole,
        OperationTextRole,
        CanTakeOverRole,
    };

    explicit McpSessionsListModel(QObject* parent = nullptr);

    int rowCount(const QModelIndex& parent = QModelIndex()) const override;
    QVariant data(const QModelIndex& index, int role = Qt::DisplayRole) const override;
    QHash<int, QByteArray> roleNames() const override;

    void setRows(QVector<SessionPermissionRow> rows);
    [[nodiscard]] const SessionPermissionRow* rowAt(int index) const;
    /** @brief 按会话 ID 查找当前行；模型重置后行号可能变化，异步/延迟操作必须按 ID 定位。 */
    [[nodiscard]] const SessionPermissionRow* rowForSession(const QString& sessionId) const;

signals:
    void countChanged();

private:
    QVector<SessionPermissionRow> _rows;
};

class McpAccessController final : public QObject
{
    Q_OBJECT
    Q_PROPERTY(bool serviceAvailable READ serviceAvailable CONSTANT)
    Q_PROPERTY(bool enabled READ enabled NOTIFY stateChanged)
    Q_PROPERTY(bool lanAccess READ lanAccess NOTIFY stateChanged)
    Q_PROPERTY(QString listenAddress READ listenAddress NOTIFY stateChanged)
    Q_PROPERTY(QStringList listenAddressOptions READ listenAddressOptions NOTIFY stateChanged)
    Q_PROPERTY(QString statusText READ statusText NOTIFY stateChanged)
    Q_PROPERTY(QObject* sessionsModel READ sessionsModelObject CONSTANT)

public:
    explicit McpAccessController(NovaTerm::Mcp::Service* service, QObject* parent = nullptr);
    ~McpAccessController() override = default;

    [[nodiscard]] bool serviceAvailable() const noexcept { return _service != nullptr; }
    [[nodiscard]] bool enabled() const;
    [[nodiscard]] bool lanAccess() const;
    [[nodiscard]] QString listenAddress() const;
    [[nodiscard]] QStringList listenAddressOptions() const { return _listenOptions; }
    [[nodiscard]] QString statusText() const { return _statusText; }
    [[nodiscard]] QObject* sessionsModelObject() const noexcept { return _sessionsModel; }

    Q_INVOKABLE void refresh();
    Q_INVOKABLE void setEnabled(bool enabled);
    Q_INVOKABLE void setLanAccess(bool enabled);
    Q_INVOKABLE void setListenAddress(const QString& address);
    Q_INVOKABLE void copyMcpConfiguration();
    Q_INVOKABLE void copyForCcSwitch();
    Q_INVOKABLE void resetAccessToken();
    Q_INVOKABLE void clearUploadMemory();

    /** @brief 按会话 ID 与具名列切换权限（使用 SessionPermissionModel::Column 序号）。 */
    Q_INVOKABLE void togglePermission(const QString& sessionId, int columnIndex);
    /** @brief 按会话 ID 接管终端控制；会话已不在列表中时忽略。 */
    Q_INVOKABLE void takeOverSession(const QString& sessionId);
    /** @brief 会话是否仍在授权列表中（供 QML 在模型重置后校验选中项）。 */
    Q_INVOKABLE bool hasSession(const QString& sessionId) const;
    Q_INVOKABLE void setElevationCredential(const QString& sessionId,
                                            const QString& method,
                                            const QString& password,
                                            bool remove);

signals:
    void stateChanged();

private:
    void applyListenAddress(const QString& address);
    void reportFailure();

    QPointer<NovaTerm::Mcp::Service> _service;
    std::unique_ptr<SessionPermissionModel> _model;
    std::unique_ptr<SettingsController> _controller;
    McpSessionsListModel* _sessionsModel{nullptr};
    QStringList _listenOptions;
    QString _statusText;
    quint64 _accessIdentity{0};
};

} // namespace NovaTerm::Ui
