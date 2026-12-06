# SC1Subtitle

《Tom Clancy's Splinter Cell》（Steam 国际版，UE2 引擎）**简体中文补丁的字幕插件**。

游戏本体没有字幕系统——Steam 版 `Echelon.dll` 连 `SubTitle*` 系列导出都删掉了，
翻译好的台词没有地方显示。本插件在 `D3DDrv.dll` 的 `Present` 上挂钩，用 GDI 烘字 +
D3D8 纹理自绘字幕，**不需要重编译或修改任何 `.u`**。

> 本仓库只包含插件本身（源码 + 编译好的 `SC1Subtitle.asi`）。
> 中文文本、字体、字幕表、ASI 加载器随汉化补丁分发，见补丁说明。

## 功能

- **游戏内字幕**：按语音事件 ID（`scene << 16 | row`）从 `Subtitle.txt` 取译文，
  显示剧情对白与 NPC 非剧情对话。
- **呼喝独立字幕框**：NPC bark / 通用对话显示在单独的第二个框里（默认 `*文本*`，
  位于主字幕下方），不会顶掉剧情字幕。
- **过场视频字幕**：IAT 挂钩 `binkw32` 的 `BinkOpen` / `BinkCopyToBuffer(Rect)` /
  `BinkClose`，按同名 SRT 在 `.bik` 上叠字，**不重编码视频**；
  每条字幕的显示时段完全由 SRT 时间轴决定。
- **严格同步音频时长**：显示窗口 = 实测音频时长 + 本通道 linger（只加一次）。
  实测时长表 `subtitle_dur.h` 覆盖 2,636 条字幕 ID，查不到才回退到字节数/字数估算。
- **三条独立渲染通道**：主字幕 / 呼喝框 / 过场 SRT，各自的字号、黑底透明度、滞留时间。
- **窗口化过场的稳定性处理**：视频期间每帧补一次消息泵检查，避免 Windows 把窗口
  判成「未响应」、DWM ghost 住最后一帧。

## 安装

汉化补丁的 `system/` 目录已经包含以下文件，覆盖到游戏目录即可：

```
Splinter Cell/
├─ system/
│  ├─ dinput8.dll                 ← Ultimate-ASI-Loader
│  ├─ SC1Subtitle.asi             ← 本插件
│  └─ SC1Subtitle/
│     ├─ SC1Subtitle.yaml         ← 配置
│     ├─ ChangBanDianSong-16-SC.ttf
│     ├─ Subtitle.txt             ← 字幕表（ID=文本）
│     └─ VideoSubs/*.srt          ← 过场字幕（14 份，文件名 = 视频名）
└─ Videos/*.bik                   ← 保持原版，不需要替换
```

1. 把 `system/` 覆盖到游戏安装目录（Steam：`steamapps/common/Splinter Cell`）；
2. 启动游戏，进入关卡触发对白即可看到字幕；
3. 调整样式改 `system/SC1Subtitle/SC1Subtitle.yaml`，**重启游戏**生效。

> ⚠ 不要在 Steam 里点「校验完整性」：会删掉 `dinput8.dll` 并还原本地化文件。
> 推荐窗口化运行；全屏模式的兼容性未完全验证。

## 配置

`system/SC1Subtitle/SC1Subtitle.yaml`，格式 `[键]=值`，`#` 之后是注释。

| 键 | 默认 | 说明 |
|---|---|---|
| `font` | `ChangBanDianSong-16-SC.ttf` | 字体文件（相对 yaml 目录；不存在时按家族名找系统字体） |
| `line_height` | `1.2` | 行高倍数（三条通道共用） |
| `size` | `14` | 主字幕字号（480p 基准，按窗口缩放并吸附整数倍） |
| `background_transparency` | `75` | 主字幕黑底透明度 0–100 |
| `linger` | `1000` | 主字幕在音频结束后的停留毫秒 |
| `talk` | `true` | 显示 Talk（呼喝 / 通用语音）来源 |
| `speech` | `false` | 显示 Speech（通信框对白）来源 |
| `unknown_as_talk` | `true` | 无 Speech/Talk 标记的事件按 Talk 处理 |
| `bark_channel` | `true` | 呼喝/通用对话走单独的框 |
| `bark_size` | `12` | 呼喝框字号（480p 基准） |
| `bark_transparency` | `75` | 呼喝框黑底透明度 |
| `bark_linger` | `500` | 呼喝框在音频时长后继续停留的毫秒 |
| `bark_wrap` | `*` | 呼喝文本两侧各加一次，空字符串 = 不装饰 |
| `video` | `true` | 过场字幕总开关；`false` = 完全不接管视频 |
| `video_size` | `14` | 过场字幕字号（480p 基准） |
| `video_transparency` | `75` | 过场字幕黑底透明度 |
| `debug` | `5` | 位掩码：`1`=log、`2`=csv、`4`=dmp；`0` 全关 |
| `readprobe` | `false` | 音频读取探针（排障用） |
| `readdump` | `false` | 读缓冲落盘（排障用） |

`debug` 位掩码对应的产物都在 `system/dump/`：

| 位 | 值 | 产物 |
|---|---|---|
| log | 1 | `SC1Subtitle.log`（运行日志） |
| csv | 2 | `dump.csv`（逐句 id / 文本 / 时长，默认关闭） |
| dmp | 4 | `*.dmp` + 模块表（崩溃时生成） |

## 构建

需要 MSVC x86 工具链、Windows SDK，以及 [MinHook](https://github.com/TsudaKageyu/minhook)
源码（默认路径见 `build_asi.bat` 顶部的 `MHSRC` / `MHINC`）。

```bat
build_asi.bat
```

产物为 `SC1Subtitle.asi` 与 `SC1Subtitle.asi.sha256`。

`subtitle_dur.h` 是**已提交的生成表**（字幕 ID → 实测音频毫秒数），正常构建不需要重新生成；
需要时用项目内的 `script/audio/gen_subtitle_dur.py` 从 `out/audio/by_id/index.csv` 重建。

## 文件

| 文件 | 说明 |
|---|---|
| `SC1Subtitle.cpp` | 插件全部源码：Present 钩、三条字幕通道、bink 钩、dump/探针 |
| `SC1Subtitle.yaml` | 默认配置 |
| `SC1Subtitle.asi` | 编译好的插件（x86 DLL，导出 `InitializeASI`） |
| `SC1Subtitle.asi.sha256` | 二进制校验值 |
| `subtitle_bytes.h` | 生成表：音频字节数 → 字幕行号（组头事件反查） |
| `subtitle_dur.h` | 生成表：字幕 ID → 实测音频时长（ms） |
| `build_asi.bat` | 构建脚本 |
| `CHANGELOG.md` | 版本变更与 Patch Notes |
| `DEPLOY.md` | 部署与实机校准记录（含逆向细节） |

## 字幕覆盖

- `Subtitle.txt` 共 3,692 条：有音频并加载 **2,444 条**（其中 1 条强制显示），
  暂无音频不加载 1,248 条；
- 过场字幕 14 份 SRT（训练开场、各关开场/结尾、Osprey、Sam & Shara 等），
  文件名必须与 `Videos/*.bik` 逐字节一致。

## 版本与 Patch Notes

版本号遵循 `MAJOR.MINOR.PATCH`。每个版本在 `CHANGELOG.md` 有一节说明，
发布 tag 使用**带注释的 tag**，注释内容即该版本 Patch Notes。

当前版本：**v1.7.0**（2026-12-07）。

## 说明

非官方插件，仅用于个人汉化项目，与 Ubisoft / 游戏发行方无关。
逆向信息（`Present` RVA、Bink 结构、SND 采样节点等）来自对 Steam 版游戏的静态分析，
仅供学习与兼容性研究。
