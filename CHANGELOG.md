# 更新说明（从 v1.7.0 起）

> 版本号规则：`MAJOR.MINOR.PATCH`；**是否发版、发什么号由项目所有者决定**。
> 下面只记简要变更，细节见项目 `docs/`。

## v1.7.0 — 2026-11-28

**字幕表**

- 字幕表独立成 `<asi>\SC1Subtitle\Subtitle.txt`，插件优先读它；没有该文件才回退
  `LOCALIZATION\HUD.<Language>`。
- 新增区块标记（必须带完整方括号，`]` 后可跟注释）：
  - `[##] … [/##]`：文本分隔，内容正常加载；
  - `[@@] … [/@@]`：内容不加载；
  - `[$$] … [/$$]`：**特殊放行**——内容加载，并且**绕过 talk/speech 开关**（显示白名单）。
- 特殊放行用 `g_forced` 集合实现，两处显示过滤改为 `KindEnabled(kind) || IdForced(ev)`，
  用于 4390915 这类 Speech 台词（默认 `speech=false`）。
- 兜底轮转（组头事件挑句子）跳过「文本=ID」的占位行。
- 新增读取探针 `readprobe`：记录 `LM0/SM0/SS0/SP0/ima/wav` 的 ReadFile
  （`[RF] 文件 +偏移 size=字节 扩展名 [id=最近节点]`），用于追踪呼喝等通用语音的读取路径。

**代码整理**

- `LoadSubtitleTable` 拆分为 `ParseSubtitleTable()` + `BuildSceneFallback()`；
- 删除未使用的 `D_GetViewport`、`PushSubtitle`；
- `/W4` 编译 0 warning / 0 error。

**配置**

- `SC1Subtitle.yaml`：`talk=true`、`speech=false`、`unknown_as_talk=true`；
  需要通信框对白也出字幕时把 `speech` 改成 `true`。
