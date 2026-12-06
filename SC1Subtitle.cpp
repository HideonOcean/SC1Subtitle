// ============================================================================
// SC1Subtitle.asi —— 细胞分裂 1（Steam 美版）中文字幕插件
//
//   Present 钩（D3DDrv.dll）+ GDI 烘字 + D3D8 纹理：
//     · 游戏内字幕：<asi>\SC1Subtitle\Subtitle.txt（语音 ID → 文本）
//     · 过场字幕：  <asi>\SC1Subtitle\VideoSubs\<视频名>.srt（BinkOpen 时载入）
//     · 配置：      <asi>\SC1Subtitle\SC1Subtitle.yaml
//   构建：build_asi.bat（Win32 / MSVC）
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
#include "subtitle_dur.h"     // 生成表：字幕 ID → 实测音频时长（ms）

#include "MinHook.h"
#pragma comment(lib, "gdi32.lib")
#pragma comment(lib, "user32.lib")

// 最小 D3D8 接口：不带 SDK 头，按 vtable 槽手动调用
// Device: Release=2 GetBackBuffer=16 CreateTexture=20 BeginScene=34 EndScene=35
//         SetRenderState=50 SetTexture=61 SetTextureStageState=63 DrawPrimitiveUP=72
// Surface: Release=2 GetDesc=8    Texture: Release=2 LockRect=16 UnlockRect=17
struct D3SURF_DESC8 { DWORD Format, Type, Usage, Pool; UINT Size, MultiSampleType, Width, Height; };
struct D3LOCKED_RECT { INT Pitch; void* pBits; };
struct D3VIEWPORT8 { DWORD X, Y, Width, Height; float MinZ, MaxZ; };

static void** D3Vt(void* self) { return *(void***)self; }
static HRESULT S_GetDesc(void* s, D3SURF_DESC8* d) { return ((HRESULT(__stdcall*)(void*, D3SURF_DESC8*))D3Vt(s)[8])(s, d); }
static ULONG   S_Release(void* s)                  { return ((ULONG(__stdcall*)(void*))D3Vt(s)[2])(s); }
static HRESULT D_GetBackBuffer(void* d, void** pbb){ return ((HRESULT(__stdcall*)(void*, UINT, UINT, void**))D3Vt(d)[16])(d, 0, 0, pbb); }
// 设备丢失/复位检测（槽 3）：复位后旧纹理失效，必须作废，否则 LockRect/Draw 会 GPF。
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

// ---------- 状态保存/还原（不还原会把游戏的 Z-buffer 关掉 → 穿墙）----------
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

// ---------- D3D8 常量 ----------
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

#define ASI_VERSION "1.7.0"   // 版本号由项目所有者决定
// ---------- 运行期产物 ----------
// <asi>\dump\：SC1Subtitle.log / dump.csv / 崩溃转储；debug 位掩码逐项开关（默认 log+dmp）。
static std::wstring SelfDir();          // 定义在下方（Log 里要用）
static std::wstring DumpDirW();         // <asi目录>\dump（首次调用时创建）

// Log 会被 Present / SND 钩子 / 游戏逻辑线程并发调用 → SRWLOCK 保护。
// 配置读出 debug 之前先缓存在内存：true 落盘回放，false 直接丢弃。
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

// ---------- 运行期配置 SC1Subtitle.yaml ----------
// 位置：<asi>\SC1Subtitle\SC1Subtitle.yaml；相对路径一律以 asi 所在目录为基准。
// 字段见 yaml；这里只保留解析后的运行时结构。
static HINSTANCE g_hInst = nullptr;
static wchar_t   g_selfDir[MAX_PATH] = {0};

// debug 位掩码：dump\ 下的三种产物各自独立开关
#define DBG_LOG         1       // SC1Subtitle.log
#define DBG_CSV         2       // dump.csv（含 LS0 读追踪）
#define DBG_DMP         4       // 崩溃转储 *.dmp
#define DBG_DEFAULT     (DBG_LOG | DBG_DMP)

struct SubCfg
{
    std::wstring dir;              // YAML 所在目录（字体同目录）
    std::wstring fontPath;         // 字体文件（不存在时=家族名）
    std::wstring face;             // 由 TTF name 表解析出的家族名（失败为空）
    int  sizePx = 14;
    int  bgTransparency = 75;
    bool renderTalk = true;        // Talk(native 1408) 来源的字幕：默认开
    bool readProbe = false;        // [RF] 读取探针：记录 LM0/SM0/SS0/ima/wav 的 ReadFile
    bool readDump = false;         // [RFDUMP] 把 SM0/LM0/IMA/WAV 的读缓冲落盘
    bool renderSpeech = false;     // Speech(native 1407) 来源的字幕：默认关
    bool unknownAsTalk = true;     // 没有 Speech/Talk 标记的事件：按 Talk 显示（默认开）
    int  lingerMs = 1000;          // 主字幕：音频结束后继续停留的时间
    double lineHeight = 1.2;       // 行高倍数（相对字体像素高）：默认 1.2
    int  debugMask = DBG_DEFAULT;  // 调试产物位掩码：1=log 2=csv 4=dmp；默认 log+dmp
    // ---- 呼喝通道（独立框）----
    bool barkChannel = true;       // 呼喝/通用对话单独一条渲染通道
    int  barkSizePx = 12;          // 呼喝框字号（480p 基准）
    int  barkTransparency = 75;    // 呼喝框黑底透明度
    int  barkLingerMs = 500;       // 呼喝字幕在音频时长后继续停留
    std::wstring barkWrap = L"*";  // 呼喝字幕两侧的装饰字符（空 = 不装饰）
    // ---- 过场动画字幕（Videos\*.bik + 同名 .srt）----
    bool videoEnabled = true;      // 是否接管过场动画字幕（false = 完全不碰视频）
    int  videoSizePx = 14;         // 过场字幕字号（480p 基准）
    int  videoTransparency = 75;   // 过场字幕黑底透明度
    bool yamlFound = false;
};
static SubCfg g_cfg;
static int    g_bgAlpha = 64;        // 主字幕黑底 alpha（75% 透明 → 64）
static int    g_barkAlpha = 64;      // 呼喝框黑底 alpha
static int    g_videoAlpha = 64;     // 过场字幕黑底 alpha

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

// <asi目录>\dump —— 日志 / dump.csv / 崩溃转储的唯一落点
static std::wstring DumpDirW()
{
    static std::wstring cached;
    if (!cached.empty()) return cached;
    cached = SelfDir() + L"\\dump";
    CreateDirectoryW(cached.c_str(), nullptr);   // 已存在时返回 ERROR_ALREADY_EXISTS，忽略
    return cached;
}

// ---------- 崩溃抓取 ----------
// GPF 时写 dump\SC1Subtitle_crash_*.{txt,dmp}。dbghelp 在正常帧里加载；
// 处理函数只用定长缓冲 + Win32 API，busy 标志 + SEH 防止递归崩溃。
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
    if (!(g_cfg.debugMask & DBG_DMP)) { Log("[CRASH] disabled by yaml (debug 无 dmp 位)\n"); return; }
    std::wstring d = DumpDirW();                 // 转储与日志/csv 同放 dump 目录
    WideCharToMultiByte(CP_ACP, 0, d.c_str(), -1, g_crashDirA, sizeof(g_crashDirA) - 1, nullptr, nullptr);
    HMODULE dbg = LoadLibraryW(L"dbghelp.dll");
    if (dbg) g_pfnMiniDump = (PFN_MiniDumpWriteDump)GetProcAddress(dbg, "MiniDumpWriteDump");
    g_prevCrashFilter = SetUnhandledExceptionFilter(CrashFilter);
    Log("[CRASH] handler ready (minidump=%s dir=%s)\n", g_pfnMiniDump ? "yes" : "no", g_crashDirA);
}

// ---------- TTF/OTF name 表：家族名（nameID 1，回退 4）----------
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
    int sizePx = 14, trans = 75;
    bool renderTalk = true, renderSpeech = false, unknownAsTalk = true;
    bool readProbe = false;
    bool readDump = false;
    int lingerMs = 1000;
    double lineHeight = 1.2;
    int  debugMask = DBG_DEFAULT;
    bool videoEnabled = true;
    bool barkChannel = true;
    int  barkSize = 12, barkTrans = 75, barkLinger = 500;
    std::wstring barkWrap = L"*";
    int  videoSize = 14, videoTrans = 75;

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
                    // 兼容 key=value 与 key: value
                    size_t sep = t.find(L'=');
                    if (sep == std::wstring::npos) sep = t.find(L':');
                    if (sep != std::wstring::npos)
                    {
                        std::wstring key = TrimW(t.substr(0, sep));
                        // yaml 的键写作 [键]，这里去掉方括号
                        if (key.size() >= 2 && key.front() == L'[' && key.back() == L']')
                            key = TrimW(key.substr(1, key.size() - 2));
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
                        {
                            // 位掩码；兼容旧写法 true/false（true = 默认位，false = 0）
                            if (val == L"true" || val == L"yes" || val == L"on")       debugMask = DBG_DEFAULT;
                            else if (val == L"false" || val == L"no" || val == L"off") debugMask = 0;
                            else                                                        debugMask = ParseIntW(val, debugMask);
                        }
                        else if (key == L"readprobe" || key == L"read_probe")
                            readProbe = ParseBoolW(val, readProbe);
                        else if (key == L"readdump" || key == L"read_dump")
                            readDump = ParseBoolW(val, readDump);
                        else if (key == L"video" || key == L"video_subtitle" || key == L"video_subs")
                            videoEnabled = ParseBoolW(val, videoEnabled);
                        else if (key == L"video_size" || key == L"video_font_size" || key == L"video_px")
                            videoSize = ParseIntW(val, videoSize);
                        else if (key == L"video_transparency" || key == L"video_bg_transparency")
                            videoTrans = ParseIntW(val, videoTrans);
                        else if (key == L"bark_channel" || key == L"bark_box" || key == L"bark_subs")
                            barkChannel = ParseBoolW(val, barkChannel);
                        else if (key == L"bark_size" || key == L"bark_font_size" || key == L"bark_px")
                            barkSize = ParseIntW(val, barkSize);
                        else if (key == L"bark_transparency" || key == L"bark_bg_transparency")
                            barkTrans = ParseIntW(val, barkTrans);
                        else if (key == L"bark_linger" || key == L"bark_linger_ms")
                            barkLinger = ParseIntW(val, barkLinger);
                        else if (key == L"bark_wrap")
                            barkWrap = val;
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
    if (barkSize < 6)  barkSize = 6;
    if (barkSize > 96) barkSize = 96;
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
    g_cfg.debugMask = debugMask & (DBG_LOG | DBG_CSV | DBG_DMP);
    g_cfg.videoEnabled = videoEnabled;
    g_cfg.barkChannel = barkChannel;
    g_cfg.barkSizePx = barkSize;
    g_cfg.barkTransparency = barkTrans;
    g_cfg.barkLingerMs = barkLinger;
    g_cfg.barkWrap = barkWrap;
    g_cfg.videoSizePx = videoSize;
    g_cfg.videoTransparency = videoTrans;
    if (barkTrans < 0) barkTrans = 0;
    if (barkTrans > 100) barkTrans = 100;
    if (videoTrans < 0) videoTrans = 0;
    if (videoTrans > 100) videoTrans = 100;
    if (barkLinger < 0) barkLinger = 0;
    if (barkLinger > 10000) barkLinger = 10000;
    g_bgAlpha = (255 * (100 - trans) + 50) / 100;
    if (g_bgAlpha < 0) g_bgAlpha = 0;
    if (g_bgAlpha > 255) g_bgAlpha = 255;
    g_barkAlpha = (255 * (100 - barkTrans) + 50) / 100;
    if (g_barkAlpha < 0) g_barkAlpha = 0;
    if (g_barkAlpha > 255) g_barkAlpha = 255;
    g_videoAlpha = (255 * (100 - videoTrans) + 50) / 100;
    if (g_videoAlpha < 0) g_videoAlpha = 0;
    if (g_videoAlpha > 255) g_videoAlpha = 255;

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

    Log("[CFG] %ls  yaml=%d font=%ls size=%d transparency=%d%% (alpha=%d) linger=%dms talk=%d speech=%d unknown=%d "
        "readprobe=%d readdump=%d line_height=%.2f debug=%d (log=%d csv=%d dmp=%d) "
        "bark=%d bark_size=%d bark_trans=%d bark_linger=%d bark_wrap=%ls "
        "video=%d video_size=%d video_trans=%d face=%ls\n",
        g_cfg.dir.c_str(), (int)g_cfg.yamlFound,
        g_cfg.fontPath.empty() ? fontName.c_str() : g_cfg.fontPath.c_str(),
        g_cfg.sizePx, g_cfg.bgTransparency, g_bgAlpha, g_cfg.lingerMs,
        (int)g_cfg.renderTalk, (int)g_cfg.renderSpeech, (int)g_cfg.unknownAsTalk,
        (int)g_cfg.readProbe, (int)g_cfg.readDump, g_cfg.lineHeight, g_cfg.debugMask,
        (g_cfg.debugMask & DBG_LOG) ? 1 : 0, (g_cfg.debugMask & DBG_CSV) ? 1 : 0,
        (g_cfg.debugMask & DBG_DMP) ? 1 : 0,
        (int)g_cfg.barkChannel, g_cfg.barkSizePx, g_cfg.barkTransparency, g_cfg.barkLingerMs,
        g_cfg.barkWrap.c_str(),
        (int)g_cfg.videoEnabled, g_cfg.videoSizePx, g_cfg.videoTransparency,
        g_cfg.face.empty() ? L"(默认)" : g_cfg.face.c_str());
}

// ---------- 配置 ----------
// demo 字幕（默认关闭）：仅用于空包时验证渲染管线。
#define DEMO_SUBTITLE_ID  0u
#define DEMO_DURATION_MS  8000
static const wchar_t* DEMO_FALLBACK = L"TEST SUBTITLE AAAA";

// 1 = 用 SND 声音请求的 a2[0] 投喂真实字幕；0 = 只出日志观察
#ifndef SC1SUB_FEED
#define SC1SUB_FEED 1
#endif

// 【组头兜底】row=0/1/2 的事件表里无键，引擎也不告知抽中哪句。
// 优先取真实行号（LastEvent→editorId / payhead / 全长反查），全失败才轮转取句；
// 宁可显示一句可能不准的，也不让屏幕空着。改成 0 = 宁缺勿错。
#ifndef SC1SUB_GROUP_ROTATE
#define SC1SUB_GROUP_ROTATE 1
#endif

// 采样节点钩子挂上后必须停用轮转：否则先闪一句猜的，几毫秒后才被真句替换。
// 钩子没挂上（SND 版本不符）时仍退回轮转。
static bool g_rotateFallback = (SC1SUB_GROUP_ROTATE != 0);

// 【dump/dump.csv】把捕获到的每条字幕落盘（含"抓到但没上屏"的），见 DumpLine。
#ifndef SC1SUB_DUMP
#define SC1SUB_DUMP 1
#endif

// 缺省字体（yaml 的 font= 优先）。
static const wchar_t* FONT_FILE_DEFAULT = L"ChangBanDianSong-16-SC.ttf";

// ---------- [SubTitle] 表 ----------
static std::unordered_map<uint32_t, std::wstring> g_subs;
static std::unordered_map<uint32_t, bool> g_forced;   // [$$] 特殊放行：绕过 speech/talk 开关
static std::unordered_map<uint32_t, std::vector<uint32_t>> g_sceneIds;  // scene → 可用句 id（升序）
static std::unordered_map<uint32_t, unsigned> g_sceneCursor;           // scene → 轮转游标
// scene -> (最小有效 row, 对应字幕 id)；只用于日志统计 fallback scenes=N。
static std::unordered_map<uint32_t, std::pair<uint32_t, uint32_t>> g_firstRow;

// ---------- 文本读取 ----------
// 支持 UTF-16LE/BE（BOM）、UTF-8、ANSI。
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

// ---------- 语言扩展名 ----------
// 游戏按 [Engine.Engine] Language=<ext> 读 Localization\HUD.<ext>；
// 只认 [Engine.Engine] 这一节，[Editor.EditorEngine] 的 Language=None 不能误取。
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

// 字幕表解析：一行一条 <id>=<文本>；`;` 注释；全 '=' 行是分区线；
// 区块标记 [##]/[@@]/[$$] 控制加载与放行（见下）。同一 id 以最后一次为准。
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
        // 区块标记：[##] 正常加载 / [@@] 不加载 / [$$] 放行（绕过来源开关）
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

// 组头兜底表：每个 scene 收集可用句（row>=3、非占位），按 row 升序轮转。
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

    // 按 ini 的 Language 选文件，再回退 .chs / .int，最后目录里任意 HUD.*
    std::wstring lang = IniLanguage();
    std::vector<std::wstring> names;
    if (!lang.empty()) names.push_back(L"HUD." + lang);
    if (_wcsicmp(lang.c_str(), L"chs") != 0) names.push_back(L"HUD.chs");
    if (_wcsicmp(lang.c_str(), L"int") != 0) names.push_back(L"HUD.int");

    HANDLE h = INVALID_HANDLE_VALUE;
    std::wstring path;
    // 优先读部署目录下的独立字幕表 <asi>\SC1Subtitle\Subtitle.txt。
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

// 一条渲染通道的纹理缓存：主字幕（剧情/对白）与呼喝字幕各一份。
struct TexSlot
{
    void* tex = nullptr;
    int   texW = 0, texH = 0;    // 纹理分配尺寸（2 的幂）
    int   texUW = 0, texUH = 0;  // 实际内容尺寸（UV 按这个比例取）
    int   px = 0;                // 烘焙时的字号
    int   scrW = 0;              // 烘焙时的屏幕宽（影响换行）
    int   lastLineTop = 0;       // 最后一行在纹理内的 y（贴住锚点）
    int   bgAlpha = 64;          // 黑底 alpha（随通道透明度变化要重烘）
    bool  dirty = false;         // 文本变了，强制重烘
    std::wstring text;
    std::vector<std::wstring> lines;
};
static TexSlot g_slotMain;
static TexSlot g_slotBark;
static TexSlot g_slotVideo;

// ---------- 时长（IMA 字节数）→ 行号反查 ----------
// 数据来自 MAPS.LM0 + HUD（subtitle_bytes.h）；bytes = 秒 × 8000。
// 取同 scene 内最近邻，且次近距至少差 2 字节，否则判歧义（宁缺勿错）。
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

// ---------- 覆盖仲裁 ----------
// A. 同文本重复触发 → 忽略（不重定时），避免永远卡在同一句；
// B. 每条最少可见 SUB_MIN_MS，未满则挂起新句（队列深度 1）；
// C. 挂起超过 SUB_PEND_TTL_MS 丢弃——过期的呼喝显示出来反而是错的。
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

static long long ClampDurMs(long long ms);

static long long SubDurMs(const std::wstring& t, float seconds)
{
    if (seconds > 0) return (long long)(seconds * 1000);
    // 兜底估算（拿不到真实音频时长时）：中文约 5 字/秒，最短 0.8s，最长 10s
    long long ms = 500 + (long long)t.size() * 200;
    if (ms < 800)  ms = 800;
    if (ms > 10000) ms = 10000;
    return ms;
}

// 查某个 ID 的 IMA 字节数（覆盖有限，但比按字数估算准）。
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
    // 时长 = 音频时长 + 本通道 linger（只加一次）；durMs=0 表示拿不到音频长度，按字数估算。
    g_dur_ms = ClampDurMs((durMs > 0 ? durMs : SubDurMs(text, 0)) + g_cfg.lingerMs);
    g_start_ms = (long long)GetTickCount64();
    if (isReal) g_realSeen = true;
    g_slotMain.dirty = true;        // 同长度不同字也要重建
    // via=句子来源精度（exact/fallback）；src=事件来源（node/sndreq），两者不同。
    Log("[FEED] %s id=%u dur=%d len=%d via=%s from=%s type=%s\n",
        isReal ? "hit" : "demo", id, (int)g_dur_ms, (int)g_text.size(),
        isFallback ? "fallback" : "exact", src, typeTag);
#if SC1SUB_DUMP
    if (isReal)
        DumpLine(id, text, typeTag, src);
#endif
}

// 呼喝通道（定义在下方）
static void PushBark(uint32_t id, const std::wstring& text, long long durMs,
                     const char* typeTag, const char* src);

// 仲裁后投喂（exact = 表里查到的具体句；isFallback = 组头兜底）
static void PushText(uint32_t id, const std::wstring& text, long long durMs,
                     bool isReal, bool isFallback, const char* typeTag = "unknown",
                     const char* src = "unknown", bool bark = false)
{
    if (text.empty()) return;
    if (bark && g_cfg.barkChannel) { PushBark(id, text, durMs, typeTag, src); return; }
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

// 精确句通道：采样节点给出的是确定句，直接替换（不受 SUB_MIN_MS 约束）并清挂起项。
static void PushTextExact(uint32_t id, const std::wstring& text, long long durMs,
                          const char* typeTag = "unknown", const char* src = "unknown",
                          bool bark = false)
{
    if (text.empty()) return;
    if (bark && g_cfg.barkChannel) { PushBark(id, text, durMs, typeTag, src); return; }
    if (!g_text.empty() && text == g_text)
    {
        g_realSeen = true;
        return;                       // 同一句在屏上，不重定时
    }
    g_pendOn = false;
    ApplySubtitle(id, text, durMs, true, false, typeTag, src);
}

// ---------- 呼喝通道（独立渲染框） ----------
// bark/通用对话不再占用主字幕通道：它只顶掉自己的框。
static std::wstring g_barkText;
static long long    g_barkStart = 0, g_barkDur = 0;
static std::wstring g_barkPendText;
static uint32_t     g_barkPendId = 0;
static long long    g_barkPendAt = 0, g_barkPendDur = 0;
static bool         g_barkPendOn = false;
static const char*  g_barkPendType = "talk";
static const char*  g_barkPendSrc  = "unknown";
#define BARK_MIN_MS      600
#define BARK_PEND_TTL_MS 1000

static std::wstring BarkDecorated(const std::wstring& t)
{
    if (g_cfg.barkWrap.empty()) return t;
    return g_cfg.barkWrap + t + g_cfg.barkWrap;
}

static void ApplyBark(uint32_t id, const std::wstring& text, long long durMs,
                      const char* typeTag, const char* src)
{
    g_barkText = BarkDecorated(text);
    // 同主字幕：音频时长 + 呼喝通道自己的 linger（主字幕 linger 不再叠加）
    g_barkDur = (durMs > 0 ? durMs : SubDurMs(text, 0)) + g_cfg.barkLingerMs;
    if (g_barkDur < 800)   g_barkDur = 800;
    if (g_barkDur > 10000) g_barkDur = 10000;
    g_barkStart = (long long)GetTickCount64();
    g_slotBark.dirty = true;
    g_realSeen = true;
    Log("[FEED] bark id=%u dur=%d len=%d from=%s\n", id, (int)g_barkDur, (int)text.size(), src);
#if SC1SUB_DUMP
    DumpLine(id, text, typeTag, src);
#endif
}

static void PushBark(uint32_t id, const std::wstring& text, long long durMs,
                     const char* typeTag, const char* src)
{
    if (text.empty()) return;
    long long now = (long long)GetTickCount64();
    bool showing = !g_barkText.empty() && g_barkStart > 0 && now >= g_barkStart &&
                   (now - g_barkStart) < g_barkDur;
    if (showing && g_barkText == BarkDecorated(text)) return;   // 同句仍在屏上
    if (!showing)
    {
        g_barkPendOn = false;
        ApplyBark(id, text, durMs, typeTag, src);
        return;
    }
    if (now - g_barkStart < BARK_MIN_MS)
    {
        g_barkPendText = text; g_barkPendId = id; g_barkPendAt = now;
        g_barkPendDur = durMs; g_barkPendOn = true;
        g_barkPendType = typeTag; g_barkPendSrc = src;
        g_realSeen = true;
        return;
    }
    g_barkPendOn = false;
    ApplyBark(id, text, durMs, typeTag, src);
}

static void PumpBark(long long now)
{
    if (!g_barkPendOn) return;
    if (now - g_barkPendAt > BARK_PEND_TTL_MS) { g_barkPendOn = false; return; }
    bool showing = !g_barkText.empty() && g_barkStart > 0 && now >= g_barkStart &&
                   (now - g_barkStart) < g_barkDur;
    if (showing && now - g_barkStart < BARK_MIN_MS) return;
    uint32_t id = g_barkPendId; std::wstring t = g_barkPendText;
    long long dur = g_barkPendDur;
    const char* type = g_barkPendType;
    const char* src  = g_barkPendSrc;
    g_barkPendOn = false;
    ApplyBark(id, t, dur, type, src);
}

// ---------- dump/dump.csv + LS0 音频段追踪 ----------
// 列：id,text,type,audio,t_ms,audio_ms,src（debug=false 时关闭）。
// 音频按段序号 1:1 配对：每行认领「本行时刻之后最早的一段未用 LS0 音频」。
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

// ---------- LS0 读追踪 ----------
// 按到达顺序记音频段：同一文件、偏移连续的 Read 合并为一段。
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
    // 只有需要 LS0 读追踪（csv 配对）或读探针时才装
    if (!(g_cfg.debugMask & DBG_CSV) && !g_cfg.readProbe && !g_cfg.readDump) return;
    static HMODULE seen[4] = { nullptr, nullptr, nullptr, nullptr };
    static const wchar_t* mods[4] = {
        L"SNDDSound3DDLL_VBR.dll", L"SNDext_VBR.dll", L"SNDdbgV.dll", L"Core.dll"
    };
    for (int i = 0; i < 4; ++i)
    {
        HMODULE m = GetModuleHandleW(mods[i]);
        if (!m || m == seen[i]) continue;          // 没加载 / 还是同一个模块
        if (seen[i])                                // 模块重载 → 旧 IAT 补丁失效，重打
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

// 段序号 1:1 认领：每行拿「本行之后最早的一段未用音频」，允许 300ms 提前量。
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

// 列：t_ms（字幕行时刻）、audio_ms（音频段时刻）、src（node/sndreq/unknown）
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
    g_dumpEnabled = (g_cfg.debugMask & DBG_CSV) != 0;
    if (!g_dumpEnabled) { Log("[DUMP] disabled by yaml (debug 无 csv 位)\n"); return; }

    // 固定 dump\dump.csv，每次启动清空重写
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
    long long dur = g_pendDur;          // 0 = 未知，ApplySubtitle 会按字数估算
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

// ---------- 字体 ----------
// 字号来自 yaml 的 size（480p 基准），按窗口缩放后吸附到 size 的整数倍，
// 像素字体只有整数倍才锐利。
#define SUB_FONT_BASE_H   480

static HFONT g_font   = nullptr;
static int   g_fontPx = 0;          // 当前字体实际像素高（0 = 未建）

static int SubFontPx(int scrW, int scrH, int baseIn = 0)
{
    // 相对窗口大小：取「宽度系数 / 高度系数」的较小者（16:9/4:3 与高度等价，
    // 超宽屏不会被宽度放大），再吸附到 base 的整数倍保持像素字体锐利。
    int base = baseIn > 0 ? baseIn : (g_cfg.sizePx > 0 ? g_cfg.sizePx : 14);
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

static int NextPow2(int v)
{
    int p = 1;
    while (p < v) p <<= 1;
    return p;
}

// 黑底白字 DIB → A8R8G8B8：底色 A=g_bgAlpha，字形 A=255，按亮度插值。
#define SUB_FG_ALPHA   255     // 字不透明

static void DibToArgb(int w, int h, const void* bits, int pitch, void* dst, int dpitch, int bgA)
{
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

static bool BuildTexture(void* dev, int scrW, int scrH, const std::wstring& text, TexSlot& s,
                         int basePx, int bgAlpha)
{
    int px = SubFontPx(scrW, scrH, basePx);
    if (!EnsureFont(px)) return false;

    // 同一句 + 同一字号 + 同一黑底 + 同一屏幕宽只烘一次
    if (s.dirty) { s.dirty = false; s.text.clear(); }
    if (s.tex && s.text == text && s.texW > 0 && s.px == px && s.scrW == scrW
        && s.bgAlpha == bgAlpha)
        return true;

    // 量文字/换行：用屏幕 DC（不选中任何资源），避免随后的 EnsureDib 重建设备 DC
    HDC measure = GetDC(nullptr);
    if (!measure) { Log("[TEX] GetDC failed\n"); return false; }
    HFONT oldF = (HFONT)SelectObject(measure, g_font);

    // 黑底四周留白（纯视觉，让黑框像一条字幕条而不是紧贴字形）；随字号缩放
    const int PAD_X = px / 2 + 2, PAD_Y = px / 6 + 2;
    // 字幕框最多占窗口 80%（左右各留 10%，防触边）
    int boxW = scrW > 0 ? (scrW * 80) / 100 : 512;
    int margin = px;
    int maxTextW = boxW - margin * 2;
    if (maxTextW < px * 4) maxTextW = px * 4;      // 极端小窗口也不至于一字一行
    // 纹理硬上限 2048：内容宽度必须留出左右留白，否则 tw>texW 会越界写纹理
    int maxContentW = 2048 - PAD_X * 2;
    if (maxTextW > maxContentW) maxTextW = maxContentW;

    int linePitch = 0, lineTextH = 0;
    WrapText(measure, text, maxTextW, s.lines, &linePitch, &lineTextH);

    std::vector<int> lineW;
    int maxLineW = 0;
    for (auto& ln : s.lines)
    {
        SIZE z = {0, 0};
        if (!ln.empty()) GetTextExtentPoint32W(measure, ln.c_str(), (int)ln.size(), &z);
        lineW.push_back(z.cx);
        if (z.cx > maxLineW) maxLineW = z.cx;
    }
    SelectObject(measure, oldF);
    ReleaseDC(nullptr, measure);

    int nLines = (int)s.lines.size();
    if (nLines < 1) nLines = 1;
    int tw = maxLineW + PAD_X * 2;
    int th = (nLines - 1) * linePitch + lineTextH + PAD_Y * 2;
    if (tw < 8) tw = 8;
    if (th < 8) th = 8;
    if (scrW > 0 && tw > scrW) tw = scrW;
    if (scrH > 0 && th > scrH) th = scrH;
    s.lastLineTop = PAD_Y + (nLines - 1) * linePitch;

    // D3D8 要求纹理尺寸为 2 的幂：分配用 NextPow2，内容只占左上角，UV 按比例缩。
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
    for (int i = 0; i < (int)s.lines.size(); ++i)
    {
        int lx = (tw - lineW[i]) / 2;
        if (lx < PAD_X) lx = PAD_X;
        TextOutW(g_mdc, lx, PAD_Y + i * linePitch,
                 s.lines[i].c_str(), (int)s.lines[i].size());
    }
    GdiFlush();

    // 建/重建纹理
    if (s.tex && (s.texW != texW || s.texH != texH))
    {
        T_Release(s.tex); s.tex = nullptr; s.texW = s.texH = 0;
    }
    if (!s.tex)
    {
        void* t = nullptr;
        HRESULT hr = D_CreateTexture(dev, (UINT)texW, (UINT)texH, 1, 0, FMT_A8R8G8B8, POOL_MANAGED, &t);
        if (FAILED(hr) || !t) { Log("[TEX] CreateTexture fail hr=%08X w=%d h=%d\n", (unsigned)hr, texW, texH); return false; }
        s.tex = t; s.texW = texW; s.texH = texH;
    }

    D3LOCKED_RECT lr = {0, nullptr};
    HRESULT hl = T_LockRect(s.tex, 0, &lr, nullptr, 0);
    if (FAILED(hl) || !lr.pBits) { Log("[TEX] LockRect fail hr=%08X\n", (unsigned)hl); return false; }
    // 先把整张纹理清零：内容只占左上角，线性采样在边界会读到邻居像素
    ZeroMemory(lr.pBits, (size_t)lr.Pitch * (size_t)s.texH);
    DibToArgb(tw, th, g_bits, g_dibW * 4, lr.pBits, lr.Pitch, bgAlpha);
    T_UnlockRect(s.tex, 0);

    s.texUW = tw; s.texUH = th;
    s.text = text;
    s.px = px;
    s.scrW = scrW;
    s.bgAlpha = bgAlpha;
    static int n = 0;
    if (n++ < 10) Log("[TEX] built %dx%d (tex %dx%d) px=%d lines=%d len=%d scr=%dx%d\n",
                      tw, th, s.texW, s.texH, px, (int)s.lines.size(), (int)text.size(), scrW, scrH);
    return true;
}

// 顶点：XYZRHW + DIFFUSE + TEX1
struct Vtx { float x, y, z, rhw; DWORD color; float u, v; };

// 把已烘好的纹理画到 (居中, topY)；返回实际顶部坐标与高度。
static bool DrawSlot(void* dev, int scrW, int scrH, TexSlot& s, int topY, int* outTop, int* outH)
{
    if (!s.tex) return false;

    int cw = s.texUW > 0 ? s.texUW : s.texW;   // 内容尺寸（纹理左上角）
    int ch = s.texUH > 0 ? s.texUH : s.texH;
    // UV 上限 = 内容占比（纹理是 2 的幂，内容只占左上角）
    float uMax = s.texW > 0 ? (float)cw / (float)s.texW : 1.0f;
    float vMax = s.texH > 0 ? (float)ch / (float)s.texH : 1.0f;

    // X 居中；topY 由调用方按锚点算好。
    int x = (scrW - cw) / 2;
    int y = topY;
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
    D_SetTexture(dev, 0, s.tex);
    HRESULT hr = D_DrawPrimitiveUP(dev, PT_TRIANGLESTRIP, 2, v, sizeof(Vtx));

    if (began) D_EndScene(dev);

    // ================= 还原现场 =================
    D_SetTexture(dev, 0, oldTex);
    if (oldTex) ((ULONG(__stdcall*)(void*))D3Vt(oldTex)[2])(oldTex);   // GetTexture 加了引用，补一次 Release
    D_SetVertexShader(dev, oldVS);
    D_SetPixelShader(dev, oldPS);
    for (int i = 0; i < RS_COUNT; ++i)  D_SetRenderState(dev, kRSList[i], oldRS[i]);
    for (int i = 0; i < TSS_COUNT; ++i) D_SetTextureStageState(dev, 0, kTSSList[i], oldTSS[i]);

    if (outTop) *outTop = y;
    if (outH) *outH = ch;
    static int n = 0, nf = 0;
    if (n++ < 4) Log("[DRAW] ok hr=%08X x=%d y=%d tex=%dx%d scr=%dx%d vs=%08X ps=%08X\n",
                     (unsigned)hr, x, y, s.texW, s.texH, scrW, scrH, (unsigned)oldVS, (unsigned)oldPS);
    if (FAILED(hr) && nf++ < 10)
        Log("[DRAW] fail hr=%08X began=%d x=%d y=%d scr=%dx%d\n",
            (unsigned)hr, (int)began, x, y, scrW, scrH);
    return SUCCEEDED(hr);
}

static bool DrawSlotGuarded(void* dev, int scrW, int scrH, TexSlot& s, int topY,
                            int* outTop, int* outH)
{
    __try { return DrawSlot(dev, scrW, scrH, s, topY, outTop, outH); }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
        Log("[DRAW] SEH caught code=%08X\n", GetExceptionCode());
        return false;
    }
}

// 烘焙 + 按 480p 锚点（440 = 91.67%）画到指定槽。
static bool DrawTextAt(void* dev, int scrW, int scrH, const std::wstring& text,
                       TexSlot& s, int anchor480, int* outTop, int* outH, int basePx,
                       int bgAlpha)
{
    if (!BuildTexture(dev, scrW, scrH, text, s, basePx, bgAlpha)) return false;
    int baseline = (int)((float)scrH * ((float)anchor480 / 480.0f));
    int y = baseline - s.lastLineTop;
    return DrawSlotGuarded(dev, scrW, scrH, s, y, outTop, outH);
}

// ---------- 前向声明 ----------
static void EnsureEchelonProbes();
static void EnsureSndHook();

// SEH 兜底：钩子里的异常必须拦下，不能冒泡成游戏 GPF。
// 薄包装里不放 C++ 对象，避免 __try 与展开冲突（C2712）。
static void DrainNodeEvents();     // 定义在采样节点钩子一节（文件后半）

// ============================================================================
// 过场动画字幕：Videos\*.bik + 同名 .srt
// ----------------------------------------------------------------------------
// 不重编码视频；IAT 钩 D3DDrv 对 binkw32 的导入，按 FrameNum 取句，
// 复用游戏内字幕的绘制管线在 Present 前叠字。
//   _BinkOpen@8            文件名 -> <SC1Subtitle>\VideoSubs\<名>.srt
//   _BinkCopyToBuffer@28   读 BINK+0x0C FrameNum（窗口/贴图播放走 Rect 版）
//   _BinkCopyToBufferRect@44
//   _BinkClose@4           清空
// BINK：+0x00 Width +0x04 Height +0x08 Frames +0x0C FrameNum；
// 帧率取 .bik 头 +0x1C 分子 / +0x20 分母。
// ============================================================================
struct VidCue { double a, b; std::wstring text; };
struct VidState
{
    std::vector<VidCue> cues;
    double fps = 0.0;
    std::wstring base;             // 当前视频名（不含目录/扩展名）
};
static SRWLOCK       g_vidLock = SRWLOCK_INIT;
static VidState      g_vid;
// 热字段全部用原子量：Bink 拷贝线程只写原子，不拿锁、不做 IO。
static std::atomic<void*>     g_vidHandle{nullptr};   // 当前 BINK*
static std::atomic<bool>      g_vidActive{false};
static std::atomic<unsigned>  g_vidFrame{0};
static std::atomic<long long> g_vidOpenTick{0};
static std::atomic<long long> g_vidFirstTick{0};
static std::atomic<long long> g_vidLastTick{0};
static std::atomic<unsigned>  g_vidCopies{0};

// BINK 指针只在游戏线程/渲染线程里有效；读 FrameNum 用 SEH 兜底，指针失效也不许崩。
static bool ReadBinkFrame(void* bink, unsigned* out)
{
    __try
    {
        *out = *(const unsigned*)((const char*)bink + 0x0C);
        return true;
    }
    __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}

static bool ReadFileBytesW(const std::wstring& path, std::string& out)
{
    HANDLE h = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
                           nullptr, OPEN_EXISTING, 0, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    DWORD sz = GetFileSize(h, nullptr);
    if (sz == INVALID_FILE_SIZE || sz == 0 || sz > 8u * 1024 * 1024)
    { CloseHandle(h); return false; }
    out.resize(sz);
    DWORD rd = 0;
    BOOL ok = ReadFile(h, &out[0], sz, &rd, nullptr);
    CloseHandle(h);
    if (!ok || rd == 0) return false;
    out.resize(rd);
    return true;
}

// UTF-8（可带 BOM）优先，失败按系统 ANSI 解。SRT 都是 UTF-8。
static std::wstring BytesToWide(const std::string& b)
{
    const char* p = b.data();
    int n = (int)b.size();
    if (n >= 3 && (unsigned char)p[0] == 0xEF && (unsigned char)p[1] == 0xBB &&
        (unsigned char)p[2] == 0xBF) { p += 3; n -= 3; }
    if (n <= 0) return std::wstring();
    UINT cp = CP_UTF8;
    int wn = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, p, n, nullptr, 0);
    if (wn <= 0)
    {
        cp = CP_ACP;
        wn = MultiByteToWideChar(CP_ACP, 0, p, n, nullptr, 0);
        if (wn <= 0) return std::wstring();
    }
    std::wstring w;
    w.resize(wn);
    MultiByteToWideChar(cp, 0, p, n, &w[0], wn);
    return w;
}

// "00:01:02,500" -> 62.5 秒；失败返回 -1
static double ParseSrtTime(const std::wstring& s, size_t& pos)
{
    // 允许前后空白
    while (pos < s.size() && (s[pos] == L' ' || s[pos] == L'\t')) ++pos;
    int hh = 0, mm = 0, ss = 0, ms = 0;
    if (swscanf_s(s.c_str() + pos, L"%d:%d:%d,%d", &hh, &mm, &ss, &ms) != 4)
    {
        if (swscanf_s(s.c_str() + pos, L"%d:%d:%d.%d", &hh, &mm, &ss, &ms) != 4)
            return -1.0;
    }
    // 找到时间串结尾
    while (pos < s.size())
    {
        wchar_t c = s[pos];
        if ((c >= L'0' && c <= L'9') || c == L':' || c == L',' || c == L'.') ++pos;
        else break;
    }
    return hh * 3600.0 + mm * 60.0 + ss + ms / 1000.0;
}

static bool ParseSrt(const std::wstring& text, std::vector<VidCue>& cues)
{
    cues.clear();
    size_t pos = 0;
    std::vector<std::wstring> lines;
    while (pos <= text.size())
    {
        size_t e = text.find(L'\n', pos);
        std::wstring ln = text.substr(pos, e == std::wstring::npos ? std::wstring::npos : e - pos);
        if (!ln.empty() && ln.back() == L'\r') ln.pop_back();
        lines.push_back(ln);
        if (e == std::wstring::npos) break;
        pos = e + 1;
    }
    for (size_t i = 0; i < lines.size();)
    {
        // 跳过空行/序号行，找时间轴行
        std::wstring t = TrimW(lines[i]);
        size_t arrow = t.find(L"-->");
        if (arrow == std::wstring::npos)
        {
            // 序号行之后再找一行；普通正文行跳过
            ++i;
            continue;
        }
        size_t p = 0;
        double a = ParseSrtTime(t, p);
        size_t p2 = arrow + 3;
        double b = ParseSrtTime(t, p2);
        if (a < 0 || b < 0 || b < a) { ++i; continue; }
        ++i;
        std::wstring body;
        while (i < lines.size())
        {
            std::wstring ln = lines[i];
            std::wstring tr = TrimW(ln);
            if (tr.empty()) break;                  // 空行 = 本条结束
            if (tr.find(L"-->") != std::wstring::npos) break;   // 下一条（缺空行）
            if (!body.empty()) body += L'\n';
            body += ln;                             // 保留行内原样（含全角空格）
            ++i;
        }
        body = TrimW(body);
        if (!body.empty()) cues.push_back({ a, b, body });
        // 跳过本条后的空行
        while (i < lines.size() && TrimW(lines[i]).empty()) ++i;
    }
    // 按开始时间排序（SRT 正常有序；容错）
    std::sort(cues.begin(), cues.end(),
              [](const VidCue& x, const VidCue& y) { return x.a < y.a; });
    return !cues.empty();
}

static std::wstring VideoBaseName(const char* name)
{
    if (!name || !*name) return std::wstring();
    char a[MAX_PATH * 2] = {0};
    lstrcpynA(a, name, sizeof(a));
    char* base = a;
    for (char* p = a; *p; ++p)
        if (*p == '\\' || *p == '/') base = p + 1;
    char* dot = strrchr(base, '.');
    if (dot && !_stricmp(dot, ".bik")) *dot = 0;
    wchar_t w[512] = {0};
    MultiByteToWideChar(CP_ACP, 0, base, -1, w, 512);
    return w;
}

// .bik 头：0x1C 分子 / 0x20 分母。name 可能是相对 system 的路径，逐个候选找文件。
static double BikFps(const char* name)
{
    if (!name || !*name) return 0.0;
    wchar_t wname[MAX_PATH * 2] = {0};
    MultiByteToWideChar(CP_ACP, 0, name, -1, wname, MAX_PATH * 2);
    std::wstring self = SelfDir();
    const std::wstring cand[5] = {
        wname,
        self + L"\\" + wname,
        self + L"\\..\\" + wname,
        self + L"\\..\\..\\" + wname,
        self + L"\\..\\Videos\\" + VideoBaseName(name) + L".bik",
    };
    for (auto& p : cand)
    {
        HANDLE h = CreateFileW(p.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
                               nullptr, OPEN_EXISTING, 0, nullptr);
        if (h == INVALID_HANDLE_VALUE) continue;
        unsigned char hdr[0x24] = {0};
        DWORD rd = 0;
        BOOL ok = ReadFile(h, hdr, sizeof(hdr), &rd, nullptr);
        CloseHandle(h);
        if (!ok || rd < 0x24) continue;
        if (!(hdr[0] == 'B' && hdr[1] == 'I' && hdr[2] == 'K')) continue;
        unsigned n = *(unsigned*)(hdr + 0x1C);
        unsigned d = *(unsigned*)(hdr + 0x20);
        if (d == 0) continue;
        double fps = (double)n / (double)d;
        if (fps >= 1.0 && fps <= 240.0) return fps;
    }
    return 0.0;
}

static void OnVideoOpened(const char* name, void* bink)
{
    if (!bink) return;
    std::wstring base = VideoBaseName(name);
    double fps = BikFps(name);

    std::vector<VidCue> cues;
    std::wstring path = g_cfg.dir + L"\\VideoSubs\\" + base + L".srt";
    std::string raw;
    if (!ReadFileBytesW(path, raw))
    {
        // 兼容：SRT 直接放在 asi 目录下的 VideoSubs
        std::wstring alt = SelfDir() + L"\\VideoSubs\\" + base + L".srt";
        if (_wcsicmp(alt.c_str(), path.c_str()) != 0) ReadFileBytesW(alt, raw);
    }
    bool ok = false;
    if (!raw.empty())
    {
        std::wstring text = BytesToWide(raw);
        ok = ParseSrt(text, cues);
    }

    long long now = (long long)GetTickCount64();
    AcquireSRWLockExclusive(&g_vidLock);
    g_vid.cues.swap(cues);
    g_vid.fps = fps;
    g_vid.base = base;
    size_t n = g_vid.cues.size();
    ReleaseSRWLockExclusive(&g_vidLock);

    g_vidFrame.store(0);
    g_vidOpenTick.store(now);
    g_vidFirstTick.store(0);
    g_vidLastTick.store(0);
    g_vidCopies.store(0);
    g_vidActive.store(true);
    g_vidHandle.store(bink);

    unsigned totalFrames = 0;
    __try { totalFrames = *(const unsigned*)((const char*)bink + 0x08); }
    __except (EXCEPTION_EXECUTE_HANDLER) { }
    Log("[VID] open '%s' base='%ls' fps=%.3f frames=%u cues=%d%s\n",
        name ? name : "", base.c_str(), fps, totalFrames, (int)n, ok ? "" : " (no srt)");
}

static void OnVideoFrame(void* bink)
{
    if (!bink) return;
    unsigned f = 0;
    if (!ReadBinkFrame(bink, &f) || f > 2000000u) return;   // 野值直接丢
    if (bink != g_vidHandle.load(std::memory_order_relaxed)) return;
    long long now = (long long)GetTickCount64();
    g_vidFrame.store(f, std::memory_order_relaxed);
    g_vidLastTick.store(now, std::memory_order_relaxed);
    if (g_vidFirstTick.load(std::memory_order_relaxed) == 0)
        g_vidFirstTick.store(now, std::memory_order_relaxed);
    g_vidCopies.fetch_add(1, std::memory_order_relaxed);
    g_vidActive.store(true, std::memory_order_relaxed);      // 暂停后恢复也能接管
}

static void OnVideoClosed(void* bink)
{
    if (!bink || bink != g_vidHandle.load()) return;
    g_vidActive.store(false);
    g_vidHandle.store(nullptr);
    std::wstring base;
    AcquireSRWLockExclusive(&g_vidLock);
    base.swap(g_vid.base);
    std::vector<VidCue>().swap(g_vid.cues);
    ReleaseSRWLockExclusive(&g_vidLock);
    Log("[VID] close base='%ls' frame=%u copies=%u\n", base.c_str(),
        g_vidFrame.load(), g_vidCopies.load());
}

// 本帧是否在放视频；在放则把当前应显示的字幕文本写到 outText（可能为空）。
static bool UpdateVideoSubtitle(long long now, std::wstring* outText)
{
    outText->clear();
    void* h = g_vidHandle.load(std::memory_order_relaxed);
    long long last = g_vidLastTick.load(std::memory_order_relaxed);
    // 1.5 秒无新帧视为视频已停；帧一恢复会自动重新接管。
    bool active = g_vidActive.load(std::memory_order_relaxed) && h &&
                  (last == 0 || now - last <= 1500);
    static bool prevActive = false;
    if (!active)
    {
        if (prevActive && h)
            Log("[VID] stall: no frames for 1500ms (frame=%u copies=%u)\n",
                g_vidFrame.load(std::memory_order_relaxed),
                g_vidCopies.load(std::memory_order_relaxed));
        prevActive = false;
        return false;
    }
    prevActive = true;

    unsigned frame = g_vidFrame.load(std::memory_order_relaxed);
    unsigned copies = g_vidCopies.load(std::memory_order_relaxed);
    bool hasHit = false;
    double t = 0.0;
    size_t ncues = 0;

    AcquireSRWLockShared(&g_vidLock);
    double fps = g_vid.fps;
    if (fps > 0.1)
        // Bink 帧号 1 起（BinkNextFrame 在 =Frames 时回 1）
        t = (frame > 0 ? (double)(frame - 1) : 0.0) / fps;
    else
    {
        long long t0 = g_vidFirstTick.load(std::memory_order_relaxed);
        if (!t0) t0 = g_vidOpenTick.load(std::memory_order_relaxed);
        t = (double)(now - t0) / 1000.0;
    }
    const VidCue* hit = nullptr;
    for (const auto& c : g_vid.cues)
    {
        if (t >= c.a && t < c.b)   // 时长完全由 SRT 时间轴控制
        {
            // 重叠时取最晚开始的那条（后期对白覆盖电视/广播声）
            if (!hit || c.a >= hit->a) hit = &c;
        }
    }
    if (hit) { *outText = hit->text; hasHit = true; }
    ncues = g_vid.cues.size();
    ReleaseSRWLockShared(&g_vidLock);

    // 进度日志：约每 20 秒一条，用于判断视频是否还在走帧
    static unsigned lastBucket = 0;
    unsigned bucket = copies / 600;
    if (copies > 0 && bucket != lastBucket)
    {
        lastBucket = bucket;
        Log("[VID] copy=%u frame=%u t=%.2f cue=%s cues=%d\n",
            copies, frame, t, hasHit ? "yes" : "-", (int)ncues);
    }
    return active;
}

// ---------- binkw32 IAT 钩 ----------
typedef void* (__stdcall *PFN_BinkOpen)(const char*, unsigned);
typedef int   (__stdcall *PFN_BinkCopyToBuffer)(void*, void*, unsigned, unsigned, unsigned, unsigned, unsigned);
typedef int   (__stdcall *PFN_BinkCopyToBufferRect)(void*, void*, unsigned, unsigned, unsigned, unsigned,
                                                    unsigned, unsigned, unsigned, unsigned, unsigned);
typedef void  (__stdcall *PFN_BinkClose)(void*);
static PFN_BinkOpen            g_origBinkOpen = nullptr;
static PFN_BinkCopyToBuffer    g_origBinkCopy = nullptr;
static PFN_BinkCopyToBufferRect g_origBinkCopyRect = nullptr;
static PFN_BinkClose           g_origBinkClose = nullptr;
static HMODULE                 g_binkMod = nullptr;
static volatile LONG           g_binkBusy = 0;

static void* __stdcall HookBinkOpen(const char* name, unsigned flags)
{
    void* b = g_origBinkOpen ? g_origBinkOpen(name, flags) : nullptr;
    __try { OnVideoOpened(name, b); }
    __except (EXCEPTION_EXECUTE_HANDLER) { Log("[VID] SEH in open\n"); }
    return b;
}
// 拷贝返回值：0 = 成功；非 0 = 表面忙，调用方会重试。连续非 0 说明视频卡住。
static void LogCopyResult(int r)
{
    if (r == 0) return;
    static volatile LONG n = 0;
    if (InterlockedIncrement(&n) <= 12) Log("[VID] copy ret=%d (surface busy)\n", r);
}
static int __stdcall HookBinkCopyToBuffer(void* bink, void* dst, unsigned pitch, unsigned height,
                                          unsigned x, unsigned y, unsigned flags)
{
    __try { OnVideoFrame(bink); }
    __except (EXCEPTION_EXECUTE_HANDLER) { }
    int r = g_origBinkCopy ? g_origBinkCopy(bink, dst, pitch, height, x, y, flags) : 0;
    __try { LogCopyResult(r); }
    __except (EXCEPTION_EXECUTE_HANDLER) { }
    return r;
}
static int __stdcall HookBinkCopyToBufferRect(void* bink, void* dst, unsigned pitch, unsigned x,
                                              unsigned y, unsigned sx, unsigned sy, unsigned sw,
                                              unsigned sh, unsigned flags, unsigned extra)
{
    __try { OnVideoFrame(bink); }
    __except (EXCEPTION_EXECUTE_HANDLER) { }
    int r = g_origBinkCopyRect ? g_origBinkCopyRect(bink, dst, pitch, x, y, sx, sy, sw, sh, flags, extra) : 0;
    __try { LogCopyResult(r); }
    __except (EXCEPTION_EXECUTE_HANDLER) { }
    return r;
}
static void __stdcall HookBinkClose(void* bink)
{
    __try { OnVideoClosed(bink); }
    __except (EXCEPTION_EXECUTE_HANDLER) { }
    if (g_origBinkClose) g_origBinkClose(bink);
}

static void EnsureBinkHooks()
{
    if (!g_cfg.videoEnabled) return;
    // 两个线程都会打补丁：必须互斥，否则可能把 Hook 当原函数 → 无限递归。
    if (InterlockedCompareExchange(&g_binkBusy, 1, 0) != 0) return;
    HMODULE m = GetModuleHandleW(L"D3DDrv.dll");
    if (!m || m == g_binkMod) { InterlockedExchange(&g_binkBusy, 0); return; }
    g_binkMod = m;
    g_origBinkOpen     = PatchIatSlot<PFN_BinkOpen>(m, "_BinkOpen@8", (void*)HookBinkOpen, "binkw32.dll");
    g_origBinkCopy     = PatchIatSlot<PFN_BinkCopyToBuffer>(m, "_BinkCopyToBuffer@28", (void*)HookBinkCopyToBuffer, "binkw32.dll");
    g_origBinkCopyRect = PatchIatSlot<PFN_BinkCopyToBufferRect>(m, "_BinkCopyToBufferRect@44", (void*)HookBinkCopyToBufferRect, "binkw32.dll");
    g_origBinkClose    = PatchIatSlot<PFN_BinkClose>(m, "_BinkClose@4", (void*)HookBinkClose, "binkw32.dll");
    InterlockedExchange(&g_binkBusy, 0);
    Log("[VID] bink IAT patched open=%p copy=%p rect=%p close=%p\n",
        (void*)g_origBinkOpen, (void*)g_origBinkCopy,
        (void*)g_origBinkCopyRect, (void*)g_origBinkClose);
}

// ---------- Present hook ----------
typedef void(__thiscall* PFN_Present)(void* self, void* viewport);
static PFN_Present g_origPresent = nullptr;
static void* g_presentAddr = nullptr;
static volatile LONG g_sehCount = 0;    // 本进程内被 SEH 拦下的异常次数

// 只清指针，不碰 std::wstring、不 Release：设备可能已销毁，动它就是二次崩溃。
// 泄漏最多一张纹理，换稳定性。
static void DropSlotPtrOnly(TexSlot& s)
{
    s.tex = nullptr;
    s.texW = s.texH = s.texUW = s.texUH = 0;
    s.px = 0;
    s.scrW = 0;
}

static void DropTexturePtrOnly()
{
    DropSlotPtrOnly(g_slotMain);
    DropSlotPtrOnly(g_slotBark);
    DropSlotPtrOnly(g_slotVideo);
}

static void InvalidateTexture(const char* why)
{
    DropTexturePtrOnly();
    g_slotMain.text.clear();
    g_slotBark.text.clear();
    g_slotVideo.text.clear();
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
    // 屏幕宽高：render device +0x46B0/+0x46B4（Steam 与 POL 的 D3DDrv 一致），非法时退回后台缓冲。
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
    // 视频期间每帧检查一次消息队列（不派发）：让 Windows 的「未响应」判定复位。
    if (g_vidActive.load())
    {
        MSG qm;
        PeekMessageW(&qm, nullptr, 0, 0, PM_NOREMOVE);
    }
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
    EnsureBinkHooks();          // 过场视频：binkw32 IAT 钩（D3DDrv 加载后就位）
    EnsureIatHooks();           // debug 开启时：给 SND/Core 的 IAT 打 LS0 读追踪
    DrainNodeEvents();          // 采样节点事件（SND 线程产物）→ 主线程投喂
    PumpPending(now);           // 挂起的下一条：当前到点/够时长就换上
    PumpBark(now);              // 呼喝通道的挂起项
    DumpTick();                 // dump 挂起行：LS0 读到了/超时就落盘

    // 过场视频优先：视频期间屏蔽游戏内字幕，避免叠两条。
    std::wstring vidText;
    bool vidActive = UpdateVideoSubtitle(now, &vidText);

    if (!vidActive)
    {
        if (!g_text.empty())
        {
            if (now - g_start_ms >= g_dur_ms || now < g_start_ms) g_text.clear();
        }
        if (!g_barkText.empty() && g_barkStart > 0 && now - g_barkStart >= g_barkDur)
            g_barkText.clear();
    }

    if (!vidActive && g_text.empty() && g_barkText.empty()) return;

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
    if (scrW <= 0 || scrH <= 0) return;

    if (vidActive)
    {
        if (!vidText.empty())
            DrawTextAt(dev, scrW, scrH, vidText, g_slotVideo, 440, nullptr, nullptr,
                       g_cfg.videoSizePx, g_videoAlpha);
        return;
    }

    bool mainBuilt = false, barkBuilt = false;
    if (!g_text.empty())
        mainBuilt = BuildTexture(dev, scrW, scrH, g_text, g_slotMain, g_cfg.sizePx, g_bgAlpha);
    if (g_cfg.barkChannel && !g_barkText.empty())
        barkBuilt = BuildTexture(dev, scrW, scrH, g_barkText, g_slotBark, g_cfg.barkSizePx,
                                 g_barkAlpha);
    if (!mainBuilt && !barkBuilt) return;

    // 主字幕按 440/480 锚点；呼喝框贴在主字幕下方；没有主字幕时落在锚点位置。
    int baseline = (int)((float)scrH * (440.0f / 480.0f));
    int mainY = baseline - (mainBuilt ? g_slotMain.lastLineTop : 0);
    int mainH = mainBuilt ? g_slotMain.texUH : 0;
    int barkH = barkBuilt ? g_slotBark.texUH : 0;
    int barkY = 0;
    if (barkBuilt)
    {
        if (mainBuilt)
        {
            int gap = g_slotBark.px / 3 + 2;
            barkY = mainY + mainH + gap;
        }
        else
        {
            barkY = baseline - g_slotBark.lastLineTop;
        }
    }

    // 底部越界：整组上移，保持「主字幕在上、呼喝框在下」。
    int overflow = (barkBuilt ? barkY + barkH : mainY + mainH) - (scrH - 2);
    if (overflow > 0)
    {
        mainY -= overflow;
        barkY -= overflow;
        if (mainY < 0) mainY = 0;
        if (barkY < 0) barkY = 0;
    }

    if (mainBuilt) DrawSlotGuarded(dev, scrW, scrH, g_slotMain, mainY, nullptr, nullptr);
    if (barkBuilt) DrawSlotGuarded(dev, scrW, scrH, g_slotBark, barkY, nullptr, nullptr);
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

// ---------- SND 声音请求钩子 ----------
// a1==3（立即播放）时，a2[0] = scene<<16|row，是组头事件的 ID。
// 是否显示由 scene 分组 + YAML 的 talk/speech 开关决定。
typedef int (__cdecl* PFN_SendSoundRequest)(void*, void*, void*, void*, void*, void*);
static PFN_SendSoundRequest g_origSendReq = nullptr;
static bool g_traceOnlyTalk = false;   // true 时只打日志不投喂（诊断用）

// lSendSoundRequest 返回 SND 请求句柄；fGetLengthSoundRequest 给出真实秒数。
typedef float (__cdecl* PFN_GetLen)(int);
static PFN_GetLen g_pfnGetLen = nullptr;
// fGetLengthSoundEvent 接收「声音事件对象」（不是请求句柄）；a2 可能就是它。
typedef float (__cdecl* PFN_GetLenEvt)(void*);
static PFN_GetLenEvt g_pfnGetLenEvt = nullptr;

// 真实行号探针：LastSoundEvent(type) → EditorId(handle) = scene<<16|row。
// 组头事件本身没有行号，它指向的子事件才有。
typedef void*    (__cdecl* PFN_GetLastEvt)(int);
typedef uint32_t (__cdecl* PFN_EdId)(void*);
static PFN_GetLastEvt g_pfnGetLastEvt = nullptr;
static PFN_EdId       g_pfnEdId      = nullptr;
static uintptr_t      g_sndBase      = 0;   // SNDDSound3DDLL_VBR.dll 实际装载基址

// SEH 薄包装：传错对象可能越界解引用，异常一律当「查不到」。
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

// 枚举声音对象类型，找 editorId 落在本 scene 且表里有文本的那个；0 = 没找到。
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

// SEH 薄包装：失败/异常都返回 -1.0。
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

// ---------- 字幕时长 ----------
// 只返回音频本身的时长（不含 linger）。优先级：
//   ① SND 请求句柄的真实时长 ② 实测音频表（subtitle_dur.h）③ IMA 字节数÷8000；
// 都拿不到返回 0，由 Apply 按字数估算。linger 由各通道在 Apply 时各加一次。
static long long AudioDurMs(uint32_t ev, int handle)
{
    // 句柄合法性：实测是 3 位数，上界给足但仍拒绝野值
    if (g_pfnGetLen && handle >= 0 && handle < (1 << 20))
    {
        float sec = SafeGetLen(handle);
        if (sec > 0.05f && sec < 60.0f) return (long long)(sec * 1000.0f + 0.5f);
    }
    uint16_t tab = SubDurLookup(ev);
    if (tab) return tab;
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

// 音频时长（不含 linger）：0 = 未知，由 Apply 估算。
static long long FinalDurMs(uint32_t ev, const std::wstring& text, int handle)
{
    (void)text;
    long long d = AudioDurMs(ev, handle);
    return d > 0 ? ClampDurMs(d) : 0;
}

// payhead：a2[+8] 的 16 字节事件头（行号/场景/标志/音量/时间）。
// 实测 row 对同一 id 恒定，只是组基准行，不能当“这一句”的行号。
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

// ---------- 采样节点钩子 ----------
// Steam SND 的 0x6D50（韩版 vEnterTrackingSample 的同一函数）在选中的采样节点
// +0 写入 editorId = scene<<16|row。钩住它、读第三参 a3[0]，就是这一句的精确 ID。
// a3 为空 / 不是采样节点 / scene 不符时原样放行，行为与未挂钩一致。
typedef void* (__cdecl* PFN_NodeStart)(void* dst, int len, void* src, int flag);
static PFN_NodeStart g_origNodeStart = nullptr;
static uintptr_t     g_sndBase2      = 0;

static bool IsBarkScene(uint32_t scene);   // 定义在下方
static bool IsPlaceholderText(const std::wstring& t);   // 定义在下方

// ---------- 来源分类：Talk / Speech ----------
// Speech/Talk 会同步发起 SND 请求：钩子记下「当前类型 + 时刻」，
// SNDreq/NodeStart 在 3 秒窗口内直接采用；窗口外按 scene 分组推断。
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

// 去重：NodeStart 刚给出真句后的 600ms 内，SNDreq 的 a2[0] 不再投喂（可能是镜像 ID）。
#define SUB_NODE_DEDUP_MS 600
static std::atomic<uint32_t> g_lastNodeScene{0xFFFFFFFFu};
static std::atomic<DWORD>    g_lastNodeTick{0};

// Steam SND 里「组头抽子采样」的固定 RVA（md5 6d586821… 已验证；非此版本不挂）
#define SND_NODESTART_RVA  0x6D50u
// 8B 4C 24 08   mov ecx,[esp+8]     a2 = len
// 8B 44 24 04   mov eax,[esp+4]     a1 = dst
// 83 F9 FF      cmp ecx,-1
#define SND_NODESTART_SIG  0x8B,0x4C,0x24,0x08,0x8B,0x44,0x24,0x04,0x83,0xF9,0xFF

// ⚠ 钩子跑在 SND 实时路径上、不保证在主线程：只写 POD 环形队列，
//   查表/日志/投喂全部交给 Present 线程的 DrainNodeEvents（否则并发碰容器会 GPF）。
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

        // 采样节点可能晚于 Speech/Talk 调用：只取 3 秒窗口内的来源，过期置 0。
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
            // 无 Speech/Talk 标记（AI 直接播放的本地语音）：按 yaml 的 unknown_as_talk 处理。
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

        // 读取探针：前 20 个节点打印关键字段，便于核对载荷偏移。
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
        // row 0/1/2 只在呼喝组是组头；剧情关的行 0/1/2 是真台词，不能丢。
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
            // 采样节点的 len 不是秒数：时长用 IMA 字节数或按字数估算。
            // 精确句必须能抢占轮转兜底放上去的错句。
            long long dur = FinalDurMs(ev, fit->second, -1);
            PushTextExact(ev, fit->second, dur, type, "node", IsBarkScene(scene));
            // 记下“这个 scene 刚由节点给出真句”，供 SNDreq 去重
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

// 是否显示：来源开关（talk/speech）+ 表里有没有真正的译文（占位符不显示）。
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
                    // 去重：节点刚给过这个 scene 的真句 → a2[0] 不再投喂/写 dump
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
                                Log("[DUR] id=%u type=%s handle=%d sec=%.3f tab=%ums bytes=%u "
                                    "audio=%lldms\n",
                                    ev, type, ret,
                                    (g_pfnGetLen && ret >= 0) ? SafeGetLen(ret) : -1.0f,
                                    SubDurLookup(ev), BytesForId(ev), dur);
                            PushTextExact(ev, g_subs[ev], dur, type, "sndreq", true);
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
                        // 组头事件（row=0/1/2）求真实行号，从强到弱：
                        //   ① LastEvent→editorId ② payhead ③ 时长→字节数反查 ④ 轮转兜底。
                        float sec = 0.0f;
                        float secEvt = 0.0f;
                        if (g_pfnGetLen && ret >= 0)
                        {
                            float v = SafeGetLen(ret);
                            if (v > 0.2f && v < 30.0f) sec = v;
                        }
                        // fGetLengthSoundEvent：a0 最符合入参约定（+4 类型 / +8 载荷），a2 备份。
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

                        // 路径 1（最强）：Type→LastEvent→editorId = 真正抽中的子事件
                        uint32_t evtCnt = 0;
                        uint32_t evtId = FindPlayedEventId(scene, &evtCnt);

                        // 路径 2：payhead（实测恒定，仅作备份/诊断）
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
                                     true, false, type, "sndreq", true);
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
                                             true, true, type, "sndreq", true);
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
                    // 剧情对白不信任 a2[0]（低 16 位是倒序镜像），一律以采样节点为准；
                    // 这里只留轨迹日志，供核对请求时刻与实际读音频时刻。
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
        // 真实行号链路：最后播放事件 → editorId
        g_sndBase = (uintptr_t)m;
        if (void* gl = (void*)GetProcAddress(m, "SND_fn_hGetLastSoundEventOfSoundObjectType"))
            g_pfnGetLastEvt = (PFN_GetLastEvt)gl;
        if (void* gi = (void*)GetProcAddress(m, "SND_fn_ulGetEditorIdFromSoundEventHandle"))
            g_pfnEdId = (PFN_EdId)gi;
        Log("[HKS] LastEvent/EditorId = %p / %p (真实行号探针)\n",
            (void*)g_pfnGetLastEvt, (void*)g_pfnEdId);
        Log("[HKS] lSendSoundRequest hooked %p  (subtitle id = a2[0])\n", fn);

        // 采样节点钩子：RVA + 签名双重校验，版本不符就不挂（退回旧路径）。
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
        EnsureBinkHooks();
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
    LogCommitConfig((g_cfg.debugMask & DBG_LOG) != 0);   // log 位：开→落盘回放，关→丢弃
    LoadSubtitleTable();
#if SC1SUB_DUMP
    DumpInit();
#endif
    DemoPush();
    // 三个 DLL 都由引擎按需加载；先挂已有，后台线程持续补挂
    EnsurePresentHook();
    EnsureEchelonProbes();
    EnsureSndHook();
    EnsureBinkHooks();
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
        // 不在这里开文件——配置的 debug 还没读出来，Log 先缓存
        Log("=== SC1Subtitle v" ASI_VERSION " ===\n");
    }
    else if (reason == DLL_PROCESS_DETACH)
    {
        if (g_log) { fclose(g_log); g_log = nullptr; }
    }
    return TRUE;
}
