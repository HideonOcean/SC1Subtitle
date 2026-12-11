# SC1Subtitle

**《Tom Clancy's Splinter Cell》（Steam 国际版）简体中文补丁 — 字幕插件**
**Simplified Chinese localization for Tom Clancy's Splinter Cell (Steam) — subtitle plugin**

---

## 中文

### 项目

Steam 版《细胞分裂 1》没有中文字形，也没有字幕系统：`Echelon.dll` 连
`SubTitleBegin / SubTitleEnd / DrawSubTitle` 这些导出都被删掉了，
翻译好的台词没有地方显示。

本仓库是补丁里的 **字幕插件**（`SC1Subtitle.asi` 源码与二进制），
以及用它渲染的三类字幕：游戏内对白、NPC 呼喝、过场视频 SRT。

### 可行性：为什么能汉化

- **引擎原生支持宽字符**：UE2 的 `Core.dll` 导出 `PBG`（wchar_t）版 `FString`，
  UI 控件、`Localize`、字体对象全程按 UTF-16 处理，不需要改引擎 DLL。
- 真正缺的只有两件事：**中文字形**（编译期烘焙）和 **字幕渲染**（Steam 版没有）。
- 因此汉化 = 替换文本 + 重编 `.u` + 一个运行时叠字的 ASI，不改任何 DLL。

### 本地化流程

```
原版资源 (.u / .int / .ls0 / .uax / .bik)
   │  解包 / 分析
   ▼
文本：.int → CSV 译文 → .chs（UTF-8 编辑，部署时转 UTF-16LE+BOM）
字形：TrueTypeFontFactory 在编译期用 GDI 把用到的字烘进 .u
   │  UCC.exe make -nobind（13 个包）
   ▼
补丁包 system\  +  SC1Subtitle.asi（运行时字幕）
```

1. **解包 / 打包**：UE2 的 `.u` 由 UCC 编译；`.int/.chs` 是纯文本；音频在
   `MAPS.LM0` 容器与 `*.LS0` 流里；过场视频是 Bink `.bik`。
2. **文本分析**：`.int` 的结构键（`[Section].Key`）作为骨架，译文只换值；
   HUD 里抽出 `[SubTitle].<id>`，字幕 ID = `scene << 16 | row`。
3. **字体分析**：用 `fontTools` 读 cmap/轮廓核对覆盖率（缺字即阻断），
   `TrueTypeFontFactory` 必须 `Path=..\System\LOCALIZATION`、`Wildcard=*.chs`，
   字体要真装进系统（UCC 走 GDI）。
4. **重编**：`CompileAll.cmd` 出 13 个 `.u`，验收 `Success - 0 error(s), 0 warnings`。
5. **字幕**：插件在 `D3DDrv.dll` 的 `Present` 上挂钩，用 GDI 烘字 + D3D8 纹理自绘；
   三条独立通道（主字幕 / 呼喝框 / 过场 SRT），时长跟实测音频走。

### 工具链（本仓库以外的项目工具）

| 工具 | 用途 |
|---|---|
| `UCC.exe` | 编译 `.u`、烘焙字形 |
| `Ubitunedec` | 解 LS0 / 6or4 / IMA / ubi_raw 音频 |
| `script/*.py` | 文本回填、CSV↔int、字幕表、音频资产、字体检查 |
| `SC1Subtitle.asi` | 运行时字幕（本仓库） |
| Ghidra / capstone | 反汇编 `Echelon.dll` / `SNDDSound3DDLL_VBR.dll` |
| MinHook | IAT/Present 钩子 |
| Ultimate-ASI-Loader | 加载 `.asi` |

构建本插件：

```bat
build_asi.bat
```

需要 MSVC x86、Windows SDK 和 [MinHook](https://github.com/TsudaKageyu/minhook) 源码。
`subtitle_dur.h` 是已提交的生成表（2,636 条字幕 ID → 实测音频毫秒），无需重建。

### 使用

把补丁的 `system/` 覆盖到游戏目录，插件从 `<游戏>\system\SC1Subtitle\` 读取：

| 文件 | 作用 |
|---|---|
| `SC1Subtitle.yaml` | 字号 / 黑底透明度 / 滞留 / 来源开关 / 过场开关 |
| `Subtitle.txt` | 字幕表（3,692 条，`[##]`/`[$$]`/`[@@]` 分区） |
| `ChangBanDianSong-16-SC.ttf` | 插件渲染字体 |
| `VideoSubs/*.srt` | 过场字幕，文件名 = `.bik` 文件名 |

`Videos/*.bik` 保持原版。`debug` 是位掩码：`1`=log、`2`=csv、`4`=dmp，默认 `5`。

### 参考

- 兄弟项目 **SCCT 中文补丁**：过场字幕的 IAT 钩思路（`subtitles.asi` + 同名 SRT）。
- **波兰语补丁（POL）**：确认 `D3DDrv.dll` 的 `Present` RVA 与 ASI 叠字可行。
- **GOG 版**：用于对照 `Engine.u` 的宽字符/字体对象差异。
- [Ultimate-ASI-Loader](https://github.com/ThirteenAG/Ultimate-ASI-Loader)、
  [MinHook](https://github.com/TsudaKageyu/minhook)、
  [Ghidra](https://github.com/NationalSecurityAgency/ghidra)。

### 版本

`MAJOR.MINOR.PATCH`，当前 **v1.7.0**。每个版本在 `CHANGELOG.md` 有同名小节，
tag 使用带注释的 tag，注释即 Patch Notes；**不在 GitHub 发布 Release**。

> 非官方插件，与 Ubisoft / 发行方无关，仅供个人汉化项目使用。

---

## English

### About

The Steam release of *Splinter Cell* has no Chinese glyphs and no subtitle system at all:
`Echelon.dll` ships without the `SubTitleBegin / SubTitleEnd / DrawSubTitle` exports,
so translated dialogue has nowhere to appear.

This repository contains the **subtitle plugin** (`SC1Subtitle.asi`, source + binary)
used by the patch: in-game dialogue, NPC barks, and cutscene SRT subtitles.

### Why localization is possible

- **The engine is natively Unicode**: `Core.dll` exports the `PBG` (wchar_t) version of
  `FString`; UI widgets, `Localize` and font objects all work with UTF-16. No engine DLL
  needs patching.
- Only two pieces are missing: **CJK glyphs** (baked at compile time) and
  **subtitle rendering** (removed from the Steam build).
- The patch is therefore: replace text → rebuild `.u` → overlay files + this ASI.

### Pipeline

1. **Unpack / repack**: UE2 `.u` packages are rebuilt with `UCC.exe`; `.int`/`.chs` are
   plain text; audio lives in `MAPS.LM0` containers and `*.LS0` streams; cutscenes are
   Bink `.bik`.
2. **Text analysis**: `.int` section/key structure is the skeleton; translations replace
   values only. Subtitle lines are extracted as `[SubTitle].<id>` with
   `id = scene << 16 | row`.
3. **Font analysis**: `fontTools` checks cmap/outline coverage (missing glyphs block the
   build). `TrueTypeFontFactory` needs `Path=..\System\LOCALIZATION` and
   `Wildcard=*.chs`; the font must be really installed because UCC bakes through GDI.
4. **Rebuild**: `CompileAll.cmd` produces 13 `.u` packages; the only accepted result is
   `Success - 0 error(s), 0 warnings`.
5. **Subtitles**: the ASI hooks `Present` in `D3DDrv.dll` and draws text with
   GDI → D3D8 texture. Three independent channels (main / bark / cutscene SRT);
   display time follows the measured audio length.

### Build

```bat
build_asi.bat
```

Requires MSVC x86, the Windows SDK and [MinHook](https://github.com/TsudaKageyu/minhook).
`subtitle_dur.h` is a committed table (2,636 subtitle IDs → measured audio ms).

### References

- The sibling **SCCT Chinese patch**: the IAT-hook + per-video SRT idea for cutscenes.
- The **Polish patch**: confirms the `Present` RVA in `D3DDrv.dll` and ASI overlay.
- The **GOG build**: used to compare `Engine.u` Unicode/font objects.
- [Ultimate-ASI-Loader](https://github.com/ThirteenAG/Ultimate-ASI-Loader),
  [MinHook](https://github.com/TsudaKageyu/minhook),
  [Ghidra](https://github.com/NationalSecurityAgency/ghidra).

### Versioning

`MAJOR.MINOR.PATCH`, currently **v1.7.0**. Each version has a matching section in
`CHANGELOG.md`; tags are annotated and their message is the patch notes.
**No GitHub Releases are published.**

> Unofficial plugin, not affiliated with Ubisoft or the publisher. For a personal
> fan-translation project only.
