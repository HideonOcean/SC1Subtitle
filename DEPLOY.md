# SC1Subtitle（美版字幕 ASI 自绘）— 部署与实机校准

> 与 `tool/SC1AudioDump` **完全独立**（不修改其源码；只共用 Ultimate-ASI-Loader 与 minhook 工具链）。
> **字幕渲染不在 UC 里**（UC 字幕已判死：启动 GPF，见 `工作记录 §79/§81`），全部由本插件自绘。

## 一、路线（v5，2026-11-08 定案）

样板是**波兰语包** `package/Tom Clancy's Splinter Cell POL`（作者 Mok）：

| 事实 | 值 |
|---|---|
| hook 点 | `D3DDrv.dll` 真实导出 `?Present@UD3DRenderDevice@@UAEXPAVUViewport@@@Z` = RVA **0xE390** |
| Steam 可用性 | ⚠ **旧记载有误**：Steam `D3DDrv.dll` = `3d541db0…`（274,432 B），POL = `b8aa204b…`（278,528 B，多 `.mok`）。**只有 `Present` RVA 0xE390 相同** |
| `this` | `UD3DRenderDevice*` |
| device | `*(void**)((char*)this + 0x4684)`（Present 自己的代码就是这么取，槽 0x3C/4 = 15 = `Present`） |
| 屏幕宽高 | `*(uint32_t*)(this + 0x46B0)` / `+0x46B4` |
| 字幕数据 | `Subtitles.pol` 形态：`Play_xxx<TAB>译文`（本插件改用 `HUD.<Language> [SubTitle]`，键=`scene<<16｜row`） |

**v4 为什么全无显示（两个硬错，勿再犯）**：
1. `IDirect3D8` vtable **只有 16 项**，`CreateDevice` = **槽 15**；旧代码用 16（越界）⇒ 钩子永不触发。
2. **D3D8 的 `IDirect3DSurface8` 没有 `GetDC/ReleaseDC`**（D3D9 才有）⇒「取后台缓冲 HDC + GDI」在 D3D8 上不可能。
   另 `GetDesc` 在 D3D8 是槽 **8**（旧代码 9）。
3. 附带：`MH_EnableHook(MH_ALL_HOOKS)` 只启用**当时的**钩子；之后创建的要单独 `MH_EnableHook`。

## 二、渲染管线（不依赖 D3DX8.dll）

```
文字 → GDI(CreateFontIndirectW, 外置 ChangBanDianSong 12, -16px, GB2312_CHARSET) 画进 32bpp top-down DIB（黑底白字）
     → 转 A8R8G8B8（A=亮度，RGB=白）
     → IDirect3DTexture8 (MANAGED, A8R8G8B8) LockRect 拷贝
     → BeginScene
          RS: ZENABLE=0 / ZWRITE=0 / CULLMODE=NONE / LIGHTING=0 / FOG=0 / CLIPPING=0
              STENCIL=0 / ALPHABLEND=1 / SRCBLEND=SRCALPHA / DESTBLEND=INVSRCALPHA / ALPHATEST=0
          TSS0: COLOROP=MODULATE(TEX,DIFFUSE) / ALPHAOP=MODULATE(TEX,DIFFUSE) / ADDRESSU|V=CLAMP / MAG|MIN=LINEAR
          SetPixelShader(0)   ← 清 PS
          SetVertexShader(FVF) ← D3D8 里「设 FVF」就是走这个（0x144 = XYZRHW|DIFFUSE|TEX1）
          SetTexture(0, tex) → DrawPrimitiveUP(TRIANGLESTRIP, 2 个三角形 = 4 顶点)
     → EndScene
     → 调原 Present
```

**D3D8 槽位速查**（源 `D:/Software/MMSYS2/mingw32/include/d3d8.h`）：
- `IDirect3D8`（16 项）：`CreateDevice` = **15**
- `IDirect3DDevice8`（97 项）：Release=2 / GetBackBuffer=16 / CreateTexture=20 / BeginScene=34 / EndScene=35 /
  GetViewport=41 / SetRenderState=50 / SetTexture=61 / SetTextureStageState=63 / DrawPrimitiveUP=72 /
  SetVertexShader=76 / SetPixelShader=88 / Present=15
- `IDirect3DSurface8`（11 项）：Release=2 / **GetDesc=8** / LockRect=9 / UnlockRect=10
- `IDirect3DTexture8`（19 项）：Release=2 / LockRect=16 / UnlockRect=17

## 三、部署

1. 编译：
```bash
cmd //c "D:\Code_GL\SCSC\tool\SC1Subtitle\build_asi.bat"
```
2. 复制到**游戏运行目录**（与 `SplinterCell.exe` 同层）：
   - `SC1Subtitle.asi`
   - 加载器 `dinput8.dll`（Ultimate-ASI-Loader v10.0.2 x86，源在 `tool/SC1AudioDump/dinput8.dll`）
   - **`SC1Subtitle\ChangBanDianSong-16-SC.ttf`**（外挂字幕字体，16px 规格；放 `system/SC1Subtitle/` 子目录）
     —— 游戏内文本用的是另一份 `ChangBanDianSong-12.ttf`，已烘焙进 `.u`，不需要部署。
   - **`SC1Subtitle\SC1Subtitle.yaml`**（v11.7 渲染参数，放在字体同目录；`key=value`）：
     ```
     font=ChangBanDianSong-16-SC.ttf   # 同目录字体文件；也接受绝对路径/已安装家族名
     size=12                            # 480p 画布字号（实际 = size × min(屏宽/640, 屏高/480)）
     background_transparency=75         # 黑底透明度 0..100（75 = 75% 透明，alpha≈64）
     talk=true                          # Talk(native 1408) 开关（呼喝 + 卡尔这类 Talk 剧情句）
     speech=false                       # Speech(native 1407) 开关（通信框剧情对白）
     unknown_as_talk=true               # 无 Speech/Talk 标记的事件（AI 直接播）按 Talk 显示
     linger=1000                        # 音频结束后无新字幕时继续停留的毫秒数
     line_height=1.2                    # 行高倍数
     debug=true                         # 是否写调试产物（dump\ 下的 log / dump.csv / 崩溃 dmp）
     ```
     解析器兼容旧的 `key: value`。改完重启游戏生效，无需重编译。字体家族名由 TTF `name` 表解析。
   - 完整交付目录：**`out\SC1Subtitle\`**，与游戏 `system\` 同构：
     `system\SC1Subtitle.asi`、`system\dinput8.dll`、`system\SC1Subtitle\`（yaml+ttf）、`system\dump\`。
   - 所有调试产物统一写到 **`<asi目录>\dump\`（= `system\dump\`）**：`SC1Subtitle.log`、`dump.csv`、崩溃 `SC1Subtitle_crash_*`。
     其中 dump 表固定为 **`dump.csv`**（每次启动清空重写，不再 dump_N 递增）：
     每次启动取 max(N)+1 新建；UTF-8 BOM + 表头 `id,text,type,audio`。
     `audio` = `2_1_2.LS0+偏移` 或 `(NULL)`（由 SND/Core 的 KERNEL32 IAT 追踪 .LS0 读）。
     v11.0 因用 cwd 拼路径会变成 `system\system\dump`（写不出来），v11.1 已修。
   - 字幕时长 = 音频时长 + `linger`（默认 1s）；音频优先取 SND 请求句柄长度，
     其次 `subtitle_bytes.h` 字节表，最后按字数估算（日志 `[DUR]`）。
   - 字幕框左右各留窗口 10%（最多 80%），行距 `line_height`；
     最后一行仍贴 440/480，多出的行向上长。
3. 游戏 `system/` 用 `out/ENG2CHS` 覆盖（中文包，13 `.u` + 33 `.int`；**不含字幕 UC 改动**）
4. 读游戏目录下 `system\dump\SC1Subtitle.log`

## 四、日志判读（v10.4）

| 行 | 含义 |
|---|---|
| `[TAB] language=chs file=…\LOCALIZATION\HUD.chs` | v11.7：按 ini 的 `[Engine.Engine] Language=` 选文件 |
| `[DEV] texture dropped (new device / device lost)` | v11.8：设备换/丢 → 纹理作废、下一帧重建 |
| `[PRES] SEH caught (total=N)` | v1.1.2 起：本插件代码里的异常被拦住（一次也不该出现；出现说明有 bug） |
| `[CRASH] handler ready (minidump=yes dir=…\dump)` | 崩溃抓取已就绪；崩溃时在 `dump\` 生成 `SC1Subtitle_crash_<时间>.dmp/.txt` |
| `[IAT] xxx.dll reloaded … re-patch` | v1.2.0：模块被卸载重载，IAT 补丁自动重打 |
| `[TAB] loaded 3692/3692 from …` | `[SubTitle]` 表载入正常（`0/0` = 文件没读到/编码不对） |
| `[HKS] Present hooked …E390 (D3DDrv base …)` | **关键**：Present 钩子已挂；RVA 应恰为 `0xE390` |
| `[HKS] lSendSoundRequest hooked …` | **字幕 ID 正源**已挂（SND 声音请求） |
| `[HKS] fGetLengthSoundRequest = …` | 时长探针导出已取到（只用于 `[LEN]` 诊断） |
| `[FNT] ttf file found: … (added=2)` | 加载到了 `ChangBanDianSong-16-SC.ttf`（`system/SC1Subtitle/`） |
| `[FNT] font+ … 48px (resolved: ChangBanDianSong 16 SC)` | GDI 实际选中的字面名，确认没回落 |
| `[TEX] built 532x68 (tex 1024x128) px=48 lines=2 len=10 scr=1600x1200` | 纹理烘好；`px` 是 YAML `size` 的整数倍，`lines` 是换行后的行数 |
| `[DRAW] ok hr=00000000 …` | 四边形画进去了（hr 非 0 查 FVF/状态/纹理） |
| `[PRES] text=1 len=5 px=48 real=1` | 每 2s 心跳；`real=1` 表示已收到真实字幕 |
| `[HKS] NodeStart hooked … (RVA 6D50)` | **v10.7 关键**：采样节点钩子已挂（= 韩版 `vEnterTrackingSample` 的调用点） |
| `[HKS] NodeStart sig mismatch at …` | SND 版本不符，未挂 → 退回 v10.6 的旧路径（日志与行为同前） |
| `[NODE?] src=… [0]=… [4]=… (像 ID/不像 ID)` | 前 12 次诊断：确认 Steam 的 a3 与韩版语义一致 |
| `[NODE] id=… scene=54 row=7 len=… -> 采样节点正源命中` | **正源命中**：拿到的是**具体句**的 ID（row≥3） |
| `[HKS] NodeStart hooked … (轮转兜底已停用)` | v10.9：正源可用，组头不再猜 |
| `[SNDreq] STORY a2[0]=0071001A id=7405594 scene=71 row=26 type=talk` | 剧情场景的具体句；`type` 决定受哪个开关控制 |
| `[HEAD] group head … -> 等采样节点真句(不猜)` | 组头不给字幕，等 `[NODE]` 给真句 |
| `[SNDreq] a2[0]=00540003 id=5505027 scene=54 row=3  <- BARK` | 组头事件对象（row 恒 0/1/2 时说明它是组头，不是具体句） |
| `[SNDreq] skip a2[0]=00710010 … (scene=剧情/其它)` | 剧情对白 → **跳过**，属预期 |
| `[FEED] hit id=… dur=… len=… src=exact` | 命中表里的**具体句**，已显示 |
| `[FB] group head id=… -> 轮转兜底(N 句) (首见)` | 组头无键 → **轮转**该 scene 的可用句（每 id 只打一次） |
| `[FEED] hit id=… src=fallback` | 轮转兜底选中的那一句 |
| `[FEED] hold id=…` | 同文本重复，**已忽略**（防止永远卡在同一句） |
| `[FEED] queue id=…` | 当前句未满 900ms，新的先挂起 |
| `[FEED] drop stale id=…` | 挂起超 1200ms 已丢弃 |
| `[FEED] miss id=589824` | 表里本就没有该键（0x09 组全是「（无译文）」占位），正常 |
| `[LEN] id=… scene=… row=… sec=…` | **诊断**：组头声音的真实秒数（离线比对 MAPS.LM0 用） |
| `=== SC1Subtitle v1.4.0 present+tex+wrap+80pct+kind+nodeauth+time+lang+guard ===` | 横幅（版本号 = git tag）；版本不符=二进制没换 |
| `[CFG] … yaml=1 font=… size=… transparency=…% (alpha=…) talk=… speech=… linger=…ms line_height=… debug=… face=…` | YAML 已读；`face` 应等于 TTF 家族名 |
| `[DUMP] <路径> (debug=1)` | 本局清空重写的 `dump.csv`；`debug=0` 时 log/csv/dmp 一个都不建 |
| `[DUMP] CreateDirectory fail / write fail` | dump 目录或文件写不了（不再静默） |
| `[DUR] id=… handle=… sec=… bytes=… final=…ms` | 字幕时长取值：`sec` 非 0=请求句柄长度；否则看 bytes/估算 |
| `[IAT] patched … (LS0 offset tracking)` | debug 开启时给 SND/Core 打 LS0 读追踪 |
| `[LS0] read … +偏移 size=…` | 前 40 条 LS0 读，用于确认 audio 列来源与时间线 |
| `[SNDreq] story-skip …` | 剧情句的 a2[0] 已不再采信（只留轨迹），字幕等 `[NODE]` |
| `[SNDreq] dedup …` | 节点已给过同一 scene 的真句，SNDreq 兜底被丢弃 |
| `[+0001234]` 行首 | v11.6 起每行日志带相对毫秒时间戳 |
| `[TAB] open fail err=… lang=…` | v11.7：ini 语言与 `LOCALIZATION\HUD.*` 都不匹配 |
| `[FEED] hit … src=exact type=talk` | 来源分类：`type=talk/speech` |

## 五、字幕 ID 正源

### 5.1 v10.7 定案：采样节点 `[0]`（与韩版等价）

**韩版做法**（反汇编实证，见 `工作记录 §九十二`）：

```
SND 0x6DB0：
  mov esi,[esp+0x10]        ; a3 = 源采样节点
  cmp dword [esi+4],1       ; 类型 == 1（SOUND 采样）
  call pGetCurrentTrackingFlag / jz 跳过
  mov eax,[esi]             ; ★ 节点[0] = editorId = scene<<16|row
  fmul 1/65536              ; → 秒
  call vEnterTrackingSample(id, sec)   ; 写 [0x1005122C] / [0x100613C0]
```
`Echelon.dll!execDrawSubTitle` 再 `id = lGetCurrentTrackingSampleID()` → `SubTitleBegin(id, dur)`
→ `Localize("SubTitle","Localization\HUD","int", id)`。

**Steam 等价点**：`SNDDSound3DDLL_VBR!+0x6D50`（md5 `6d586821…`，字节 `8B 4C 24 08 8B 44 24 04 83 F9 FF`）。
参数 `(dst, len, src, flag)`，**`src[0]` 就是 `scene<<16|row`**。调用点 `0x7263` / `0x765B`，与韩版一一对应。

⇒ v10.7 挂这里，直接拿**具体句**的 ID；不再依赖时长反查或轮转。

### 5.1b ⚠ 这个钩子在 SND 实时音频线程上（v10.7 启动 GPF 的根因，v10.8 已修）

`+0x6D50` 是**每一个采样节点启动**都走的通用路径（音乐/环境音/呼喝全走），
**不是**只在呼喝时调用，也**不保证在游戏主线程**。所以钩子里**绝对不能**：
调用 `Log()`（CRT/文件 IO）、使用 `std::unordered_map` 等 C++ 对象、直接改 `g_text` 等共享状态。

现在的约定（**改这个钩子必须遵守**）：
- 钩子体内只允许：读 `src[0]` / `src[4]`（`__try` 包住）、`InterlockedIncrement`、写 POD 环形队列；
- 查表、判 scene、`PushText`、打日志全部在 `DrainNodeEvents()`（`HookPresent` 里，主线程）做；
- 环形队列 64 槽，写游标超前就把读点跳到 `w-64`（丢弃过期事件，不读被覆盖的槽）；
- `Log()` 内部已加 `SRWLOCK` 串行化（Present / SND / 逻辑线程三路并发写同一个 `FILE*` 会堆破坏）。

### 5.2 旧记载（部分是错的，看 §5.1）

- ❌ `Speech`/`Talk` 的 `USound*` 首 dword 是 **vtable 指针**，实测恒为 `104E8790` —— 不是字幕 ID。
- ⚠ `SND_fn_lSendSoundRequest` 的 `a2[0]`：**不是具体句**，而是**组头事件对象**。
  只有该声音组本身就是一个独立事件（row≥3）时它才等于字幕 ID；
  组头（row=0/1/2）时它永远给不出"这一句"，这就是 v10.4~v10.6 反复失败的根因。
- **只抓 Talk**：`Speech`（剧情对白）游戏左上角自带显示框，插件跳过；
  `Talk`（NPC 呼喝）才出字幕。

## 六、备注

- 同一句字幕只烘一次纹理（`g_texText` 比对），换 device 时释放旧纹理。
- 位置：**与韩版一致** —— 韩版 `EMainHUD.uc::DrawSubTitle` 是 `SetPos(320,440)` + `TXT_CENTER`
  于 **640x480** 画布 ⇒ X 居中、Y 顶部 = 440/480 ≈ 91.67%。
  实现 `y = scrH * (440/480)`，任何分辨率下与韩版位置一致（相对窗口大小）。
- 黑底白字：`DibToArgb` 里 **A 恒 255**（不透明黑框，天然压在最上层），RGB 保留 DIB 的黑/白；
  四周留白 `PAD_X=6 / PAD_Y=3`。
- 字号：**随窗口缩放，但吸附到 16 的整数倍** —— `want = 16*scrH/480`，
  `px = 16 * round(want/16)`（钳 16..96）→ 480→16、768→32、1200→48、1440→48、2160→80。
  外挂字幕用 **`ChangBanDianSong-16-SC`**（16px 设计，韩版字幕规格），非整数倍会糊。
- 采样：**`TEXF_POINT`**（最近邻），`LINEAR` 会把像素笔画糊开。
- 黑底：**75% 透明**（`SUB_BG_ALPHA=64`），字形不透明（`SUB_FG_ALPHA=255`），
  按亮度插值，抗锯齿边缘自然过渡。
- 纹理按 2 的幂分配（D3D8 `D3DPTEXTURECAPS_POW2`），内容占左上角，UV 按比例取。
- 时长：按字数估算 `clamp(800 + 字数×200, 2000, 8000)` ms。
- **字体文件**：`ChangBanDianSong-16-SC.ttf` 放 `system/SC1Subtitle/`（插件 FR_PRIVATE 加载）。
- **覆盖仲裁（v10.4）**：`PushText()` 是唯一投喂入口，`ApplySubtitle()` 是唯一切换点。
  - 同文本重复 → 忽略（不重定时）；
  - 每条最少可见 `SUB_MIN_MS=900`，未满则新字幕挂起（队列深度 1）；
  - 挂起超 `SUB_PEND_TTL_MS=1200` 丢弃；
  - `PumpPending()` 在 `HookPresent` 每帧检查。
  **新增自绘投喂一律走 `PushText`，不要直接改 `g_text` / `g_start_ms`。**
- **组头兜底是轮转不是首句（v10.4）**：`g_sceneIds[scene]` 收集该 scene 全部可用句
  （排除「（无译文）」），`g_sceneCursor[scene]` 逐次取下一句。
  旧版固定取首句导致屏上永远停在「通知警卫。」（0x54 row=0 一局出现 8 次）。

## 七、手写 vtable 调用的硬性检查（2026-11-08 实机 GPF 教训）

### 7.0 ⚠ 改 D3D 状态必须完整还原（「穿墙看房间」根因）

UE2 的 `FRenderInterface` 有**状态缓存**。插件在 `Present` 里偷改
`ZENABLE / ZWRITEENABLE / CULLMODE / ALPHABLENDENABLE / LIGHTING / CLIPPING / STENCILENABLE`
而不还原 → 引擎以为这些状态没变、整帧不再重设 → **Z-buffer 全程失效 ⇒ 可透过墙壁看到房间**。

正确做法（v6 已实现）：绘制前把要改的状态全部取旧值，画完逐个写回。

| 取旧值 | 槽位 |
|---|---|
| `GetRenderState(state, &v)` | 51 |
| `GetTextureStageState(stage, type, &v)` | 62 |
| `GetTexture(stage, &tex)` | 60（**会加引用，还原后要 Release**） |
| `GetVertexShader(&h)` | 77 |
| `GetPixelShader(&h)` | 89 |

**新增任何自绘功能都要照这个模式写。**


**`LockRect` 少传参数 = 必崩**。`IDirect3DTexture8::LockRect` 原型：

```c
HRESULT LockRect(UINT level, D3DLOCKED_RECT* locked_rect, const RECT* rect, DWORD flags);  // this 之外 4 个
```

初版只传 3 个（漏 `const RECT*`）→ `__stdcall` 被调方多弹一个 dword → 调用方 ESP 错位 →
返回地址取错 → **GPF**，且崩点恰好卡在 `[FNT] font+` 之后、`[TEX] built` 之前。

**本插件用到的全部 D3D8 槽位与参数个数**（已逐个对照 `d3d8.h` 核对）：

| 接口 | 方法 | this 外参数个数 |
|---|---|---|
| `IDirect3DDevice8` | `GetBackBuffer` (16) | 3 |
| | `CreateTexture` (20) | 7 |
| | `BeginScene` (34) / `EndScene` (35) | 0 |
| | `SetRenderState` (50) | 2 |
| | `SetTexture` (61) | 2 |
| | `SetTextureStageState` (63) | 3 |
| | `DrawPrimitiveUP` (72) | 4 |
| | `SetVertexShader` (76) / `SetPixelShader` (88) | 1 |
| `IDirect3DSurface8` | `GetDesc` (8) | 1 |
| | `Release` (2) | 0 |
| `IDirect3DTexture8` | `LockRect` (16) | **4** |
| | `UnlockRect` (17) | 1 |
| | `Release` (2) | 0 |

**加 SEH 兜底**：绘制走 `DrawSubtitleGuarded`（`__try/__except`），钩子内异常只记
`[DRAW] SEH caught code=…`，不再把游戏整个带崩。
