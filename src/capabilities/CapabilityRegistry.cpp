#include "CapabilityRegistry.h"

namespace NovaTerm::Capabilities {
ResourceKind resourceKind(const ResourceBinding& binding)
{
    if (std::holds_alternative<DirectoryBinding>(binding)) {
        return ResourceKind::Directory;
    }
    if (std::holds_alternative<SessionBinding>(binding)) {
        return ResourceKind::Session;
    }
    if (std::holds_alternative<HistoryCaptureBinding>(binding)) {
        return ResourceKind::HistoryCapture;
    }
    return ResourceKind::ImportedFile;
}

bool sameResource(const ResourceBinding& a, const ResourceBinding& b)
{
    return a == b;
}
bool CapabilityRegistry::add(Definition definition)
{
    if (definition.id.empty() || definition.version == 0
        || definition.status != ImplementationStatus::Implemented || find(definition.id)
        || (!definition.mcpTool.isEmpty() && findByMcpTool(definition.mcpTool))) return false;
    _definitions.push_back(std::move(definition));
    return true;
}
std::optional<Definition> CapabilityRegistry::find(const CapabilityId& id) const
{
    for (const auto& definition : _definitions) if (definition.id == id) return definition;
    return std::nullopt;
}
std::optional<Definition> CapabilityRegistry::findByMcpTool(const QString& tool) const
{
    if (tool.isEmpty()) return std::nullopt;
    for (const auto& definition : _definitions) if (definition.mcpTool == tool) return definition;
    return std::nullopt;
}
CapabilityRegistry CapabilityRegistry::terminalCapabilities()
{
    CapabilityRegistry registry;
    const auto add = [&registry](const char* id, const char* tool, Policy policy,
                                ResourceKind kind = ResourceKind::Session) {
        registry.add({CapabilityId{QString::fromLatin1(id)}, 1, ImplementationStatus::Implemented,
            kind, policy, QString::fromLatin1(tool)});
    };
    add("session.list", "novaterm_list_sessions", Policy::DirectoryRead, ResourceKind::Directory);
    add("terminal.context.read", "novaterm_read_context", Policy::ReadOutput);
    add("terminal.context.search", "novaterm_search_context", Policy::ReadOutput);
    add("terminal.interact", "novaterm_interact_terminal", Policy::FullInput);
    add("terminal.elevation.request", "novaterm_request_elevation", Policy::Elevation);
    return registry;
}
CapabilityRegistry CapabilityRegistry::implementedCapabilities()
{
    auto registry = terminalCapabilities();
    registry.add({CapabilityId{"history.capture.list"}, 1, ImplementationStatus::Implemented,
        ResourceKind::Directory, Policy::HistoryRead, "novaterm_list_captures"});
    registry.add({CapabilityId{"history.raw.read"}, 1, ImplementationStatus::Implemented,
        ResourceKind::HistoryCapture, Policy::HistoryRead, "novaterm_read_history"});
    registry.add({CapabilityId{"history.literal.search"}, 1, ImplementationStatus::Implemented,
        ResourceKind::HistoryCapture, Policy::HistoryRead, "novaterm_search_history"});
    registry.add({CapabilityId{"terminal.clear"}, 1, ImplementationStatus::Implemented,
        ResourceKind::Session, Policy::ClearTerminal, "novaterm_clear_terminal"});
    registry.add({CapabilityId{"terminal.text.wait"}, 1, ImplementationStatus::Implemented,
        ResourceKind::Session, Policy::ReadOutput, "novaterm_wait_text"});
    registry.add({CapabilityId{"terminal.task.start"}, 1, ImplementationStatus::Implemented,
        ResourceKind::Session, Policy::FullInput, "novaterm_start_task"});
    registry.add({CapabilityId{"terminal.task.query"}, 1, ImplementationStatus::Implemented,
        ResourceKind::Session, Policy::ReadOutput, "novaterm_query_task"});
    registry.add({CapabilityId{"terminal.task.stop"}, 1, ImplementationStatus::Implemented,
        ResourceKind::Session, Policy::FullInput, "novaterm_stop_task"});
    // 传输工具绑定具体会话，但 query/cancel 只携带 transferId，无法在准入层
    // 推导会话；因此资源种类保持 Directory，`Policy::FileTransfer` 的会话级
    // 判定由传输 owner 的 authorize() 依 canTransferFiles() 执行。
    registry.add({CapabilityId{"serial.file.upload"}, 1, ImplementationStatus::Implemented,
        ResourceKind::Directory, Policy::FileTransfer, "novaterm_upload_serial_file"});
    registry.add({CapabilityId{"serial.file.query"}, 1, ImplementationStatus::Implemented,
        ResourceKind::Directory, Policy::FileTransfer, "novaterm_query_serial_transfer"});
    registry.add({CapabilityId{"serial.file.cancel"}, 1, ImplementationStatus::Implemented,
        ResourceKind::Directory, Policy::FileTransfer, "novaterm_cancel_serial_transfer"});
    registry.add({CapabilityId{"file.upload"}, 1, ImplementationStatus::Implemented,
        ResourceKind::Directory, Policy::FileTransfer, "novaterm_upload_file"});
    registry.add({CapabilityId{"file.transfer.download"}, 1, ImplementationStatus::Implemented,
        ResourceKind::Directory, Policy::FileTransfer, "novaterm_download_file"});
    registry.add({CapabilityId{"file.transfer.query"}, 1, ImplementationStatus::Implemented,
        ResourceKind::Directory, Policy::FileTransfer, "novaterm_query_transfer"});
    registry.add({CapabilityId{"file.transfer.cancel"}, 1, ImplementationStatus::Implemented,
        ResourceKind::Directory, Policy::FileTransfer, "novaterm_cancel_transfer"});
    return registry;
}
}
