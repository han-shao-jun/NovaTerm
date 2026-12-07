# NovaTerm 渲染架构

## 1. 管线

```mermaid
flowchart LR
    S[RendererSnapshot] --> D[DirtyRegion]
    D --> RS[RenderScheduler]
    RS --> CB[Per-row RenderCommandBuffer]
    CB --> GB[Fixed row GPU slots]
    GC[Glyph Cache/Atlas] --> GB
    GB --> P[QRhi Pipeline]
    P --> F[Framebuffer]
```

渲染采用固定行槽位局部上传：每行独立背景区和内容区，Overlay 独立。提交顺序为“全部背景 → 全部内容 → Overlay”，避免相邻背景覆盖字形抗锯齿边缘。

- **串口关键词高亮**：串口会话按物理行对命中范围着色（错误、警告、成功、提示、调试、地址及路径规则），高亮角色按列缓存，变化时重建对应行；高亮预过滤在扩展正则语法或未解析尾部出现分支时保守回退。终端基础配色仍由用户方案决定，选区保持半透明叠加。

## 2. RenderScheduler 与可见性策略

- Scheduler 裁剪并合并相邻/重叠 DirtyRegion；区域超过 32 个或覆盖率达到 60% 时升级全屏；按 60/120/144 Hz 帧间隔最多提交一次。Cursor 和 Selection 只使 Overlay 失效。
- **隐藏与恢复**：`TerminalRenderer` 隐藏或最小化时暂停 Scheduler 和光标计时器，仅保留全屏恢复标记、overlay 标记与最新内容版本，不持续唤醒绘制；恢复显示后基于最新不可变快照全量重建（解析与历史维护不受暂停影响）。
- **光标闪烁**：可见时按 530 ms 周期闪烁，隐藏/最小化时停止；浏览历史时不查询也不请求光标帧。
- **字体与配色更新**：字体先归一化字号再比较，相同有效字体不清空 Atlas 或触发重排；配色变化按实际影响分层（默认前景/背景或 ANSI 调色板变化重建内容，仅光标/选区色变化只更新 overlay，相同绘制颜色不请求新帧）。

## 3. Command 模型与行级优化约束

- 后端无关命令包括 `BackgroundRect`、`GlyphInstance`、`Underline`、`Strike`、`Cursor`、`Selection` 及预留 Hyperlink/Search Overlay，只保存逻辑矩形、UV 和颜色，不持有 QRhi 资源。
- **排序不变量**：`RenderCommandRow::backgrounds` 与 `contents` 恒按 `cellColumn` 升序；增量重建经 `mergeRowCommandsIncremental()` 按列线性扫描合并，`assembleSpanInstances()` 复用暂存缓冲，新增列级命令须保持升序。
- **块级损伤与缓冲预算**：`RowBlockDamageTracker` 消费 `RendererSnapshot` 发布的 8 列块指纹并在原 span 容器内排序压缩；`BufferBudget` 先做宽整数与预算校验再提交布局，超预算帧不上传旧 buffer 并保留下一次完整重建意图。

## 4. Snapshot 与增量更新

每帧只获取一次稳定快照：`RendererSnapshot` 采用分行不可变存储（每行 `std::shared_ptr<const std::vector<Cell>>` + 整行与 8 列块指纹），未脏行跳过 Cell 拷贝并保留 CPU 命令和 GPU 数据，仅脏行物化。

历史视口折行时取得的逻辑行 pin 直接移交 `RendererSnapshot.historyPins`。Core 按行 ID 顺序复用这些 pin 复制 Cell 或计算身份指纹，避免布局后经 `lineById()` 重读；Pending 不交付部分视口，完成锚点绑定实际全量重建。

## 5. Glyph 与字体管线

```mermaid
flowchart TB
    CL[Character Cluster] --> FM[FontManager / Fallback]
    FM --> K[Glyph Key<br/>font,size,style,baseline,cluster,DPI,span]
    K --> C[GlyphCache]
    C -->|miss| RA[AsyncGlyphRasterizer]
    RA --> A[Multi-page Atlas]
    A -->|partial upload| Q[QRhi Texture]
    C -->|hit| CMD[GlyphInstance]
```

- `FontManager` 基于 Qt `QFontDatabase` 解析主字体与回退字体，按字体 generation 失效；`Cell` 粗体与斜体属性透传至字体选择，ASCII 走直连缓存。
- **基线与墨迹边界**：主字体基线以 1/1024 逻辑单位缓存并进入 `GlyphKey`，回退字体按同一主基线绘制避免中英文错位；字形位图以 `tightBoundingRect`、网格和 advance 并集确定边界（允许负 bearing/重音伸出，单图上限 256 KiB），避免字符裁剪。
- **异步光栅化**：`AsyncGlyphRasterizer` 在独立线程生成位图（请求上限 512、结果上限 32），不持有 QRhi 对象；GUI 线程在绘制回调中消费位图并维护多页 Atlas LRU 与局部纹理上传。
- **平台验收状态**：Linux Vulkan/OpenGL、Windows D3D11/D3D12 与 Windows 30 分钟长稳验收已完成；macOS Metal、真实多屏 DPR 与真实 120/144 Hz 验收待补，详见 [P5 阶段文档](stages/P5_Glyph_and_GPU_Pipeline.md)。

## 6. 退化与恢复

- resize、字体、主题、滚动映射和 GPU 资源恢复触发全屏失效；
- 固定槽位不足时扩容，禁止截断命令；
- Atlas miss 不得显示错误旧字形；
- GPU 资源丢失后所有有效 CPU 命令重新上传；
- 高频输出允许跳过中间画面，但最终帧必须来自最新一致快照。

## 7. 指标

记录原始/合并 Dirty 数、调度/合并/全屏帧、重建行、命令数、命令生成时间、CPU 帧时间、上传字节、Draw Call 和 Buffer 重分配。GPU 时间应使用后端时间戳或外部工具测量，禁止为统计引入同步等待。
