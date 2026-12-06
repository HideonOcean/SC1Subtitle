# SC1Subtitle.asi

《Tom Clancy's Splinter Cell》（Steam 国际版，UE2）简体中文补丁的**字幕渲染插件**。

游戏本体没有字幕系统（Steam 版 `Echelon.dll` 连 `SubTitle*` 导出都被删掉了），
翻译后的台词无法显示。本插件在 `D3DDrv.dll` 的 `Present` 上挂钩，用 GDI 烘字 +
D3D8 纹理自绘字幕，不需要改动引擎 `.u`。

## 功能

- **游戏内字幕**：按语音事件 ID（`scene<<16 | row`）从 `Subtitle.txt` 取译文，
  支持剧情对白与 NPC 非剧情对话。
- **呼喝独立通道**：NPC bark / 通用对话显示在独立的第二个字幕框里（默认 `*文本*`），
  不会顶掉剧情字幕。
- **过场视频字幕**：IAT 挂钩 `binkw32` 的 `BinkOpen/BinkCopyToBuffer(Rect)/BinkClose`，
  按同名 SRT 在 `.bik` 上叠字，**不重编码视频**；时长完全由 SRT 时间轴决定。
- **严格同步音频时长**：字幕显示窗口 = 实测音频时长 + 本通道 linger（只加一次）；
  实测时长表 `subtitle_dur.h` 覆盖 2,636 条字幕 ID。
- **三条渲染通道**（主字幕 / 呼喝框 / 过场）各自独立字号、黑底透明度、滞留时间。
- 窗口化播放过场时每帧补一次消息泵检查，避免 Windows 把窗口判成「未响应」。

## 运行要求

| 组件 | 说明 |
|---|---|
| 游戏 | Steam 版《Splinter Cell 1》 |
| 加载器 | `Ultimate-ASI-Loader` 的 `dinput8.dll`（放在 `system/`） |
| 插件 | `system/SC1Subtitle.asi` |
| 资源 | `system/SC1Subtitle/`：`SC1Subtitle.yaml`、字体、`Subtitle.txt`、`VideoSubs/*.srt` |
| 字体 | `ChangBanDianSong-16-SC.ttf`（随补丁分发，插件私有加载，无需安装到系统） |

> ⚠ 不要在 Steam 里点「校验完整性」：会删掉 `dinput8.dll` 并还原本地化文件。

## 配置

`system/SC1Subtitle/SC1Subtitle.yaml`，格式 `[键]=值`，`#` 后为注释，改完重启游戏。

| 键 | 默认 | 说明 |
|---|---|---|
| `font` | `ChangBanDianSong-16-SC.ttf` | 字体文件（相对 yaml 目录） |
| `line_height` | `1.2` | 行高倍数（三条通道共用） |
| `size` | `14` | 主字幕字号（480p 基准） |
| `background_transparency` | `75` | 主字幕黑底透明度 0–100 |
| `linger` | `1000` | 主字幕音频结束后的停留 ms |
| `talk` / `speech` / `unknown_as_talk` | `true` / `false` / `true` | 来源开关 |
| `bark_channel` | `true` | 呼喝单独一条通道 |
| `bark_size` / `bark_transparency` / `bark_linger` | `12` / `75` / `500` | 呼喝框样式 |
| `bark_wrap` | `*` | 呼喝文本两侧装饰（空 = 不装饰） |
| `video` | `true` | 过场字幕总开关；`false` = 完全不碰视频 |
| `video_size` / `video_transparency` | `14` / `75` | 过场字幕样式 |
| `debug` | `5` | 位掩码：`1`=log、`2`=csv、`4`=dmp |
| `readprobe` / `readdump` | `false` / `false` | 音频读取探针 / 读缓冲落盘 |

## 构建

需要 MSVC x86 与 Windows SDK（路径见 `build_asi.bat`），以及 `tool/minhook` 源码：

```
build_asi.bat
```

脚本会先用 `script/audio/gen_subtitle_dur.py` 从 `out/audio/by_id/index.csv`
重新生成 `subtitle_dur.h`，再编译出 `SC1Subtitle.asi`。

## 文件

| 文件 | 说明 |
|---|---|
| `SC1Subtitle.cpp` | 插件全部源码（Present 钩 + 三条字幕通道 + bink 钩） |
| `SC1Subtitle.yaml` | 默认配置 |
| `subtitle_bytes.h` | 生成表：音频字节数 → 字幕行号（组头反查） |
| `subtitle_dur.h` | 生成表：字幕 ID → 实测音频时长（ms） |
| `build_asi.bat` | 构建脚本 |
| `CHANGELOG.md` | 版本变更与 Patch Notes |
| `DEPLOY.md` | 部署与实机校准记录（逆向细节） |

## 版本与 Patch Notes

版本号遵循 `MAJOR.MINOR.PATCH`，由项目所有者决定。每个版本在 `CHANGELOG.md`
里有一节对应说明，发布 tag 使用带注释的 tag，注释内容即该版本的 Patch Notes。
