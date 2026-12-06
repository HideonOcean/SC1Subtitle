# 更新说明

> 版本号规则：`MAJOR.MINOR.PATCH`；**是否发版、发什么号由项目所有者决定**。
> 每个版本的 tag 注释 / GitHub Release 内容即该版本的 Patch Notes。

## v1.7.0 — 2026-12-07

### 字幕表与显示白名单

- 字幕表独立成 `<asi>\SC1Subtitle\Subtitle.txt`，插件优先读它；没有该文件才回退
  `LOCALIZATION\HUD.<Language>`。
- 新增区块标记（必须带完整方括号，`]` 后可跟注释）：
  - `[##] … [/##]`：文本分隔，内容正常加载；
  - `[@@] … [/@@]`：内容不加载；
  - `[$$] … [/$$]`：**特殊放行**——内容加载，并且**绕过 talk/speech 开关**（显示白名单）。
- 特殊放行用 `g_forced` 集合实现，两处显示过滤改为 `KindEnabled(kind) || IdForced(ev)`，
  用于 4390915 这类 Speech 台词（默认 `speech=false`）。
- 兜底轮转（组头事件挑句子）跳过「文本=ID」的占位行。

### 过场视频字幕（新增）

- 新增 binkw32 IAT 钩（只钩 `D3DDrv.dll` 的导入）：
  `_BinkOpen@8` / `_BinkCopyToBuffer@28` / `_BinkCopyToBufferRect@44` / `_BinkClose@4`。
- `BinkOpen` 时按视频名载入 `<SC1Subtitle>\VideoSubs\<视频名>.srt`；
  `BinkCopyToBuffer(Rect)` 读 `BINK+0x0C` 的 `FrameNum`，按 `.bik` 头帧率换算时间轴。
- 绘制复用游戏内字幕管线，Present 前叠加，**不重编码 `.bik`**。
- SRT 目录固定 `VideoSubs`，显示时段完全由 SRT 时间轴决定。
- 视频停止 1.5 秒无新帧自动让位给游戏内字幕；指针读取全部有 SEH 兜底。
- `video=false` 时完全不碰视频（不装钩子、不加载 SRT、不打 `[VID]` 日志）。

### 呼喝独立渲染通道（新增）

- `IsBarkScene` 判定为呼喝/通用对话的文本不再进入主字幕仲裁，只更新自己的框，
  不会顶掉剧情对白与 NPC 非剧情对话。
- 呼喝框显示在主字幕正下方；没有主字幕时落在主字幕锚点（440/480）；
  底部越界时整组上移。
- 独立样式：`bark_size`（默认 12）、`bark_transparency`（75）、`bark_linger`（500ms）。
- 显示格式可配置：`bark_wrap` 在文本两侧各加一次，默认 `*`（即 `*文本*`）。
- 呼喝通道有自己的最短可见时长（600ms）、挂起项（1000ms TTL）与独立纹理缓存。

### 三条通道独立样式

- 主字幕 / 呼喝框 / 过场 SRT 各自使用独立纹理槽、字号、黑底透明度与滞留时间：
  `size`（14）、`bark_size`（12）、`video_size`（14）；
  `background_transparency` / `bark_transparency` / `video_transparency`（均 75）。

### 字幕时长严格同步音频

- 显示时长 = **音频时长 + 本通道 linger（只加一次）**：主字幕加 `linger`，
  呼喝框加 `bark_linger`。修复呼喝框此前叠加主字幕 linger 的问题（1000 + 500 = 1500ms）。
- 新增生成表 `subtitle_dur.h`（2,636 条字幕 ID → 实测音频毫秒数）。
  时长优先级：SND 句柄真实秒数 → 实测表 → IMA 字节数 → 按字数估算。
- 删除 LS0 读取字节数延长显示时长的逻辑：LS0 文件字节/秒并不固定（实测 18–28 KB/s），
  按 8000 B/s 换算会把时长放大约 2–3 倍。

### 窗口化过场「未响应」修复

- 视频播放期间每帧调用一次 `PeekMessageW(..., PM_NOREMOVE)`，让 Windows 的
  「未响应」判定复位，DWM 不再 ghost 最后一帧。
- 根因：窗口化视频时游戏主线程不泵消息，5 秒后窗口被标记未响应、画面冻住，
  音频与 Bink 解码继续。

### debug 位掩码与 yaml 解析修复

- `debug` 改为位掩码：`1`=log、`2`=csv、`4`=dmp；默认 `5`（log+dmp），`0` 全关；
  兼容旧写法 `true`（=5）/`false`（=0）。
- `dump.csv` 默认关闭；只有 csv 位打开时才安装 LS0 读追踪的 IAT 钩。
- **修复 yaml 键解析**：`[键]=值` 的方括号此前没有去掉，所有配置项都被静默忽略、
  一律使用代码默认值。现在自定义 `size` / `linger` / `bark_*` / `video_*` / `debug`
  都会真正生效。

### 探针与发布整理

- 删除仅用于排障的 `[HUNG]` 线程抓取与视频控制钩；`[VID] copy=` 降为约每 20 秒一条。
- 保留 dmp 崩溃机制与低频 `[VID]` 事件日志。
- 源码注释压缩为要点说明；`/W4` 编译 0 warning / 0 error。
- `SC1Subtitle.yaml` 分组整理，配置键统一为 `[键]=值`，短注释放在同行。

### 字幕表与探针（2026-11-28 起的同版本改动）

- 新增读取探针 `readprobe`：记录 `LM0/SM0/SS0/SP0/ima/wav` 的 ReadFile
  （`[RF] 文件 +偏移 size=字节 扩展名 [id=最近节点]`）。
- `LoadSubtitleTable` 拆分为 `ParseSubtitleTable()` + `BuildSceneFallback()`；
  删除未使用的 `D_GetViewport`、`PushSubtitle`。
