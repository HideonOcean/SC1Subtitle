# SC1Subtitle

《Tom Clancy's Splinter Cell》（Steam 国际版）**简体中文补丁的字幕插件**。

Steam 版游戏没有字幕系统（`Echelon.dll` 的 `SubTitle*` 导出被删掉了），翻译好的台词
无处显示。本插件在 `D3DDrv.dll` 的 `Present` 上挂钩，用 GDI 烘字 + D3D8 纹理自绘字幕，
**不改动任何 `.u`**。

> 仓库只含插件本身。中文文本、字体、字幕表、ASI 加载器随汉化补丁分发。

## 重点

- **游戏内字幕**：按语音事件 ID（`scene<<16 | row`）从 `Subtitle.txt` 取译文。
- **呼喝独立字幕框**：NPC bark / 通用对话显示在单独的框（默认 `*文本*`，主字幕下方），
  不会顶掉剧情字幕。
- **过场视频字幕**：挂钩 `binkw32`，按同名 SRT 在 `.bik` 上叠字，**不重编码视频**；
  显示时段完全由 SRT 决定。
- **时长跟音频走**：显示窗口 = 实测音频时长 + 本通道 linger（只加一次），
  实测表覆盖 2,636 条字幕 ID。
- **三条通道独立样式**：主字幕 / 呼喝框 / 过场，各自字号、黑底透明度、滞留时间。

## 安装

补丁的 `system/` 覆盖到游戏目录即可：

```
system/
├─ dinput8.dll              ← Ultimate-ASI-Loader
├─ SC1Subtitle.asi          ← 本插件
└─ SC1Subtitle/
   ├─ SC1Subtitle.yaml
   ├─ ChangBanDianSong-16-SC.ttf
   ├─ Subtitle.txt
   └─ VideoSubs/*.srt       ← 过场字幕，文件名 = 视频名
```

`Videos/*.bik` 保持原版，不需要替换。

> ⚠ 不要在 Steam 点「校验完整性」（会删 `dinput8.dll`）。推荐窗口化运行。

## 配置

`system/SC1Subtitle/SC1Subtitle.yaml`，格式 `[键]=值`，改完重启游戏。常用项：

```ini
[size]=14                  # 主字幕字号（480p 基准）
[background_transparency]=75
[linger]=1000              # 音频结束后的停留 ms
[bark_size]=12             # 呼喝框字号
[bark_wrap]=*              # *文本*，留空 = 不装饰
[video_size]=14            # 过场字幕字号
[debug]=5                  # 位掩码：1=log 2=csv 4=dmp，0=全关
```

其余键（`talk` / `speech` / `unknown_as_talk` / `line_height` / `bark_*` / `video_*` /
`readprobe` / `readdump`）见文件内注释。

## 构建

需要 MSVC x86、Windows SDK 和 [MinHook](https://github.com/TsudaKageyu/minhook) 源码
（路径见 `build_asi.bat`）：

```bat
build_asi.bat
```

产物 `SC1Subtitle.asi` + `.sha256`。`subtitle_dur.h` 是已提交的生成表，无需重新生成。

## 版本

当前 **v1.7.0**（2026-12-07）。版本号 `MAJOR.MINOR.PATCH`，每个版本在 `CHANGELOG.md`
有同名小节，tag 使用带注释的 tag，注释即该版本 Patch Notes。

## 说明

非官方插件，与 Ubisoft / 发行方无关，仅供个人汉化项目使用。
