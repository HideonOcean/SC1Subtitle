# SC1Subtitle

《Tom Clancy's Splinter Cell》（细胞分裂 1，Steam / 零售英文版）的**中文字幕 ASI 插件**源码。

游戏本体没有字幕系统（韩版独有，Steam 版被移除），本插件通过运行时钩子复刻：

- 钩 `SNDDSound3DDLL_VBR.dll + 0x6D50`（采样起播）读源采样节点 `[0]`，得到字幕 ID = `(scene << 16) | row`；
- 钩 `Echelon.dll` 的 `Speech`(native 1407) / `Talk`(native 1408)，区分通信框对白与呼喝；
- 钩 `D3DDrv.dll` 导出的 `?Present@UD3DRenderDevice@@UAEXPAVUViewport@@@Z`（RVA `0xE390`），
  用 GDI 把中文烘进 32bpp DIB，再上传为 D3D8 纹理自绘；
- 字幕文本来自游戏自己的本地化表 `system\LOCALIZATION\HUD.<Language>` 的 `[SubTitle]` 节，
  键就是上面的数字 ID。

插件只读游戏数据、不改 `.u` 包，卸载即恢复原版。

---

## 1. 编译环境

| 项 | 版本 / 路径（本机） |
|---|---|
| OS | Windows 11 x64（构建目标为 **Win32 / x86 DLL**） |
| 编译器 | Visual Studio 2022 Build Tools，MSVC **14.50.35717** |
| 工具链目录 | `D:\Software\Microsoft Visual Studio\VC\Tools\MSVC\14.50.35717\bin\Hostx86\x86` |
| Windows SDK | **10.0.26100.0**（`C:\Program Files (x86)\Windows Kits\10`） |
| MinHook | 源码内联编译：`src\buffer.c`、`src\hook.c`、`src\trampoline.c`、`src\hde\hde32.c`、`src\hde\hde64.c` |
| 运行库 | `/MT`（静态 CRT，无需 VC++ 运行库） |
| 额外依赖 | 无。D3D8 接口用最小 vtable 定义手写，不链接 `d3d8.lib` / `d3dx8.dll` |

`build_asi.bat` 里 `MSVC` / `SDK` / `MHSRC` / `MHINC` 四个变量是绝对路径，
换机器时改这四行即可（MinHook 使用官方源码树，`src` 与 `include` 两目录）。

## 2. 构建

```bat
build_asi.bat
```

流程：

1. `cl /TC /O1 /GF /Gy /MT` 编译 MinHook 的 5 个 C 文件；
2. `cl /TP /utf-8` 编译 `SC1Subtitle.cpp`；
3. `link /dll /export:InitializeASI` 生成 **`SC1Subtitle.asi`**；
4. 删除中间 `.obj`。

产物是 PE32 DLL，唯一导出 `InitializeASI`（Ultimate-ASI-Loader 的加载入口）。

## 3. 最终部署到游戏的文件结构

ASI 加载器（[Ultimate-ASI-Loader](https://github.com/ThirteenAG/Ultimate-ASI-Loader) **v10.0.2 Win32**）
重命名为 `dinput8.dll` 放在 `SplinterCell.exe` 同目录即可被加载：

```
<Splinter Cell>\
  system\
    SplinterCell.exe
    dinput8.dll                         ← Ultimate-ASI-Loader v10.0.2 x86（重命名）
    SC1Subtitle.asi                     ← 本仓库构建产物
    SC1Subtitle\
      SC1Subtitle.yaml                  ← 渲染/来源开关
      ChangBanDianSong-16-SC.ttf        ← 外挂字幕字体（16px 规格）
    LOCALIZATION\
      HUD.chs                           ← UTF-16LE + BOM，含 [SubTitle] 数字 ID 表
    dump\                               ← 运行时自动创建
      SC1Subtitle.log                   ← 每次启动清空
      dump.csv                          ← 每次启动清空；id,text,type,audio,t_ms,audio_ms,src
      SC1Subtitle_crash_<时间>.txt/.dmp ← 崩溃时生成
```

说明：

- `HUD.chs` 的文件名由 `SplinterCell.ini` 的 `[Engine.Engine] Language=` 决定
  （`Language=chs` → `HUD.chs`，`Language=int` → `HUD.int`），插件启动时按同一规则选文件。
- 本地化文件必须是 **UTF-16LE + BOM**，这是 UE2 本地化加载器的要求。
- `ChangBanDianSong-16-SC.ttf` 只给字幕用；游戏内菜单/正文的中文字体是编译期烘进 `.u` 包的另一份 12px 字体，
  与本插件无关。
- 调试产物统一写到 `<asi 所在目录>\dump\`；`debug=false` 时不写任何文件。

## 4. 配置（`SC1Subtitle.yaml`）

```yaml
font=ChangBanDianSong-16-SC.ttf   # 相对 yaml 目录 / 绝对路径 / 已安装字体家族名
size=16                           # 480p 画布字号；实际 = size × min(屏宽/640, 屏高/480)
background_transparency=75        # 黑底透明度 0..100
talk=true                         # native 1408 Talk（呼喝、部分剧情）
speech=false                      # native 1407 Speech（左上角通信框对白）
unknown_as_talk=true              # 无标记事件按 Talk 处理
linger=1000                       # 音频结束后继续停留的毫秒数
line_height=1.2
debug=true
```

修改后重启游戏生效，不需要重新编译。

## 5. 版本

版本号遵循 `MAJOR.MINOR.PATCH`，每个版本都有 annotated tag：

| tag | 内容 |
|---|---|
| `v1.0.0` | ASI v11.4 基线（Present 钩 + GDI 纹理） |
| `v1.1.0` | 剧情句以 NodeStart 为准；dump 加时间戳与 1:1 音频配对 |
| `v1.1.1` | HUD 表按 ini 的 `Language` 选扩展名（支持 `.chs`） |
| `v1.1.2` | 崩溃抓取 + Present 路径重构 |
| `v1.2.0` | minidump / 模块表；IAT 重载重打 |
| `v1.3.0` | 调试产物统一写 `dump\`；`dump.csv` 固定名、启动清空 |
| `v1.4.0` | 无 Speech/Talk 标记的事件默认按 Talk 显示 |
| `v1.5.0` | 长句显示时长按 LS0 音频段字节数实时校正 |
| `v1.6.0` | 内存扫描读取 `EPlayerInfo.MapCompleted`（诊断用，实机卡死已回退） |
| `v1.6.1` | 回退 v1.6.0（当前版本） |

## 6. 已知限制

- 字幕 ID 依赖游戏音频节点；没有 `[SubTitle]` 表项的音频不会显示字幕（日志里有 `MISS` 记录）。
- 只处理 `.LS0` 音频段的读追踪；`.LM0` 逐句资源需要靠 MAPS.LM0 索引离线对照
  （见项目内 `docs/韩版字幕DLL逆向.md`）。
- Steam「校验游戏文件」会删除 `dinput8.dll`，校验后需重新部署。
