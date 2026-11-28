// ============================================================================
// SC1Subtitle.asi —— 美版（Steam）细胞分裂 1 中文字幕【Present 钩 + GDI 烘字纹理】
// ----------------------------------------------------------------------------
// 结论链:
//   - UC 层字幕 → 美版启动 GPF（弃用，见 工作记录 §79）
//   - 引擎 Canvas 自绘（DrawTextC 钩）→ 引擎不回调/字体不可控（弃用）
//   - v4 钩 IDirect3D8::CreateDevice + 后台缓冲 GetDC 自绘 → 原理错误:
//       * IDirect3D8 vtable 只有 16 项，CreateDevice = 槽 15（旧代码写 16 = 越界）
//       * D3D8 的 IDirect3DSurface8 没有 GetDC/ReleaseDC（那是 D3D9 才有的，
//         槽 12/13 是 LockRect/UnlockRect）→ 后台缓冲 GDI 在 D3D8 上不可能
//
// 本版（v5）：抄波兰语补丁（package/Tom Clancy's Splinter Cell POL）Mok 的路线:
//   钩 D3DDrv.dll 的【真实导出】
//       ?Present@UD3DRenderDevice@@UAEXPAVUViewport@@@Z   (RVA 0xE390)
//   → this = UD3DRenderDevice*，设备指针 = *(void**)((char*)this + 0x4684)
//     （Present 自己的代码就是这么取：mov eax,[esi+0x4684] / mov ecx,[eax] /
//       call [ecx+0x3C]  ← 槽 15 = IDirect3DDevice8::Present）
//   → 字幕文字用【外置字体 ChangBanDianSong 12】经 GDI 画进 32bpp DIB
//   → DIB 上传为 IDirect3DTexture8(A8R8G8B8)，用 DrawPrimitiveUP(TRIANGLESTRIP)
//     画一个屏幕坐标四边形（BeginScene/EndScene 自己包）
//   → 再调原 Present
//
// 不依赖 D3DX8.dll（那要额外随包分发），只用 d3d8 + gdi32 + user32。
//
// 字幕数据：运行时读 [SubTitle] 表（System/LOCALIZATION/HUD.<Language>，v11.7 起按 ini 语言选）；演示 demo=6029413。
// 字体文件位置：系统已装 或 <exe 路径>\ChangBanDianSong-12.ttf（需先 AddFontResourceEx）
//
// 构建：build_asi.bat（无需额外 SDK）
// ============================================================================
#include <windows.h>
#include <stdio.h>
#include <stdint.h>
#include <tlhelp32.h>
#include <atomic>
#include <string>
#include <vector>
#include <unordered_map>
#include <algorithm>
#include <cstring>
#include "subtitle_bytes.h"   // 生成表：音频字节数 → 行号（只收跨关卡稳定+本 scene 唯一的）

#include "MinHook.h"
#pragma comment(lib, "gdi32.lib")
#pragma comment(lib, "user32.lib")

// ---- 最小 D3D8 接口（无 d3d8 SDK 头），经 vtable 槽手动调用 ----
// IDirect3DDevice8 槽位（0-based，取自 d3d8.h 实测导出顺序）:
//   Release=2, GetBackBuffer=16, CreateTexture=20, BeginScene=34, EndScene=35,
//   SetRenderState=50, SetTexture=61, SetTextureStageState=63, DrawPrimitiveUP=72
// IDirect3DSurface8: Release=2, GetDesc=8
// IDirect3DTexture8: Release=2, LockRect=16, UnlockRect=17
struct D3SURF_DESC8 { DWORD Format, Type, Usage, Pool; UINT Size, MultiSampleType, Width, Height; };
struct D3LOCKED_RECT { INT Pitch; void* pBits; };
struct D3VIEWPORT8 { DWORD X, Y, Width, Height; float MinZ, MaxZ; };

static void** D3Vt(void* self) { return *(void***)self; }
static HRESULT S_GetDesc(void* s, D3SURF_DESC8* d) { return ((HRESULT(__stdcall*)(void*, D3SURF_DESC8*))D3Vt(s)[8])(s, d); }
static ULONG   S_Release(void* s)                  { return ((ULONG(__stdcall*)(void*))D3Vt(s)[2])(s); }
static HRESULT D_GetBackBuffer(void* d, void** pbb){ return ((HRESULT(__stdcall*)(void*, UINT, UINT, void**))D3Vt(d)[16])(d, 0, 0, pbb); }
// v11.8：设备丢失/复位检测（IDirect3DDevice8 槽 3 = TestCooperativeLevel）。
//   复位（Alt-Tab、改分辨率、关卡切换重建后台缓冲）后缓存的纹理指针可能已失效，
//   继续 LockRect/Draw 就是 GPF。每帧问一次，返回 DEVICELOST/DEVICENOTRESET 就作废纹理。
#define D3DERR_DEVICELOST      0x88760868L
#define D3DERR_DEVICENOTRESET  0x88760869L
static HRESULT D_TestCoop(void* d) { return ((HRESULT(__stdcall*)(void*))D3Vt(d)[3])(d); }
static HRESULT D_CreateTexture(void* d, UINT w, UINT h, UINT lv, DWORD usage, DWORD fmt, DWORD pool, void** ppt)
{ return ((HRESULT(__stdcall*)(void*, UINT, UINT, UINT, DWORD, DWORD, DWORD, void**))D3Vt(d)[20])(d, w, h, lv, usage, fmt, pool, ppt); }
static HRESULT D_BeginScene(void* d) { return ((HRESULT(__stdcall*)(void*))D3Vt(d)[34])(d); }
static HRESULT D_EndScene(void* d)   { return ((HRESULT(__stdcall*)(void*))D3Vt(d)[35])(d); }
static HRESULT D_SetRenderState(void* d, DWORD s, DWORD v) { return ((HRESULT(__stdcall*)(void*, DWORD, DWORD))D3Vt(d)[50])(d, s, v); }
static HRESULT D_SetTexture(void* d, DWORD stage, void* tex) { return ((HRESULT(__stdcall*)(void*, DWORD, void*))D3Vt(d)[61])(d, stage, tex); }
static HRESULT D_SetTextureStageState(void* d, DWORD st, DWORD type, DWORD v) { return ((HRESULT(__stdcall*)(void*, DWORD, DWORD, DWORD))D3Vt(d)[63])(d, st, type, v); }
static HRESULT D_DrawPrimitiveUP(void* d, DWORD pt, UINT np, const void* vb, DWORD stride)
{ return ((HRESULT(__stdcall*)(void*, DWORD, UINT, const void*, DWORD))D3Vt(d)[72])(d, pt, np, vb, stride); }
// D3D8 里 SetVertexShader(DWORD) 同时承担「设 FVF」；传 0 清空像素着色器（槽 88）
static HRESULT D_SetVertexShader(void* d, DWORD h) { return ((HRESULT(__stdcall*)(void*, DWORD))D3Vt(d)[76])(d, h); }
static HRESULT D_SetPixelShader(void* d, DWORD h)  { return ((HRESULT(__stdcall*)(void*, DWORD))D3Vt(d)[88])(d, h); }

// ---- 状态保存/还原（见 DrawSubtitle：不还原会把游戏的 Z-buffer 关掉 → 穿墙看房间）----
static HRESULT D_GetRenderState(void* d, DWORD s, DWORD* v) { return ((HRESULT(__stdcall*)(void*, DWORD, DWORD*))D3Vt(d)[51])(d, s, v); }
static HRESULT D_GetTextureStageState(void* d, DWORD st, DWORD type, DWORD* v)
{ return ((HRESULT(__stdcall*)(void*, DWORD, DWORD, DWORD*))D3Vt(d)[62])(d, st, type, v); }
static HRESULT D_GetTexture(void* d, DWORD stage, void** tex) { return ((HRESULT(__stdcall*)(void*, DWORD, void**))D3Vt(d)[60])(d, stage, tex); }
static HRESULT D_GetVertexShader(void* d, DWORD* h) { return ((HRESULT(__stdcall*)(void*, DWORD*))D3Vt(d)[77])(d, h); }
static HRESULT D_GetPixelShader(void* d, DWORD* h)  { return ((HRESULT(__stdcall*)(void*, DWORD*))D3Vt(d)[89])(d, h); }
// ⚠ 必须传满 4 个参数（level, locked_rect, rect, flags）：少传一个 → __stdcall 多弹一个 dword → 栈错位 → GPF
static HRESULT T_LockRect(void* t, UINT lv, D3LOCKED_RECT* lr, const RECT* rc, DWORD flags)
{ return ((HRESULT(__stdcall*)(void*, UINT, D3LOCKED_RECT*, const RECT*, DWORD))D3Vt(t)[16])(t, lv, lr, rc, flags); }
static void    T_UnlockRect(void* t, UINT lv) { ((HRESULT(__stdcall*)(void*, UINT))D3Vt(t)[17])(t, lv); }
static ULONG   T_Release(void* t) { return ((ULONG(__stdcall*)(void*))D3Vt(t)[2])(t); }

// ---- D3D8 常量（取自 d3d8types.h）----
#define RS_ZENABLE          7
#define RS_ZWRITEENABLE     14
#define RS_ALPHATESTENABLE  15
#define RS_SRCBLEND         19
#define RS_DESTBLEND        20
#define RS_CULLMODE         22
#define RS_ALPHABLENDENABLE 27
#define RS_FOGENABLE        28
#define RS_LIGHTING         137
#define RS_CLIPPING         136
#define RS_STENCILENABLE    52
#define RS_COLORVERTEX      141

// 会被本插件改动、因此必须保存/还原的渲染状态（顺序无关，仅需与 kRSList 一致）
static const DWORD kRSList[] = {
    RS_ZENABLE, RS_ZWRITEENABLE, RS_ALPHATESTENABLE, RS_SRCBLEND, RS_DESTBLEND,
    RS_CULLMODE, RS_ALPHABLENDENABLE, RS_FOGENABLE, RS_CLIPPING, RS_STENCILENABLE, RS_LIGHTING,
};
#define RS_COUNT (int)(sizeof(kRSList)/sizeof(kRSList[0]))

#define TSS_COLOROP         1
#define TSS_COLORARG1       2
#define TSS_COLORARG2       3
#define TSS_ALPHAOP         4
#define TSS_ALPHAARG1       5
#define TSS_ALPHAARG2       6
#define TSS_ADDRESSU        13
#define TSS_ADDRESSV        14
#define TSS_MAGFILTER       16
#define TSS_MINFILTER       17
#define TSS_MIPFILTER       18

// 同上：会被改动、必须还原的纹理阶段 0 状态
static const DWORD kTSSList[] = {
    TSS_COLOROP, TSS_COLORARG1, TSS_COLORARG2, TSS_ALPHAOP, TSS_ALPHAARG1, TSS_ALPHAARG2,
    TSS_ADDRESSU, TSS_ADDRESSV, TSS_MAGFILTER, TSS_MINFILTER, TSS_MIPFILTER,
};
#define TSS_COUNT (int)(sizeof(kTSSList)/sizeof(kTSSList[0]))

#define TOP_MODULATE        4
#define TA_DIFFUSE          0
#define TA_TEXTURE          2
#define TADDR_CLAMP         3
#define TEXF_POINT          1
#define TEXF_LINEAR         2
#define TEXF_NONE           0
#define BLEND_SRCALPHA      5
#define BLEND_INVSRCALPHA   6
#define CULL_NONE           1
#define ZB_FALSE            0
#define FMT_A8R8G8B8        21
#define POOL_MANAGED        1
#define PT_TRIANGLESTRIP    5

#define FVF_XYZRHW_DIFFUSE_TEX1  (0x004 | 0x040 | 0x100)   /* = 0x144 */

#define ASI_VERSION "1.7.0"   // 与 git tag 一致（v*.*.* 起，内部 11.x 编号停用）
// ===================== 运行期产物目录（v1.3.0）=====================
// 所有调试产物统一写到 **<asi目录>\dump\**：
//   SC1Subtitle.log          日志（每次启动清空重写）
//   dump.csv                 字幕表（每次启动清空重写，不再递增 dump_N）
//   SC1Subtitle_crash_*.dmp  崩溃转储
//   SC1Subtitle_crash_*.txt  崩溃文本报告
// 三者都是 YAML `debug=true`（默认）下的产物；debug=false 时一个文件都不建。
static std::wstring SelfDir();          // 定义在下方（Log 里要用）
static std::wstring DumpDirW();         // <asi目录>\dump（首次调用时创建）

// ⚠ 多线程：Log 会被 Present 线程、SND 采样钩子线程、游戏逻辑线程（SNDreq）并发调用。
//   同一个 FILE* 并发 vfprintf/fflush = 未定义行为（堆破坏 → GPF）。
//   SRWLOCK 可静态初始化（SRWLOCK_INIT），不需要 DllMain 里额外初始化。
// v1.3.0：配置（debug 开关）读出来之前，日志先缓存在内存里；
//         读到 debug=true 再落盘并回放，debug=false 直接丢弃——不会留下半个日志文件。
static SRWLOCK    g_logLock = SRWLOCK_INIT;
static FILE*      g_log = nullptr;
static long long  g_logT0 = 0;          // 首条日志的时刻（每行前缀 [+毫秒]）
static int        g_logState = 0;       // 0=等配置 1=开 2=关
static std::vector<std::string> g_logPending;

static void LogOpenLocked()
{
    if (g_log) return;
    std::wstring p = DumpDirW() + L"\\SC1Subtitle.log";
    _wfopen_s(&g_log, p.c_str(), L"w");        // 启动清空（与 dump.csv 一致）
}

static void Log(const char* fmt, ...)
{
    char buf[1024];
    va_list ap;
    va_start(ap, fmt);
    int n = _vsnprintf_s(buf, sizeof(buf), _TRUNCATE, fmt, ap);
    va_end(ap);
    if (n < 0) return;

    AcquireSRWLockExclusive(&g_logLock);
    long long now = (long long)GetTickCount64();
    if (!g_logT0) g_logT0 = now;
    char line[1100];
    _snprintf_s(line, sizeof(line), _TRUNCATE, "[+%07lld] %s", now - g_logT0, buf);

    if (g_logState == 2) { ReleaseSRWLockExclusive(&g_logLock); return; }
    if (g_logState == 0)
    {
        if (g_logPending.size() < 512) g_logPending.push_back(line);
        ReleaseSRWLockExclusive(&g_logLock);
        return;
    }
    LogOpenLocked();
    if (g_log) { fputs(line, g_log); fputc('\n', g_log); fflush(g_log); }
    ReleaseSRWLockExclusive(&g_logLock);
}

// 配置读完（知道 debug 开/关）后调用一次：落盘并回放，或整体丢弃
static void LogCommitConfig(bool enable)
{
    AcquireSRWLockExclusive(&g_logLock);
    g_logState = enable ? 1 : 2;
    if (enable)
    {
        LogOpenLocked();
        if (g_log)
        {
            for (size_t i = 0; i < g_logPending.size(); ++i)
            {
                fputs(g_logPending[i].c_str(), g_log);
                fputc('\n', g_log);
            }
            fflush(g_log);
        }
    }
    g_logPending.clear();
    ReleaseSRWLockExclusive(&g_logLock);
}

// ===================== 运行期配置 SC1Subtitle.yaml（v11.3）=====================
// 位置：<SC1Subtitle.asi 所在目录>\SC1Subtitle\SC1Subtitle.yaml
//   font:                   字体文件名（放在本 YAML 同一目录；也接受绝对/相对路径或已安装家族名）
//   size:                   480p 画布上的字幕像素高（默认 16；窗口变高时按 scrH/480 整数倍放大）
//   background_transparency: 黑底透明度 0..100（默认 75 = 75% 透明，即 alpha≈64）
//
// 路径统一以 **ASI 自身所在目录** 为基准（不是 cwd）：游戏 cwd 可能是 exe 根，也可能是 system/，
// 用 cwd 拼 "system\dump" 会拼出 system\system\dump（v11.0 的 bug，dump 永远写不出来）。
// =====================================================================================
static HINSTANCE g_hInst = nullptr;
static wchar_t   g_selfDir[MAX_PATH] = {0};

struct SubCfg
{
    std::wstring dir;              // YAML 所在目录（字体同目录）
    std::wstring fontPath;         // 字体文件（不存在时=家族名）
    std::wstring face;             // 由 TTF name 表解析出的家族名（失败为空）
    int  sizePx = 16;
    int  bgTransparency = 75;
    bool renderTalk = true;        // Talk(native 1408) 来源的字幕：默认开
    bool readProbe = false;        // [RF] 读取探针：记录 LM0/SM0/SS0/ima/wav 的 ReadFile
    bool readDump = false;         // [RFDUMP] 把 SM0/LM0/IMA/WAV 的读缓冲落盘
    bool renderSpeech = false;     // Speech(native 1407) 来源的字幕：默认关
    bool unknownAsTalk = true;     // 没有 Speech/Talk 标记的事件：按 Talk 显示（默认开）
    int  lingerMs = 1000;          // 音频结束后、无新字幕时继续停留的时间：默认 1s
    double lineHeight = 1.2;       // 行高倍数（相对字体像素高）：默认 1.2
    bool debugDump = true;         // 调试产物开关（dump\ 下的 log/csv/dmp）：默认开
    bool yamlFound = false;
};
static SubCfg g_cfg;
static int    g_bgAlpha = 64;      // 由 bgTransparency 换算（75% → 64）

static const wchar_t* FONT_FACE_DEFAULT    = L"ChangBanDianSong 16 SC";
static const wchar_t* FONT_FACE_CN_DEFAULT = L"\x957F\x5742\x70B9\x5B8B 16 SC";  // 长坂点宋 16 SC

static std::wstring TrimW(const std::wstring& s)
{
    size_t b = s.find_first_not_of(L" \t\r\n");
    if (b == std::wstring::npos) return std::wstring();
    size_t e = s.find_last_not_of(L" \t\r\n");
    return s.substr(b, e - b + 1);
}

static bool FileExistsW(const std::wstring& p)
{
    return !p.empty() && GetFileAttributesW(p.c_str()) != INVALID_FILE_ATTRIBUTES;
}

// ASI 自身所在目录（结尾不带反斜杠）。取不到时退回 cwd。
static std::wstring SelfDir()
{
    if (g_selfDir[0]) return std::wstring(g_selfDir);
    wchar_t buf[MAX_PATH] = {0};
    DWORD n = g_hInst ? GetModuleFileNameW(g_hInst, buf, MAX_PATH) : 0;
    if (n > 0)
    {
        for (int i = (int)n - 1; i >= 0; --i)
        {
            if (buf[i] == L'\\' || buf[i] == L'/') { buf[i] = 0; break; }
        }
        lstrcpynW(g_selfDir, buf, MAX_PATH);
        return std::wstring(g_selfDir);
    }
    wchar_t cwd[MAX_PATH] = {0};
    GetCurrentDirectoryW(MAX_PATH, cwd);
    lstrcpynW(g_selfDir, cwd, MAX_PATH);
    return std::wstring(g_selfDir);
}

// <asi目录>\dump —— 日志 / dump.csv / 崩溃转储的唯一落点（v1.3.0）
static std::wstring DumpDirW()
{
    static std::wstring cached;
    if (!cached.empty()) return cached;
    cached = SelfDir() + L"\\dump";
    CreateDirectoryW(cached.c_str(), nullptr);   // 已存在时返回 ERROR_ALREADY_EXISTS，忽略
    return cached;
}

// ===================== 崩溃抓取（v1.2.0）=====================
// 目的：GPF 时留下「异常码 + 出错地址 + 寄存器 + 模块表 + minidump」，
//       而不是只有 UE2 那个没有调用栈的 Critical Error 对话框。
// 约束（崩溃时进程状态可能已损坏）：
//   - dbghelp 在**正常帧**里加载好（不放在 DllMain / 不放在崩溃处理里，避免加载器锁死锁）；
//   - 处理函数只用定长栈缓冲 + Win32 API，不构造 C++ 对象；
//   - busy 标志 + SEH 双保险，写文件失败就算了，绝不递归崩溃。
typedef BOOL (WINAPI *PFN_MiniDumpWriteDump)(HANDLE, DWORD, HANDLE, DWORD, void*, void*, void*);
static PFN_MiniDumpWriteDump      g_pfnMiniDump = nullptr;
static LPTOP_LEVEL_EXCEPTION_FILTER g_prevCrashFilter = nullptr;
static volatile LONG g_crashBusy = 0;
static char g_crashDirA[MAX_PATH] = {0};

static void CrashWriteText(const char* path, EXCEPTION_POINTERS* ep)
{
    FILE* f = nullptr;
    if (fopen_s(&f, path, "w") != 0 || !f) return;
    const EXCEPTION_RECORD* er = ep ? ep->ExceptionRecord : nullptr;
    fprintf(f, "=== SC1Subtitle crash report ===\n");
    if (er)
    {
        fprintf(f, "exception code = %08lX\n", (unsigned long)er->ExceptionCode);
        fprintf(f, "exception addr = %p\n", er->ExceptionAddress);
        if (er->ExceptionCode == EXCEPTION_ACCESS_VIOLATION && er->NumberParameters >= 2)
            fprintf(f, "access violation: %s at %p\n",
                    er->ExceptionInformation[0] ? "write" : "read",
                    (void*)er->ExceptionInformation[1]);
    }
    if (ep && ep->ContextRecord)
    {
        const CONTEXT* c = ep->ContextRecord;
        fprintf(f, "EIP=%08lX ESP=%08lX EBP=%08lX\n",
                (unsigned long)c->Eip, (unsigned long)c->Esp, (unsigned long)c->Ebp);
        fprintf(f, "EAX=%08lX EBX=%08lX ECX=%08lX EDX=%08lX ESI=%08lX EDI=%08lX\n",
                (unsigned long)c->Eax, (unsigned long)c->Ebx, (unsigned long)c->Ecx,
                (unsigned long)c->Edx, (unsigned long)c->Esi, (unsigned long)c->Edi);
    }
    fprintf(f, "asi base = %p\n\nmodules:\n", (void*)g_hInst);
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPMODULE, GetCurrentProcessId());
    if (snap != INVALID_HANDLE_VALUE)
    {
        MODULEENTRY32W me;
        me.dwSize = sizeof(me);
        for (BOOL ok = Module32FirstW(snap, &me); ok; ok = Module32NextW(snap, &me))
        {
            char name[MAX_PATH] = {0};
            WideCharToMultiByte(CP_ACP, 0, me.szModule, -1, name, sizeof(name) - 1, nullptr, nullptr);
            fprintf(f, "  %p %08lX %s\n", me.modBaseAddr, (unsigned long)me.modBaseSize, name);
        }
        CloseHandle(snap);
    }
    fclose(f);
}

static void CrashHandle(EXCEPTION_POINTERS* ep)
{
    char txt[MAX_PATH + 40], dmp[MAX_PATH + 40], ts[32];
    SYSTEMTIME st;
    GetLocalTime(&st);
    _snprintf_s(ts, sizeof(ts), _TRUNCATE, "%04d%02d%02d_%02d%02d%02d",
                st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond);
    _snprintf_s(txt, sizeof(txt), _TRUNCATE, "%s\\SC1Subtitle_crash_%s.txt", g_crashDirA, ts);
    _snprintf_s(dmp, sizeof(dmp), _TRUNCATE, "%s\\SC1Subtitle_crash_%s.dmp", g_crashDirA, ts);
    __try
    {
        CrashWriteText(txt, ep);
        if (g_pfnMiniDump)
        {
            HANDLE h = CreateFileA(dmp, GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, 0, nullptr);
            if (h != INVALID_HANDLE_VALUE)
            {
                // 0x43 = MiniDumpNormal(0)|WithDataSegs(1)|WithIndirectlyReferencedMemory(64)
                g_pfnMiniDump(GetCurrentProcess(), GetCurrentProcessId(), h, 0x43, ep, nullptr, nullptr);
                CloseHandle(h);
            }
        }
    }
    __except (EXCEPTION_EXECUTE_HANDLER) { }
}

static LONG WINAPI CrashFilter(EXCEPTION_POINTERS* ep)
{
    if (InterlockedExchange(&g_crashBusy, 1) == 0) CrashHandle(ep);
    if (g_prevCrashFilter) return g_prevCrashFilter(ep);   // 交还给之前的处理器（如引擎自己的）
    return EXCEPTION_EXECUTE_HANDLER;
}

// 由 RenderFrame 在正常帧里调用一次（不要在 DllMain 里 LoadLibrary）
static void EnsureCrashHandler()
{
    static bool checked = false;
    if (checked) return;
    checked = true;
    if (!g_cfg.debugDump) { Log("[CRASH] disabled by yaml (debug=false)\n"); return; }   // dmp 也是 debug 产物
    std::wstring d = DumpDirW();                 // v1.3.0：转储与日志/csv 同放 dump 目录
    WideCharToMultiByte(CP_ACP, 0, d.c_str(), -1, g_crashDirA, sizeof(g_crashDirA) - 1, nullptr, nullptr);
    HMODULE dbg = LoadLibraryW(L"dbghelp.dll");
    if (dbg) g_pfnMiniDump = (PFN_MiniDumpWriteDump)GetProcAddress(dbg, "MiniDumpWriteDump");
    g_prevCrashFilter = SetUnhandledExceptionFilter(CrashFilter);
    Log("[CRASH] handler ready (minidump=%s dir=%s)\n", g_pfnMiniDump ? "yes" : "no", g_crashDirA);
}

// ---- TTF/OTF name 表：取家族名（nameID 1，回退 nameID 4）----
static uint16_t Be16(const unsigned char* p) { return (uint16_t)((p[0] << 8) | p[1]); }
static uint32_t Be32(const unsigned char* p)
{
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3];
}

static bool ReadFontFamily(const std::wstring& path, std::wstring& out)
{
    out.clear();
    HANDLE h = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr,
                           OPEN_EXISTING, 0, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    DWORD sz = GetFileSize(h, nullptr);
    if (sz < 12 || sz > 64u * 1024 * 1024) { CloseHandle(h); return false; }
    std::vector<unsigned char> buf(sz);
    DWORD rd = 0;
    bool ok = ReadFile(h, buf.data(), sz, &rd, nullptr) != FALSE && rd >= 12;
    CloseHandle(h);
    if (!ok) return false;
    buf.resize(rd);
    const unsigned char* p = buf.data();

    uint32_t sfnt = 0;
    if (p[0] == 't' && p[1] == 't' && p[2] == 'c' && p[3] == 'f')
    {
        if (buf.size() < 16) return false;
        sfnt = Be32(p + 12);                       // TTC：第一个字体
    }
    if ((size_t)sfnt + 12 > buf.size()) return false;
    uint16_t numTables = Be16(p + sfnt + 4);
    uint32_t nameOff = 0, nameLen = 0;
    for (uint16_t i = 0; i < numTables; ++i)
    {
        size_t rec = (size_t)sfnt + 12 + (size_t)i * 16;
        if (rec + 16 > buf.size()) break;
        if (p[rec] == 'n' && p[rec+1] == 'a' && p[rec+2] == 'm' && p[rec+3] == 'e')
        {
            nameOff = Be32(p + rec + 8);
            nameLen = Be32(p + rec + 12);
            break;
        }
    }
    if (!nameOff || (size_t)nameOff + 6 > buf.size()) return false;
    if (nameLen && (size_t)nameOff + nameLen > buf.size())
        nameLen = (uint32_t)(buf.size() - nameOff);
    uint16_t count  = Be16(p + nameOff + 2);
    uint16_t strOff = Be16(p + nameOff + 4);

    // 选一条最可信的记录：优先 Windows 英文，其次 Windows 中文，再 Mac
    struct Cand { int score; uint32_t off, len; uint16_t plat; };
    Cand best1 = {0, 0, 0, 0}, best4 = {0, 0, 0, 0};
    for (uint16_t i = 0; i < count; ++i)
    {
        size_t rec = (size_t)nameOff + 6 + (size_t)i * 12;
        if (rec + 12 > buf.size()) break;
        uint16_t plat = Be16(p + rec);
        uint16_t lang = Be16(p + rec + 4);
        uint16_t nid  = Be16(p + rec + 6);
        uint16_t len  = Be16(p + rec + 8);
        uint16_t off  = Be16(p + rec + 10);
        if (nid != 1 && nid != 4) continue;
        if ((size_t)nameOff + strOff + off + len > buf.size()) continue;
        int score = 0;
        if (plat == 3 && lang == 0x409) score = 6;
        else if (plat == 3 && lang == 0x804) score = 5;
        else if (plat == 3) score = 4;
        else if (plat == 1 && lang == 0) score = 3;
        else if (plat == 1) score = 2;
        else if (plat == 0) score = 1;
        if (score == 0) continue;
        Cand c = { score, off, len, plat };
        Cand& b = (nid == 1) ? best1 : best4;
        if (score > b.score) b = c;
    }
    Cand pick = (best1.score > 0) ? best1 : best4;
    if (pick.score == 0) return false;

    uint32_t a = nameOff + strOff + pick.off;
    std::wstring s;
    if (pick.plat == 3)                            // UTF-16BE
    {
        for (uint32_t k = 0; k + 1 < pick.len; k += 2)
            s.push_back((wchar_t)Be16(p + a + k));
    }
    else
    {
        for (uint32_t k = 0; k < pick.len; ++k)
            s.push_back((wchar_t)p[a + k]);
    }
    out = TrimW(s);
    return !out.empty();
}

static int ParseIntW(const std::wstring& s, int defVal)
{
    std::wstring t = TrimW(s);
    while (!t.empty() && (t.back() == L'%' || t.back() == L' ')) t.pop_back();
    if (t.empty()) return defVal;
    int v = 0; bool neg = false; size_t i = 0;
    if (t[0] == L'-') { neg = true; i = 1; }
    if (i >= t.size()) return defVal;
    for (; i < t.size(); ++i)
    {
        if (t[i] < L'0' || t[i] > L'9') return defVal;
        v = v * 10 + (int)(t[i] - L'0');
        if (v > 100000) break;
    }
    return neg ? -v : v;
}

static double ParseDoubleW(const std::wstring& s, double defVal)
{
    std::wstring t = TrimW(s);
    if (t.empty()) return defVal;
    // 只接受十进制小数（YAML 里不会写科学计数法）
    bool neg = false; size_t i = 0;
    if (t[i] == L'-') { neg = true; ++i; }
    double v = 0.0; bool any = false;
    for (; i < t.size() && t[i] >= L'0' && t[i] <= L'9'; ++i) { v = v * 10.0 + (t[i] - L'0'); any = true; }
    if (i < t.size() && t[i] == L'.')
    {
        double f = 0.1;
        for (++i; i < t.size() && t[i] >= L'0' && t[i] <= L'9'; ++i) { v += (t[i] - L'0') * f; f *= 0.1; any = true; }
    }
    if (!any) return defVal;
    return neg ? -v : v;
}

static bool ParseBoolW(const std::wstring& s, bool defVal)
{
    std::wstring t = TrimW(s);
    for (auto& c : t)
        if (c >= L'A' && c <= L'Z') c = (wchar_t)(c - L'A' + L'a');
    if (t == L"1" || t == L"true" || t == L"yes" || t == L"on")  return true;
    if (t == L"0" || t == L"false" || t == L"no" || t == L"off") return false;
    return defVal;
}

// YAML 值：去引号、去行内 `# 注释`
static std::wstring YamlValue(const std::wstring& v)
{
    std::wstring s = TrimW(v);
    if (s.empty()) return s;
    if (s[0] == L'"' || s[0] == L'\'')
    {
        size_t e = s.find(s[0], 1);
        return (e == std::wstring::npos) ? s.substr(1) : s.substr(1, e - 1);
    }
    size_t hash = s.find(L'#');
    if (hash != std::wstring::npos) s = TrimW(s.substr(0, hash));
    return s;
}

static void LoadConfig()
{
    g_cfg.dir = SelfDir() + L"\\SC1Subtitle";
    std::wstring fontName = L"ChangBanDianSong-16-SC.ttf";
    int sizePx = 16, trans = 75;
    bool renderTalk = true, renderSpeech = false, unknownAsTalk = true;
    bool readProbe = false;
    bool readDump = false;
    int lingerMs = 1000;
    double lineHeight = 1.2;
    bool debugDump = true;

    std::wstring yaml = g_cfg.dir + L"\\SC1Subtitle.yaml";
    HANDLE h = CreateFileW(yaml.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
                           nullptr, OPEN_EXISTING, 0, nullptr);
    if (h != INVALID_HANDLE_VALUE)
    {
        DWORD sz = GetFileSize(h, nullptr);
        if (sz > 0 && sz < 256u * 1024)
        {
            std::vector<char> raw(sz + 4, 0);
            DWORD rd = 0;
            ReadFile(h, raw.data(), sz, &rd, nullptr);
            const char* b = raw.data();
            if (rd >= 3 && (unsigned char)b[0] == 0xEF &&
                (unsigned char)b[1] == 0xBB && (unsigned char)b[2] == 0xBF)
            { b += 3; rd -= 3; }
            std::wstring text;
            int wn = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, b, (int)rd, nullptr, 0);
            if (wn > 0)
            {
                text.resize(wn);
                MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, b, (int)rd, &text[0], wn);
            }
            else
            {
                wn = MultiByteToWideChar(CP_ACP, 0, b, (int)rd, nullptr, 0);
                if (wn > 0)
                {
                    text.resize(wn);
                    MultiByteToWideChar(CP_ACP, 0, b, (int)rd, &text[0], wn);
                }
            }
            size_t pos = 0;
            while (pos <= text.size())
            {
                size_t eol = text.find(L'\n', pos);
                std::wstring line = text.substr(pos, eol == std::wstring::npos ? std::wstring::npos : eol - pos);
                if (!line.empty() && line.back() == L'\r') line.pop_back();
                std::wstring t = TrimW(line);
                if (!t.empty() && t[0] != L'#')
                {
                    // v11.4：配置改为 key=value（也兼容旧的 key: value）
                    size_t sep = t.find(L'=');
                    if (sep == std::wstring::npos) sep = t.find(L':');
                    if (sep != std::wstring::npos)
                    {
                        std::wstring key = TrimW(t.substr(0, sep));
                        std::wstring val = YamlValue(t.substr(sep + 1));
                        for (auto& ch : key)
                            if (ch >= L'A' && ch <= L'Z') ch = (wchar_t)(ch - L'A' + L'a');
                        if (key == L"font" || key == L"font_file" || key == L"fontfile" || key == L"ttf")
                            fontName = val;
                        else if (key == L"size" || key == L"font_size" || key == L"fontsize" || key == L"px")
                            sizePx = ParseIntW(val, sizePx);
                        else if (key == L"background_transparency" || key == L"bg_transparency" ||
                                 key == L"transparency")
                            trans = ParseIntW(val, trans);
                        else if (key == L"talk" || key == L"render_talk" || key == L"subtitle_talk")
                            renderTalk = ParseBoolW(val, renderTalk);
                        else if (key == L"speech" || key == L"render_speech" || key == L"subtitle_speech")
                            renderSpeech = ParseBoolW(val, renderSpeech);
                        else if (key == L"unknown_as_talk" || key == L"unknown_talk" || key == L"show_unknown")
                            unknownAsTalk = ParseBoolW(val, unknownAsTalk);
                        else if (key == L"linger" || key == L"linger_ms" || key == L"subtitle_linger" ||
                                 key == L"subtitle_linger_ms")
                            lingerMs = ParseIntW(val, lingerMs);
                        else if (key == L"line_height" || key == L"lineheight" || key == L"line_spacing")
                            lineHeight = ParseDoubleW(val, lineHeight);
                        else if (key == L"debug" || key == L"debug_dump" || key == L"dump")
                            debugDump = ParseBoolW(val, debugDump);
                        else if (key == L"readprobe" || key == L"read_probe")
                            readProbe = ParseBoolW(val, readProbe);
                        else if (key == L"readdump" || key == L"read_dump")
                            readDump = ParseBoolW(val, readDump);
                    }
                }
                if (eol == std::wstring::npos) break;
                pos = eol + 1;
            }
        }
        CloseHandle(h);
        g_cfg.yamlFound = true;
    }

    if (sizePx < 6)  sizePx = 6;
    if (sizePx > 96) sizePx = 96;
    if (trans < 0)   trans = 0;
    if (trans > 100) trans = 100;
    if (lingerMs < 0)    lingerMs = 0;
    if (lingerMs > 10000) lingerMs = 10000;
    if (lineHeight < 1.0) lineHeight = 1.0;
    if (lineHeight > 2.0) lineHeight = 2.0;
    g_cfg.sizePx = sizePx;
    g_cfg.bgTransparency = trans;
    g_cfg.renderTalk = renderTalk;
    g_cfg.readProbe = readProbe;
    g_cfg.readDump = readDump;
    g_cfg.renderSpeech = renderSpeech;
    g_cfg.unknownAsTalk = unknownAsTalk;
    g_cfg.lingerMs = lingerMs;
    g_cfg.lineHeight = lineHeight;
    g_cfg.debugDump = debugDump;
    g_bgAlpha = (255 * (100 - trans) + 50) / 100;
    if (g_bgAlpha < 0) g_bgAlpha = 0;
    if (g_bgAlpha > 255) g_bgAlpha = 255;

    // 字体：相对路径一律以 YAML 所在目录为基准（绝对路径原样用）
    // 同目录文件名 → 找不到再补扩展名 → 仍找不到就当家族名（已安装字体）
    std::wstring fp = fontName;
    bool absolute = fp.size() >= 2 &&
                    ((fp[0] == L'\\' && fp[1] == L'\\') ||
                     (fp[1] == L':' && fp[0] >= L'A' && fp[0] <= L'z'));
    if (!fp.empty() && !absolute)
        fp = g_cfg.dir + L"\\" + fp;
    if (!FileExistsW(fp))
    {
        static const wchar_t* kExt[] = { L".ttf", L".otf", L".ttc" };
        for (int i = 0; i < 3; ++i)
        {
            std::wstring t = fp + kExt[i];
            if (FileExistsW(t)) { fp = t; break; }
        }
    }
    g_cfg.fontPath = FileExistsW(fp) ? fp : std::wstring();
    g_cfg.face.clear();
    if (!g_cfg.fontPath.empty())
        ReadFontFamily(g_cfg.fontPath, g_cfg.face);   // 失败→空，EnsureFont 用默认家族名
    else if (!fontName.empty())
        g_cfg.face = fontName;                        // 已安装字体：值就是家族名

    Log("[CFG] %ls  yaml=%d font=%ls size=%d transparency=%d%% (alpha=%d) talk=%d speech=%d unknown=%d readprobe=%d "
        "readdump=%d linger=%dms line_height=%.2f debug=%d face=%ls\n",
        g_cfg.dir.c_str(), (int)g_cfg.yamlFound,
        g_cfg.fontPath.empty() ? fontName.c_str() : g_cfg.fontPath.c_str(),
        g_cfg.sizePx, g_cfg.bgTransparency, g_bgAlpha,
        (int)g_cfg.renderTalk, (int)g_cfg.renderSpeech, (int)g_cfg.unknownAsTalk, (int)g_cfg.readProbe, (int)g_cfg.readDump,
        g_cfg.lingerMs, g_cfg.lineHeight, (int)g_cfg.debugDump,
        g_cfg.face.empty() ? L"(默认)" : g_cfg.face.c_str());
}

// ---------- 配置 ----------
// demo 字幕：真实呼喝字幕已实机验证可用（v10.2，2026-11-09），故默认关闭。
// 用途仅剩「空包/无 BARK 时验证渲染管线（位置/字号/透明度）」→ 需要时改回 6029413。
#define DEMO_SUBTITLE_ID  0u
#define DEMO_DURATION_MS  8000
static const wchar_t* DEMO_FALLBACK = L"TEST SUBTITLE AAAA";

// 1 = 用 SND 声音请求的 a2[0] 投喂真实字幕；0 = 只出日志观察
#ifndef SC1SUB_FEED
#define SC1SUB_FEED 1
#endif

// 【显示策略，v10.6】组头事件（row=0/1/2，占呼喝事件的绝大多数）表里没有键，
// 引擎也不直接告诉我们它抽中了哪一句。三轮实机下来的教训：
//   v10.4 轮转兜底 → 有字幕，但**文本和音频对不上**；
//   v10.5 只显示确定的 → **完全没有字幕**（用户 2026-11-09 反馈）——更糟。
// v10.6 起：优先拿**真实行号**（三条路：LastEvent→editorId / payhead / 全长反查），
// 三条都失败再退回轮转兜底（宁可显示、也不让屏幕空着）。
// 把下面改成 0 = 只显示能确定行号的（宁缺勿错）。
#ifndef SC1SUB_GROUP_ROTATE
#define SC1SUB_GROUP_ROTATE 1
#endif

// 【运行时开关，v10.9】采样节点钩子一旦挂上，组头轮转兜底就**必须停用**：
// 否则 group head 先到 → 轮转放一句猜的（多半是「通知警卫。」这类高频错句）
// → 几毫秒后 [NODE] 给出真句。虽然 PushTextExact 会抢占，但那句错的仍会闪一下。
// 实测 v10.8：32 次精确命中 vs 6 次轮转，兜底纯属噪声。
// 钩子没挂上（SND 版本不符）时自动退回轮转，行为与 v10.6 一致。
static bool g_rotateFallback = (SC1SUB_GROUP_ROTATE != 0);

// 【dump/dump.csv】把捕获到的每条字幕落盘（含"抓到但没上屏"的），见 DumpLine。
#ifndef SC1SUB_DUMP
#define SC1SUB_DUMP 1
#endif

// 外挂字幕字体（韩版字幕 16px 规格）——与游戏内文本用的 ChangBanDianSong-12 区分开。
// v11.1 起实际使用哪个字体 / 多大字号 / 黑底多透明，全部由 SC1Subtitle.yaml 决定
// （见文件前部 “运行期配置” 一节）；这里的常量只是缺省值。
static const wchar_t* FONT_FILE_DEFAULT = L"ChangBanDianSong-16-SC.ttf";

// ---------- [SubTitle] 表 ----------
static std::unordered_map<uint32_t, std::wstring> g_subs;
static std::unordered_map<uint32_t, bool> g_forced;   // [$$] 特殊放行：绕过 speech/talk 开关
static std::unordered_map<uint32_t, std::vector<uint32_t>> g_sceneIds;  // scene → 可用句 id（升序）
static std::unordered_map<uint32_t, unsigned> g_sceneCursor;           // scene → 轮转游标
// 组头兜底表：scene -> (最小有效 row, 对应字幕 id)；只用于日志统计 fallback scenes=N。
// v10.4 起实际投喂走 g_sceneIds 轮转（见 LoadSubtitleTable 末尾与 HookSendSoundRequest）。
static std::unordered_map<uint32_t, std::pair<uint32_t, uint32_t>> g_firstRow;

// ---------- 文本读取（v11.7）----------
// 支持 UTF-16LE/BE（带 BOM）、UTF-8、ANSI；以前只按 UTF-16LE 硬解，换编码就整表读空。
static std::wstring LoadTextFileW(const std::wstring& path)
{
    HANDLE h = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr,
                           OPEN_EXISTING, 0, nullptr);
    if (h == INVALID_HANDLE_VALUE) return std::wstring();
    DWORD sz = GetFileSize(h, nullptr);
    if (sz == 0 || sz > 16u * 1024 * 1024) { CloseHandle(h); return std::wstring(); }
    std::vector<char> raw(sz);
    DWORD rd = 0;
    BOOL ok = ReadFile(h, raw.data(), sz, &rd, nullptr);
    CloseHandle(h);
    if (!ok || rd == 0) return std::wstring();

    const unsigned char* p = (const unsigned char*)raw.data();
    if (rd >= 2 && p[0] == 0xFF && p[1] == 0xFE)
        return std::wstring((const wchar_t*)(p + 2), (rd - 2) / 2);
    if (rd >= 2 && p[0] == 0xFE && p[1] == 0xFF)
    {
        std::wstring out((rd - 2) / 2, L'\0');
        for (size_t i = 0; i < out.size(); ++i)
            out[i] = (wchar_t)((p[2 + i * 2] << 8) | p[3 + i * 2]);
        return out;
    }
    // 无 BOM：先按 UTF-8 严格解，失败再按 ANSI
    int n = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, raw.data(), (int)rd, nullptr, 0);
    UINT cp = CP_UTF8;
    if (n <= 0) { cp = CP_ACP; n = MultiByteToWideChar(CP_ACP, 0, raw.data(), (int)rd, nullptr, 0); }
    if (n <= 0) return std::wstring();
    std::wstring out((size_t)n, L'\0');
    MultiByteToWideChar(cp, 0, raw.data(), (int)rd, &out[0], n);
    return out;
}

// ---------- 语言扩展名（v11.7）----------
// 游戏按 [Engine.Engine] Language=<ext> 去读 Localization\HUD.<ext>；
// 以前插件写死 HUD.int，切成 Language=chs（文件为 *.chs）后就整表读不到 → 字幕全没了。
// 只认 [Engine.Engine] 这一节（[Editor.EditorEngine] 也有 Language=None，不能误取）。
static std::wstring IniLanguage()
{
    std::wstring self = SelfDir();
    const wchar_t* files[2] = { L"\\SplinterCell.ini", L"\\Default.ini" };
    for (int fi = 0; fi < 2; ++fi)
    {
        std::wstring text = LoadTextFileW(self + files[fi]);
        if (text.empty()) continue;
        bool inSec = false;
        size_t pos = 0;
        while (pos < text.size())
        {
            size_t eol = text.find(L'\n', pos);
            std::wstring line = text.substr(pos, eol == std::wstring::npos ? std::wstring::npos : eol - pos);
            if (!line.empty() && line.back() == L'\r') line.pop_back();
            pos = (eol == std::wstring::npos) ? text.size() : eol + 1;
            std::wstring t = TrimW(line);
            if (t.empty() || t[0] == L';') continue;
            if (t[0] == L'[' && t[t.size() - 1] == L']')
            {
                inSec = (_wcsicmp(t.c_str(), L"[Engine.Engine]") == 0);
                continue;
            }
            if (!inSec) continue;
            size_t eq = t.find(L'=');
            if (eq == std::wstring::npos) continue;
            std::wstring k = TrimW(t.substr(0, eq)), v = TrimW(t.substr(eq + 1));
            if (_wcsicmp(k.c_str(), L"Language") == 0 && !v.empty()
                && _wcsicmp(v.c_str(), L"None") != 0)
                return v;
        }
    }
    return std::wstring();
}

// ---------------------------------------------------------------------------
// 字幕表解析（格式见 docs/英韩字幕逆向总结.md）
//   - 一行一条：<十进制 id>=<文本>
//   - 全 '=' 行：分区线，跳过但继续读
//   - '@@@' 行：用户标记，后面的内容不再加载
//   - ';' 开头：注释
// 返回本次读到的条数（同一 id 以最后一次为准）。
static size_t ParseSubtitleTable(const std::wstring& text)
{
    size_t sec = text.find(L"[SubTitle]");
    size_t pos = (sec == std::wstring::npos) ? 0 : sec + 10;   // 纯 id=text 文件也接受
    size_t n = 0;
    bool excluded = false;                                     // [@@]...[/@@] 之间不加载
    bool forced = false;                                       // [$$]...[/$$] 之间：放行（绕过来源开关）
    while (pos < text.size())
    {
        size_t eol = text.find(L'\n', pos);
        std::wstring line = text.substr(pos, eol == std::wstring::npos ? text.size() - pos : eol - pos);
        if (!line.empty() && line.back() == L'\r') line.pop_back();
        size_t a = line.find_first_not_of(L" \t");
        size_t b = line.find_last_not_of(L" \t");
        std::wstring t = (a == std::wstring::npos) ? std::wstring() : line.substr(a, b - a + 1);
        // 区块标记（必须带方括号，允许 ] 后带注释）：
        //   [##] ... [/##]  文本分隔，正常加载
        //   [@@] ... [/@@]  不加载
        //   [$$] ... [/$$]  特殊放行，正常加载
        bool marker = false;
        if (t.rfind(L"[##]", 0) == 0 || t.rfind(L"[/##]", 0) == 0) { excluded = false; marker = true; }
        else if (t.rfind(L"[@@]", 0) == 0) { excluded = true; marker = true; }
        else if (t.rfind(L"[/@@]", 0) == 0) { excluded = false; marker = true; }
        else if (t.rfind(L"[$$]", 0) == 0) { excluded = false; forced = true; marker = true; }
        else if (t.rfind(L"[/$$]", 0) == 0) { excluded = false; forced = false; marker = true; }
        if (!marker && !excluded)
        {
            bool sep = t.size() >= 2;                  // 一长串 '='：分区线，跳过继续读
            for (wchar_t c : t) { if (c != L'=') { sep = false; break; } }
            if (!sep)
            {
                if (!t.empty() && t[0] == L'[' && t.find(L']') != std::wstring::npos && t != L"[SubTitle]") break;
                size_t eq = line.find(L'=');
                if (eq != std::wstring::npos && !line.empty() && line[0] != L';')
                {
                    std::wstring key = line.substr(0, eq), val = line.substr(eq + 1);
                    uint32_t id = 0; bool ok = !key.empty();
                    for (wchar_t c : key) { if (c < L'0' || c > L'9') { ok = false; break; } id = id * 10 + (c - L'0'); }
                    if (ok && !val.empty()) { g_subs[id] = val; if (forced) g_forced[id] = true; n++; }
                }
            }
        }
        if (eol == std::wstring::npos) break;
        pos = eol + 1;
    }
    return n;
}

// 组头兜底表：每个 scene 收集全部可用句子（row>=3、非占位），按 row 升序。
// 组头事件（scene<<16|row=0/1/2）在表里无键，引擎不告诉是哪一句；轮转取句避免永远停在第一句。
static void BuildSceneFallback()
{
    g_firstRow.clear();
    g_sceneIds.clear();
    g_sceneCursor.clear();
    for (auto& kv : g_subs)
    {
        uint32_t scene = kv.first >> 16, row = kv.first & 0xFFFF;
        if (row < 3) continue;                 // 跳过组头/占位行
        if (kv.second.empty()) continue;
        if (kv.second.find(L"\xFF08\x65E0\x8BD1\x6587") != std::wstring::npos) continue; // 无译文 占位
        wchar_t idbuf[16] = {0};
        swprintf_s(idbuf, L"%u", kv.first);
        if (kv.second == idbuf) continue;      // 文本就是 ID：占位行，不参与兜底轮转
        g_sceneIds[scene].push_back(kv.first);
    }
    for (auto& kv : g_sceneIds)
    {
        auto& v = kv.second;
        std::sort(v.begin(), v.end(),
                  [](uint32_t a, uint32_t b) { return (a & 0xFFFFu) < (b & 0xFFFFu); });
        g_firstRow[kv.first] = std::make_pair(v.front() & 0xFFFFu, v.front());
    }
}

static void LoadSubtitleTable()
{
    // 以 ASI 所在目录为第一基准（= <游戏根>\system），再试 cwd / 游戏根。
    std::vector<std::wstring> bases;
    std::wstring self = SelfDir();
    bases.push_back(self);
    wchar_t cwd[MAX_PATH] = {0};
    GetCurrentDirectoryW(MAX_PATH, cwd);
    if (cwd[0] && std::wstring(cwd) != self) bases.push_back(cwd);
    if (self.size() > 7 && self.substr(self.size() - 7) == L"\\system")
        bases.push_back(self.substr(0, self.size() - 7));

    // v11.7：按 ini 的 Language 选文件，再回退 .chs / .int，最后目录里任意 HUD.*
    std::wstring lang = IniLanguage();
    std::vector<std::wstring> names;
    if (!lang.empty()) names.push_back(L"HUD." + lang);
    if (_wcsicmp(lang.c_str(), L"chs") != 0) names.push_back(L"HUD.chs");
    if (_wcsicmp(lang.c_str(), L"int") != 0) names.push_back(L"HUD.int");

    HANDLE h = INVALID_HANDLE_VALUE;
    std::wstring path;
    // v1.7.0：优先读部署目录下的独立字幕表 <asi>\SC1Subtitle\Subtitle.txt。
    // 该文件由 HUD.<lang> 的 [SubTitle] 导出，`==` 之后是无音频引用的缺省 ID（不加载）。
    {
        std::wstring sub = self + L"\\SC1Subtitle\\Subtitle.txt";
        h = CreateFileW(sub.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr,
                        OPEN_EXISTING, 0, nullptr);
        if (h != INVALID_HANDLE_VALUE) path = sub;
    }
    for (size_t bi = 0; bi < bases.size() && h == INVALID_HANDLE_VALUE; ++bi)
    {
        for (size_t ni = 0; ni < names.size() && h == INVALID_HANDLE_VALUE; ++ni)
        {
            std::wstring c1 = bases[bi] + L"\\LOCALIZATION\\" + names[ni];
            std::wstring c2 = bases[bi] + L"\\System\\LOCALIZATION\\" + names[ni];
            h = CreateFileW(c1.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr,
                            OPEN_EXISTING, 0, nullptr);
            if (h != INVALID_HANDLE_VALUE) { path = c1; break; }
            h = CreateFileW(c2.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr,
                            OPEN_EXISTING, 0, nullptr);
            if (h != INVALID_HANDLE_VALUE) { path = c2; break; }
        }
    }
    if (h == INVALID_HANDLE_VALUE)        // 最后兜底：目录里任意 HUD.*
    {
        for (size_t bi = 0; bi < bases.size() && h == INVALID_HANDLE_VALUE; ++bi)
        {
            WIN32_FIND_DATAW fd = {0};
            std::wstring pat = bases[bi] + L"\\LOCALIZATION\\HUD.*";
            HANDLE f = FindFirstFileW(pat.c_str(), &fd);
            if (f == INVALID_HANDLE_VALUE) continue;
            FindClose(f);
            std::wstring c = bases[bi] + L"\\LOCALIZATION\\" + fd.cFileName;
            h = CreateFileW(c.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr,
                            OPEN_EXISTING, 0, nullptr);
            if (h != INVALID_HANDLE_VALUE) path = c;
        }
    }
    if (h == INVALID_HANDLE_VALUE) { Log("[TAB] open fail err=%u lang=%ls\n", GetLastError(),
                                        lang.empty() ? L"(none)" : lang.c_str()); return; }
    CloseHandle(h);
    std::wstring text = LoadTextFileW(path);
    if (text.empty()) { Log("[TAB] empty %ls\n", path.c_str()); return; }
    Log("[TAB] language=%ls file=%ls\n", lang.empty() ? L"(none)" : lang.c_str(), path.c_str());
    g_subs.clear();
    g_forced.clear();
    size_t n = ParseSubtitleTable(text);
    BuildSceneFallback();
    Log("[TAB] loaded %u/%u from %ls, fallback scenes=%u\n",
        (unsigned)g_subs.size(), (unsigned)n, path.c_str(), (unsigned)g_firstRow.size());
}

// ---------- 字幕状态 ----------
static std::wstring g_text;
static long long g_start_ms = 0, g_dur_ms = 0;
static unsigned long long g_durSegSeq = 0;   // v1.5.0：本条字幕绑定的 LS0 音频段

// ===== 时长（字节数）→ 行号 反查（v10.5）=====
// 表由 MAPS.LM0 目录 + HUD.int 生成（subtitle_bytes.h）。用法：组头事件拿到实测
// 字节数后，在本 scene 内找**唯一**匹配行；找不到就不显示（宁缺勿错）。
// bytes = 秒 × 8000（IMA 4bit/8kHz：v44 ÷ 8000 ≈ 秒，见 §42）。
// 最近邻匹配：取距离最近的一条；**次近距至少比最近远大 2 字节**才认，否则判歧义。
// （离线自测：精确字节数 99.1% 命中，±3 字节噪声仍有 97.8%。容差式匹配只有 74%，
//   因为它会把「相邻两个相近长度」都算进来。见 工作记录 §九十 自测数据。）
static uint32_t RowFromBytes(uint32_t scene, uint32_t bytes, bool* ambiguous)
{
    if (ambiguous) *ambiguous = false;
    if (bytes == 0) return 0;
    const uint32_t MAXD = 60;   // 最近的一条也不能离太远，否则不可信
    uint32_t bestId = 0, bestD = 0xFFFFFFFF, secondD = 0xFFFFFFFF;
    for (unsigned i = 0; i < kSubByBytesCount; ++i)
    {
        const SubByBytes& e = kSubByBytes[i];
        if (e.scene != scene) continue;
        uint32_t d = (e.bytes > bytes) ? (e.bytes - bytes) : (bytes - e.bytes);
        uint32_t id = ((uint32_t)e.scene << 16) | e.row;
        if (d < bestD) { secondD = bestD; bestD = d; bestId = id; }
        else if (d < secondD && id != bestId) secondD = d;
    }
    if (bestId == 0 || bestD > MAXD) return 0;
    if (secondD - bestD < 2) { if (ambiguous) *ambiguous = true; return 0; }
    return bestId;
}

static std::atomic<bool> g_realSeen{false};   // 收到过真实字幕 → 停用 demo
static std::atomic<bool> g_dirty{false};      // 文本变了 → 强制重烘纹理

// ===================== 覆盖仲裁（v10.4，2026-11-09）=====================
// 用户报「字幕重复显示[通知警卫]，无法正常触发其他字幕」。两个成因：
//   ① 旧 PushSubtitle 无条件覆盖 g_text/g_start_ms —— 后一条一到，前一条立刻消失。
//      v10.3 实机日志：一局 14 次 FEED，其中 10 次被下一条顶掉（中间没有一次
//      text=0 心跳），呼喝间隔 ~0.3–1s，而每条估时长 2s → 永远只看得到半句。
//   ② 组头兜底把 scene<<16|row=0/1 全部映射成「该 scene 首句」：
//      0x54 → 5505027「通知警卫。」、0x56 → 5636099「通知警卫。」、0x60 →
//      6291459「怎么会这样，这不对。」。而组头事件是最高频的（本局 0x54 row=0
//      8 次、0x60 row=0 4 次），于是屏上几乎永远停在那两句相同文本上。
//
// 规则：
//   A. 同文本重复触发 → **忽略**（不重定时）：不再「永远卡住」，这一句走完自然消失。
//   B. 每条字幕**最少可见 SUB_MIN_MS**：未满就不硬切，新来的先挂起（队列深度 1）。
//   C. 挂起超过 SUB_PEND_TTL_MS 直接丢弃 —— 过期的呼喝显示出来反而是错的。
#define SUB_MIN_MS        900
#define SUB_PEND_TTL_MS   1200

static std::wstring g_pendText;
static uint32_t     g_pendId  = 0;
static long long    g_pendAt  = 0;
static bool         g_pendOn  = false;
static bool         g_pendFb  = false;
static long long    g_pendDur = 0;
static const char*  g_pendType = "unknown";   // talk / speech（静态字面量，无需拷贝）
static const char*  g_pendSrc  = "unknown";   // node / sndreq

// 显示时长统一钳制：探针/估算的野值都可能很大或很小
#define SUB_DUR_MIN_MS   600
#define SUB_DUR_MAX_MS 60000

static long long SubDurMs(const std::wstring& t, float seconds)
{
    if (seconds > 0) return (long long)(seconds * 1000);
    // 兜底估算（拿不到真实音频时长时）：中文约 5 字/秒，最短 0.8s，最长 10s
    long long ms = 500 + (long long)t.size() * 200;
    if (ms < 800)  ms = 800;
    if (ms > 10000) ms = 10000;
    return ms;
}

// MAPS.LM0 目录里的逐句 IMA 字节数（subtitle_bytes.h）→ 时长。
// 覆盖率有限（539 条，主要是呼喝组），但比按字数猜准得多。
static uint32_t BytesForId(uint32_t ev)
{
    uint16_t scene = (uint16_t)(ev >> 16);
    uint16_t row   = (uint16_t)(ev & 0xFFFF);
    for (unsigned i = 0; i < kSubByBytesCount; ++i)
        if (kSubByBytes[i].scene == scene && kSubByBytes[i].row == row)
            return kSubByBytes[i].bytes;
    return 0;
}

static void DumpLine(uint32_t id, const std::wstring& text, const char* type,
                     const char* src = "unknown");
static void DumpTick();
static void EnsureIatHooks();

// 真正切换显示内容 —— 唯一入口（typeTag = talk / speech）
static void ApplySubtitle(uint32_t id, const std::wstring& text, long long durMs,
                          bool isReal, bool isFallback,
                          const char* typeTag = "unknown",
                          const char* src = "unknown")
{
    g_text = text;
    g_dur_ms = durMs;
    g_durSegSeq = 0;               // v1.5.0：新的一句重新认领音频段
    g_start_ms = (long long)GetTickCount64();
    if (isReal) g_realSeen = true;
    g_dirty = true;                 // 同长度不同字也要重建
    // 注意：这里的 via=exact/fallback 表示"句子来源精度"，与 dump 的 src 列
    //      （node/sndreq = 事件来源）不是一回事，刻意用不同字段名避免混淆。
    Log("[FEED] %s id=%u dur=%d len=%d via=%s from=%s type=%s\n",
        isReal ? "hit" : "demo", id, (int)g_dur_ms, (int)g_text.size(),
        isFallback ? "fallback" : "exact", src, typeTag);
#if SC1SUB_DUMP
    if (isReal)
        DumpLine(id, text, typeTag, src);
#endif
}

// 仲裁后投喂（exact = 表里查到的具体句；isFallback = 组头兜底）
static void PushText(uint32_t id, const std::wstring& text, long long durMs,
                     bool isReal, bool isFallback, const char* typeTag = "unknown",
                     const char* src = "unknown")
{
    if (text.empty()) return;
    long long now = (long long)GetTickCount64();
    bool showing = !g_text.empty() && g_start_ms > 0
                   && now >= g_start_ms && (now - g_start_ms) < g_dur_ms;

    // A. 同文本重复 → 忽略（这一句照常走完自己的时长，不再被无限续命）
    if (showing && text == g_text)
    {
        if (isReal) g_realSeen = true;
        static unsigned nHold = 0;
        if (++nHold % 40 == 1)
            Log("[FEED] hold id=%u (同文本重复已忽略 %u 次)\n", id, nHold);
        return;
    }

    if (!showing)
    {
        g_pendOn = false;                       // 屏上空的：挂起项已无意义
        ApplySubtitle(id, text, durMs, isReal, isFallback, typeTag, src);
        return;
    }

    // B. 屏上这句还没到最短可见时长 → 挂起（后来的覆盖先来的）
    long long shown = now - g_start_ms;
    if (shown < SUB_MIN_MS)
    {
        g_pendText = text; g_pendId = id; g_pendAt = now;
        g_pendOn = true;  g_pendFb = isFallback; g_pendType = typeTag; g_pendDur = durMs;
        g_pendSrc = src;
        if (isReal) g_realSeen = true;
        static unsigned nQ = 0;
        if (++nQ % 20 == 1)
            Log("[FEED] queue id=%u (屏上已显示 %dms < %dms)\n", id, (int)shown, SUB_MIN_MS);
        return;
    }

    // C. 已够最短时长 → 允许替换
    g_pendOn = false;
    ApplySubtitle(id, text, durMs, isReal, isFallback, typeTag, src);
}

// 【精确句专用通道，v10.9】采样节点正源给的是**确定的这一句**，优先级高于一切。
// 场景：组头事件先到 → 轮转兜底放了一句猜的（多半是错的，例如「通知警卫。」）
//       → 几毫秒后采样节点给出真正的句子 → 若走普通 PushText，会因「未满 900ms」
//       被挂起甚至超时丢弃，屏上就一直错着。
// 所以精确句：① 直接替换（不受 SUB_MIN_MS 约束）；② 顺带清掉挂起项。
static void PushTextExact(uint32_t id, const std::wstring& text, long long durMs,
                          const char* typeTag = "unknown", const char* src = "unknown")
{
    if (text.empty()) return;
    if (!g_text.empty() && text == g_text)
    {
        g_realSeen = true;
        return;                       // 同一句在屏上，不重定时
    }
    g_pendOn = false;
    ApplySubtitle(id, text, durMs, true, false, typeTag, src);
}

// ===================== dump/dump.csv（v1.3.0）+ LS0 音频段追踪 =====================
// 用户口径：
//   - 固定写 <asi目录>\dump\dump.csv，每次启动 CREATE_ALWAYS 清空重写；
//   - 列：id,text,type,audio,t_ms,audio_ms,src
//       t_ms      = 这条字幕被投喂的时刻（相对 dump 起始，毫秒）
//       audio_ms  = 认领到的音频段起始时刻（相对 dump 起始；无音频为空）
//       src       = node（采样节点正源）/ sndreq（SND 请求兜底）/ unknown
//   - YAML `debug: false` 关闭（默认开）。
//
// v11.6 两个关键修正：
//   1) **音频配对按段序号 1:1**：LS0 的每次 ReadFile 先按偏移合并成"段"，字幕行按到达顺序
//      认领「自己时刻之后最早的一段未用音频」。旧规则（只记最近一次读、先挂起先拿）会让
//      错句抢走音频、真句写成 (NULL)。
//   2) **正文观点写入 dump**：t_ms/audio_ms 两列直接回答"字幕请求时刻 vs 实际读音频时刻"
//      谁先谁后，不必再从没有时间戳的日志里猜。
// 呼喝预载在 MAPS.SM0 时没有 LS0 读 → 音频列就是 (NULL)（诚实结果）。
static std::wstring g_dumpPath;
static CRITICAL_SECTION g_dumpLock;
static bool         g_dumpLockInit = false;
static bool         g_dumpEnabled = false;
static std::unordered_map<uint32_t, int> g_dumpState;   // 1=只有ID 2=有句子

struct DumpPending
{
    uint32_t     id = 0;
    std::wstring text;
    const char*  type = "unknown";
    const char*  src  = "unknown";   // node / sndreq / unknown
    long long    tick = 0;
};
#define DUMP_PENDING_MAX 4
static DumpPending g_dumpPending[DUMP_PENDING_MAX];
static int          g_dumpPendHead = 0;
static int          g_dumpPendCount = 0;

// ---------- LS0 读追踪（只记 .LS0；SS0 是环境层，按 §7c 不绑）----------
// v11.6：不再「只记最近一次读」。改为**按到达顺序的音频段队列**：
//   - 同一文件、偏移连续（off <= last.off + last.len + 64）的 Read 视为同一段的续读 → 合并；
//   - dump 配对改成按段序号 1:1：每一行认领「本行时刻之后最早的一段未被认领的音频」。
//   旧规则（只要最近一次读、先挂起的行先拿）会让错句抢走音频、真句反而 (NULL)。
struct LsSeg
{
    char file[160];
    unsigned long long off;
    unsigned long long len;
    long long tick;                 // 段起始时间
    unsigned long long seq;         // 段序号（1 起）
    bool used;                      // 已被某一行认领
};
#define LS_SEG_MAX 128
static LsSeg   g_lsSeg[LS_SEG_MAX];
static int     g_lsSegCount = 0;
static unsigned long long g_lsSegSeq = 0;
static SRWLOCK g_ls0Lock = SRWLOCK_INIT;

static void PushLsSeg(const char* file, unsigned long long off, unsigned long long len)
{
    AcquireSRWLockExclusive(&g_ls0Lock);
    long long now = (long long)GetTickCount64();
    if (g_lsSegCount > 0)
    {
        LsSeg& last = g_lsSeg[g_lsSegCount - 1];
        if (_stricmp(last.file, file ? file : "") == 0 && off >= last.off
            && off <= last.off + last.len + 64)
        {
            if (off + len > last.off + last.len) last.len = off + len - last.off;   // 续读
            ReleaseSRWLockExclusive(&g_ls0Lock);
            return;
        }
    }
    LsSeg s;
    strncpy_s(s.file, file ? file : "", _TRUNCATE);
    s.off = off;
    s.len = len;
    s.tick = now;
    s.seq = ++g_lsSegSeq;
    s.used = false;
    if (g_lsSegCount == LS_SEG_MAX)             // 丢最旧的一段
    {
        memmove(&g_lsSeg[0], &g_lsSeg[1], sizeof(LsSeg) * (LS_SEG_MAX - 1));
        --g_lsSegCount;
    }
    g_lsSeg[g_lsSegCount++] = s;
    ReleaseSRWLockExclusive(&g_ls0Lock);
}

// v1.5.0：按「本条字幕对应的 LS0 音频段」字节数校正显示时长。
//   LS0 是 IMA 8kHz 单声道，实测 8000 字节 ≈ 1 秒（与 subtitle_bytes.h 同一换算）。
//   长句（如 4063248，131 字）按字数估算会被 10s 上限截断，音频却有 13s；
//   这里改成「音频还在读就一直延长」，段落读完即为真实时长。
// 认领「本行开始后 1 秒内出现的第一段音频」的序号（只读，不碰 dump 的 used 标记）
static unsigned long long ClaimDurationSeg(long long startMs)
{
    unsigned long long seq = 0;
    AcquireSRWLockShared(&g_ls0Lock);
    for (int i = 0; i < g_lsSegCount; ++i)
    {
        const LsSeg& s = g_lsSeg[i];
        if (s.tick < startMs - 300) continue;
        if (s.tick > startMs + 1000) break;
        seq = s.seq;
        break;
    }
    ReleaseSRWLockShared(&g_ls0Lock);
    return seq;
}

static unsigned long long LsSegLenBySeq(unsigned long long seq)
{
    unsigned long long len = 0;
    if (!seq) return 0;
    AcquireSRWLockShared(&g_ls0Lock);
    for (int i = 0; i < g_lsSegCount; ++i)
        if (g_lsSeg[i].seq == seq) { len = g_lsSeg[i].len; break; }
    ReleaseSRWLockShared(&g_ls0Lock);
    return len;
}

static std::atomic<uint32_t> g_lastNodeId{0};      // 读取探针：最近的采样节点 ID
static std::atomic<DWORD>    g_lastNodeIdTick{0};  // 读取探针：该节点的时间戳

struct LsHandle { HANDLE h; char file[160]; char ext[8]; unsigned long pos; };
#define MAX_LS_HANDLES 32
static LsHandle     g_ls[MAX_LS_HANDLES];
static volatile LONG g_lsn = 0;
static SRWLOCK      g_lsLock = SRWLOCK_INIT;

// 关注的音频容器扩展名（大写入参，返回 "LS0"/"LM0"/... 或 nullptr）
static const char* SoundExt(const char* p)
{
    static const char* kExt[] = { "LS0", "LM0", "SM0", "SS0", "SP0", "IMA", "WAV" };
    if (!p) return nullptr;
    size_t n = strlen(p);
    if (n < 4 || p[n - 4] != '.') return nullptr;
    char e[4];
    for (int i = 0; i < 3; ++i)
    {
        char c = p[n - 3 + i];
        if (c >= 'a' && c <= 'z') c = (char)(c - 'a' + 'A');
        e[i] = c;
    }
    e[3] = 0;
    for (const char* x : kExt)
        if (!strcmp(e, x)) return x;
    return nullptr;
}

static void TrackLsHandle(HANDLE h, const char* file)
{
    const char* ext = SoundExt(file);
    if (h == INVALID_HANDLE_VALUE || !file || !ext) return;
    AcquireSRWLockExclusive(&g_lsLock);
    for (LONG i = 0; i < g_lsn; ++i)
    {
        if (g_ls[i].h == h)          // 句柄复用：原地改名
        {
            strncpy_s(g_ls[i].file, file, _TRUNCATE);
            strncpy_s(g_ls[i].ext, ext, _TRUNCATE);
            g_ls[i].pos = 0;
            ReleaseSRWLockExclusive(&g_lsLock);
            return;
        }
    }
    LONG n = InterlockedIncrement(&g_lsn);
    if (n <= MAX_LS_HANDLES)
    {
        g_ls[n - 1].h = h;
        g_ls[n - 1].pos = 0;
        strncpy_s(g_ls[n - 1].file, file, _TRUNCATE);
        strncpy_s(g_ls[n - 1].ext, ext, _TRUNCATE);
    }
    else InterlockedDecrement(&g_lsn);
    ReleaseSRWLockExclusive(&g_lsLock);
}

static void UntrackLsHandle(HANDLE h)
{
    AcquireSRWLockExclusive(&g_lsLock);
    for (LONG i = 0; i < g_lsn; ++i)
    {
        if (g_ls[i].h == h)
        {
            g_ls[i] = g_ls[g_lsn - 1];
            InterlockedDecrement(&g_lsn);
            break;
        }
    }
    ReleaseSRWLockExclusive(&g_lsLock);
}

static bool FindLsLocked(HANDLE h, int* idx)
{
    for (LONG i = 0; i < g_lsn; ++i)
        if (g_ls[i].h == h) { if (idx) *idx = (int)i; return true; }
    return false;
}

// ---------- KERNEL32 IAT 钩子（只用于 LS0 偏移采集）----------
typedef HANDLE (WINAPI *PFN_CreateFileA)(LPCSTR, DWORD, DWORD, LPSECURITY_ATTRIBUTES, DWORD, DWORD, HANDLE);
typedef HANDLE (WINAPI *PFN_CreateFileW)(LPCWSTR, DWORD, DWORD, LPSECURITY_ATTRIBUTES, DWORD, DWORD, HANDLE);
typedef DWORD  (WINAPI *PFN_SetFilePointer)(HANDLE, LONG, LONG*, DWORD);
typedef BOOL   (WINAPI *PFN_ReadFile)(HANDLE, LPVOID, DWORD, LPDWORD, LPOVERLAPPED);
typedef BOOL   (WINAPI *PFN_CloseHandle)(HANDLE);
static PFN_CreateFileA    g_origCreateFileA = nullptr;
static PFN_CreateFileW    g_origCreateFileW = nullptr;
static PFN_SetFilePointer g_origSetFilePointer = nullptr;
static PFN_ReadFile       g_origReadFile = nullptr;
static PFN_CloseHandle    g_origCloseHandle = nullptr;

static HANDLE WINAPI HookCreateFileA(LPCSTR name, DWORD acc, DWORD sh, LPSECURITY_ATTRIBUTES sa,
                                     DWORD disp, DWORD fl, HANDLE tpl)
{
    HANDLE h = g_origCreateFileA ? g_origCreateFileA(name, acc, sh, sa, disp, fl, tpl)
                                 : ::CreateFileA(name, acc, sh, sa, disp, fl, tpl);
    TrackLsHandle(h, name);
    return h;
}
static HANDLE WINAPI HookCreateFileW(LPCWSTR name, DWORD acc, DWORD sh, LPSECURITY_ATTRIBUTES sa,
                                     DWORD disp, DWORD fl, HANDLE tpl)
{
    HANDLE h = g_origCreateFileW ? g_origCreateFileW(name, acc, sh, sa, disp, fl, tpl)
                                 : ::CreateFileW(name, acc, sh, sa, disp, fl, tpl);
    if (name)
    {
        char a[160] = {0};
        WideCharToMultiByte(CP_ACP, 0, name, -1, a, sizeof(a) - 1, nullptr, nullptr);
        TrackLsHandle(h, a);
    }
    return h;
}
static DWORD WINAPI HookSetFilePointer(HANDLE h, LONG dist, LONG* hi, DWORD method)
{
    DWORD r = g_origSetFilePointer ? g_origSetFilePointer(h, dist, hi, method)
                                   : ::SetFilePointer(h, dist, hi, method);
    AcquireSRWLockExclusive(&g_lsLock);
    int idx;
    if (FindLsLocked(h, &idx)) g_ls[idx].pos = r;
    ReleaseSRWLockExclusive(&g_lsLock);
    return r;
}
// [RFDUMP] 把读缓冲落盘：dump@rf@<name>_<off>_<size>.bin
static void DumpReadBuffer(const char* file, unsigned long long off, const void* buf, DWORD size)
{
    static volatile LONG n = 0;
    if (size < 4096 || size > (64u << 20)) return;
    if (InterlockedIncrement(&n) > 12) return;
    std::wstring dir = DumpDirW() + L"\\rf";
    CreateDirectoryW(dir.c_str(), nullptr);
    const char* base = file;
    for (const char* p = file; p && *p; ++p)
        if (*p == '\\' || *p == '/') base = p + 1;
    wchar_t wbase[128] = {0};
    MultiByteToWideChar(CP_ACP, 0, base, -1, wbase, 128);
    wchar_t path[MAX_PATH] = {0};
    swprintf_s(path, L"%s\\%s_%llu_%u.bin", dir.c_str(), wbase, off, size);
    HANDLE h = CreateFileW(path, GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, 0, nullptr);
    if (h == INVALID_HANDLE_VALUE) return;
    DWORD wr = 0;
    WriteFile(h, buf, size, &wr, nullptr);
    CloseHandle(h);
    Log("[RFDUMP] %ls size=%u\n", path, size);
}

static BOOL WINAPI HookReadFile(HANDLE h, LPVOID buf, DWORD sz, LPDWORD read, LPOVERLAPPED ovl)
{
    char file[160] = {0};
    char ext[8] = {0};
    unsigned long long off = 0;
    bool tracked = false;
    AcquireSRWLockShared(&g_lsLock);
    int idx;
    if (FindLsLocked(h, &idx))
    {
        strncpy_s(file, g_ls[idx].file, _TRUNCATE);
        strncpy_s(ext, g_ls[idx].ext, _TRUNCATE);
        off = ovl ? ((unsigned long long)ovl->Offset + ((unsigned long long)ovl->OffsetHigh << 32))
                  : (unsigned long long)g_ls[idx].pos;
        tracked = true;
    }
    ReleaseSRWLockShared(&g_lsLock);

    BOOL ok = g_origReadFile ? g_origReadFile(h, buf, sz, read, ovl)
                             : ::ReadFile(h, buf, sz, read, ovl);
    DWORD got = read ? *read : (ok ? sz : 0);
    if (tracked && got > 0)
    {
        bool ls0 = !strcmp(ext, "LS0");
        if (ls0) PushLsSeg(file, off, got);
        AcquireSRWLockExclusive(&g_lsLock);
        if (FindLsLocked(h, &idx) && !ovl) g_ls[idx].pos = (unsigned long)(off + got);
        ReleaseSRWLockExclusive(&g_lsLock);
        if (ls0)
        {
            static volatile LONG nLsLog = 0;
            if (InterlockedIncrement(&nLsLog) <= 40)
                Log("[LS0] read %s +%llu size=%u\n", file, off, got);
        }
        else
        {
            if (g_cfg.readDump && (!strcmp(ext, "SM0") || !strcmp(ext, "LM0") ||
                                   !strcmp(ext, "IMA") || !strcmp(ext, "WAV")))
                DumpReadBuffer(file, off, buf, got);
            if (g_cfg.readProbe)
            {
            // 读取探针：LM0/SM0/SS0/SP0/ima/wav 的每次读，尽量带上最近的节点 ID
            static volatile LONG nRfLog = 0;
            if (InterlockedIncrement(&nRfLog) <= 3000)
            {
                DWORD tk = GetTickCount();
                uint32_t nid = g_lastNodeId.load(std::memory_order_relaxed);
                DWORD nt = g_lastNodeIdTick.load(std::memory_order_relaxed);
                if (nid && (DWORD)(tk - nt) <= 500)
                    Log("[RF] %s +%llu size=%u %s id=%u (+%ums)\n",
                        file, off, got, ext, nid, (unsigned)(tk - nt));
                else
                    Log("[RF] %s +%llu size=%u %s\n", file, off, got, ext);
            }
        }
    }
}
    return ok;
}
static BOOL WINAPI HookCloseHandle(HANDLE h)
{
    UntrackLsHandle(h);
    return g_origCloseHandle ? g_origCloseHandle(h) : ::CloseHandle(h);
}

template <typename T>
static T PatchIatSlot(HMODULE mod, const char* api, void* hook, const char* dllName)
{
    if (!mod) return nullptr;
    const IMAGE_DOS_HEADER* dos = (const IMAGE_DOS_HEADER*)mod;
    const IMAGE_NT_HEADERS* nt = (const IMAGE_NT_HEADERS*)((const BYTE*)mod + dos->e_lfanew);
    DWORD impRva = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT].VirtualAddress;
    if (!impRva) return nullptr;
    const IMAGE_IMPORT_DESCRIPTOR* imp = (const IMAGE_IMPORT_DESCRIPTOR*)((const BYTE*)mod + impRva);
    for (; imp->Name; ++imp)
    {
        const char* dll = (const char*)mod + imp->Name;
        if (_stricmp(dll, dllName)) continue;
        DWORD_PTR* thunk = (DWORD_PTR*)((BYTE*)mod + imp->FirstThunk);
        const IMAGE_THUNK_DATA* origThunk = (const IMAGE_THUNK_DATA*)(
            (BYTE*)mod + (imp->OriginalFirstThunk ? imp->OriginalFirstThunk : imp->FirstThunk));
        for (; *((DWORD_PTR*)origThunk); ++thunk, origThunk = (const IMAGE_THUNK_DATA*)((const BYTE*)origThunk + 4))
        {
            if (IMAGE_SNAP_BY_ORDINAL(*((DWORD_PTR*)origThunk))) continue;
            const IMAGE_IMPORT_BY_NAME* n = (const IMAGE_IMPORT_BY_NAME*)(
                (BYTE*)mod + (DWORD)(*((DWORD_PTR*)origThunk)));
            if (strcmp(n->Name, api)) continue;
            T orig = (T)*thunk;
            DWORD old;
            if (!VirtualProtect(thunk, sizeof(void*), PAGE_READWRITE, &old)) return orig;
            *thunk = (DWORD_PTR)hook;
            VirtualProtect(thunk, sizeof(void*), old, &old);
            return orig;
        }
    }
    return nullptr;
}

static void PatchModuleIat(HMODULE m)
{
    PFN_CreateFileA oa = PatchIatSlot<PFN_CreateFileA>(m, "CreateFileA", (void*)HookCreateFileA, "KERNEL32.dll");
    PFN_CreateFileW ow = PatchIatSlot<PFN_CreateFileW>(m, "CreateFileW", (void*)HookCreateFileW, "KERNEL32.dll");
    PFN_SetFilePointer op = PatchIatSlot<PFN_SetFilePointer>(m, "SetFilePointer", (void*)HookSetFilePointer, "KERNEL32.dll");
    PFN_ReadFile orr = PatchIatSlot<PFN_ReadFile>(m, "ReadFile", (void*)HookReadFile, "KERNEL32.dll");
    PFN_CloseHandle oc = PatchIatSlot<PFN_CloseHandle>(m, "CloseHandle", (void*)HookCloseHandle, "KERNEL32.dll");
    if (oa && !g_origCreateFileA) g_origCreateFileA = oa;
    if (ow && !g_origCreateFileW) g_origCreateFileW = ow;
    if (op && !g_origSetFilePointer) g_origSetFilePointer = op;
    if (orr && !g_origReadFile) g_origReadFile = orr;
    if (oc && !g_origCloseHandle) g_origCloseHandle = oc;
}

static void PatchModuleIatSafe(HMODULE m)
{
    __try { PatchModuleIat(m); }
    __except (EXCEPTION_EXECUTE_HANDLER) { Log("[IAT] SEH during patch (code=%08X)\n", GetExceptionCode()); }
}

static void EnsureIatHooks()
{
    if (!g_cfg.debugDump) return;
    static HMODULE seen[4] = { nullptr, nullptr, nullptr, nullptr };
    static const wchar_t* mods[4] = {
        L"SNDDSound3DDLL_VBR.dll", L"SNDext_VBR.dll", L"SNDdbgV.dll", L"Core.dll"
    };
    for (int i = 0; i < 4; ++i)
    {
        HMODULE m = GetModuleHandleW(mods[i]);
        if (!m || m == seen[i]) continue;          // 没加载 / 还是同一个模块
        if (seen[i])                                // v1.2.0：模块被卸载重载 → 旧 IAT 补丁已失效，重打
            Log("[IAT] %ls reloaded %p -> %p, re-patch\n", mods[i], (void*)seen[i], (void*)m);
        seen[i] = m;
        PatchModuleIatSafe(m);
        Log("[IAT] patched %ls (LS0 offset tracking)\n", mods[i]);
    }
}

// ---------- CSV ----------
static void CsvAppend(std::string& out, const std::wstring& w)
{
    if (w.empty()) return;
    int n = WideCharToMultiByte(CP_UTF8, 0, w.c_str(), (int)w.size(), nullptr, 0, nullptr, nullptr);
    if (n <= 0) return;
    std::string s((size_t)n, '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.c_str(), (int)w.size(), &s[0], n, nullptr, nullptr);
    bool quote = false;
    for (char c : s) if (c == ',' || c == '"' || c == '\r' || c == '\n') { quote = true; break; }
    if (!quote) { out += s; return; }
    out += '"';
    for (char c : s) { if (c == '"') out += '"'; out += c; }
    out += '"';
}

static void CsvAppendA(std::string& out, const char* s)
{
    if (!s || !s[0]) return;
    bool quote = false;
    for (const char* p = s; *p; ++p) if (*p == ',' || *p == '"') { quote = true; break; }
    if (!quote) { out += s; return; }
    out += '"';
    for (const char* p = s; *p; ++p) { if (*p == '"') out += '"'; out += *p; }
    out += '"';
}

// v11.6：段序号 1:1 认领。
//   行 A 认领「A 时刻之后最早的一段未用音频」，行 B 只能拿更晚的一段——顺序天然对齐。
//   允许 300ms 的提前量（引擎可能先读后报字幕）。
static bool PendingAudio(long long lineTick, char* out, size_t outSz,
                         unsigned long long* segSeq, long long* segTick)
{
    if (outSz) out[0] = 0;
    if (segSeq) *segSeq = 0;
    if (segTick) *segTick = 0;
    bool ok = false;
    AcquireSRWLockExclusive(&g_ls0Lock);
    for (int i = 0; i < g_lsSegCount; ++i)
    {
        LsSeg& s = g_lsSeg[i];
        if (s.used || !s.file[0]) continue;
        if (s.tick < lineTick - 300) continue;          // 早于本行太多 → 属于前一行
        if (s.tick > lineTick + 1500) break;            // 还没到 → 继续等（Flush 超时兜底）
        s.used = true;
        const char* base = s.file;
        for (const char* p = s.file; *p; ++p)
            if (*p == '\\' || *p == '/') base = p + 1;
        _snprintf_s(out, outSz, _TRUNCATE, "%s+%llu", base, s.off);
        if (segSeq) *segSeq = s.seq;
        if (segTick) *segTick = s.tick;
        ok = true;
        break;
    }
    ReleaseSRWLockExclusive(&g_ls0Lock);
    return ok;
}

static long long g_dumpT0 = 0;   // dump 起始时刻（t_ms / audio_ms 的相对基准）

// v11.6 新列：t_ms（字幕行时刻）、audio_ms（认领到的音频段时刻）、src（node/sndreq/unknown）
static bool WriteRowLocked(uint32_t id, const std::wstring& text, const char* type,
                           const char* audio, long long lineTick, long long audioTick,
                           const char* src)
{
    std::string line;
    line.reserve(text.size() * 3 + 96);
    line += std::to_string((unsigned)id);
    line += ',';
    CsvAppend(line, text);
    line += ',';
    line += (type && type[0]) ? type : "unknown";
    line += ',';
    CsvAppendA(line, (audio && audio[0]) ? audio : "(NULL)");
    line += ',';
    line += std::to_string((long long)(lineTick - g_dumpT0));
    line += ',';
    if (audioTick > 0 && audio) line += std::to_string((long long)(audioTick - g_dumpT0));
    line += ',';
    line += (src && src[0]) ? src : "unknown";
    line += "\r\n";

    bool wrote = false;
    DWORD err = 0;
    HANDLE h = CreateFileW(g_dumpPath.c_str(), FILE_APPEND_DATA, FILE_SHARE_READ,
                           nullptr, OPEN_ALWAYS, 0, nullptr);
    if (h != INVALID_HANDLE_VALUE)
    {
        DWORD wr = 0;
        wrote = WriteFile(h, line.data(), (DWORD)line.size(), &wr, nullptr) != FALSE;
        if (!wrote) err = GetLastError();
        CloseHandle(h);
    }
    else err = GetLastError();
    if (!wrote)
    {
        static LONG nFail = 0;
        if (InterlockedIncrement(&nFail) <= 3)
            Log("[DUMP] write fail err=%u path=%ls\n", err, g_dumpPath.c_str());
    }
    return wrote;
}

// 落盘队首。force=false 时若还没有 LS0 读且未超时，保留不动（返回 false）。
static bool FlushOneLocked(bool force)
{
    if (g_dumpPendCount <= 0) return false;
    DumpPending& e = g_dumpPending[g_dumpPendHead];
    long long now = (long long)GetTickCount64();
    char audio[256] = {0};
    unsigned long long segSeq = 0;
    long long audioTick = 0;
    bool hasAudio = PendingAudio(e.tick, audio, sizeof(audio), &segSeq, &audioTick);
    if (!hasAudio && !force && now - e.tick < 1500) return false;   // 再等等 LS0 读

    WriteRowLocked(e.id, e.text, e.type, hasAudio ? audio : "", e.tick, hasAudio ? audioTick : 0, e.src);
    g_dumpPendHead = (g_dumpPendHead + 1) % DUMP_PENDING_MAX;
    --g_dumpPendCount;
    return true;
}

static void DumpInit()
{
    if (g_dumpLockInit) return;
    InitializeCriticalSection(&g_dumpLock);
    g_dumpLockInit = true;
    g_dumpEnabled = g_cfg.debugDump;
    if (!g_dumpEnabled) { Log("[DUMP] disabled by yaml (debug=false)\n"); return; }

    // v1.3.0：固定 dump\dump.csv，每次启动清空重写（不再 dump_N 递增）
    g_dumpPath = DumpDirW() + L"\\dump.csv";
    g_dumpT0 = (long long)GetTickCount64();

    HANDLE h = CreateFileW(g_dumpPath.c_str(), GENERIC_WRITE, FILE_SHARE_READ,
                           nullptr, CREATE_ALWAYS, 0, nullptr);
    if (h != INVALID_HANDLE_VALUE)
    {
        static const char hdr[] = "\xEF\xBB\xBF" "id,text,type,audio,t_ms,audio_ms,src\r\n";
        DWORD wr = 0;
        WriteFile(h, hdr, (DWORD)(sizeof(hdr) - 1), &wr, nullptr);
        CloseHandle(h);
    }
    else Log("[DUMP] create fail err=%u path=%ls\n", GetLastError(), g_dumpPath.c_str());
    Log("[DUMP] %ls (debug=1)\n", g_dumpPath.c_str());
}

// 一行：<id>,<文本>,<talk|speech>,<LS0+偏移 或 (NULL)>,<t_ms>,<audio_ms>,<src>
static void DumpLine(uint32_t id, const std::wstring& text, const char* type,
                     const char* src)
{
    if (!g_dumpEnabled || !g_dumpLockInit) return;
    int rank = text.empty() ? 1 : 2;

    EnterCriticalSection(&g_dumpLock);
    int prev = g_dumpState.count(id) ? g_dumpState[id] : 0;
    if (rank <= prev)          // 已写过/已排队同等级 → 不重复
    {
        LeaveCriticalSection(&g_dumpLock);
        return;
    }
    g_dumpState[id] = rank;    // 排队即占位，防同一 ID 重复排队

    if (text.empty())
    {
        WriteRowLocked(id, text, type, "", (long long)GetTickCount64(), 0, src);
    }
    else
    {
        // 队列满 → 队首强制落盘（宁可有音频缺失，也不能丢行）
        if (g_dumpPendCount >= DUMP_PENDING_MAX) FlushOneLocked(true);
        int slot = (g_dumpPendHead + g_dumpPendCount) % DUMP_PENDING_MAX;
        g_dumpPending[slot].id = id;
        g_dumpPending[slot].text = text;
        g_dumpPending[slot].type = type;
        g_dumpPending[slot].src = src;
        g_dumpPending[slot].tick = (long long)GetTickCount64();
        ++g_dumpPendCount;
    }
    LeaveCriticalSection(&g_dumpLock);
}

// Present 每帧调用：队列里 LS0 读到了就落盘；等 1.5s 仍没有就写 (NULL)
static void DumpTick()
{
    if (!g_dumpEnabled || !g_dumpLockInit) return;
    EnterCriticalSection(&g_dumpLock);
    while (FlushOneLocked(false)) { }
    LeaveCriticalSection(&g_dumpLock);
}

// 每帧检查挂起项（Present 里调用）：要么当前已到期，要么已过最短可见时长
static void PumpPending(long long now)
{
    if (!g_pendOn) return;
    if (now - g_pendAt > SUB_PEND_TTL_MS)
    {
        g_pendOn = false;
        Log("[FEED] drop stale id=%u (挂起 %dms)\n", g_pendId, (int)(now - g_pendAt));
        return;
    }
    bool expired = g_text.empty() || g_start_ms <= 0
                   || (now >= g_start_ms && (now - g_start_ms) >= g_dur_ms);
    bool minElapsed = g_start_ms > 0 && now >= g_start_ms
                      && (now - g_start_ms) >= SUB_MIN_MS;
    if (!expired && !minElapsed) return;
    if (!expired && g_pendText == g_text) { g_pendOn = false; return; }  // 换上同样的字没意义
    uint32_t id = g_pendId; std::wstring t = g_pendText; bool fb = g_pendFb;
    const char* type = g_pendType;
    const char* src = g_pendSrc;
    long long dur = g_pendDur > 0 ? g_pendDur : SubDurMs(t, 0);
    g_pendOn = false;
    ApplySubtitle(id, t, dur, true, fb, type, src);
}

static void DemoPush()
{
#if DEMO_SUBTITLE_ID
    auto it = g_subs.find(DEMO_SUBTITLE_ID);
    if (it != g_subs.end())
        PushText(DEMO_SUBTITLE_ID, it->second, (long long)DEMO_DURATION_MS, false, false);
    else
        PushText(DEMO_SUBTITLE_ID, std::wstring(DEMO_FALLBACK), (long long)DEMO_DURATION_MS, false, false);
#endif
}

// ---------- 字体（字号随窗口高度缩放）----------
// 字体文件 / 480p 字号来自 SC1Subtitle.yaml（缺省 ChangBanDianSong-16-SC / 16）。
// 目标：size px @ 480 高（韩版 640x480 画布上的字幕规格），窗口变大时等比放大；
// 【吸附到 size 的整数倍】——像素字体只有在设计尺寸的整数倍下才锐利。
// （若换成非该设计尺寸的字体，请把 size 填成字体的设计字号。）
#define SUB_FONT_BASE_H   480

static HFONT g_font   = nullptr;
static int   g_fontPx = 0;          // 当前字体实际像素高（0 = 未建）

static int SubFontPx(int scrW, int scrH)
{
    // 相对窗口大小：取「宽度系数 / 高度系数」的较小者（16:9/4:3 与高度等价，
    // 超宽屏不会被宽度放大），再吸附到 base 的整数倍保持像素字体锐利。
    int base = g_cfg.sizePx > 0 ? g_cfg.sizePx : 16;
    double sx = (scrW > 0) ? (double)scrW / 640.0 : 1.0;
    double sy = (scrH > 0) ? (double)scrH / 480.0 : 1.0;
    double scale = sx < sy ? sx : sy;
    double want = (double)base * scale;
    int k = (int)(want / base + 0.5);                    // 吸附到 base 的整数倍
    if (k < 1) k = 1;
    int px = base * k;
    if (px < 6)  px = 6;
    if (px > 256) px = 256;
    return px;
}

static void LoadPrivateFont()
{
    static bool done = false;
    if (done) return;
    done = true;

    std::wstring self = SelfDir();
    // 1) YAML 指定的字体（同目录）；2) 缺省文件名的常规位置
    std::wstring cand[6] = {
        g_cfg.fontPath,
        g_cfg.dir + L"\\" + FONT_FILE_DEFAULT,
        self + L"\\" + FONT_FILE_DEFAULT,
        self + L"\\SC1Subtitle\\" + FONT_FILE_DEFAULT,
        self + L"\\..\\localization\\" + FONT_FILE_DEFAULT,
        self + L"\\SC1Subtitle\\ChangBanDianSong 16 SC.ttf",
    };
    int added = 0;
    for (auto& p : cand)
    {
        if (p.empty() || GetFileAttributesW(p.c_str()) == INVALID_FILE_ATTRIBUTES) continue;
        added += AddFontResourceExW(p.c_str(), FR_PRIVATE, 0);
        Log("[FNT] ttf file found: %ls (added=%d)\n", p.c_str(), added);
        if (added > 0) break;
    }
    if (added == 0) Log("[FNT] ttf not found, fallback to installed font\n");
}

static bool EnsureFont(int px)
{
    if (g_font && g_fontPx == px) return true;
    if (g_font) { DeleteObject(g_font); g_font = nullptr; g_fontPx = 0; }
    LoadPrivateFont();

    LOGFONTW lf = {0};
    lf.lfHeight = -px;                  // 负值 = 字符高度
    lf.lfWeight = FW_NORMAL;
    lf.lfCharSet = GB2312_CHARSET;      // 中文
    lf.lfOutPrecision = OUT_TT_PRECIS;
    lf.lfQuality = ANTIALIASED_QUALITY;
    lf.lfPitchAndFamily = DEFAULT_PITCH | FF_DONTCARE;

    const wchar_t* faces[3] = {
        g_cfg.face.empty() ? FONT_FACE_DEFAULT : g_cfg.face.c_str(),
        FONT_FACE_DEFAULT,
        FONT_FACE_CN_DEFAULT,
    };
    for (int i = 0; i < 3 && !g_font; ++i)
    {
        if (!faces[i] || !faces[i][0]) continue;
        if (i > 0 && !lstrcmpiW(faces[i], faces[0])) continue;   // 去重
        lstrcpynW(lf.lfFaceName, faces[i], LF_FACESIZE);
        g_font = CreateFontIndirectW(&lf);
    }
    if (g_font)
    {
        g_fontPx = px;
        // 用 GetTextFace 证实 GDI 实际选中的字面名（防止静默回落到别的字体）
        LOGFONTW got = {0};
        if (GetObjectW(g_font, sizeof(got), &got))
            Log("[FNT] font+ %ls %dpx (resolved: %ls)\n", lf.lfFaceName, px, got.lfFaceName);
        else
            Log("[FNT] font+ %ls %dpx\n", lf.lfFaceName, px);
        return true;
    }
    Log("[FNT] CreateFontIndirect fail\n");
    return false;
}

// ---------- GDI 烘字 → D3D 纹理 ----------
static HDC     g_mdc    = nullptr;
static HBITMAP g_bmp    = nullptr;
static HBITMAP g_oldBmp = nullptr;
static void*   g_bits   = nullptr;
static int     g_dibW   = 0, g_dibH = 0;

static void* g_dev    = nullptr;   // 当前 device（用于失效旧纹理）
static void* g_tex    = nullptr;
static int   g_texW   = 0, g_texH = 0;   // 纹理分配尺寸（2 的幂）
static int   g_texUW  = 0, g_texUH = 0;  // 实际内容尺寸（UV 按这个比例取）
static std::wstring g_texText;

static int NextPow2(int v)
{
    int p = 1;
    while (p < v) p <<= 1;
    return p;
}

// 把「黑底白字」DIB 转成 A8R8G8B8：
//   底色（黑）→ A=g_bgAlpha（由 YAML 的 background_transparency 换算，75% 透明 → 约 64）；
//   字形（白）→ A=255（不透明）。
//   按亮度插值，抗锯齿边缘自然过渡。RGB 保持 DIB 原值（黑底/白字）。
#define SUB_FG_ALPHA   255     // 字不透明

static void DibToArgb(int w, int h, const void* bits, int pitch, void* dst, int dpitch)
{
    const int bgA = g_bgAlpha;
    for (int y = 0; y < h; ++y)
    {
        const uint32_t* s = (const uint32_t*)((const char*)bits + (size_t)y * pitch);
        uint32_t* d = (uint32_t*)((char*)dst + (size_t)y * dpitch);
        for (int x = 0; x < w; ++x)
        {
            uint32_t v = s[x];
            uint32_t r = (v >> 16) & 0xFF, g = (v >> 8) & 0xFF, b = v & 0xFF;
            uint32_t lum = r > g ? (r > b ? r : b) : (g > b ? g : b);   // 0=底, 255=字
            uint32_t a = (uint32_t)bgA + (lum * (SUB_FG_ALPHA - bgA)) / 255;
            d[x] = (a << 24) | (v & 0x00FFFFFFu);
        }
    }
}

static bool EnsureDib(int w, int h)
{
    if (g_mdc && g_bmp && g_dibW == w && g_dibH == h) return true;

    // 先删 DC 再删位图：位图若仍被 DC 选中，DeleteObject 会失败并泄漏
    if (g_mdc) { if (g_oldBmp) SelectObject(g_mdc, g_oldBmp); DeleteDC(g_mdc); g_mdc = nullptr; }
    if (g_bmp) { DeleteObject(g_bmp); g_bmp = nullptr; }
    g_bits = nullptr; g_oldBmp = nullptr; g_dibW = g_dibH = 0;

    g_mdc = CreateCompatibleDC(nullptr);
    if (!g_mdc) { Log("[DIB] CreateCompatibleDC fail\n"); return false; }

    BITMAPINFO bi = {0};
    bi.bmiHeader.biSize        = sizeof(BITMAPINFOHEADER);
    bi.bmiHeader.biWidth       = w;
    bi.bmiHeader.biHeight      = -h;              // top-down
    bi.bmiHeader.biPlanes      = 1;
    bi.bmiHeader.biBitCount    = 32;
    bi.bmiHeader.biCompression = BI_RGB;
    void* bits = nullptr;
    g_bmp = CreateDIBSection(g_mdc, &bi, DIB_RGB_COLORS, &bits, nullptr, 0);
    if (!g_bmp) { Log("[DIB] CreateDIBSection fail\n"); return false; }
    g_oldBmp = (HBITMAP)SelectObject(g_mdc, g_bmp);
    g_bits = bits; g_dibW = w; g_dibH = h;
    return true;
}

static int g_texPx = 0;      // 烘焙该纹理时用的字号（窗口变化要重建）
static int g_texScrW = 0;    // 烘焙该纹理时的屏幕宽（换行结果与它有关）
static int g_texLastLineTop = 0;   // 最后一行文字在纹理内的 y（DrawSubtitle 用它贴住 440/480）
static std::vector<std::wstring> g_lines;

// 中文标点不能出现在行首（简单禁则）：宁可让这一行多一个字符，也不把标点甩到下一行
static bool IsNoStartChar(wchar_t c)
{
    switch (c)
    {
    case L'\xFF0C': case L'\x3002': case L'\x3001': case L'\xFF1B': case L'\xFF1A':
    case L'\xFF01': case L'\xFF1F': case L'\xFF09': case L'\x300B': case L'\x300D':
    case L'\x300F': case L'\x201D': case L'\x2019': case L'\x2026': case L'\x2014':
    case L',': case L'.': case L';': case L':': case L'!': case L'?': case L')': case L']':
        return true;
    }
    return false;
}

static std::wstring TrimRightW(const std::wstring& s)
{
    size_t e = s.find_last_not_of(L" \t");
    return (e == std::wstring::npos) ? std::wstring() : s.substr(0, e + 1);
}

// 按 maxW 像素宽度换行（中文逐字断；英文优先在空格断；`\n` 与字面量 `\n` 强制换行）
static void WrapText(HDC dc, const std::wstring& text, int maxW,
                     std::vector<std::wstring>& out, int* linePitch, int* lineTextH)
{
    out.clear();
    TEXTMETRICW tm = {0};
    GetTextMetricsW(dc, &tm);
    int th = tm.tmHeight > 0 ? tm.tmHeight : 16;
    int pitch = (int)((double)th * g_cfg.lineHeight + 0.5);   // 行高倍数（YAML line_height，默认 1.2）
    if (pitch < th) pitch = th;
    if (lineTextH) *lineTextH = th;
    if (linePitch) *linePitch = pitch;

    auto widthOf = [&](const std::wstring& s) -> int
    {
        if (s.empty()) return 0;
        SIZE z = {0, 0};
        GetTextExtentPoint32W(dc, s.c_str(), (int)s.size(), &z);
        return z.cx;
    };

    std::wstring cur;
    size_t i = 0;
    while (i < text.size())
    {
        wchar_t c = text[i];
        if (c == L'\r') { ++i; continue; }
        if (c == L'\n' || (c == L'\\' && i + 1 < text.size() && text[i + 1] == L'n'))
        {
            out.push_back(TrimRightW(cur));
            cur.clear();
            i += (c == L'\n') ? 1 : 2;
            continue;
        }
        if (cur.empty() && (c == L' ' || c == L'\t')) { ++i; continue; }   // 行首空白吞掉

        std::wstring cand = cur;
        cand.push_back(c);
        if (widthOf(cand) <= maxW || cur.empty() || IsNoStartChar(c))
        {
            cur.swap(cand);
            ++i;
            continue;
        }

        // 需要断行：英文优先断在最后一个空格，中文直接断在当前字前
        size_t br = cur.find_last_of(L" \t");
        if (br != std::wstring::npos && br > 0 && br + 1 < cur.size())
        {
            out.push_back(cur.substr(0, br));
            std::wstring rest = cur.substr(br + 1);
            rest.push_back(c);
            cur.swap(rest);
        }
        else
        {
            out.push_back(TrimRightW(cur));
            cur.clear();
            cur.push_back(c);
        }
        ++i;
    }
    if (!cur.empty()) out.push_back(TrimRightW(cur));
    if (out.empty()) out.push_back(L"");
}

static bool BuildTexture(void* dev, int scrW, int scrH)
{
    int px = SubFontPx(scrW, scrH);
    if (!EnsureFont(px)) return false;

    // 同一句 + 同一字号 + 同一屏幕宽只烘一次（每帧重排 GDI + 重传纹理纯属浪费）
    if (g_dirty.exchange(false)) g_texText.clear();
    if (g_tex && g_texText == g_text && g_texW > 0 && g_texPx == px && g_texScrW == scrW)
        return true;

    // 量文字/换行：用屏幕 DC（不选中任何资源），避免随后的 EnsureDib 重建设备 DC
    HDC measure = GetDC(nullptr);
    if (!measure) { Log("[TEX] GetDC failed\n"); return false; }
    HFONT oldF = (HFONT)SelectObject(measure, g_font);

    // 黑底四周留白（纯视觉，让黑框像一条字幕条而不是紧贴字形）；随字号缩放
    const int PAD_X = px / 2 + 2, PAD_Y = px / 6 + 2;
    // 字幕框：左右各留窗口 10%，最多占 80%（v11.4 用户口径；防触边）
    int boxW = scrW > 0 ? (scrW * 80) / 100 : 512;
    int margin = px;
    int maxTextW = boxW - margin * 2;
    if (maxTextW < px * 4) maxTextW = px * 4;      // 极端小窗口也不至于一字一行
    // 纹理硬上限 2048：内容宽度必须留出左右留白，否则 tw>texW 会越界写纹理
    int maxContentW = 2048 - PAD_X * 2;
    if (maxTextW > maxContentW) maxTextW = maxContentW;

    int linePitch = 0, lineTextH = 0;
    WrapText(measure, g_text, maxTextW, g_lines, &linePitch, &lineTextH);

    std::vector<int> lineW;
    int maxLineW = 0;
    for (auto& ln : g_lines)
    {
        SIZE z = {0, 0};
        if (!ln.empty()) GetTextExtentPoint32W(measure, ln.c_str(), (int)ln.size(), &z);
        lineW.push_back(z.cx);
        if (z.cx > maxLineW) maxLineW = z.cx;
    }
    SelectObject(measure, oldF);
    ReleaseDC(nullptr, measure);

    int nLines = (int)g_lines.size();
    if (nLines < 1) nLines = 1;
    int tw = maxLineW + PAD_X * 2;
    int th = (nLines - 1) * linePitch + lineTextH + PAD_Y * 2;
    if (tw < 8) tw = 8;
    if (th < 8) th = 8;
    if (scrW > 0 && tw > scrW) tw = scrW;
    if (scrH > 0 && th > scrH) th = scrH;
    g_texLastLineTop = PAD_Y + (nLines - 1) * linePitch;

    // D3D8 有设备要求纹理尺寸为 2 的幂（D3DPTEXTURECAPS_POW2）→ 分配用 NextPow2，内容只占左上角，
    // 采样时按 tw/g_texW、th/g_texH 缩 UV
    int texW = NextPow2(tw), texH = NextPow2(th);
    if (texW > 2048) texW = 2048;
    if (texH > 1024) texH = 1024;

    if (!EnsureDib(tw, th)) return false;

    // 黑底白字：逐行居中
    RECT rc = {0, 0, tw, th};
    FillRect(g_mdc, &rc, (HBRUSH)GetStockObject(BLACK_BRUSH));
    SelectObject(g_mdc, g_font);
    SetBkMode(g_mdc, TRANSPARENT);
    SetTextColor(g_mdc, RGB(255, 255, 255));
    SetTextAlign(g_mdc, TA_TOP | TA_LEFT);
    GdiFlush();
    for (int i = 0; i < (int)g_lines.size(); ++i)
    {
        int lx = (tw - lineW[i]) / 2;
        if (lx < PAD_X) lx = PAD_X;
        TextOutW(g_mdc, lx, PAD_Y + i * linePitch,
                 g_lines[i].c_str(), (int)g_lines[i].size());
    }
    GdiFlush();

    // 建/重建纹理
    if (g_tex && (g_texW != texW || g_texH != texH))
    {
        T_Release(g_tex); g_tex = nullptr; g_texW = g_texH = 0;
    }
    if (!g_tex)
    {
        void* t = nullptr;
        HRESULT hr = D_CreateTexture(dev, (UINT)texW, (UINT)texH, 1, 0, FMT_A8R8G8B8, POOL_MANAGED, &t);
        if (FAILED(hr) || !t) { Log("[TEX] CreateTexture fail hr=%08X w=%d h=%d\n", (unsigned)hr, texW, texH); return false; }
        g_tex = t; g_texW = texW; g_texH = texH;
    }

    D3LOCKED_RECT lr = {0, nullptr};
    HRESULT hl = T_LockRect(g_tex, 0, &lr, nullptr, 0);
    if (FAILED(hl) || !lr.pBits) { Log("[TEX] LockRect fail hr=%08X\n", (unsigned)hl); return false; }
    // 先把整张纹理清零：内容只占左上角，线性采样在边界会读到邻居像素
    ZeroMemory(lr.pBits, (size_t)lr.Pitch * (size_t)g_texH);
    DibToArgb(tw, th, g_bits, g_dibW * 4, lr.pBits, lr.Pitch);
    T_UnlockRect(g_tex, 0);

    g_texUW = tw; g_texUH = th;
    g_texText = g_text;
    g_texPx = px;
    g_texScrW = scrW;
    static int n = 0;
    if (n++ < 8) Log("[TEX] built %dx%d (tex %dx%d) px=%d lines=%d len=%d scr=%dx%d\n",
                     tw, th, g_texW, g_texH, px, (int)g_lines.size(), (int)g_text.size(), scrW, scrH);
    return true;
}

// 顶点：XYZRHW + DIFFUSE + TEX1
struct Vtx { float x, y, z, rhw; DWORD color; float u, v; };

static bool DrawSubtitle(void* dev, int scrW, int scrH)
{
    if (!BuildTexture(dev, scrW, scrH)) return false;

    int cw = g_texUW > 0 ? g_texUW : g_texW;   // 内容尺寸（纹理左上角）
    int ch = g_texUH > 0 ? g_texUH : g_texH;
    // UV 上限 = 内容占比（纹理是 2 的幂，内容只占左上角）
    float uMax = g_texW > 0 ? (float)cw / (float)g_texW : 1.0f;
    float vMax = g_texH > 0 ? (float)ch / (float)g_texH : 1.0f;

    // 位置照韩版：640x480 画布里的 SetPos(320,440) → X 居中、Y = 440/480 = 91.67%。
    // 多行时**最后一行**仍贴在 440/480 这个位置，其余行向上长（不会掉出屏幕）。
    int x = (scrW - cw) / 2;
    int y = (int)((float)scrH * (440.0f / 480.0f)) - g_texLastLineTop;
    if (y + ch > scrH) y = scrH - ch;
    if (y < 0) y = 0;

    DWORD white = 0xFFFFFFFFu;
    Vtx v[4] = {
        { (float)x,          (float)y,          0, 1, white, 0.0f, 0.0f },
        { (float)(x + cw),   (float)y,          0, 1, white, uMax, 0.0f },
        { (float)x,          (float)(y + ch),   0, 1, white, 0.0f, vMax },
        { (float)(x + cw),   (float)(y + ch),   0, 1, white, uMax, vMax },
    };

    // ================= 保存现场（不还原 = 游戏 Z-buffer 被永久关掉 → 穿墙看房间）=================
    DWORD oldRS[RS_COUNT];
    for (int i = 0; i < RS_COUNT; ++i) { oldRS[i] = 0; D_GetRenderState(dev, kRSList[i], &oldRS[i]); }
    DWORD oldTSS[TSS_COUNT];
    for (int i = 0; i < TSS_COUNT; ++i) { oldTSS[i] = 0; D_GetTextureStageState(dev, 0, kTSSList[i], &oldTSS[i]); }
    void* oldTex = nullptr;  D_GetTexture(dev, 0, &oldTex);
    DWORD oldVS = 0, oldPS = 0;
    D_GetVertexShader(dev, &oldVS);
    D_GetPixelShader(dev, &oldPS);

    bool began = SUCCEEDED(D_BeginScene(dev));

    // 设定本插件需要的状态
    D_SetRenderState(dev, RS_ZENABLE,          ZB_FALSE);
    D_SetRenderState(dev, RS_ZWRITEENABLE,     0);
    D_SetRenderState(dev, RS_CULLMODE,         CULL_NONE);
    D_SetRenderState(dev, RS_LIGHTING,         0);
    D_SetRenderState(dev, RS_FOGENABLE,        0);
    D_SetRenderState(dev, RS_CLIPPING,         0);
    D_SetRenderState(dev, RS_STENCILENABLE,    0);
    D_SetRenderState(dev, RS_ALPHABLENDENABLE, 1);
    D_SetRenderState(dev, RS_SRCBLEND,         BLEND_SRCALPHA);
    D_SetRenderState(dev, RS_DESTBLEND,        BLEND_INVSRCALPHA);
    D_SetRenderState(dev, RS_ALPHATESTENABLE,  0);

    D_SetTextureStageState(dev, 0, TSS_COLOROP,   TOP_MODULATE);
    D_SetTextureStageState(dev, 0, TSS_COLORARG1, TA_TEXTURE);
    D_SetTextureStageState(dev, 0, TSS_COLORARG2, TA_DIFFUSE);
    D_SetTextureStageState(dev, 0, TSS_ALPHAOP,   TOP_MODULATE);
    D_SetTextureStageState(dev, 0, TSS_ALPHAARG1, TA_TEXTURE);
    D_SetTextureStageState(dev, 0, TSS_ALPHAARG2, TA_DIFFUSE);
    D_SetTextureStageState(dev, 0, TSS_ADDRESSU,  TADDR_CLAMP);
    D_SetTextureStageState(dev, 0, TSS_ADDRESSV,  TADDR_CLAMP);
    // 像素字体：用 POINT（最近邻）采样保住字形锐利，线性过滤会把笔画糊开
    D_SetTextureStageState(dev, 0, TSS_MAGFILTER, TEXF_POINT);
    D_SetTextureStageState(dev, 0, TSS_MINFILTER, TEXF_POINT);
    D_SetTextureStageState(dev, 0, TSS_MIPFILTER, TEXF_NONE);

    D_SetPixelShader(dev, 0);
    D_SetVertexShader(dev, FVF_XYZRHW_DIFFUSE_TEX1);   // D3D8：设 FVF 就是 SetVertexShader
    D_SetTexture(dev, 0, g_tex);
    HRESULT hr = D_DrawPrimitiveUP(dev, PT_TRIANGLESTRIP, 2, v, sizeof(Vtx));

    if (began) D_EndScene(dev);

    // ================= 还原现场 =================
    D_SetTexture(dev, 0, oldTex);
    if (oldTex) ((ULONG(__stdcall*)(void*))D3Vt(oldTex)[2])(oldTex);   // GetTexture 加了引用，补一次 Release
    D_SetVertexShader(dev, oldVS);
    D_SetPixelShader(dev, oldPS);
    for (int i = 0; i < RS_COUNT; ++i)  D_SetRenderState(dev, kRSList[i], oldRS[i]);
    for (int i = 0; i < TSS_COUNT; ++i) D_SetTextureStageState(dev, 0, kTSSList[i], oldTSS[i]);

    static int n = 0;
    if (n++ < 3) Log("[DRAW] ok hr=%08X x=%d y=%d w=%d h=%d scr=%dx%d vs=%08X ps=%08X\n",
                     (unsigned)hr, x, y, g_texW, g_texH, scrW, scrH, (unsigned)oldVS, (unsigned)oldPS);
    return SUCCEEDED(hr);
}

// ---------- 前向声明 ----------
static void EnsureEchelonProbes();
static void EnsureSndHook();
static bool DrawSubtitle(void* dev, int scrW, int scrH);

// SEH 兜底：任何异常都不许冒泡到游戏（钩子里的异常会直接 GPF 掉整个进程）。
// 放在无析构对象的薄包装里，避免 __try 与 C++ 展开冲突（C2712）。
static void DrainNodeEvents();     // 定义在采样节点钩子一节（文件后半）

static bool DrawSubtitleGuarded(void* dev, int scrW, int scrH)
{
    __try
    {
        return DrawSubtitle(dev, scrW, scrH);
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
        Log("[DRAW] SEH caught code=%08X\n", GetExceptionCode());
        return false;
    }
}

// ---------- Present hook（v11.8 重构：设备状态/屏幕尺寸/帧工作拆开 + SEH 兜底）----------
typedef void(__thiscall* PFN_Present)(void* self, void* viewport);
static PFN_Present g_origPresent = nullptr;
static void* g_presentAddr = nullptr;
static volatile LONG g_sehCount = 0;    // 本进程内被 SEH 拦下的异常次数

// 最小化丢弃：**只清指针，不碰 std::wstring，也不 Release**。
//   - 设备可能已销毁：对已释放设备调 Release 本身就会 GPF；
//   - SEH 兜底路径不能碰 C++ 对象：异常可能正发生在 g_texText 内部。
// 泄漏的只是一张纹理（每次设备重建最多一张），换稳定性。
static void DropTexturePtrOnly()
{
    g_tex = nullptr;
    g_texW = g_texH = g_texUW = g_texUH = 0;
    g_texPx = 0;
    g_texScrW = 0;
}

static void InvalidateTexture(const char* why)
{
    DropTexturePtrOnly();
    g_texText.clear();
    Log("[DEV] texture dropped (%s)\n", why ? why : "");
}

// 薄函数：设备对象若已释放，TestCooperativeLevel 会抛 AV，这里拦住并按「不可用」处理
static bool DeviceUsable(void* dev)
{
    __try
    {
        if (!dev) return false;
        HRESULT hr = D_TestCoop(dev);
        if (hr == D3DERR_DEVICELOST || hr == D3DERR_DEVICENOTRESET) return false;
        return true;   // D3DERR_INVALIDCALL 之类不拦，交给绘制路径的 SEH
    }
    __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}

// 屏幕尺寸：先读 UD3DRenderDevice 的 +0x46B0/+0x46B4，非法再用后台缓冲描述
static void PickScreenSize(void* self, void* dev, int* pw, int* ph)
{
    int w = 0, h = 0;
    // Mok 的 .mok 用 this+0x46B0 / +0x46B4 当屏幕宽高（与 Present 同源结构）
    // Steam 的 D3DDrv.dll 与 POL 的 md5 相同，偏移可确定复用；仍加合法性钳制
    if (self)
    {
        w = (int)*(uint32_t*)((char*)self + 0x46B0);
        h = (int)*(uint32_t*)((char*)self + 0x46B4);
        if (!(w > 0 && w <= 4096 && h > 0 && h <= 4096)) { w = 0; h = 0; }
    }
    if ((w <= 0 || h <= 0) && dev)
    {
        void* bb = nullptr;
        if (SUCCEEDED(D_GetBackBuffer(dev, &bb)) && bb)
        {
            D3SURF_DESC8 d8;
            if (SUCCEEDED(S_GetDesc(bb, &d8))) { w = (int)d8.Width; h = (int)d8.Height; }
            S_Release(bb);
        }
    }
    *pw = w; *ph = h;
}

// 每帧：心跳 → 装钩子 → 消费节点事件 → 挂起/落盘 → 到期清理 → 设备检查 → 绘制
static void RenderFrame(void* self)
{
    long long now = (long long)GetTickCount64();
    static long long lastBeat = 0;
    if (now - lastBeat > 2000)
    {
        lastBeat = now;
        // demo 只在还没收到过真实字幕时兜底，否则会把真实字幕顶掉
        if (g_text.empty() && !g_realSeen)
        {
#if DEMO_SUBTITLE_ID
            DemoPush();
#endif
        }
        Log("[PRES] text=%d len=%d px=%d real=%d\n",
            (int)!g_text.empty(), (int)g_text.size(), g_fontPx, (int)g_realSeen.load());
    }
    EnsureCrashHandler();       // 崩溃抓取（正常帧里加载 dbghelp）
    EnsureEchelonProbes();
    EnsureSndHook();
    EnsureIatHooks();           // debug 开启时：给 SND/Core 的 IAT 打 LS0 读追踪
    DrainNodeEvents();          // 采样节点事件（SND 线程产物）→ 主线程投喂
    PumpPending(now);           // 挂起的下一条：当前到点/够时长就换上
    DumpTick();                 // dump 挂起行：LS0 读到了/超时就落盘

    if (g_text.empty()) return;
    // v1.5.0：音频段还在读就一直延长显示时长（长句不再被“按字数估算”的上限截断）
    if (g_durSegSeq == 0) g_durSegSeq = ClaimDurationSeg(g_start_ms);
    if (g_durSegSeq)
    {
        unsigned long long bytes = LsSegLenBySeq(g_durSegSeq);
        if (bytes > 0)
        {
            long long want = (long long)(bytes / 8) + g_cfg.lingerMs;   // 8000 B/s
            if (want > g_dur_ms && want <= SUB_DUR_MAX_MS) g_dur_ms = want;
        }
    }
    if (now - g_start_ms >= g_dur_ms || now < g_start_ms) { g_text.clear(); return; }

    void* dev = self ? *(void**)((char*)self + 0x4684) : nullptr;
    if (!dev) return;
    if (dev != g_dev)                       // 设备对象换了 → 旧纹理一律作废
    {
        InvalidateTexture("new device");
        g_dev = dev;
        Log("[DEV] new device %p\n", dev);
    }
    if (!DeviceUsable(dev)) { DropTexturePtrOnly(); return; }   // 丢失/待复位：本帧不画

    int scrW = 0, scrH = 0;
    PickScreenSize(self, dev, &scrW, &scrH);
    if (scrW > 0 && scrH > 0) DrawSubtitleGuarded(dev, scrW, scrH);
}

// 只有 POD 的薄包装：所有 C++ 对象都在 RenderFrame 里，这里只负责拦异常
static void RenderFrameGuarded(void* self)
{
    __try { RenderFrame(self); }
    __except (EXCEPTION_EXECUTE_HANDLER) { InterlockedIncrement(&g_sehCount); }
}

static void __fastcall HookPresent(void* self, void* edxZ, void* viewport)
{
    (void)edxZ;
    RenderFrameGuarded(self);               // 我们的代码有 SEH 兜底，异常不冒到游戏
    LONG n = InterlockedCompareExchange(&g_sehCount, 0, 0);
    if (n)
    {
        static LONG reported = 0;
        if (n != reported)
        {
            reported = n;
            Log("[PRES] SEH caught (total=%ld) -> 纹理作废\n", n);
            DropTexturePtrOnly();           // 只在异常处理之外动状态，避免二次崩溃
        }
    }
    g_origPresent(self, viewport);
}

static void EnsurePresentHook()
{
    if (g_origPresent) return;
    HMODULE mod = GetModuleHandleW(L"D3DDrv.dll");
    if (!mod) return;
    const char* name = "?Present@UD3DRenderDevice@@UAEXPAVUViewport@@@Z";
    void* fn = (void*)GetProcAddress(mod, name);
    if (!fn) { Log("[HKS] Present export not found\n"); return; }
    g_presentAddr = fn;
    if (MH_CreateHook(fn, (void*)HookPresent, (void**)&g_origPresent) != MH_OK)
    { Log("[HKS] MH_CreateHook Present fail\n"); return; }
    MH_EnableHook(fn);              // ← 必须逐个启用（MH_ALL_HOOKS 只在调用当时生效）
    Log("[HKS] Present hooked %p (D3DDrv base %p)\n", fn, (void*)mod);
}

// ---------- 只读安全访问 ----------
static bool SafeReadDword(const void* p, uint32_t* out)
{
    if (!p || ((uintptr_t)p & 3)) return false;
    MEMORY_BASIC_INFORMATION mbi;
    if (VirtualQuery(p, &mbi, sizeof(mbi)) != sizeof(mbi)) return false;
    if (mbi.State != MEM_COMMIT) return false;
    if (mbi.Protect & (PAGE_NOACCESS | PAGE_GUARD)) return false;
    __try { *out = *(const uint32_t*)p; return true; }
    __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}

// ---------- 【字幕 ID 正源 + 呼喝/剧情筛选】SND 声音请求：a2[0] = scene<<16|row ----------
// 依据（工作要点 §40/§41/§56）：
//   SND_fn_lSendSoundRequest 的第 2 参 a1 == 3 表示「立即播放」，
//   第 3 参 a2 指向声音事件对象，其 [0] 就是 场景<<16|行号 = 字幕 ID。
//   （Echelon 的 Speech/Talk 拿到的 USound* 首 dword 是 vtable，不是 ID —— 实测恒为 104E8790。）
//
// 【只抓呼喝，不抓剧情对白】——用户 2026-11-09 定：
//   Speech（剧情对白）游戏左上角有固定显示框，再叠一层是重复显示；
//   只给 NPC 呼喝（Talk）出字幕。
//   判据 = **scene 分组本身**（不用「最近一次 Echelon 调用」——Talk/Speech 紧密交错时
//   时序判据会被剧情覆盖，误杀呼喝；日志实证：scene 0x71/0x72=剧情、0x54/0x56/0x60=呼喝）。
//   分组来源：工作要点 §7d —— 呼喝 0x54/0x56/0x5C/0x5D/0x60/0x61..0x67/0x7E..0x81，
//   剧情 0x3C..0x43/0x47..0x51/0x70..0x8x。
typedef int (__cdecl* PFN_SendSoundRequest)(void*, void*, void*, void*, void*, void*);
static PFN_SendSoundRequest g_origSendReq = nullptr;
static bool g_traceOnlyTalk = false;   // true 时只打日志不投喂（诊断用）

// 【实测时长探针，v10.4】lSendSoundRequest 的返回值就是 SND 请求句柄
// （反汇编 0xD511：命中时 eax=递增的 [0x100635ec]）。拿到句柄后调
// fGetLengthSoundRequest(handle) 即得该声音的**真实秒数**（0xDC80：node[+1c] 经
// 0x7970 换算 ×1/65536）。它与 MAPS.LM0 目录里的 ima_bytes/8000 同源，
// 是把「组头事件(无行号)」还原成「具体是哪一句」的唯一可用信号。
typedef float (__cdecl* PFN_GetLen)(int);
static PFN_GetLen g_pfnGetLen = nullptr;
// fGetLengthSoundEvent 接收「声音事件对象」（不是请求句柄）；a2 可能就是它。
typedef float (__cdecl* PFN_GetLenEvt)(void*);
static PFN_GetLenEvt g_pfnGetLenEvt = nullptr;

// 【真实行号探针 v10.6】——前两条路（payhead / 时长）实机已判死，改走这条：
//   SND_fn_hGetLastSoundEventOfSoundObjectType(type)
//     → 表 [0x100635FC] + type*0x54 + 0x40 = 该声音对象类型**最后一次播放的事件句柄**
//   SND_fn_ulGetEditorIdFromSoundEventHandle(handle) = *(uint32_t*)handle = **editorId**
// 组头事件（row=0/1/2）只是"某个声音组被触发"，真正抽中的子事件才是字幕行。
// 若能拿到它的 editorId（scene<<16|row，row>=3 才在表里），就是**精确行号**。
typedef void*    (__cdecl* PFN_GetLastEvt)(int);
typedef uint32_t (__cdecl* PFN_EdId)(void*);
static PFN_GetLastEvt g_pfnGetLastEvt = nullptr;
static PFN_EdId       g_pfnEdId      = nullptr;
static uintptr_t      g_sndBase      = 0;   // SNDDSound3DDLL_VBR.dll 实际装载基址

// SEH 薄包装（薄函数避免 __try 与 C++ 展开冲突）
static void* SafeGetLastEvt(int type)
{
    __try { return g_pfnGetLastEvt ? g_pfnGetLastEvt(type) : nullptr; }
    __except (EXCEPTION_EXECUTE_HANDLER) { return nullptr; }
}
static uint32_t SafeEdId(void* h)
{
    __try { return g_pfnEdId ? g_pfnEdId(h) : 0; }
    __except (EXCEPTION_EXECUTE_HANDLER) { return 0; }
}

// 枚举所有声音对象类型，找 editorId 落在本 scene 且表里有文本的那一个。
// 返回 0 = 没找到。*pcount 回传类型数量（诊断用）。
static uint32_t FindPlayedEventId(uint32_t scene, uint32_t* pcount)
{
    if (pcount) *pcount = 0;
    if (!g_pfnGetLastEvt || !g_pfnEdId || !g_sndBase) return 0;

    uint32_t cnt = 0;
    // [imagebase+0x635F8] = 声音对象类型数量
    if (!SafeReadDword((const void*)(g_sndBase + 0x635F8), &cnt)) return 0;
    if (pcount) *pcount = cnt;
    if (cnt == 0 || cnt > 64) return 0;     // 未初始化/异常值 → 放弃

    for (uint32_t i = 0; i < cnt; ++i)
    {
        void* h = SafeGetLastEvt((int)i);
        if (!h) continue;
        uint32_t id = SafeEdId(h);
        if ((id >> 16) != scene) continue;   // 只要本 scene
        if (!g_subs.count(id)) continue;     // 表里没有就是 row<3 的组头，跳过
        return id;
    }
    return 0;
}

// SEH 薄包装：这两个导出都是「只读、失败返回 -1.0」，但传错对象仍可能越界解引用。
// 所以一律走 __try，异常直接当「查不到」。（薄函数，避免 __try 与 C++ 展开冲突）
static float SafeGetLen(int handle)
{
    __try { return g_pfnGetLen ? g_pfnGetLen(handle) : -1.0f; }
    __except (EXCEPTION_EXECUTE_HANDLER) { return -1.0f; }
}
static float SafeGetLenEvt(void* obj)
{
    __try { return g_pfnGetLenEvt ? g_pfnGetLenEvt(obj) : -1.0f; }
    __except (EXCEPTION_EXECUTE_HANDLER) { return -1.0f; }
}

// ===== 字幕时长：音频时长 + 滞留（v11.3）=====
// 韩版的做法（EMainHUD.DrawSubTitle + Echelon SubTitleBegin）：
//   native 每帧从 SND tracking 拿到**当前采样**的 id 与 time（time = 该采样长度，秒），
//   SubTitleBegin 把它写进 SubTitleTotalTime；字幕按这个时长轮播/结束，采样结束即清。
//   即：**字幕时长 = 音频时长**，不是按字数猜。
// Steam 版没有 tracking 导出，所以这里按优先级取时长：
//   ① `fGetLengthSoundRequest(本次 SND 请求句柄)` —— 最准（实测组头常为 0，具体句可能有效）
//   ② `subtitle_bytes.h` 的 IMA 字节数 ÷ 8000 —— 539 条呼喝句，准确
//   ③ 按字数估算（SubDurMs）
// 最后统一加 `linger`（音频结束后无新字幕时继续停留，默认 1000ms）。
static long long AudioDurMs(uint32_t ev, int handle)
{
    // v11.8：句柄合法性——实测句柄是 3 位数（90/136/591…），上界给足但仍拒绝野值
    if (g_pfnGetLen && handle >= 0 && handle < (1 << 20))
    {
        float sec = SafeGetLen(handle);
        if (sec > 0.05f && sec < 60.0f) return (long long)(sec * 1000.0f + 0.5f);
    }
    uint32_t bytes = BytesForId(ev);
    if (bytes > 0) return (long long)((double)bytes * 1000.0 / 8000.0 + 0.5);
    return 0;
}

static long long ClampDurMs(long long ms)
{
    if (ms < SUB_DUR_MIN_MS) ms = SUB_DUR_MIN_MS;
    if (ms > SUB_DUR_MAX_MS) ms = SUB_DUR_MAX_MS;
    return ms;
}

static long long FinalDurMs(uint32_t ev, const std::wstring& text, int handle)
{
    long long d = AudioDurMs(ev, handle);
    if (d <= 0) d = SubDurMs(text, 0);
    d += g_cfg.lingerMs;
    return ClampDurMs(d);
}

// 【payhead 探针，v10.5】§41 定案：a2[+8] 指向 16 字节「事件头」——
//   u16 行号 / u16 场景 / u32 标志 / u32 音量 / u32 高位时间
// ⚠ **v10.5 实机已判定：payrow 对同一 id 恒定**（0x56→188、0x60→150、0x09→61，
//   10 次调用一次没变）→ 它只是**组基准行**，不是"这一句"的行号。此路不通。
static bool ReadPayhead(void* a2, uint32_t* prow, uint32_t* pscene, uint32_t* pflags)
{
    uint32_t pay = 0;
    if (!SafeReadDword((const char*)a2 + 8, &pay) || !pay) return false;
    uint32_t w0 = 0, w1 = 0;
    if (!SafeReadDword((const void*)(uintptr_t)pay, &w0)) return false;
    if (!SafeReadDword((const void*)(uintptr_t)(pay + 4), &w1)) return false;
    *prow = w0 & 0xFFFF;
    *pscene = (w0 >> 16) & 0xFFFF;
    *pflags = w1;
    return true;
}

// ===================== 采样节点钩子（v10.7，2026-11-09）=====================
// 【韩版怎么做的 —— 反汇编实证，见 工作记录 §九十二】
//   韩版 SNDDSound3DDLL_VBR.dll 导出 7 个 *TrackingSample*；Echelon.dll 只导入 2 个：
//     SND_fn_lGetCurrentTrackingSampleID  = [0x1005122C]
//     SND_fn_fGetCurrentTrackingSampleTime = [0x100613C0]
//   **这两个全局只在 vEnterTrackingSample(0xF3E0) 里被写**（0xF3E8/0xF3ED）。
//   vEnterTrackingSample 在整个 KOR SND 里只有 **1 处调用**：0x6DE0。
//   那一段（0x6DB0 函数）做的正是「选中一个子采样、开始播」：
//       0x6DB4  cmp [esi+4],1          ; 节点类型 == 1 (SOUND 采样)
//       0x6DCF  mov eax,[esi]          ; ★ 节点[0] = 该采样的 editorId = scene<<16|row
//       0x6DD6  fmul  [0x10047228]     ; ×1/65536 → 秒
//       0x6DE0  call vEnterTrackingSample(id, seconds)
//   ⇒ 韩版字幕 ID 的**真正来源是「被抽中的那个采样节点」的 [0]，不是 lSendSoundRequest
//     的 a2[0]**（那是组头事件对象，row 恒为 0/1/2，所以我们一直反查不到行号）。
//
// 【Steam 版有没有同一处？——有，而且指令级同构】
//   Steam SND 没有 *TrackingSample* 导出，但 **0x6D50** 是同一个函数的 Steam 编译：
//       0x6D50  mov ecx,[esp+8]        ; a2 = 采样长度（-1 表示失败）
//       0x6D54  mov eax,[esp+4]        ; a1 = 目标节点
//       0x6D58  cmp ecx,-1 / je 0x6D80 ; 失败分支：写 type=1 后返回 -1
//       0x6D61  mov [eax+0x14], ecx    ; 长度
//       0x6D68  mov [eax+4], 1         ; 类型 = 1  ← 与韩版 0x6DB4 的判据同一个字段
//       0x6D6F  mov [eax+0x18], ecx    ; 源节点
//       0x6D74  mov [eax], 0           ; ▼ 韩版在此处存 editorId；Steam 清零
//   a3 = 源采样节点（即韩版 0x6DD1 的 esi），**src[0] 就是 editorId**。
//   调用点两处，与韩版一一对应：
//     0x7263（对应韩版 0x7303，组头抽具体子采样）
//     0x765B（对应韩版 0x76FB，push 1 = 直接指定）
//   ⇒ 挂 0x6D50，拿 a3[0]，就是**这一句**的字幕 ID（scene<<16|row，row>=3）。
//
// 这是与韩版**完全等价**的正源：既不靠时长反查、也不靠轮转兜底。
// 安全的兜底：a3 为 0、或 node 头部不是 0x104Exxxx 的 vtable、或 scene 不在
// 呼喝组 → 一律原样放行（不投喂），行为与现在一致。
// 原函数有返回值（成功 = dst，失败 = -1），且**调用点忽略 eax**；仍按原样返回，避免任何语义偏差。
typedef void* (__cdecl* PFN_NodeStart)(void* dst, int len, void* src, int flag);
static PFN_NodeStart g_origNodeStart = nullptr;
static uintptr_t     g_sndBase2      = 0;

static bool IsBarkScene(uint32_t scene);   // 定义在下方
static bool IsPlaceholderText(const std::wstring& t);   // 定义在下方

// ---------- 字幕来源分类：Talk(native 1408) / Speech(native 1407)（v11.2）----------
// 为什么能可靠分类：Echelon 的 Speech/Talk 会**同步**发起 SND 播放请求
// （日志实测：`[Speech]` 下一行就是 `[SNDreq] a2[0]=…`；`[Talk]` 同理）。
// 所以在 HookSpeech/HookTalk 里记下「当前调用类型 + 时刻」，SNDreq / NodeStart
// 读到的就是**这次调用内部**的类型，不是事后猜"最近一次是谁"（v8/v9 的时序误判就是这个）。
// 只有在窗口外（音频异步启动）才退回 scene 分组：呼喝组→talk，其余→speech。
enum SubKind { KIND_UNKNOWN = 0, KIND_SPEECH = 1, KIND_TALK = 2 };
static std::atomic<int>   g_lastKind{KIND_UNKNOWN};
static std::atomic<DWORD> g_lastKindTick{0};
#define SUB_KIND_WINDOW_MS 3000

static int ResolveKind(uint32_t scene)
{
    DWORD t = g_lastKindTick.load(std::memory_order_relaxed);
    if (t)
    {
        DWORD now = GetTickCount();
        if ((DWORD)(now - t) <= SUB_KIND_WINDOW_MS)
            return g_lastKind.load(std::memory_order_relaxed);
    }
    return IsBarkScene(scene) ? KIND_TALK : KIND_SPEECH;
}

static bool IdForced(uint32_t id) { return g_forced.count(id) != 0; }

static bool KindEnabled(int kind)
{
    if (kind == KIND_TALK)   return g_cfg.renderTalk;
    if (kind == KIND_SPEECH) return g_cfg.renderSpeech;
    return true;
}

static const char* KindTag(int kind)
{
    return kind == KIND_SPEECH ? "speech" : (kind == KIND_TALK ? "talk" : "unknown");
}

// v11.6 两条来源去重：节点（NodeStart）刚给出真句后的一小段时间内，
//   SNDreq 那条 a2[0] 不再投喂/写 dump —— 它可能是同一个 Talk 的镜像 ID（见 §一百零五）。
#define SUB_NODE_DEDUP_MS 600
static std::atomic<uint32_t> g_lastNodeScene{0xFFFFFFFFu};
static std::atomic<DWORD>    g_lastNodeTick{0};

// Steam SND 里「组头抽子采样」的固定 RVA（md5 6d586821… 已验证；非此版本不挂）
#define SND_NODESTART_RVA  0x6D50u
// 8B 4C 24 08   mov ecx,[esp+8]     a2 = len
// 8B 44 24 04   mov eax,[esp+4]     a1 = dst
// 83 F9 FF      cmp ecx,-1
#define SND_NODESTART_SIG  0x8B,0x4C,0x24,0x08,0x8B,0x44,0x24,0x04,0x83,0xF9,0xFF

// ⚠⚠ v10.7 实机 GPF 教训（2026-11-09）：这个钩子跑在 **SND 的实时采样启动路径**上，
//   调用频率高（音乐/环境音/呼喝都会走），且**不保证在游戏主线程**。
//   初版在钩子里直接调 `Log()`（fopen/fflush）和函数内静态 `unordered_map`，
//   再往下还会经 PushText 写 `std::wstring g_text` —— 这些都与渲染线程并发碰
//   CRT/堆/容器，**进游戏几帧内即 GPF**，日志恰好停在 `[NODE?]` 那一行。
//   现在改成：**钩子只写 POD 环形队列**（无锁、无 IO、无 C++ 对象），
//   查表/日志/投喂全部由 Present 线程在 DrainNodeEvents() 里做。
#define NODEQ_SLOTS 64
struct NodeEv { uint32_t id; int32_t len; int32_t kind; uint32_t f14, f2c, f38, f60; };
static NodeEv        g_nodeQ[NODEQ_SLOTS];
static volatile LONG g_nodeW = 0;   // 写游标（SND 线程，InterlockedIncrement）
static LONG          g_nodeR = 0;   // 读游标（Present 线程独占）

static void* HookNodeStart(void* dst, int len, void* src, int flag)
{
    // 必须先跑原函数：它负责把长度/类型/源节点写进 dst
    void* ret = g_origNodeStart(dst, len, src, flag);

    __try
    {
        if (!src) return ret;
        // 与韩版 0x6DB5 `cmp dword [esi+4],1` 同判据：只认 SOUND 采样节点
        uint32_t type = *(const uint32_t*)((const char*)src + 4);
        if (type != 1) return ret;
        // 韩版 0x6DCF `mov eax,[esi]` 同一位置 = editorId = scene<<16|row
        uint32_t ev = *(const uint32_t*)src;
        if (!ev) return ret;
        uint32_t f14 = *(const uint32_t*)((const char*)src + 0x14);
        uint32_t f2c = *(const uint32_t*)((const char*)src + 0x2C);
        uint32_t f38 = *(const uint32_t*)((const char*)src + 0x38);
        uint32_t f60 = *(const uint32_t*)((const char*)src + 0x60);

        // 采样节点可能晚于 Speech/Talk 调用启动：读一次「当前来源」，过期就置 0
        // （主线程会在 DrainNodeEvents 里用 scene 分组兜底）。
        DWORD tk = g_lastKindTick.load(std::memory_order_relaxed);
        int kind = KIND_UNKNOWN;
        if (tk && (DWORD)(GetTickCount() - tk) <= SUB_KIND_WINDOW_MS)
            kind = g_lastKind.load(std::memory_order_relaxed);

        LONG w = InterlockedIncrement(&g_nodeW) - 1;
        LONG slot = (LONG)((uint32_t)w % NODEQ_SLOTS);
        g_nodeQ[slot].id   = ev;
        g_nodeQ[slot].len  = len;
        g_nodeQ[slot].kind = kind;
        g_nodeQ[slot].f14  = f14;
        g_nodeQ[slot].f2c  = f2c;
        g_nodeQ[slot].f38  = f38;
        g_nodeQ[slot].f60  = f60;
    }
    __except (EXCEPTION_EXECUTE_HANDLER) { }
    return ret;
}

// Present 线程消费采样节点事件：查表、判 scene、投喂、打日志（全在主线程，安全）
static void DrainNodeEvents()
{
    // 原子读写游标（写侧在 SND 线程用 InterlockedIncrement）
    LONG w = (LONG)InterlockedCompareExchange(&g_nodeW, 0, 0);
    // 环形溢出：比当前读点早太多的直接丢弃（宁丢过期事件，也不读被覆盖的槽）
    if ((uint32_t)(w - g_nodeR) > NODEQ_SLOTS) g_nodeR = w - NODEQ_SLOTS;

    for (LONG r = g_nodeR; r != w; ++r)
    {
        LONG slot = (LONG)((uint32_t)r % NODEQ_SLOTS);
        uint32_t ev = g_nodeQ[slot].id;
        int      len = g_nodeQ[slot].len;
        g_nodeR = r + 1;

        uint32_t scene = ev >> 16, row = ev & 0xFFFF;
        int kind = g_nodeQ[slot].kind;
        if (IsBarkScene(scene)) kind = KIND_TALK;          // 呼喝组一律 Talk
        else if (kind == KIND_UNKNOWN)
        {
            // v1.4.0：没有 Speech/Talk 标记 —— 常见于 AI 直接播放的本地语音，
            // 或 Talk/Speech 调用早于音频启动 3s 以上（如 4390915 黑手党报告）。
            // 默认按 Talk 显示（本地语音本来就该有下方字幕）；显式 speech 的才隐藏。
            kind = g_cfg.unknownAsTalk ? KIND_TALK : KIND_SPEECH;
            static std::unordered_map<uint32_t, bool> unkLogged;
            if (!unkLogged.count(scene))
            {
                unkLogged[scene] = true;
                Log("[KIND] scene=%02X 无 Speech/Talk 标记 -> %s\n", scene,
                    g_cfg.unknownAsTalk ? "按 talk 显示" : "按 speech 隐藏");
            }
        }
        const char* type = KindTag(kind);

        // 诊断：前 12 条把原始值打出来，确认 Steam 的 a3 语义与韩版一致
        static int nDiag = 0;
        if (nDiag < 12)
        {
            ++nDiag;
            Log("[NODE?] id=%08X scene=%02X row=%u len=%d kind=%s (%s)\n",
                ev, scene, row, len, type, (scene && scene < 0x100) ? "像 ID" : "不像 ID");
        }

        // 读取探针 v2：前 20 个节点把源采样节点的关键字段打出来，
        // 用于判断载荷偏移是 f14/f2c/f38/f60 里的哪一个（配合 readdump 的缓冲）。
        static int nNodeF = 0;
        if (nNodeF < 20)
        {
            ++nNodeF;
            Log("[NODEF] id=%u len=%d f14=%08X f2c=%08X f38=%08X f60=%08X\n",
                ev, len, g_nodeQ[slot].f14, g_nodeQ[slot].f2c, g_nodeQ[slot].f38, g_nodeQ[slot].f60);
        }

        if (scene == 0 || scene >= 0x100) continue;
        g_lastNodeId.store(ev, std::memory_order_relaxed);
        g_lastNodeIdTick.store(GetTickCount(), std::memory_order_relaxed);
        // v11.6：组头（row 0/1/2）只存在于**呼喝组**；剧情关的行 0/1/2 是真实台词
        //        （训练关 0_0_2 的开场三句就是这样），不能一律丢掉。
        if (row < 3 && IsBarkScene(scene)) continue;
        auto fit = g_subs.find(ev);
        if (fit == g_subs.end())
        {
            // 音乐/环境节点（scene 在字幕表里没有分组）不进 dump，否则一整局都是噪声
            if (g_sceneIds.count(scene))
            {
#if SC1SUB_DUMP
                DumpLine(ev, std::wstring(), type, "node");
#endif
            }
            continue;                           // 表里没有 → 不显示
        }
        if (IsPlaceholderText(fit->second))     // 「（无译文）」：抓到但不上屏
        {
#if SC1SUB_DUMP
            DumpLine(ev, fit->second, type, "node");
#endif
            continue;
        }

#if SC1SUB_FEED
        if (g_traceOnlyTalk)
        {
#if SC1SUB_DUMP
            DumpLine(ev, fit->second, type, "node");   // 只探测、不投喂
#endif
        }
        else if (!KindEnabled(kind) && !IdForced(ev))
        {
#if SC1SUB_DUMP
            DumpLine(ev, fit->second, type, "node");   // 开关关闭：抓到但不显示
#endif
        }
        else
        {
            // ⚠ 采样节点钩子的 len（Steam 版实测）是数据/银行值，不是秒数（如 268722496），
            //   不能用来算时长。改用 subtitle_bytes.h 的 IMA 字节数；没有就按字数估算。
            // 采样节点是**精确句**，必须能抢占刚由轮转兜底放上去的错句。
            long long dur = FinalDurMs(ev, fit->second, -1);
            PushTextExact(ev, fit->second, dur, type, "node");
            // v11.6：记下"这个 scene 刚由节点给出真句"，供 SNDreq 兜底去重
            g_lastNodeScene.store(scene, std::memory_order_relaxed);
            g_lastNodeTick.store(GetTickCount(), std::memory_order_relaxed);
        }
#endif

        static std::unordered_map<uint32_t, bool> logged;
        if (!logged.count(ev))
        {
            logged[ev] = true;
            Log("[NODE] id=%u scene=%02X row=%u len=%d -> 采样节点正源命中\n",
                ev, scene, row, len);
        }
    }
}

// 字幕是否可显示（v11.2：来源开关 + 表里有没有真正译文）
//
// 【来源开关】Talk / Speech 各一个（YAML），默认 talk=true / speech=false。
//   来源由 Echelon 的 Speech/Talk 钩子在调用瞬间标记（见 g_lastKind），
//   不靠"最近一次是谁"的事后时序猜测。呼喝组一律按 Talk。
//
// 【文本判据】`g_subs.count(id)` 且不是「（无译文）」占位：
//   0x09/0x45/0x4A/0x46 等整组是占位（608 条），投喂它们只会显示「（无译文）」。
//   IsBarkScene 现在只用于：① 呼喝组兜底分类；② 日志分类。
static bool IsPlaceholderText(const std::wstring& t)
{
    // 「（无译文）」= FF08 65E0 8BD1 6587 FF09
    return t.find(L"\xFF08\x65E0\x8BD1\x6587") != std::wstring::npos;
}

static bool IsBarkScene(uint32_t scene)
{
    switch (scene)
    {
        case 0x09: case 0x13: case 0x54: case 0x56: case 0x5C: case 0x5D: case 0x60:
        case 0x7E: case 0x7F: case 0x80: case 0x81:
            return true;
    }
    if (0x61 <= scene && scene <= 0x65) return true;
    return false;
}

static int __cdecl HookSendSoundRequest(void* a0, void* a1, void* a2, void* a3, void* a4, void* a5)
{
    // 先调原函数：返回值 = SND 请求句柄（反汇编 0xD511 命中时 eax=[0x100635ec] 递增），
    // 用它才能查这条声音的真实时长。
    int ret = g_origSendReq(a0, a1, a2, a3, a4, a5);

    if ((uintptr_t)a1 == 3 && a2)
    {
        uint32_t ev = 0;
        if (SafeReadDword(a2, &ev))
        {
            uint32_t scene = ev >> 16, row = ev & 0xFFFF;
            if (scene != 0 && scene < 0x100)
            {
                bool isBark = IsBarkScene(scene);
                // 呼喝组一律算 Talk（这些 SND 请求来自 Talk/PlaySound，不来自 Speech）
                int  kind = isBark ? KIND_TALK : ResolveKind(scene);
                const char* type = KindTag(kind);
                bool enabled = KindEnabled(kind) || IdForced(ev);

                if (isBark)
                {
                    Log("[SNDreq] a2[0]=%08X id=%u scene=%02X row=%u type=%s <- BARK\n",
                        ev, ev, scene, row, type);
                    // v11.6 去重：节点刚给过这个 scene 的真句 → a2[0] 不再投喂/写 dump
                    DWORD nodeTk = g_lastNodeTick.load(std::memory_order_relaxed);
                    bool nodeJustSpoke = g_lastNodeScene.load(std::memory_order_relaxed) == scene
                                         && nodeTk
                                         && (DWORD)(GetTickCount() - nodeTk) <= SUB_NODE_DEDUP_MS;
                    if (nodeJustSpoke)
                    {
                        static std::unordered_map<uint32_t, bool> dedupLogged;
                        if (!dedupLogged.count(ev))
                        { dedupLogged[ev] = true;
                          Log("[SNDreq] dedup id=%u (节点 %ums 内已给 scene=%02X 真句)\n",
                              ev, (unsigned)(GetTickCount() - nodeTk), scene); }
                    }
                    else
                    {
#if SC1SUB_FEED
                    if (g_traceOnlyTalk) { /* probe only */ }
                    else if (g_subs.count(ev) && !IsPlaceholderText(g_subs[ev]))
                    {
                        // 具体句（row>=3）：走精确通道，可立刻抢占轮转兜底留下的错句
                        if (enabled)
                        {
                            long long dur = FinalDurMs(ev, g_subs[ev], ret);
                            static int nDur = 0;
                            if (nDur++ < 30)
                                Log("[DUR] id=%u type=%s handle=%d sec=%.3f bytes=%u final=%lldms\n",
                                    ev, type, ret,
                                    (g_pfnGetLen && ret >= 0) ? SafeGetLen(ret) : -1.0f,
                                    BytesForId(ev), dur);
                            PushTextExact(ev, g_subs[ev], dur, type, "sndreq");
                        }
#if SC1SUB_DUMP
                        else
                            DumpLine(ev, g_subs[ev], type, "sndreq");  // 开关关闭：抓到不显示
#endif
                    }
                    else
                    {
#if SC1SUB_DUMP
                        // dump 里也留一条：组头（无文本）或占位句
                        if (!g_subs.count(ev))
                            DumpLine(ev, std::wstring(), type, "sndreq");
                        else
                            DumpLine(ev, g_subs[ev], type, "sndreq");
#endif
                        if (enabled)   // 该来源被关闭：不猜、不轮转
                        {
                        // ===== 组头事件（row=0/1/2）：表里无键，引擎不直接告知抽中哪一句 =====
                        // v10.6 三条路，从强到弱，见 SC1SUB_GROUP_ROTATE 的注释：
                        //   ① Type→LastEvent→editorId（FindPlayedEventId，最准）
                        //   ② payhead 行号（v10.5 已证恒定，降级为备份）
                        //   ③ 实测时长 → 字节数 → 最近邻反查（subtitle_bytes.h）
                        // 三条都失败 → 轮转兜底（SC1SUB_GROUP_ROTATE=1 时）。
                        float sec = 0.0f;
                        float secEvt = 0.0f;
                        if (g_pfnGetLen && ret >= 0)
                        {
                            float v = SafeGetLen(ret);
                            if (v > 0.2f && v < 30.0f) sec = v;
                        }
                        // 事件时长：a0 = 请求对象（§39：+4 类型 / +8 载荷）——最符合
                        // fGetLengthSoundEvent 的入参约定（[+4]≤0xa 才继续）；a2 作备份。
                        if (g_pfnGetLenEvt)
                        {
                            float v0 = SafeGetLenEvt(a0);
                            if (v0 > 0.2f && v0 < 30.0f) secEvt = v0;
                            else
                            {
                                float v2 = SafeGetLenEvt(a2);
                                if (v2 > 0.2f && v2 < 30.0f) secEvt = v2;
                            }
                        }
                        if (sec <= 0 && secEvt > 0) sec = secEvt;
                        uint32_t bytes = sec > 0 ? (uint32_t)(sec * 8000.0f + 0.5f) : 0;

                        uint32_t hitId = 0;
                        bool amb = false;
                        if (bytes) hitId = RowFromBytes(scene, bytes, &amb);

                        // 路径 1（v10.6，最强）：Type→LastEvent→editorId = 真正抽中的子事件
                        uint32_t evtCnt = 0;
                        uint32_t evtId = FindPlayedEventId(scene, &evtCnt);

                        // 路径 2：payhead（v10.5 已证恒定，仅作备份/诊断）
                        uint32_t prow = 0, pscene = 0, pflags = 0;
                        bool hasPay = ReadPayhead(a2, &prow, &pscene, &pflags);
                        if (!evtId && hasPay && pscene == scene)
                        {
                            uint32_t pid = (scene << 16) | prow;
                            if (g_subs.count(pid)) evtId = pid;
                        }
                        if (evtId) hitId = evtId;

                        static std::unordered_map<uint32_t, int> lenCnt;
                        int& cnt = lenCnt[ev];
                        if (cnt < 8)
                        {
                            ++cnt;
                            Log("[LEN] id=%u scene=%02X row=%u ret=%d sec=%.3f secEvt=%.3f bytes=%u "
                                "evtId=%u(types=%u) payrow=%s%u payflags=%s%X -> %s\n",
                                ev, scene, row, ret, sec, secEvt, bytes,
                                evtId, evtCnt,
                                hasPay ? "" : "(无)", hasPay ? prow : 0,
                                hasPay ? "" : "(无)", hasPay ? pflags : 0,
                                hitId ? "行号确定" : (amb ? "歧义" : "反查不到"));
                        }

                        if (hitId && g_subs.count(hitId))
                        {
                            auto fit = g_subs.find(hitId);
                            PushText(hitId, fit->second, FinalDurMs(hitId, fit->second, -1),
                                     true, false, type, "sndreq");
                        }
                        else if (g_rotateFallback)
                        {
                            auto s = g_sceneIds.find(scene);
                            if (s != g_sceneIds.end() && !s->second.empty())
                            {
                                auto& v = s->second;
                                unsigned k = g_sceneCursor[scene]++ % (unsigned)v.size();
                                uint32_t fb = v[k];
                                static std::unordered_map<uint32_t, bool> fbLogged;
                                if (!fbLogged.count(ev))
                                { fbLogged[ev] = true;
                                  Log("[FB] group head id=%u scene=%02X row=%u -> 轮转兜底(%u 句) (首见)\n",
                                      ev, scene, row, (unsigned)v.size()); }
                                auto fit = g_subs.find(fb);
                                if (fit != g_subs.end())
                                    PushText(fb, fit->second, FinalDurMs(fb, fit->second, -1),
                                             true, true, type, "sndreq");
                            }
                        }
                        else
                        {
                            // 采样节点钩子在跑：组头不给字幕，等 [NODE] 给出真句即可。
                            static std::unordered_map<uint32_t, bool> headLogged;
                            if (!headLogged.count(ev))
                            { headLogged[ev] = true;
                              Log("[HEAD] group head id=%u scene=%02X row=%u -> 等采样节点真句(不猜)\n",
                                  ev, scene, row); }
                        }
                        }   // if (enabled)
                    }       // else (组头/占位)
#endif
                    }       // else (nodeJustSpoke 为假)
                }
                else
                {
                    // 【剧情对白，v11.6】**不再信任 a2[0]**。
                    //
                    // 2026-11-15 实测（训练关 0_0_2，dump_12 + 日志 4086–4216）：
                    //   同一句台词会同时出现两个 ID ——
                    //     SNDreq 的 a2[0]（低 16 位是**倒序镜像**：a2row + 真实行号 = 41）
                    //     采样节点 NodeStart 的 editorId（真实字幕行号）
                    //   把 a2[0] 当字幕行号 → 查到的是同一段对话的倒序（行 41/40 的训练场通信框
                    //   台词被当成开场字幕显示，真正的开场句反而没出现）。
                    // 所以剧情句一律以采样节点为准；这里只留一条带时间戳的轨迹日志，
                    // 供以后核对「SND 请求时刻 vs 实际读音频时刻」。
                    static int n = 0;
                    bool exact = (row >= 3) && g_subs.count(ev) && !IsPlaceholderText(g_subs[ev]);
                    if (n++ < 60)
                        Log("[SNDreq] story-skip a2[0]=%08X id=%u scene=%02X row=%u handle=%d "
                            "tbl=%s type=%s (以采样节点为准)\n",
                            ev, ev, scene, row, ret, exact ? "有" : "无", type);
                    (void)enabled;
                }
            }
        }
    }
    return ret;
}

static void EnsureSndHook()
{
    if (g_origSendReq) return;
    HMODULE m = GetModuleHandleW(L"SNDDSound3DDLL_VBR.dll");
    if (!m) return;
    void* fn = (void*)GetProcAddress(m, "SND_fn_lSendSoundRequest");
    if (!fn) { static int n = 0; if (n++ < 1) Log("[HKS] lSendSoundRequest not found\n"); return; }
    if (MH_CreateHook(fn, (void*)HookSendSoundRequest, (void**)&g_origSendReq) == MH_OK)
    {
        MH_EnableHook(fn);
        // 时长查询：不是钩子，只借用导出（句柄 → 秒）
        if (void* gl = (void*)GetProcAddress(m, "SND_fn_fGetLengthSoundRequest"))
        {
            g_pfnGetLen = (PFN_GetLen)gl;
            Log("[HKS] fGetLengthSoundRequest = %p (时长探针)\n", gl);
        }
        if (void* ge = (void*)GetProcAddress(m, "SND_fn_fGetLengthSoundEvent"))
        {
            g_pfnGetLenEvt = (PFN_GetLenEvt)ge;
            Log("[HKS] fGetLengthSoundEvent = %p (事件时长探针)\n", ge);
        }
        // v10.6：真实行号链路「最后播放事件 → editorId」
        g_sndBase = (uintptr_t)m;
        if (void* gl = (void*)GetProcAddress(m, "SND_fn_hGetLastSoundEventOfSoundObjectType"))
            g_pfnGetLastEvt = (PFN_GetLastEvt)gl;
        if (void* gi = (void*)GetProcAddress(m, "SND_fn_ulGetEditorIdFromSoundEventHandle"))
            g_pfnEdId = (PFN_EdId)gi;
        Log("[HKS] LastEvent/EditorId = %p / %p (真实行号探针)\n",
            (void*)g_pfnGetLastEvt, (void*)g_pfnEdId);
        Log("[HKS] lSendSoundRequest hooked %p  (subtitle id = a2[0])\n", fn);

        // ===== v10.7：采样节点钩子（= 韩版 vEnterTrackingSample 的调用点）=====
        // 只在这一版 SND 上挂（RVA + 签名双重校验），否则不挂，退回旧路径。
        g_sndBase2 = (uintptr_t)m;
        static const uint8_t sig[] = { SND_NODESTART_SIG };
        const uint8_t* at = (const uint8_t*)(g_sndBase2 + SND_NODESTART_RVA);
        if (memcmp(at, sig, sizeof(sig)) == 0)
        {
            if (MH_CreateHook((void*)at, (void*)HookNodeStart, (void**)&g_origNodeStart) == MH_OK)
            {
                MH_EnableHook((void*)at);
                // 正源已就位：停用组头轮转兜底，否则每次组头都会先闪一句猜的
                g_rotateFallback = false;
                Log("[HKS] NodeStart hooked %p (RVA %X)  (采样节点正源 = 韩版 tracking, 轮转兜底已停用)\n",
                    (void*)at, SND_NODESTART_RVA);
            }
            else Log("[HKS] NodeStart MH_CreateHook fail\n");
        }
        else
        {
            Log("[HKS] NodeStart sig mismatch at %p (期望 %02X%02X%02X%02X...), 不挂\n",
                (void*)at, sig[0], sig[1], sig[2], sig[3]);
        }
    }
}

// ---------- Echelon Speech/Talk 探针（只做对照日志，不取 ID）----------
struct FStringVal { void* Data; int Count; void* Special; };
typedef void(__thiscall* PFN_Speech)(void*, FStringVal, void*, int, unsigned char, unsigned char, float, int);
typedef void(__thiscall* PFN_Talk)(void*, void*, int, float, int, float);
static PFN_Speech g_origSpeech = nullptr;
static PFN_Talk   g_origTalk   = nullptr;
static void __fastcall HookSpeech(void*, void*, FStringVal, void*, int, unsigned char, unsigned char, float, int);
static void __fastcall HookTalk(void*, void*, void*, int, float, int, float);
static void EnsureEchelonProbes()
{
    if (g_origSpeech) return;
    HMODULE ech = GetModuleHandleW(L"Echelon.dll");
    if (!ech) return;
    PFN_Speech s = (PFN_Speech)GetProcAddress(ech, "?Speech@AEPattern@@QAEXVFString@@PAVUSound@@HEEMH@Z");
    PFN_Talk   t = (PFN_Talk  )GetProcAddress(ech, "?Talk@AEPattern@@QAEXPAVUSound@@HMHM@Z");
    if (!s) { static int n=0; if(n++<1) Log("[HKS] Speech export not found\n"); return; }
    if (MH_CreateHook(s, (void*)HookSpeech, (void**)&g_origSpeech) == MH_OK) MH_EnableHook(s);
    if (t && MH_CreateHook(t, (void*)HookTalk, (void**)&g_origTalk) == MH_OK) MH_EnableHook(t);
    Log("[HKS] Echelon probes ok speech=%p talk=%p\n", (void*)s, (void*)t);
}

static void __fastcall HookSpeech(void* ecx, void* edxZ, FStringVal text, void* sound,
                                  int id, unsigned char b1, unsigned char b2, float f, int i)
{
    (void)edxZ;
    // 标记本次调用的来源：Speech 内部会同步发起 SND 请求，SNDreq/NodeStart 读到的就是它
    g_lastKind.store(KIND_SPEECH, std::memory_order_relaxed);
    g_lastKindTick.store(GetTickCount(), std::memory_order_relaxed);
    static int n = 0;
    if (sound && n++ < 8)
        Log("[Speech] sound=%p vtbl=%08X id=%d f=%.2f  (type=speech)\n",
            sound, *(uint32_t*)sound, id, f);
    g_origSpeech(ecx, text, sound, id, b1, b2, f, i);
}
static void __fastcall HookTalk(void* ecx, void* edxZ, void* sound, int ci, float delay, int blatent, float prog)
{
    (void)edxZ;
    g_lastKind.store(KIND_TALK, std::memory_order_relaxed);
    g_lastKindTick.store(GetTickCount(), std::memory_order_relaxed);
    static int n = 0;
    if (sound && n++ < 8)
        Log("[Talk] sound=%p vtbl=%08X blatent=%d (type=talk)\n", sound, *(uint32_t*)sound, blatent);
    g_origTalk(ecx, sound, ci, delay, blatent, prog);
}

// ---------- 初始化 ----------
static std::atomic<bool> g_inited{false};

static DWORD WINAPI AttachThread(LPVOID)
{
    for (;;)
    {
        EnsurePresentHook();
        EnsureEchelonProbes();
        EnsureSndHook();
        if (g_origPresent && g_origSpeech && g_origSendReq) break;
        Sleep(50);
    }
    return 0;
}

static void DoInit()
{
    if (g_inited.exchange(true)) return;
    if (MH_Initialize() != MH_OK) { Log("[INI] MH fail\n"); return; }
    LoadConfig();                 // 必须在字体/绘制/组表之前：size/透明度/字体都来自它
    LogCommitConfig(g_cfg.debugDump);   // debug 已知：开→落盘并回放缓存；关→丢弃
    LoadSubtitleTable();
#if SC1SUB_DUMP
    DumpInit();
#endif
    DemoPush();
    // 三个 DLL 都由引擎按需加载；先挂已有，后台线程持续补挂
    EnsurePresentHook();
    EnsureEchelonProbes();
    EnsureSndHook();
    EnsureIatHooks();
    CreateThread(nullptr, 0, AttachThread, nullptr, 0, nullptr);
    Log("[INI] done\n");
}
extern "C" __declspec(dllexport) void InitializeASI() { DoInit(); }

BOOL WINAPI DllMain(HINSTANCE h, DWORD reason, LPVOID)
{
    if (reason == DLL_PROCESS_ATTACH)
    {
        g_hInst = h;                 // SelfDir()/dump/字体/YAML 都以它所在目录为基准
        // v1.3.0：不在这里开文件——配置里的 debug 还没读出来，Log 先缓存
        Log("=== SC1Subtitle v" ASI_VERSION " present+tex+wrap+80pct+kind+nodeauth+time+lang+guard ===\n");
    }
    else if (reason == DLL_PROCESS_DETACH)
    {
        if (g_log) { fclose(g_log); g_log = nullptr; }
    }
    return TRUE;
}
