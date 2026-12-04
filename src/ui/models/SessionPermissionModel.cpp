/** @file SessionPermissionModel.cpp @brief 列映射与只读行快照实现。 */
#include "SessionPermissionModel.h"

namespace NovaTerm::Ui {

std::optional<NovaTerm::Mcp::PermissionKind> SessionPermissionModel::permissionForColumn(
    int column)
{
    using NovaTerm::Mcp::PermissionKind;
    switch (column) {
    case index(Column::ReadOutput): return PermissionKind::ReadOutput;
    case index(Column::FileTransfer): return PermissionKind::FileTransfer;
    case index(Column::TerminalInput): return PermissionKind::FullTerminalInput;
    case index(Column::Elevation): return PermissionKind::ManagedElevation;
    case index(Column::ClearTerminal): return PermissionKind::ClearTerminal;
    case index(Column::RelaxedPermissions): return PermissionKind::RelaxedPermissions;
    default: return std::nullopt;
    }
}

bool SessionPermissionModel::isPermissionColumn(int column)
{
    return permissionForColumn(column).has_value();
}

void SessionPermissionModel::rebuild(QVector<SessionPermissionRow> rows)
{
    _rows = std::move(rows);
}

const SessionPermissionRow* SessionPermissionModel::find(const QString& sessionId) const
{
    for (const auto& row : _rows)
        if (row.key.sessionId == sessionId)
            return &row;
    return nullptr;
}

bool SessionPermissionModel::replaceRow(const SessionPermissionRow& row)
{
    for (auto& current : _rows) {
        if (current.key.sessionId != row.key.sessionId)
            continue;
        current = row;
        return true;
    }
    return false;
}

} // namespace NovaTerm::Ui
