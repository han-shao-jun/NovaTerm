# 离线历史授权、读取与搜索

构建目标 `novaterm_history_search`，负责独立资源授权、分页读取、字面搜索及 UTF-8/终端控制序列投影。只链接 `Qt::Core`，通过 `HistoryReadPort` 注入数据源。

- 共享记录值类型来自 `recording/HistoryTypes.h`；本库不链接 `HistoryService`、磁盘录制、SQLite、当前终端缓存、MCP 或 UI。已录制数据与显式导入资源均由组合根注入端口。
- MCP 与资源共享应用服务复用本库；协议解析和可信身份留在接入层。
- 行为测试位于 `tests/historysearch/`，CTest 标签为 `history-search`。
