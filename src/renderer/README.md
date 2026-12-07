# Renderer Layer

基于 Qt `QRhiWidget` 的增量 GPU 文本渲染管线，只消费 `TerminalCore` 发布的不可变快照与脏区，不理解 ANSI、SSH 或配置文件格式。

## 模块划分

- **顶层编排** — `TerminalRenderer`（`QRhiWidget` 子类，含可见性暂停/恢复与历史视口预读）、`RenderScheduler`（脏区裁剪/合并与帧率调度）、`RenderCommandBuffer`（按行 8-cell 块缓存命令）、`RowBlockDamageTracker`、`TerminalColorScheme`、`TerminalHighlighting`
- **`font/`** — `FontManager`（基于 Qt `QFontDatabase` 的主字体与回退字体选择，按 generation 失效）
- **`glyph/`** — `GlyphAtlas`（多页灰度/彩色纹理图集与 LRU 淘汰）、`GlyphCache`、`AsyncGlyphRasterizer`（独立光栅化线程，只产出位图，不持有 QRhi 对象）
- **`gpu/`** — `RowSlotMap`（固定行槽位局部上传）、`BufferBudget`（GPU 缓冲规划与预算检查）、`MaterialBatcher`、`RendererCapabilities`
- **`shaders/`** — GLSL 顶点/片元着色器，构建期经 `qt_add_shaders` 编译为 `.qsb`
