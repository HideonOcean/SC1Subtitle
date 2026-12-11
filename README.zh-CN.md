# SC1Subtitle

**《Tom Clancy's Splinter Cell》（2002，Steam 版）简体中文化 —— 字幕插件，
同时是一份「UE2 游戏如何做本地化」的可复现实例。**

[English](README.md) · 中文说明

---

## 这是什么

Steam 版《细胞分裂 1》显示不了中文：UnrealScript 包里的文本只有英文，字体里没有汉字
字形，而且**字幕系统本身在 `Echelon.dll` 里被删掉了**（`SubTitleBegin`、`SubTitleEnd`、
`DrawSubTitle` 这些导出根本不存在）。

本仓库是汉化的**运行期部分**：`SC1Subtitle.asi`，在游戏画面上叠字的 ASI 插件，
以及它读取的字幕表（游戏内对白、NPC 呼喝、过场 SRT）。

## 为什么可行 —— 以及它对做别的汉化的人有什么用

这份代码更重要的价值，是给**同年代其它游戏的本地化**提供一个可参考的做法，
而不只是给一个游戏打补丁。

关键事实：**引擎本身就是 Unicode 的**。UE2 的 `Core.dll` 导出了 `PBG`（`wchar_t`）
版的 `FString`，控件、`Localize()`、字体对象全程按 UTF-16 处理——引擎层不需要为中文
做任何修改。真正缺的只有两样：

1. **字形**——出厂字体没有汉字，文本画出来是空白；
2. **渲染器**——某个发行版可能把整个 UI 功能删掉了（这里是字幕）。

于是本地化可以拆成三层可逆的改动，而不是去改二进制：

- 替换本地化文件里的文本；
- **在编译期把需要的字烘进 `.u` 包**；
- **在渲染层重新实现缺失的 UI**（插件叠字）。

这个思路对很多 UE1/UE2 游戏都成立：先确认引擎是否已经是宽字符、再确认发行版到底还
保留着哪些 UI，然后决定「重编包」还是「运行时叠加」。整个过程不修改引擎 DLL，游戏可
校验、补丁可撤除。

## 技术路线

```
原版资源 (.u / .int / .ls0 / .uax / .bik)
   │  解包 / 分析
   ▼
文本：.int → 表格译文 → .chs（编辑用 UTF-8，编译用 UTF-16LE+BOM）
字形：TrueTypeFontFactory 在编译期通过 GDI 把用到的字烘进包
   │  UCC.exe make -nobind（13 个包）
   ▼
游戏 system\  +  SC1Subtitle.asi（运行时字幕）
```

1. **解包 / 打包**：UE2 的 `.u` 用 `UCC` 重编；`.int`/`.chs` 是纯文本；语音在
   `MAPS.LM0` 容器与 `*.LS0` 流里；过场是 Bink `.bik`。
2. **文本分析**：以 `.int` 的「段/键」结构为骨架，只替换值；字幕按
   `id = scene << 16 | row` 编号，ID 来自声音系统的采样节点。
3. **字体分析**：编译前用字体 cmap/轮廓核对覆盖率（缺字直接阻断）。
   `TrueTypeFontFactory` 必须是 `Path=..\System\LOCALIZATION`、`Wildcard=*.chs`，
   字体还要真装进系统——UCC 是走 GDI 取字形的。
4. **重编**：`CompileAll.cmd` 出 13 个 `.u`，唯一验收标准是
   `Success - 0 error(s), 0 warnings`。
5. **运行时叠加**：发行版已经没有字幕渲染器，所以 ASI 钩住 `D3DDrv.dll` 的
   `Present`，用 GDI 把字画进 D3D8 纹理，在每帧提交前画上去。三条独立通道：
   主对白、NPC 呼喝、过场 SRT。

## 仓库内容

| 路径 | 内容 |
|---|---|
| `SC1Subtitle.cpp` | 插件源码：Present 钩、三条字幕通道、Bink 钩、dump/探针 |
| `SC1Subtitle.yaml` | 配置（字体、字号、黑底透明度、滞留、来源开关） |
| `SC1Subtitle.asi` | 编译好的 x86 插件（导出 `InitializeASI`） |
| `subtitle_bytes.h` | 生成表：音频字节长度 → 字幕行号（组头反查） |
| `subtitle_dur.h` | 生成表：字幕 ID → 实测音频时长（ms） |
| `build_asi.bat` | 构建脚本 |
| `CHANGELOG.md` | 各版本说明 |

插件运行时从 `<游戏>\system\SC1Subtitle\` 读取 YAML、字幕表、字体和
`VideoSubs/*.srt`。`.u` 包和文本文件属于补丁分发包，不在本仓库内。

## 构建

```bat
build_asi.bat
```

需要 MSVC x86、Windows SDK 和 [MinHook](https://github.com/TsudaKageyu/minhook)。
`subtitle_dur.h` 是已提交的生成表（2,636 条 ID → 实测音频毫秒），正常构建不需要重建。

## 致谢

- **Joshhhuaaa**：提供了完整的游戏 UnrealScript 源码与技术支持，
  见 [EnhancedSC](https://github.com/Joshhhuaaa/EnhancedSC) 与
  [EnhancedSCCT](https://github.com/Joshhhuaaa/EnhancedSCCT)。
  能拿到可读的 UC 源码并重编 `.u`，来自这项工作。
- **官方韩版（亚洲发行版）**：它自带 UnrealScript 字幕实现
  （`EMainHUD.DrawSubTitle` 与 `EPlayerController` 的 `SubTitle*` 字段）。
  这是「引擎能够显示本地化字幕」的直接证据，也是字幕时长/分行逻辑的参考。
- [Ultimate-ASI-Loader](https://github.com/ThirteenAG/Ultimate-ASI-Loader)、
  [MinHook](https://github.com/TsudaKageyu/minhook)、
  [Ghidra](https://github.com/NationalSecurityAgency/ghidra)。

## 版本

`MAJOR.MINOR.PATCH`，当前 **v1.7.0**。每个版本在 `CHANGELOG.md` 有同名小节，
tag 使用带注释的 tag，注释即该版本的 Patch Notes；**不在 GitHub 发布 Release**。

> 非官方、非商业的同人项目，与 Ubisoft 及发行方无关。
> 逆向内容仅用于学习与互操作性研究。
