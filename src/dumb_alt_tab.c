#ifndef UNICODE
#define UNICODE
#endif
#ifndef _UNICODE
#define _UNICODE
#endif
#define WIN32_LEAN_AND_MEAN
#define _WIN32_WINNT 0x0A00

/*
    dumb-alt-tab: a compact, icon-only Alt+Tab replacement for Windows 10/11.

    Quick local build, no UIAccess manifest:
        $ gcc -O -municode -mwindows -o dumb_alt_tab.exe
            dumb_alt_tab.c -ldwmapi -lgdi32 -lshell32 -luser32

    Signed UIAccess build:
        $ windres dumb_alt_tab.rc -O coff -o dumb_alt_tab.res
        $ gcc -O -municode -mwindows -o dumb_alt_tab.exe
            dumb_alt_tab.c dumb_alt_tab.res -ldwmapi -lgdi32 -lshell32 -luser32
        $ aas-sign sign dumb_alt_tab.exe

    UIAccess only works when the signed EXE is installed in a trusted location,
    such as Program Files. The unsigned build is intended for normal testing.
*/

#include <windows.h>
#include <dwmapi.h>
#include <shellapi.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>

#ifndef DWMWA_CLOAKED
#define DWMWA_CLOAKED 14
#endif

#ifndef EVENT_OBJECT_CLOAKED
#define EVENT_OBJECT_CLOAKED 0x8017
#endif

#ifndef EVENT_OBJECT_UNCLOAKED
#define EVENT_OBJECT_UNCLOAKED 0x8018
#endif

#ifndef ICON_SMALL2
#define ICON_SMALL2 2
#endif

#ifndef PROCESS_QUERY_LIMITED_INFORMATION
#define PROCESS_QUERY_LIMITED_INFORMATION 0x1000
#endif

#ifndef WM_DPICHANGED
#define WM_DPICHANGED 0x02E0
#endif

#ifndef DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2
#define DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2 ((HANDLE)-4)
#endif

#define COUNT_OF(a) ((int)(sizeof(a) / sizeof((a)[0])))
#define MAX_TASKS 256
#define CLASS_NAME L"DumbAltTabOverlay"
#define MUTEX_NAME L"Local\\DumbAltTabSingleton"
#define SELECTOR_DELAY_MS 100
#define TIMER_SHOW_SELECTOR 1
#define TIMER_CAPTURE_REFRESH 2
#define CAPTURE_REFRESH_MS 750

#define WM_APP_ALTTAB   (WM_APP + 1)
#define WM_APP_ALTUP    (WM_APP + 2)
#define WM_APP_CANCEL   (WM_APP + 3)
#define WM_APP_REPAINT  (WM_APP + 4)
#define WM_APP_QUITAPP  (WM_APP + 5)
#define WM_APP_CAPTURE_READY (WM_APP + 6)
#define WM_APP_CAPTURE_REQUEST (WM_APP + 7)

typedef BOOL (WINAPI *SetProcessDpiAwarenessContextFn)(HANDLE);
typedef UINT (WINAPI *GetDpiForWindowFn)(HWND);
typedef int  (WINAPI *GetSystemMetricsForDpiFn)(int, UINT);
typedef VOID (WINAPI *SwitchToThisWindowFn)(HWND, BOOL);

typedef struct TaskItem {
    HWND hwnd;
    HICON icon;
    HTHUMBNAIL thumbnail;
    HBITMAP capturedFrame;
    HWND captureSource;
    int captureWidth;
    int captureHeight;
    uint64_t captureHashes[3];
    unsigned int unchangedCaptureCounts[3];
    unsigned int captureMethod;
    bool capturePending;
    bool wasOffscreen;
    WCHAR title[256];
} TaskItem;

typedef struct Layout {
    int dpi;
    int icon;
    int pad;
    int gap;
    int cardWidth;
    int cardHeight;
    int thumbHeight;
    int titleHeight;
    int cell;
    int outer;
    int columns;
    int rows;
    RECT bounds;
} Layout;

static HINSTANCE g_instance;
static HWND g_overlay;
static DWORD g_uiThreadId;
static DWORD g_hookThreadId;
static HHOOK g_keyboardHook;
static HANDLE g_hookReadyEvent;
static HANDLE g_hookThread;
static HANDLE g_captureThread;
static DWORD g_captureThreadId;
static HANDLE g_captureReadyEvent;
static HANDLE g_singleInstanceMutex;
static HWINEVENTHOOK g_foregroundHook;
static HWINEVENTHOOK g_minimizeHook;
static HWINEVENTHOOK g_lifecycleHook;
static HWINEVENTHOOK g_cloakHook;
static HWINEVENTHOOK g_locationHook;

static TaskItem g_tasks[MAX_TASKS];
static int g_taskCount;
static int g_selectedIndex;
static HWND g_mru[MAX_TASKS];
static int g_mruCount;
static HWND g_minimizedBack[MAX_TASKS];
static int g_minimizedBackCount;
static bool g_overlayVisible;
static bool g_switching;

static void LogThumbnailEvent(const wchar_t *event, HWND hwnd, const wchar_t *detail);

static SetProcessDpiAwarenessContextFn pSetProcessDpiAwarenessContext;
static GetDpiForWindowFn pGetDpiForWindow;
static GetSystemMetricsForDpiFn pGetSystemMetricsForDpi;
static SwitchToThisWindowFn pSwitchToThisWindow;

static UINT DpiForWindowSafe(HWND hwnd) {
    if (pGetDpiForWindow && hwnd) {
        UINT dpi = pGetDpiForWindow(hwnd);
        if (dpi) return dpi;
    }
    HDC dc = GetDC(hwnd);
    UINT dpi = dc ? (UINT)GetDeviceCaps(dc, LOGPIXELSX) : 96;
    if (dc) ReleaseDC(hwnd, dc);
    return dpi ? dpi : 96;
}

static int ScaleForDpi(int value, UINT dpi) {
    return MulDiv(value, (int)dpi, 96);
}

static int SystemMetricForDpiSafe(int metric, UINT dpi) {
    if (pGetSystemMetricsForDpi) {
        return pGetSystemMetricsForDpi(metric, dpi);
    }
    return ScaleForDpi(GetSystemMetrics(metric), dpi);
}

static void LoadDynamicApis(void) {
    HMODULE user32 = GetModuleHandleW(L"user32.dll");
    if (!user32) return;

    union { FARPROC proc; SetProcessDpiAwarenessContextFn fn; } dpiAwareness;
    union { FARPROC proc; GetDpiForWindowFn fn; } dpiForWindow;
    union { FARPROC proc; GetSystemMetricsForDpiFn fn; } metricsForDpi;
    union { FARPROC proc; SwitchToThisWindowFn fn; } switchToThisWindow;

    dpiAwareness.proc = GetProcAddress(user32, "SetProcessDpiAwarenessContext");
    dpiForWindow.proc = GetProcAddress(user32, "GetDpiForWindow");
    metricsForDpi.proc = GetProcAddress(user32, "GetSystemMetricsForDpi");
    switchToThisWindow.proc = GetProcAddress(user32, "SwitchToThisWindow");

    pSetProcessDpiAwarenessContext = dpiAwareness.fn;
    pGetDpiForWindow = dpiForWindow.fn;
    pGetSystemMetricsForDpi = metricsForDpi.fn;
    pSwitchToThisWindow = switchToThisWindow.fn;
}

static void SetDpiAwareness(void) {
    if (pSetProcessDpiAwarenessContext) {
        pSetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    }
}

static bool IsOwnWindow(HWND hwnd) {
    return hwnd && hwnd == g_overlay;
}

static bool ClassNameEquals(HWND hwnd, const wchar_t *name) {
    wchar_t className[128];
    if (!GetClassNameW(hwnd, className, COUNT_OF(className))) return false;
    return lstrcmpiW(className, name) == 0;
}

static bool IsExcludedShellClass(HWND hwnd) {
    static const wchar_t *excluded[] = {
        L"Shell_TrayWnd",
        L"Shell_SecondaryTrayWnd",
        L"Progman",
        L"WorkerW",
        L"Windows.UI.Core.CoreWindow",
        L"ApplicationManager_DesktopShellWindow",
        L"MultitaskingViewFrame",
        CLASS_NAME
    };

    for (int i = 0; i < COUNT_OF(excluded); ++i) {
        if (ClassNameEquals(hwnd, excluded[i])) return true;
    }
    return false;
}

static bool IsCloaked(HWND hwnd) {
    DWORD cloaked = 0;
    HRESULT hr = DwmGetWindowAttribute(hwnd, DWMWA_CLOAKED, &cloaked, sizeof(cloaked));
    return SUCCEEDED(hr) && cloaked != 0;
}

static bool IsRepresentativeWindow(HWND hwnd) {
    LONG_PTR exStyle = GetWindowLongPtrW(hwnd, GWL_EXSTYLE);
    if (exStyle & WS_EX_APPWINDOW) return true;

    HWND walk = GetAncestor(hwnd, GA_ROOTOWNER);
    if (!walk) return false;

    for (;;) {
        HWND tryWindow = GetLastActivePopup(walk);
        if (tryWindow == walk) break;
        if (IsWindowVisible(tryWindow) && !IsCloaked(tryWindow)) {
            break;
        }
        walk = tryWindow;
    }

    return walk == hwnd;
}

static bool IsAltTabWindow(HWND hwnd) {
    if (!hwnd || IsOwnWindow(hwnd) || !IsWindow(hwnd)) return false;
    if (!IsWindowVisible(hwnd)) return false;

    LONG_PTR exStyle = GetWindowLongPtrW(hwnd, GWL_EXSTYLE);
    if ((exStyle & WS_EX_TOOLWINDOW) && !(exStyle & WS_EX_APPWINDOW)) return false;
    if (exStyle & WS_EX_NOACTIVATE) return false;
    if (IsExcludedShellClass(hwnd)) return false;
    if (IsCloaked(hwnd)) return false;
    if (!IsRepresentativeWindow(hwnd)) return false;

    return true;
}

static void MruRemove(HWND hwnd) {
    for (int i = 0; i < g_mruCount; ++i) {
        if (g_mru[i] == hwnd) {
            MoveMemory(&g_mru[i], &g_mru[i + 1], (SIZE_T)(g_mruCount - i - 1) * sizeof(g_mru[0]));
            --g_mruCount;
            --i;
        }
    }
}

static bool BackListContains(HWND hwnd) {
    for (int i = 0; i < g_minimizedBackCount; ++i) {
        if (g_minimizedBack[i] == hwnd) return true;
    }
    return false;
}

static void BackListRemove(HWND hwnd) {
    for (int i = 0; i < g_minimizedBackCount; ++i) {
        if (g_minimizedBack[i] == hwnd) {
            MoveMemory(&g_minimizedBack[i], &g_minimizedBack[i + 1],
                       (SIZE_T)(g_minimizedBackCount - i - 1) * sizeof(g_minimizedBack[0]));
            --g_minimizedBackCount;
            --i;
        }
    }
}

static void BackListAppend(HWND hwnd) {
    if (!hwnd || !IsWindow(hwnd)) return;
    BackListRemove(hwnd);
    if (g_minimizedBackCount < MAX_TASKS) {
        g_minimizedBack[g_minimizedBackCount++] = hwnd;
    }
}

static void BackListPrune(void) {
    for (int i = 0; i < g_minimizedBackCount; ++i) {
        if (!IsWindow(g_minimizedBack[i])) {
            BackListRemove(g_minimizedBack[i]);
            --i;
        }
    }
}

static void MruPushFront(HWND hwnd) {
    if (!hwnd || !IsWindow(hwnd)) return;
    BackListRemove(hwnd);
    MruRemove(hwnd);
    if (g_mruCount == MAX_TASKS) {
        --g_mruCount;
    }
    MoveMemory(&g_mru[1], &g_mru[0], (SIZE_T)g_mruCount * sizeof(g_mru[0]));
    g_mru[0] = hwnd;
    ++g_mruCount;
}

static void MruAppendBack(HWND hwnd) {
    if (!hwnd || !IsWindow(hwnd)) return;
    MruRemove(hwnd);
    BackListAppend(hwnd);
    if (g_mruCount < MAX_TASKS) {
        g_mru[g_mruCount++] = hwnd;
    }
}

static void MruPrune(void) {
    for (int i = 0; i < g_mruCount; ++i) {
        if (!IsWindow(g_mru[i])) {
            MruRemove(g_mru[i]);
            --i;
        }
    }
    BackListPrune();
}

static bool ShouldRankLast(HWND hwnd) {
    return BackListContains(hwnd) || IsIconic(hwnd);
}

static HICON CopyIconIfValid(HICON icon) {
    if (!icon) return NULL;
    return CopyIcon(icon);
}

static HICON LoadIconFromProcess(HWND hwnd) {
    DWORD pid = 0;
    GetWindowThreadProcessId(hwnd, &pid);
    if (!pid) return NULL;

    HANDLE process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!process) return NULL;

    wchar_t path[MAX_PATH];
    DWORD pathLen = COUNT_OF(path);
    HICON largeIcon = NULL;
    HICON smallIcon = NULL;
    HICON result = NULL;

    if (QueryFullProcessImageNameW(process, 0, path, &pathLen)) {
        UINT extracted = ExtractIconExW(path, 0, &largeIcon, &smallIcon, 1);
        if (extracted > 0) {
            result = largeIcon ? largeIcon : smallIcon;
            if (largeIcon && largeIcon != result) DestroyIcon(largeIcon);
            if (smallIcon && smallIcon != result) DestroyIcon(smallIcon);
        }
    }

    CloseHandle(process);
    return result;
}

static HICON LoadWindowIcon(HWND hwnd) {
    static const WPARAM kinds[] = { ICON_BIG, ICON_SMALL2, ICON_SMALL };
    const UINT timeoutMs = 80;
    HICON icon = NULL;

    for (int i = 0; i < COUNT_OF(kinds); ++i) {
        DWORD_PTR value = 0;
        if (!SendMessageTimeoutW(hwnd, WM_GETICON, kinds[i], 0,
                                 SMTO_ABORTIFHUNG | SMTO_BLOCK, timeoutMs, &value)) {
            break;  /* timed out or hung: the other kinds would only stall again */
        }
        icon = CopyIconIfValid((HICON)value);
        if (icon) return icon;
    }

    icon = CopyIconIfValid((HICON)(ULONG_PTR)GetClassLongPtrW(hwnd, GCLP_HICON));
    if (icon) return icon;

    icon = CopyIconIfValid((HICON)(ULONG_PTR)GetClassLongPtrW(hwnd, GCLP_HICONSM));
    if (icon) return icon;

    icon = LoadIconFromProcess(hwnd);
    if (icon) return icon;

    icon = LoadIconW(NULL, IDI_APPLICATION);
    return CopyIconIfValid(icon);
}

static void ClearTasks(void) {
    for (int i = 0; i < g_taskCount; ++i) {
        if (g_tasks[i].thumbnail) {
            HRESULT hr = DwmUnregisterThumbnail(g_tasks[i].thumbnail);
            WCHAR detail[128];
            swprintf(detail, COUNT_OF(detail), L"ClearTasks DwmUnregisterThumbnail hr=0x%08lx",
                     (unsigned long)hr);
            LogThumbnailEvent(L"DWM_THUMBNAIL_UNREGISTER_CLEAR", g_tasks[i].hwnd, detail);
            g_tasks[i].thumbnail = NULL;
        }
        if (g_tasks[i].icon) {
            DestroyIcon(g_tasks[i].icon);
        }
        if (g_tasks[i].capturedFrame) {
            DeleteObject(g_tasks[i].capturedFrame);
            g_tasks[i].capturedFrame = NULL;
        }
    }
    ZeroMemory(g_tasks, sizeof(g_tasks));
    g_taskCount = 0;
    g_selectedIndex = 0;
}

typedef struct EnumState {
    HWND windows[MAX_TASKS];
    int count;
} EnumState;

static BOOL CALLBACK EnumWindowsProc(HWND hwnd, LPARAM lParam) {
    EnumState *state = (EnumState *)lParam;
    if (state->count >= MAX_TASKS) return FALSE;
    if (IsAltTabWindow(hwnd)) {
        state->windows[state->count++] = hwnd;
    }
    return TRUE;
}

static bool EnumStateContains(const EnumState *state, HWND hwnd) {
    for (int i = 0; i < state->count; ++i) {
        if (state->windows[i] == hwnd) return true;
    }
    return false;
}

static bool TaskListContains(HWND hwnd) {
    for (int i = 0; i < g_taskCount; ++i) {
        if (g_tasks[i].hwnd == hwnd) return true;
    }
    return false;
}

static void AddTask(HWND hwnd) {
    if (g_taskCount >= MAX_TASKS || TaskListContains(hwnd) || !IsAltTabWindow(hwnd)) return;
    g_tasks[g_taskCount].hwnd = hwnd;
    g_tasks[g_taskCount].icon = NULL;
    g_tasks[g_taskCount].thumbnail = NULL;
    g_tasks[g_taskCount].capturedFrame = NULL;
    g_tasks[g_taskCount].captureSource = NULL;
    g_tasks[g_taskCount].captureWidth = 0;
    g_tasks[g_taskCount].captureHeight = 0;
    g_tasks[g_taskCount].capturePending = false;
    g_tasks[g_taskCount].wasOffscreen = false;
    g_tasks[g_taskCount].title[0] = L'\\0';
    GetWindowTextW(hwnd, g_tasks[g_taskCount].title, COUNT_OF(g_tasks[g_taskCount].title));
    if (!g_tasks[g_taskCount].title[0]) {
        lstrcpyW(g_tasks[g_taskCount].title, L"Untitled window");
    }
    ++g_taskCount;
}

/* Icons are fetched only when the selector is about to appear, not in
   RefreshTaskList. WM_GETICON goes through SendMessageTimeout, and every
   window whose thread is busy or stopped under a debugger costs the full
   timeout, so a quick Alt+Tab tap must not wait on it. */
static void LoadTaskIcons(void) {
    for (int i = 0; i < g_taskCount; ++i) {
        if (!g_tasks[i].icon) {
            g_tasks[i].icon = LoadWindowIcon(g_tasks[i].hwnd);
        }
    }
}

static void RefreshTaskList(void) {
    EnumState state;
    ZeroMemory(&state, sizeof(state));

    ClearTasks();
    MruPrune();

    HWND foreground = GetForegroundWindow();
    if (IsAltTabWindow(foreground)) {
        MruPushFront(foreground);
    }

    EnumWindows(EnumWindowsProc, (LPARAM)&state);

    for (int i = 0; i < g_mruCount; ++i) {
        if (EnumStateContains(&state, g_mru[i]) && !ShouldRankLast(g_mru[i])) {
            AddTask(g_mru[i]);
        }
    }
    for (int i = 0; i < state.count; ++i) {
        if (!ShouldRankLast(state.windows[i])) {
            AddTask(state.windows[i]);
        }
    }
    for (int i = 0; i < g_minimizedBackCount; ++i) {
        if (EnumStateContains(&state, g_minimizedBack[i])) {
            AddTask(g_minimizedBack[i]);
        }
    }
    for (int i = 0; i < state.count; ++i) {
        if (ShouldRankLast(state.windows[i])) {
            AddTask(state.windows[i]);
        }
    }
}

static RECT CurrentMonitorWorkArea(void) {
    HWND basis = GetForegroundWindow();
    HMONITOR monitor = NULL;
    if (basis) monitor = MonitorFromWindow(basis, MONITOR_DEFAULTTONEAREST);
    if (!monitor) {
        POINT cursor;
        GetCursorPos(&cursor);
        monitor = MonitorFromPoint(cursor, MONITOR_DEFAULTTONEAREST);
    }

    MONITORINFO mi;
    mi.cbSize = sizeof(mi);
    if (monitor && GetMonitorInfoW(monitor, &mi)) {
        return mi.rcWork;
    }

    RECT fallback = {
        GetSystemMetrics(SM_XVIRTUALSCREEN),
        GetSystemMetrics(SM_YVIRTUALSCREEN),
        GetSystemMetrics(SM_XVIRTUALSCREEN) + GetSystemMetrics(SM_CXVIRTUALSCREEN),
        GetSystemMetrics(SM_YVIRTUALSCREEN) + GetSystemMetrics(SM_CYVIRTUALSCREEN)
    };
    return fallback;
}

static Layout ComputeLayout(void) {
    Layout layout;
    ZeroMemory(&layout, sizeof(layout));

    RECT work = CurrentMonitorWorkArea();
    UINT dpi = DpiForWindowSafe(g_overlay);
    int workWidth = work.right - work.left;
    int workHeight = work.bottom - work.top;
    int maxWidth = max(ScaleForDpi(240, dpi), workWidth * 4 / 5);

    layout.dpi = (int)dpi;
    layout.icon = max(ScaleForDpi(32, dpi), SystemMetricForDpiSafe(SM_CXICON, dpi));
    layout.pad = ScaleForDpi(8, dpi);
    layout.gap = ScaleForDpi(8, dpi);
    layout.outer = ScaleForDpi(12, dpi);
    layout.cardWidth = ScaleForDpi(220, dpi);
    layout.thumbHeight = ScaleForDpi(124, dpi);
    layout.titleHeight = ScaleForDpi(32, dpi);
    layout.cardHeight = layout.thumbHeight + layout.titleHeight;
    layout.cell = layout.cardWidth;
    layout.columns = g_taskCount
        ? max(1, min(g_taskCount, max(1, (maxWidth - layout.outer * 2 + layout.gap) /
                                          (layout.cardWidth + layout.gap))))
        : 1;
    layout.rows = g_taskCount ? (g_taskCount + layout.columns - 1) / layout.columns : 1;

    int width = layout.outer * 2 + layout.columns * layout.cardWidth +
                max(0, layout.columns - 1) * layout.gap;
    int height = layout.outer * 2 + layout.rows * layout.cardHeight +
                 max(0, layout.rows - 1) * layout.gap;
    layout.bounds.left = work.left + (workWidth - width) / 2;
    layout.bounds.top = work.top + (workHeight - height) / 2;
    layout.bounds.right = layout.bounds.left + width;
    layout.bounds.bottom = layout.bounds.top + height;
    return layout;
}

static void LogThumbnailEvent(const wchar_t *event, HWND hwnd, const wchar_t *detail) {
    WCHAR directory[MAX_PATH];
    DWORD length = GetEnvironmentVariableW(L"LOCALAPPDATA", directory, COUNT_OF(directory));
    if (!length || length >= COUNT_OF(directory) - 32) {
        lstrcpyW(directory, L".");
    }
    lstrcatW(directory, L"\\dumb-alt-tab");
    CreateDirectoryW(directory, NULL);

    WCHAR path[MAX_PATH];
    lstrcpyW(path, directory);
    lstrcatW(path, L"\\thumbnail.log");

    SYSTEMTIME now;
    GetLocalTime(&now);
    RECT rect = {0, 0, 0, 0};
    BOOL hasRect = hwnd && IsWindow(hwnd) && GetWindowRect(hwnd, &rect);
    DWORD pid = 0;
    if (hwnd && IsWindow(hwnd)) GetWindowThreadProcessId(hwnd, &pid);
    WCHAR title[256] = L"";
    WCHAR className[128] = L"";
    if (hwnd && IsWindow(hwnd)) {
        GetWindowTextW(hwnd, title, COUNT_OF(title));
        GetClassNameW(hwnd, className, COUNT_OF(className));
    }

    WCHAR line[2048];
    int chars = swprintf(line, COUNT_OF(line),
        L"%04u-%02u-%02u %02u:%02u:%02u.%03u [pid=%lu tid=%lu] %ls hwnd=0x%p pid=%lu "
        L"rect=%ls%ld,%ld,%ld,%ld class=\"%ls\" title=\"%ls\" detail=\"%ls\"\r\n",
        now.wYear, now.wMonth, now.wDay, now.wHour, now.wMinute, now.wSecond,
        now.wMilliseconds, GetCurrentProcessId(), GetCurrentThreadId(),
        event ? event : L"EVENT", hwnd, pid, hasRect ? L"" : L"unavailable/",
        rect.left, rect.top, rect.right, rect.bottom,
        className, title, detail ? detail : L"");
    if (chars <= 0 || chars >= (int)COUNT_OF(line)) return;

    HANDLE file = CreateFileW(path, FILE_APPEND_DATA,
        FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_ALWAYS,
        FILE_ATTRIBUTE_NORMAL, NULL);
    if (file != INVALID_HANDLE_VALUE) {
        char utf8[8192];
        int bytes = WideCharToMultiByte(CP_UTF8, 0, line, chars, utf8,
                                        (int)sizeof(utf8), NULL, NULL);
        if (bytes > 0) {
            DWORD written = 0;
            WriteFile(file, utf8, (DWORD)bytes, &written, NULL);
        }
        CloseHandle(file);
    }
    OutputDebugStringW(line);
}

static bool IsWindowOutsideVirtualScreen(HWND hwnd) {
    RECT windowRect;
    if (!GetWindowRect(hwnd, &windowRect)) return false;

    int left = GetSystemMetrics(SM_XVIRTUALSCREEN);
    int top = GetSystemMetrics(SM_YVIRTUALSCREEN);
    int right = left + GetSystemMetrics(SM_CXVIRTUALSCREEN);
    int bottom = top + GetSystemMetrics(SM_CYVIRTUALSCREEN);

    return windowRect.right <= left || windowRect.left >= right ||
           windowRect.bottom <= top || windowRect.top >= bottom;
}

typedef struct CaptureResult {
    HWND hwnd;
    HWND sourceHwnd;
    HBITMAP bitmap;
    int width;
    int height;
    uint64_t frameHash;
    unsigned int method;
} CaptureResult;

/* FNV-1a over the complete top-down 32-bit DIB. This detects whether
   PrintWindow is returning new pixels or repeatedly returning the same frame. */
static uint64_t HashCapturedPixels(const void *data, SIZE_T size) {
    const unsigned char *bytes = (const unsigned char *)data;
    uint64_t hash = UINT64_C(14695981039346656037);
    for (SIZE_T i = 0; i < size; ++i) {
        hash ^= bytes[i];
        hash *= UINT64_C(1099511628211);
    }
    return hash;
}

/* Use one stable capture path for offscreen windows. Rotating methods made
   the displayed image alternate between different rendering paths, which can
   look like black/old-frame flicker. */
static unsigned int CountNearBlackPixels(const void *data, SIZE_T pixelCount) {
    const unsigned char *bytes = (const unsigned char *)data;
    unsigned int nearBlack = 0;
    for (SIZE_T i = 0; i < pixelCount; ++i) {
        const unsigned char *pixel = bytes + i * 4;
        if (pixel[0] <= 2 && pixel[1] <= 2 && pixel[2] <= 2) {
            ++nearBlack;
        }
    }
    return nearBlack;
}

typedef struct ChromeChildProbe {
    HWND parent;
    unsigned int totalChildren;
    unsigned int renderWidgetCount;
    unsigned int intermediateD3DCount;
} ChromeChildProbe;

static BOOL CALLBACK EnumChromeChildProc(HWND hwnd, LPARAM parameter) {
    ChromeChildProbe *probe = (ChromeChildProbe *)parameter;
    if (!probe || !IsWindow(hwnd)) return TRUE;
    ++probe->totalChildren;

    WCHAR className[128] = L"";
    GetClassNameW(hwnd, className, COUNT_OF(className));
    RECT rect = {0, 0, 0, 0};
    BOOL hasRect = GetWindowRect(hwnd, &rect);
    HWND parent = GetParent(hwnd);
    WCHAR detail[384];
    swprintf(detail, COUNT_OF(detail),
             L"child parent=0x%p class=%ls visible=%u rect=%ls%ld,%ld,%ld,%ld",
             parent, className, IsWindowVisible(hwnd) ? 1U : 0U,
             hasRect ? L"" : L"unavailable/",
             rect.left, rect.top, rect.right, rect.bottom);
    LogThumbnailEvent(L"CHROME_CHILD_WINDOW", hwnd, detail);

    bool isRenderer = lstrcmpW(className, L"Chrome_RenderWidgetHostHWND") == 0;
    bool isIntermediateD3D = lstrcmpW(className, L"Intermediate D3D Window") == 0;
    if ((isRenderer && probe->renderWidgetCount < 8) ||
        (isIntermediateD3D && probe->intermediateD3DCount < 8)) {
        if (isRenderer) ++probe->renderWidgetCount;
        if (isIntermediateD3D) ++probe->intermediateD3DCount;
        /* Probe the renderer surface independently. This is diagnostic only:
           it does not replace the currently displayed top-level capture. */
        RECT childRect;
        if (!GetWindowRect(hwnd, &childRect)) {
            LogThumbnailEvent(L"CHROME_SURFACE_PROBE_FAILED", hwnd,
                              L"GetWindowRect failed");
            return TRUE;
        }
        int width = childRect.right - childRect.left;
        int height = childRect.bottom - childRect.top;
        if (width <= 0 || height <= 0 || width > 4096 || height > 4096 ||
            (uint64_t)width * (uint64_t)height > 16000000ULL) {
            WCHAR invalid[160];
            swprintf(invalid, COUNT_OF(invalid),
                     L"renderer dimensions rejected: %d x %d", width, height);
            LogThumbnailEvent(L"CHROME_SURFACE_PROBE_SKIP", hwnd, invalid);
            return TRUE;
        }

        HDC screen = GetDC(NULL);
        HDC memory = screen ? CreateCompatibleDC(screen) : NULL;
        BITMAPINFO info;
        ZeroMemory(&info, sizeof(info));
        info.bmiHeader.biSize = sizeof(info.bmiHeader);
        info.bmiHeader.biWidth = width;
        info.bmiHeader.biHeight = -height;
        info.bmiHeader.biPlanes = 1;
        info.bmiHeader.biBitCount = 32;
        info.bmiHeader.biCompression = BI_RGB;
        void *pixels = NULL;
        HBITMAP bitmap = memory
            ? CreateDIBSection(screen, &info, DIB_RGB_COLORS, &pixels, NULL, 0)
            : NULL;
        if (!screen || !memory || !bitmap || !pixels) {
            LogThumbnailEvent(L"CHROME_SURFACE_PROBE_FAILED", hwnd,
                              L"could not allocate child surface probe DIB");
            if (bitmap) DeleteObject(bitmap);
            if (memory) DeleteDC(memory);
            if (screen) ReleaseDC(NULL, screen);
            return TRUE;
        }

        HGDIOBJ previous = SelectObject(memory, bitmap);
        SIZE_T pixelCount = (SIZE_T)width * (SIZE_T)height;
        ZeroMemory(pixels, pixelCount * 4);
        BOOL painted = PrintWindow(hwnd, memory, PW_RENDERFULLCONTENT);
        if (!painted) painted = PrintWindow(hwnd, memory, 0);
        SelectObject(memory, previous);
        DeleteDC(memory);
        ReleaseDC(NULL, screen);

        if (painted) {
            uint64_t hash = HashCapturedPixels(pixels, pixelCount * 4);
            unsigned int nearBlack = CountNearBlackPixels(pixels, pixelCount);
            unsigned int blackPermille =
                (unsigned int)(((uint64_t)nearBlack * 1000ULL) / pixelCount);
            WCHAR result[256];
            swprintf(result, COUNT_OF(result),
                     L"surface=%ls PrintWindow delivered; parent=0x%p size=%d x %d hash=0x%016llx near_black_permille=%u",
                     isRenderer ? L"renderer" : L"intermediate-d3d",
                     probe->parent, width, height,
                     (unsigned long long)hash, blackPermille);
            LogThumbnailEvent(isRenderer ? L"CHROME_RENDER_PROBE_SUCCESS" :
                              L"CHROME_D3D_PROBE_SUCCESS", hwnd, result);
        } else {
            LogThumbnailEvent(isRenderer ? L"CHROME_RENDER_PROBE_FAILED" :
                              L"CHROME_D3D_PROBE_FAILED", hwnd,
                              L"PrintWindow failed for child surface");
        }
        DeleteObject(bitmap);
    }
    return TRUE;
}

static void ProbeChromeChildWindows(HWND hwnd) {
    ChromeChildProbe probe;
    ZeroMemory(&probe, sizeof(probe));
    probe.parent = hwnd;
    EnumChildWindows(hwnd, EnumChromeChildProc, (LPARAM)&probe);
    WCHAR detail[160];
    swprintf(detail, COUNT_OF(detail),
             L"enumeration complete; descendants=%u renderer_children=%u intermediate_d3d_children=%u",
             probe.totalChildren, probe.renderWidgetCount, probe.intermediateD3DCount);
    LogThumbnailEvent(L"CHROME_CHILD_ENUM_COMPLETE", hwnd, detail);
}


typedef struct D3DSurfaceSearch {
    HWND best;
    uint64_t bestArea;
    unsigned int candidates;
} D3DSurfaceSearch;

static BOOL CALLBACK FindD3DSurfaceProc(HWND child, LPARAM parameter) {
    D3DSurfaceSearch *search = (D3DSurfaceSearch *)parameter;
    if (!search || !IsWindow(child) || !IsWindowVisible(child)) return TRUE;
    WCHAR className[128] = L"";
    if (!GetClassNameW(child, className, COUNT_OF(className)) ||
        lstrcmpW(className, L"Intermediate D3D Window") != 0) return TRUE;

    RECT rect;
    if (!GetWindowRect(child, &rect)) return TRUE;
    int width = rect.right - rect.left;
    int height = rect.bottom - rect.top;
    if (width <= 0 || height <= 0 || width > 4096 || height > 4096 ||
        (uint64_t)width * (uint64_t)height > 16000000ULL) return TRUE;

    uint64_t area = (uint64_t)width * (uint64_t)height;
    ++search->candidates;
    if (area > search->bestArea) {
        search->best = child;
        search->bestArea = area;
    }
    return TRUE;
}

/* Chromium-based browsers often place the accelerated page surface in a
   visible Intermediate D3D Window owned by the GPU process. Capture that
   child directly; do not disturb the parent window's position or activation. */
static HWND FindChromiumD3DSurface(HWND hwnd) {
    WCHAR className[128] = L"";
    if (!GetClassNameW(hwnd, className, COUNT_OF(className)) ||
        lstrcmpW(className, L"Chrome_WidgetWin_1") != 0) return hwnd;

    D3DSurfaceSearch search;
    ZeroMemory(&search, sizeof(search));
    EnumChildWindows(hwnd, FindD3DSurfaceProc, (LPARAM)&search);

    if (search.best) {
        WCHAR detail[192];
        RECT rect;
        GetWindowRect(search.best, &rect);
        swprintf(detail, COUNT_OF(detail),
                 L"selected visible Intermediate D3D Window hwnd=0x%p candidates=%u size=%ld x %ld area=%llu",
                 search.best, search.candidates,
                 rect.right - rect.left, rect.bottom - rect.top,
                 (unsigned long long)search.bestArea);
        LogThumbnailEvent(L"CHROME_D3D_SURFACE_SELECTED", hwnd, detail);
        return search.best;
    }

    LogThumbnailEvent(L"CHROME_D3D_SURFACE_NOT_FOUND", hwnd,
                      L"no visible Intermediate D3D Window; falling back to top-level PrintWindow");
    return hwnd;
}

static CaptureResult *CaptureWindowFrame(HWND hwnd) {
    CaptureResult *result = (CaptureResult *)HeapAlloc(
        GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(CaptureResult));
    if (!result) return NULL;
    result->hwnd = hwnd;
    result->sourceHwnd = hwnd;
    result->method = 0;

    LogThumbnailEvent(L"CAPTURE_METHOD_BEGIN", hwnd,
                      L"starting PrintWindow; Chromium D3D child preferred when available");

    if (!IsWindow(hwnd) || IsIconic(hwnd)) {
        LogThumbnailEvent(L"PRINTWINDOW_SKIP", hwnd, L"window invalid or minimized");
        return result;
    }

    HWND captureHwnd = FindChromiumD3DSurface(hwnd);
    result->sourceHwnd = captureHwnd;
    RECT rect;
    if (!IsWindow(captureHwnd) || !GetWindowRect(captureHwnd, &rect)) {
        LogThumbnailEvent(L"PRINTWINDOW_SKIP", hwnd, L"capture source invalid or GetWindowRect failed");
        return result;
    }

    int width = rect.right - rect.left;
    int height = rect.bottom - rect.top;
    if (width <= 0 || height <= 0 || width > 4096 || height > 4096 ||
        (uint64_t)width * (uint64_t)height > 16000000ULL) {
        WCHAR detail[256];
        swprintf(detail, COUNT_OF(detail), L"capture dimensions rejected: %d x %d", width, height);
        LogThumbnailEvent(L"PRINTWINDOW_SKIP", hwnd, detail);
        return result;
    }

    HDC screen = GetDC(NULL);
    if (!screen) {
        LogThumbnailEvent(L"PRINTWINDOW_RESOURCE_FAILED", captureHwnd, L"GetDC(NULL) failed");
        return result;
    }
    HDC memory = CreateCompatibleDC(screen);
    if (!memory) {
        LogThumbnailEvent(L"PRINTWINDOW_RESOURCE_FAILED", captureHwnd, L"CreateCompatibleDC failed");
        ReleaseDC(NULL, screen);
        return result;
    }

    BITMAPINFO info;
    ZeroMemory(&info, sizeof(info));
    info.bmiHeader.biSize = sizeof(info.bmiHeader);
    info.bmiHeader.biWidth = width;
    info.bmiHeader.biHeight = -height;
    info.bmiHeader.biPlanes = 1;
    info.bmiHeader.biBitCount = 32;
    info.bmiHeader.biCompression = BI_RGB;

    void *pixels = NULL;
    HBITMAP bitmap = CreateDIBSection(screen, &info, DIB_RGB_COLORS,
                                      &pixels, NULL, 0);
    if (!bitmap || !pixels) {
        LogThumbnailEvent(L"PRINTWINDOW_RESOURCE_FAILED", captureHwnd, L"CreateDIBSection failed");
        if (bitmap) DeleteObject(bitmap);
        DeleteDC(memory);
        ReleaseDC(NULL, screen);
        return result;
    }

    HGDIOBJ previous = SelectObject(memory, bitmap);
    SIZE_T pixelCount = (SIZE_T)width * (SIZE_T)height;
    ZeroMemory(pixels, pixelCount * 4);
    BOOL painted = PrintWindow(captureHwnd, memory, PW_RENDERFULLCONTENT);
    if (!painted) painted = PrintWindow(captureHwnd, memory, 0);

    SelectObject(memory, previous);
    DeleteDC(memory);
    ReleaseDC(NULL, screen);

    if (!painted) {
        LogThumbnailEvent(L"CAPTURE_METHOD_FAILED", captureHwnd,
                          L"PrintWindow failed with both flags");
        DeleteObject(bitmap);
        return result;
    }

    result->frameHash = HashCapturedPixels(pixels, pixelCount * 4);
    unsigned int nearBlack = CountNearBlackPixels(pixels, pixelCount);
    unsigned int blackPermille = (unsigned int)(((uint64_t)nearBlack * 1000ULL) / pixelCount);
    WCHAR detail[256];
    swprintf(detail, COUNT_OF(detail),
             L"method=PrintWindow delivered; frame=%d x %d hash=0x%016llx near_black_permille=%u",
             width, height, (unsigned long long)result->frameHash, blackPermille);
    LogThumbnailEvent(L"CAPTURE_METHOD_SUCCESS", captureHwnd, detail);

    /* A successful API return with an untouched/black DIB is not a useful
       frame. Keep the last known-good bitmap instead of flashing black. */
    if (blackPermille >= 995) {
        swprintf(detail, COUNT_OF(detail),
                 L"PrintWindow frame rejected: near_black_permille=%u threshold=995 hash=0x%016llx",
                 blackPermille, (unsigned long long)result->frameHash);
        LogThumbnailEvent(L"CAPTURE_FRAME_REJECTED_BLACK", captureHwnd, detail);
        DeleteObject(bitmap);
        return result;
    }

    result->bitmap = bitmap;
    result->width = width;
    result->height = height;
    return result;
}

static DWORD WINAPI CaptureWorkerProc(void *context) {
    (void)context;
    g_captureThreadId = GetCurrentThreadId();
    MSG message;
    PeekMessageW(&message, NULL, WM_USER, WM_USER, PM_NOREMOVE);
    if (g_captureReadyEvent) SetEvent(g_captureReadyEvent);

    while (GetMessageW(&message, NULL, 0, 0) > 0) {
        if (message.message == WM_APP_CAPTURE_REQUEST) {
            CaptureResult *result = CaptureWindowFrame((HWND)message.wParam);
            if (result && (!g_overlay ||
                !PostMessageW(g_overlay, WM_APP_CAPTURE_READY, 0, (LPARAM)result))) {
                if (result->bitmap) DeleteObject(result->bitmap);
                HeapFree(GetProcessHeap(), 0, result);
            }
        }
    }
    return 0;
}

static bool StartCaptureWorker(void) {
    g_captureReadyEvent = CreateEventW(NULL, TRUE, FALSE, NULL);
    if (!g_captureReadyEvent) return false;
    g_captureThread = CreateThread(NULL, 0, CaptureWorkerProc, NULL, 0, NULL);
    if (!g_captureThread) return false;
    if (WaitForSingleObject(g_captureReadyEvent, 2000) != WAIT_OBJECT_0) {
        return false;
    }
    return g_captureThreadId != 0;
}

static void StopCaptureWorker(void) {
    if (g_captureThreadId) {
        PostThreadMessageW(g_captureThreadId, WM_QUIT, 0, 0);
    }
    if (g_captureThread) {
        /* A target can hang inside PrintWindow. Never block application exit
           waiting for that target's window thread. */
        WaitForSingleObject(g_captureThread, 250);
        CloseHandle(g_captureThread);
        g_captureThread = NULL;
    }
    if (g_captureReadyEvent) {
        CloseHandle(g_captureReadyEvent);
        g_captureReadyEvent = NULL;
    }
    g_captureThreadId = 0;
}

static void RequestOffscreenCaptures(void) {
    if (!g_captureThreadId || !g_overlayVisible) return;
    for (int i = 0; i < g_taskCount; ++i) {
        TaskItem *task = &g_tasks[i];
        if (!IsWindow(task->hwnd) || IsIconic(task->hwnd) ||
            !IsWindowOutsideVirtualScreen(task->hwnd) || task->capturePending) {
            continue;
        }
        task->capturePending = true;
        LogThumbnailEvent(L"CAPTURE_REQUEST", task->hwnd,
                          L"queued offscreen capture using stable method=PrintWindow");
        if (!PostThreadMessageW(g_captureThreadId, WM_APP_CAPTURE_REQUEST,
                                (WPARAM)task->hwnd, 0)) {
            task->capturePending = false;
            LogThumbnailEvent(L"CAPTURE_QUEUE_FAILED", task->hwnd, L"PostThreadMessageW failed");
        }
    }
}

static void AcceptCaptureResult(CaptureResult *result) {
    if (!result) return;
    for (int i = 0; i < g_taskCount; ++i) {
        TaskItem *task = &g_tasks[i];
        if (task->hwnd != result->hwnd) continue;
        task->capturePending = false;
        if (result->bitmap && IsWindow(task->hwnd) && !IsIconic(task->hwnd) &&
            IsWindowOutsideVirtualScreen(task->hwnd)) {
            bool sameSource = task->captureSource == result->sourceHwnd;
            uint64_t previousHash = sameSource ? task->captureHashes[0] : 0;
            bool sameFrame = previousHash != 0 && previousHash == result->frameHash;
            WCHAR detail[256];
            if (sameFrame) {
                ++task->unchangedCaptureCounts[0];
                swprintf(detail, COUNT_OF(detail),
                         L"PrintWindow pixels unchanged; hash=0x%016llx consecutive_unchanged=%u; keep existing bitmap",
                         (unsigned long long)result->frameHash,
                         task->unchangedCaptureCounts[0]);
                LogThumbnailEvent(L"CAPTURE_FRAME_UNCHANGED", task->hwnd, detail);
                DeleteObject(result->bitmap);
                result->bitmap = NULL;
            } else {
                swprintf(detail, COUNT_OF(detail),
                         L"PrintWindow pixels changed/new baseline; old_hash=0x%016llx new_hash=0x%016llx",
                         (unsigned long long)previousHash,
                         (unsigned long long)result->frameHash);
                LogThumbnailEvent(L"CAPTURE_FRAME_CHANGED", task->hwnd, detail);
                task->unchangedCaptureCounts[0] = 0;
                task->captureHashes[0] = result->frameHash;
                task->captureSource = result->sourceHwnd;
                if (task->capturedFrame) DeleteObject(task->capturedFrame);
                task->capturedFrame = result->bitmap;
                task->captureWidth = result->width;
                task->captureHeight = result->height;
                result->bitmap = NULL;
                LogThumbnailEvent(L"CAPTURE_APPLIED", task->hwnd,
                                  L"new valid PrintWindow frame installed");
                InvalidateRect(g_overlay, NULL, FALSE);
            }
        } else {
            LogThumbnailEvent(L"CAPTURE_DISCARDED", result->hwnd,
                              result->bitmap ? L"window no longer valid/offscreen when result arrived" :
                                               L"no valid frame; preserve last known-good bitmap");
        }
        break;
    }
    if (result->bitmap) DeleteObject(result->bitmap);
    HeapFree(GetProcessHeap(), 0, result);
}

static void UpdateTaskThumbnails(const Layout *layout) {
    if (!g_overlay || !layout) return;

    for (int i = 0; i < g_taskCount; ++i) {
        TaskItem *task = &g_tasks[i];
        if (!IsWindow(task->hwnd) || IsIconic(task->hwnd)) {
            if (task->thumbnail) {
                HRESULT hr = DwmUnregisterThumbnail(task->thumbnail);
                WCHAR detail[128];
                swprintf(detail, COUNT_OF(detail), L"minimized/invalid source; unregister hr=0x%08lx",
                         (unsigned long)hr);
                LogThumbnailEvent(L"DWM_THUMBNAIL_UNREGISTER_MINIMIZED", task->hwnd, detail);
                task->thumbnail = NULL;
            }
            continue;
        }

        /* DWM can freeze the redirected surface for windows outside the
           virtual desktop. Use the asynchronously captured PrintWindow frame
           for those sources instead of showing a stale DWM thumbnail. */
        if (IsWindowOutsideVirtualScreen(task->hwnd)) {
            if (!task->wasOffscreen) {
                task->wasOffscreen = true;
                LogThumbnailEvent(L"WINDOW_OFFSCREEN_DETECTED", task->hwnd,
                                  L"window is fully outside virtual screen during thumbnail update");
            }
            if (task->thumbnail) {
                HRESULT unregisterHr = DwmUnregisterThumbnail(task->thumbnail);
                WCHAR detail[128];
                swprintf(detail, COUNT_OF(detail), L"DwmUnregisterThumbnail hr=0x%08lx",
                         (unsigned long)unregisterHr);
                LogThumbnailEvent(L"DWM_THUMBNAIL_UNREGISTER_OFFSCREEN", task->hwnd, detail);
                task->thumbnail = NULL;
            }
            continue;
        }

        if (task->wasOffscreen) {
            task->wasOffscreen = false;
            LogThumbnailEvent(L"WINDOW_BACK_ONSCREEN", task->hwnd,
                              L"window returned to virtual screen; resume DWM thumbnail path");
        }
        if (!task->thumbnail) {
            HRESULT registerHr = DwmRegisterThumbnail(g_overlay, task->hwnd, &task->thumbnail);
            if (FAILED(registerHr)) {
                WCHAR detail[128];
                swprintf(detail, COUNT_OF(detail), L"DwmRegisterThumbnail failed hr=0x%08lx",
                         (unsigned long)registerHr);
                LogThumbnailEvent(L"DWM_THUMBNAIL_REGISTER_FAILED", task->hwnd, detail);
                task->thumbnail = NULL;
            } else {
                LogThumbnailEvent(L"DWM_THUMBNAIL_REGISTERED", task->hwnd,
                                  L"DwmRegisterThumbnail succeeded");
            }
        }
        if (!task->thumbnail) continue;

        int row = i / layout->columns;
        int col = i % layout->columns;
        RECT destination = {
            layout->outer + col * (layout->cardWidth + layout->gap),
            layout->outer + row * (layout->cardHeight + layout->gap),
            layout->outer + col * (layout->cardWidth + layout->gap) + layout->cardWidth,
            layout->outer + row * (layout->cardHeight + layout->gap) + layout->thumbHeight
        };
        DWM_THUMBNAIL_PROPERTIES props;
        ZeroMemory(&props, sizeof(props));
        props.dwFlags = DWM_TNP_RECTDESTINATION | DWM_TNP_VISIBLE |
                        DWM_TNP_OPACITY | DWM_TNP_SOURCECLIENTAREAONLY;
        props.rcDestination = destination;
        props.fVisible = TRUE;
        props.opacity = 255;
        props.fSourceClientAreaOnly = FALSE;
        HRESULT updateHr = DwmUpdateThumbnailProperties(task->thumbnail, &props);
        if (FAILED(updateHr)) {
            WCHAR detail[128];
            swprintf(detail, COUNT_OF(detail), L"DwmUpdateThumbnailProperties failed hr=0x%08lx",
                     (unsigned long)updateHr);
            LogThumbnailEvent(L"DWM_THUMBNAIL_UPDATE_FAILED", task->hwnd, detail);
            HRESULT unregisterHr = DwmUnregisterThumbnail(task->thumbnail);
            swprintf(detail, COUNT_OF(detail), L"after update failure; unregister hr=0x%08lx",
                     (unsigned long)unregisterHr);
            LogThumbnailEvent(L"DWM_THUMBNAIL_UNREGISTER_AFTER_UPDATE_FAILURE", task->hwnd, detail);
            task->thumbnail = NULL;
        } else {
            WCHAR detail[160];
            swprintf(detail, COUNT_OF(detail), L"destination=%ld,%ld,%ld,%ld",
                     destination.left, destination.top, destination.right, destination.bottom);
            LogThumbnailEvent(L"DWM_THUMBNAIL_UPDATE_OK", task->hwnd, detail);
        }
    }
}

static void PositionOverlay(void) {
    if (!g_overlay || g_taskCount <= 0) return;
    Layout layout = ComputeLayout();
    SetWindowPos(g_overlay, HWND_TOPMOST,
                 layout.bounds.left, layout.bounds.top,
                 layout.bounds.right - layout.bounds.left,
                 layout.bounds.bottom - layout.bounds.top,
                 SWP_NOACTIVATE | SWP_SHOWWINDOW);
    UpdateTaskThumbnails(&layout);
}

static void ShowSelectorNow(void) {
    if (!g_overlay || g_taskCount <= 0 || g_overlayVisible) return;
    KillTimer(g_overlay, TIMER_SHOW_SELECTOR);
    LoadTaskIcons();
    g_overlayVisible = true;
    PositionOverlay();
    RequestOffscreenCaptures();
    SetTimer(g_overlay, TIMER_CAPTURE_REFRESH, CAPTURE_REFRESH_MS, NULL);
    InvalidateRect(g_overlay, NULL, FALSE);
}

static void DrawOverlay(HDC hdc, const RECT *client) {
    Layout layout = ComputeLayout();
    RECT local = *client;

    HDC memDc = CreateCompatibleDC(hdc);
    HBITMAP bitmap = CreateCompatibleBitmap(hdc, local.right - local.left, local.bottom - local.top);
    HGDIOBJ oldBitmap = SelectObject(memDc, bitmap);

    HBRUSH background = CreateSolidBrush(RGB(34, 34, 34));
    HBRUSH selected = CreateSolidBrush(RGB(0, 96, 215));
    HBRUSH border = CreateSolidBrush(RGB(96, 96, 96));
    HPEN borderPen = CreatePen(PS_SOLID, max(1, ScaleForDpi(1, (UINT)layout.dpi)), RGB(110, 110, 110));
    HPEN selectedPen = CreatePen(PS_SOLID, max(1, ScaleForDpi(1, (UINT)layout.dpi)), RGB(125, 175, 255));
    HGDIOBJ oldPen = SelectObject(memDc, borderPen);
    HGDIOBJ oldBrush = SelectObject(memDc, background);

    FillRect(memDc, &local, background);
    RoundRect(memDc, local.left, local.top, local.right, local.bottom,
              ScaleForDpi(10, (UINT)layout.dpi), ScaleForDpi(10, (UINT)layout.dpi));

    SetBkMode(memDc, TRANSPARENT);
    SetTextColor(memDc, RGB(238, 238, 238));
    HFONT font = CreateFontW(-ScaleForDpi(13, (UINT)layout.dpi), 0, 0, 0,
                             FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                             OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                             CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_DONTCARE, L"Segoe UI");
    HGDIOBJ oldFont = SelectObject(memDc, font);

    for (int i = 0; i < g_taskCount; ++i) {
        int row = i / layout.columns;
        int col = i % layout.columns;
        int x = layout.outer + col * (layout.cardWidth + layout.gap);
        int y = layout.outer + row * (layout.cardHeight + layout.gap);
        RECT card = { x, y, x + layout.cardWidth, y + layout.cardHeight };
        RECT title = { x + ScaleForDpi(8, (UINT)layout.dpi),
                       y + layout.thumbHeight,
                       x + layout.cardWidth - ScaleForDpi(8, (UINT)layout.dpi),
                       y + layout.cardHeight };

        SelectObject(memDc, i == g_selectedIndex ? selectedPen : borderPen);
        SelectObject(memDc, i == g_selectedIndex ? selected : background);
        RoundRect(memDc, card.left, card.top, card.right, card.bottom,
                  ScaleForDpi(8, (UINT)layout.dpi), ScaleForDpi(8, (UINT)layout.dpi));

        bool offscreen = IsWindow(g_tasks[i].hwnd) &&
                         IsWindowOutsideVirtualScreen(g_tasks[i].hwnd);
        if (offscreen && g_tasks[i].capturedFrame &&
            g_tasks[i].captureWidth > 0 && g_tasks[i].captureHeight > 0) {
            HDC captureDc = CreateCompatibleDC(memDc);
            if (captureDc) {
                HGDIOBJ oldCapture = SelectObject(captureDc, g_tasks[i].capturedFrame);
                SetStretchBltMode(memDc, HALFTONE);
                StretchBlt(memDc, x, y, layout.cardWidth, layout.thumbHeight,
                           captureDc, 0, 0, g_tasks[i].captureWidth,
                           g_tasks[i].captureHeight, SRCCOPY);
                SelectObject(captureDc, oldCapture);
                DeleteDC(captureDc);
            }
        } else if (!g_tasks[i].thumbnail || IsIconic(g_tasks[i].hwnd)) {
            HICON icon = g_tasks[i].icon ? g_tasks[i].icon : LoadIconW(NULL, IDI_APPLICATION);
            int ix = x + (layout.cardWidth - layout.icon) / 2;
            int iy = y + max(0, (layout.thumbHeight - layout.icon) / 2);
            DrawIconEx(memDc, ix, iy, icon, layout.icon, layout.icon, 0, NULL, DI_NORMAL);
        }
        DrawTextW(memDc, g_tasks[i].title, -1, &title,
                  DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS | DT_NOPREFIX);
    }

    SelectObject(memDc, oldFont);
    DeleteObject(font);

    BitBlt(hdc, 0, 0, local.right - local.left, local.bottom - local.top, memDc, 0, 0, SRCCOPY);

    SelectObject(memDc, oldBrush);
    SelectObject(memDc, oldPen);
    SelectObject(memDc, oldBitmap);
    DeleteObject(selectedPen);
    DeleteObject(borderPen);
    DeleteObject(border);
    DeleteObject(selected);
    DeleteObject(background);
    DeleteObject(bitmap);
    DeleteDC(memDc);
}

static void HideOverlay(void) {
    if (g_overlay) {
        KillTimer(g_overlay, TIMER_SHOW_SELECTOR);
        KillTimer(g_overlay, TIMER_CAPTURE_REFRESH);
        if (g_overlayVisible) {
            ShowWindow(g_overlay, SW_HIDE);
        }
    }
    g_overlayVisible = false;
    ClearTasks();
    g_switching = false;
}

static void CycleSelection(bool reverse) {
    if (g_taskCount <= 0) return;
    if (reverse) {
        g_selectedIndex = (g_selectedIndex + g_taskCount - 1) % g_taskCount;
    } else {
        g_selectedIndex = (g_selectedIndex + 1) % g_taskCount;
    }
    ShowSelectorNow();
    InvalidateRect(g_overlay, NULL, FALSE);
}

/* An Alt pressed and released with no key between is a request for the
   menu bar: Win32 menus (SC_KEYMENU) and toolkits such as Dear ImGui move
   the keyboard focus there, out of whatever field had it. The foreground
   window must never see one from us, so a Ctrl tap goes between: the hook
   swallows Tab, which would otherwise leave the user's own Alt alone, and
   the foreground unlock below presses Alt itself. Ctrl, not an unassigned
   key as some tools use, since toolkits ignore keys they cannot map, and
   not Shift, which with Alt switches the keyboard layout. */
static void SetKey(INPUT *input, WORD vk, bool up) {
    ZeroMemory(input, sizeof(*input));
    input->type = INPUT_KEYBOARD;
    input->ki.wVk = vk;
    input->ki.dwFlags = up ? KEYEVENTF_KEYUP : 0;
}

/* With Ctrl already held, Alt is not alone, and an injected Ctrl up would
   release the user's Ctrl while it is still down. */
static bool CtrlHeld(void) {
    return (GetAsyncKeyState(VK_CONTROL) & 0x8000) != 0;
}

static void SendAltMask(void) {
    if (CtrlHeld()) return;
    INPUT input[2];
    SetKey(&input[0], VK_CONTROL, false);
    SetKey(&input[1], VK_CONTROL, true);
    SendInput(2, input, sizeof(INPUT));
}

static void SendSyntheticAltPulse(void) {
    INPUT input[4];
    UINT n = 0;
    bool mask = !CtrlHeld();
    SetKey(&input[n++], VK_MENU, false);
    if (mask) SetKey(&input[n++], VK_CONTROL, false);
    if (mask) SetKey(&input[n++], VK_CONTROL, true);
    SetKey(&input[n++], VK_MENU, true);
    SendInput(n, input, sizeof(INPUT));
}

static void ActivateWindow(HWND hwnd) {
    if (!hwnd || !IsWindow(hwnd)) return;

    /* Cross-thread ShowWindow and SetWindowPos wait for the target thread
       to apply the change. A thread stopped under a debugger never does, so
       the synchronous forms would hang this thread until the debuggee
       continues. The asynchronous forms post the request instead.
       SetForegroundWindow and SwitchToThisWindow already return at once. */
    if (IsIconic(hwnd)) {
        ShowWindowAsync(hwnd, SW_RESTORE);
    } else if (pSwitchToThisWindow) {
        /* Not for a minimized window: SwitchToThisWindow(hwnd, TRUE) restores
           one itself, and because the restore above is only posted and has
           not run yet, that would be a second SW_RESTORE. SW_RESTORE on a
           window that is already restored but arranged (snapped) un-snaps it
           back to its normal size. SetForegroundWindow below activates the
           window either way. */
        pSwitchToThisWindow(hwnd, TRUE);
    }

    /* GetForegroundWindow() cannot judge the outcome: it reads NULL for a
       moment after any cross-thread activation, and keeps reading NULL
       while a stopped target cannot run. SetForegroundWindow's return value
       reports the permission decision directly, so use that to decide on
       the synthetic Alt press that unlocks foreground changes.

       There is no AttachThreadInput fallback any more. Attaching only the
       foreground thread's queue never granted permission, and attaching the
       target's queue makes the activation synchronous, which hangs this
       thread while the target is stopped under a debugger. */
    if (!SetForegroundWindow(hwnd)) {
        SendSyntheticAltPulse();
        SetForegroundWindow(hwnd);
    }

    SetWindowPos(hwnd, HWND_TOP, 0, 0, 0, 0,
                 SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_ASYNCWINDOWPOS);
    MruPushFront(hwnd);
}

static void BeginOrCycleSwitch(bool reverse) {
    if (g_switching) {
        CycleSelection(reverse);
        return;
    }

    RefreshTaskList();
    if (g_taskCount <= 0) return;

    g_selectedIndex = (g_taskCount > 1) ? (reverse ? g_taskCount - 1 : 1) : 0;
    g_switching = true;
    g_overlayVisible = false;
    SetTimer(g_overlay, TIMER_SHOW_SELECTOR, SELECTOR_DELAY_MS, NULL);
}

static void CommitSwitch(void) {
    if (!g_switching) return;

    HWND target = NULL;
    if (g_selectedIndex >= 0 && g_selectedIndex < g_taskCount) {
        target = g_tasks[g_selectedIndex].hwnd;
    }

    HideOverlay();

    if (target && IsWindow(target)) {
        ActivateWindow(target);
    }
}

static void CancelSwitch(void) {
    if (!g_switching) return;
    HideOverlay();
}

static void CALLBACK WinEventProc(HWINEVENTHOOK hook, DWORD event, HWND hwnd,
                                  LONG idObject, LONG idChild,
                                  DWORD eventThread, DWORD eventTime) {
    (void)hook;
    (void)eventThread;
    (void)eventTime;

    if (idObject != OBJID_WINDOW || idChild != CHILDID_SELF || !hwnd || IsOwnWindow(hwnd)) {
        return;
    }

    switch (event) {
        case EVENT_SYSTEM_FOREGROUND:
            if (IsAltTabWindow(hwnd)) {
                MruPushFront(hwnd);
            }
            break;
        case EVENT_SYSTEM_MINIMIZESTART:
            if (IsWindow(hwnd)) {
                MruAppendBack(hwnd);
            }
            break;
        case EVENT_SYSTEM_MINIMIZEEND:
            if (GetForegroundWindow() == hwnd && IsAltTabWindow(hwnd)) {
                MruPushFront(hwnd);
            }
            break;
        case EVENT_OBJECT_DESTROY:
        case EVENT_OBJECT_HIDE:
        case EVENT_OBJECT_CLOAKED:
            MruRemove(hwnd);
            BackListRemove(hwnd);
            break;
        case EVENT_OBJECT_SHOW:
        case EVENT_OBJECT_UNCLOAKED:
            if (IsAltTabWindow(hwnd)) {
                MruPushFront(hwnd);
            }
            break;
        case EVENT_OBJECT_LOCATIONCHANGE:
            if (IsWindow(hwnd) && IsWindowOutsideVirtualScreen(hwnd)) {
                LogThumbnailEvent(L"LOCATION_CHANGE_OFFSCREEN", hwnd,
                                  L"EVENT_OBJECT_LOCATIONCHANGE: window is fully outside virtual screen");
            }
            /* DWM can retain a stale thumbnail when a source window is moved
               completely outside the virtual desktop. Re-register only that
               source after its position changes so DWM rebuilds the capture. */
            if (g_overlayVisible) {
                for (int i = 0; i < g_taskCount; ++i) {
                    if (g_tasks[i].hwnd == hwnd && g_tasks[i].thumbnail) {
                        HRESULT hr = DwmUnregisterThumbnail(g_tasks[i].thumbnail);
                        WCHAR detail[128];
                        swprintf(detail, COUNT_OF(detail),
                                 L"location-change thumbnail unregister hr=0x%08lx",
                                 (unsigned long)hr);
                        LogThumbnailEvent(L"DWM_THUMBNAIL_UNREGISTER_LOCATION_CHANGE", hwnd, detail);
                        g_tasks[i].thumbnail = NULL;
                        PositionOverlay();
                        break;
                    }
                }
            }
            break;
        default:
            break;
    }
}

static LRESULT CALLBACK OverlayWndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    switch (msg) {
        case WM_ERASEBKGND:
            return 1;
        case WM_PAINT: {
            PAINTSTRUCT ps;
            HDC hdc = BeginPaint(hwnd, &ps);
            RECT client;
            GetClientRect(hwnd, &client);
            DrawOverlay(hdc, &client);
            EndPaint(hwnd, &ps);
            return 0;
        }
        case WM_DPICHANGED:
            if (g_switching) {
                if (g_overlayVisible) {
                    PositionOverlay();
                    InvalidateRect(hwnd, NULL, FALSE);
                }
            }
            return 0;
        case WM_APP_CAPTURE_READY:
            AcceptCaptureResult((CaptureResult *)lParam);
            return 0;
        case WM_TIMER:
            if (wParam == TIMER_CAPTURE_REFRESH) {
                RequestOffscreenCaptures();
                return 0;
            }
            if (wParam == TIMER_SHOW_SELECTOR) {
                if (g_switching) {
                    ShowSelectorNow();
                } else {
                    KillTimer(hwnd, TIMER_SHOW_SELECTOR);
                }
                return 0;
            }
            return DefWindowProcW(hwnd, msg, wParam, lParam);
        case WM_DESTROY:
            PostQuitMessage(0);
            return 0;
        default:
            return DefWindowProcW(hwnd, msg, wParam, lParam);
    }
}

static bool CreateOverlayWindow(void) {
    WNDCLASSEXW wc;
    ZeroMemory(&wc, sizeof(wc));
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = OverlayWndProc;
    wc.hInstance = g_instance;
    wc.hCursor = LoadCursorW(NULL, IDC_ARROW);
    wc.hbrBackground = NULL;
    wc.lpszClassName = CLASS_NAME;

    if (!RegisterClassExW(&wc)) {
        return false;
    }

    g_overlay = CreateWindowExW(
        WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE | WS_EX_LAYERED,
        CLASS_NAME,
        L"Dumb Alt-Tab",
        WS_POPUP,
        CW_USEDEFAULT, CW_USEDEFAULT, 1, 1,
        NULL, NULL, g_instance, NULL);

    if (!g_overlay) {
        return false;
    }

    SetLayeredWindowAttributes(g_overlay, 0, 245, LWA_ALPHA);
    return true;
}

static LRESULT CALLBACK LowLevelKeyboardProc(int nCode, WPARAM wParam, LPARAM lParam) {
    /* Tracks the physical key sequence as this thread sees it. It must not
       be the UI thread's g_switching: that is set only after RefreshTaskList
       returns, so an Alt release arriving during a slow refresh would find it
       clear, never post WM_APP_ALTUP, and leave the selector open. Posted
       messages stay in order, so the UI thread still sees WM_APP_ALTTAB
       before the matching WM_APP_ALTUP. */
    static bool switching;

    if (nCode != HC_ACTION) {
        return CallNextHookEx(g_keyboardHook, nCode, wParam, lParam);
    }

    KBDLLHOOKSTRUCT *key = (KBDLLHOOKSTRUCT *)lParam;
    bool keyDown = (wParam == WM_KEYDOWN || wParam == WM_SYSKEYDOWN);
    bool keyUp = (wParam == WM_KEYUP || wParam == WM_SYSKEYUP);
    bool altDown = (key->flags & LLKHF_ALTDOWN) != 0;
    bool injected = (key->flags & LLKHF_INJECTED) != 0;

    if (injected) {
        return CallNextHookEx(g_keyboardHook, nCode, wParam, lParam);
    }

    if (keyDown && key->vkCode == 'Q' &&
        (GetAsyncKeyState(VK_CONTROL) & 0x8000) &&
        (GetAsyncKeyState(VK_SHIFT) & 0x8000) &&
        (GetAsyncKeyState(VK_MENU) & 0x8000)) {
        PostThreadMessageW(g_uiThreadId, WM_APP_QUITAPP, 0, 0);
        return 1;
    }

    if (keyDown && key->vkCode == VK_TAB && altDown) {
        bool reverse = (GetAsyncKeyState(VK_SHIFT) & 0x8000) != 0;
        if (!switching) {
            SendAltMask();  /* the Tab goes nowhere: Alt must not be alone */
        }
        switching = true;
        PostThreadMessageW(g_uiThreadId, WM_APP_ALTTAB, reverse ? 1 : 0, 0);
        return 1;
    }

    if (switching && keyDown && key->vkCode == VK_ESCAPE) {
        switching = false;
        PostThreadMessageW(g_uiThreadId, WM_APP_CANCEL, 0, 0);
        return 1;
    }

    if (switching && keyUp &&
        (key->vkCode == VK_MENU || key->vkCode == VK_LMENU || key->vkCode == VK_RMENU)) {
        switching = false;
        PostThreadMessageW(g_uiThreadId, WM_APP_ALTUP, 0, 0);
        return CallNextHookEx(g_keyboardHook, nCode, wParam, lParam);
    }

    return CallNextHookEx(g_keyboardHook, nCode, wParam, lParam);
}

static DWORD WINAPI HookThreadProc(void *context) {
    (void)context;
    g_hookThreadId = GetCurrentThreadId();

    MSG msg;
    PeekMessageW(&msg, NULL, WM_USER, WM_USER, PM_NOREMOVE);

    g_keyboardHook = SetWindowsHookExW(WH_KEYBOARD_LL, LowLevelKeyboardProc, g_instance, 0);
    SetEvent(g_hookReadyEvent);

    if (!g_keyboardHook) {
        return 1;
    }

    while (GetMessageW(&msg, NULL, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }

    UnhookWindowsHookEx(g_keyboardHook);
    g_keyboardHook = NULL;
    return 0;
}

static bool StartKeyboardHook(void) {
    g_hookReadyEvent = CreateEventW(NULL, TRUE, FALSE, NULL);
    if (!g_hookReadyEvent) return false;

    g_hookThread = CreateThread(NULL, 0, HookThreadProc, NULL, 0, NULL);
    if (!g_hookThread) return false;

    WaitForSingleObject(g_hookReadyEvent, 2000);
    return g_keyboardHook != NULL;
}

static void StopKeyboardHook(void) {
    if (g_hookThreadId) {
        PostThreadMessageW(g_hookThreadId, WM_QUIT, 0, 0);
    }
    if (g_hookThread) {
        WaitForSingleObject(g_hookThread, 2000);
        CloseHandle(g_hookThread);
        g_hookThread = NULL;
    }
    if (g_hookReadyEvent) {
        CloseHandle(g_hookReadyEvent);
        g_hookReadyEvent = NULL;
    }
}

static void InstallWinEventHooks(void) {
    DWORD flags = WINEVENT_OUTOFCONTEXT | WINEVENT_SKIPOWNPROCESS;
    g_foregroundHook = SetWinEventHook(EVENT_SYSTEM_FOREGROUND, EVENT_SYSTEM_FOREGROUND,
                                       NULL, WinEventProc, 0, 0, flags);
    g_minimizeHook = SetWinEventHook(EVENT_SYSTEM_MINIMIZESTART, EVENT_SYSTEM_MINIMIZEEND,
                                     NULL, WinEventProc, 0, 0, flags);
    g_lifecycleHook = SetWinEventHook(EVENT_OBJECT_DESTROY, EVENT_OBJECT_HIDE,
                                      NULL, WinEventProc, 0, 0, flags);
    g_cloakHook = SetWinEventHook(EVENT_OBJECT_CLOAKED, EVENT_OBJECT_UNCLOAKED,
                                  NULL, WinEventProc, 0, 0, flags);
    g_locationHook = SetWinEventHook(EVENT_OBJECT_LOCATIONCHANGE, EVENT_OBJECT_LOCATIONCHANGE,
                                     NULL, WinEventProc, 0, 0, flags);
}

static void UninstallWinEventHooks(void) {
    if (g_foregroundHook) UnhookWinEvent(g_foregroundHook);
    if (g_minimizeHook) UnhookWinEvent(g_minimizeHook);
    if (g_lifecycleHook) UnhookWinEvent(g_lifecycleHook);
    if (g_cloakHook) UnhookWinEvent(g_cloakHook);
    if (g_locationHook) UnhookWinEvent(g_locationHook);
    g_foregroundHook = NULL;
    g_minimizeHook = NULL;
    g_lifecycleHook = NULL;
    g_cloakHook = NULL;
    g_locationHook = NULL;
}

static int RunMessageLoop(void) {
    MSG msg;
    while (GetMessageW(&msg, NULL, 0, 0) > 0) {
        switch (msg.message) {
            case WM_APP_ALTTAB:
                BeginOrCycleSwitch(msg.wParam != 0);
                break;
            case WM_APP_ALTUP:
                CommitSwitch();
                break;
            case WM_APP_CANCEL:
                CancelSwitch();
                break;
            case WM_APP_REPAINT:
                InvalidateRect(g_overlay, NULL, FALSE);
                break;
            case WM_APP_QUITAPP:
                DestroyWindow(g_overlay);
                break;
            default:
                TranslateMessage(&msg);
                DispatchMessageW(&msg);
                break;
        }
    }
    return (int)msg.wParam;
}

int WINAPI wWinMain(HINSTANCE hInstance, HINSTANCE previousInstance,
                    PWSTR commandLine, int showCommand) {
    (void)previousInstance;
    (void)commandLine;
    (void)showCommand;

    g_instance = hInstance;
    g_uiThreadId = GetCurrentThreadId();

    g_singleInstanceMutex = CreateMutexW(NULL, TRUE, MUTEX_NAME);
    if (!g_singleInstanceMutex || GetLastError() == ERROR_ALREADY_EXISTS) {
        MessageBoxW(NULL, L"dumb-alt-tab is already running.", L"dumb-alt-tab", MB_OK | MB_ICONINFORMATION);
        return 0;
    }

    LoadDynamicApis();
    SetDpiAwareness();

    if (!CreateOverlayWindow()) {
        MessageBoxW(NULL, L"Could not create the Alt-Tab overlay window.", L"dumb-alt-tab", MB_OK | MB_ICONERROR);
        return 1;
    }
    LogThumbnailEvent(L"THUMBNAIL_LOG_STARTED", NULL,
                      L"logging to %LOCALAPPDATA%\\dumb-alt-tab\\thumbnail.log");

    if (!StartCaptureWorker()) {
        /* The selector remains usable with DWM thumbnails and icons if the
           optional background capture worker cannot be started. */
    }

    InstallWinEventHooks();
    if (!StartKeyboardHook()) {
        MessageBoxW(NULL, L"Could not install the low-level keyboard hook.", L"dumb-alt-tab", MB_OK | MB_ICONERROR);
        UninstallWinEventHooks();
        DestroyWindow(g_overlay);
        return 1;
    }

    int result = RunMessageLoop();

    StopKeyboardHook();
    StopCaptureWorker();
    UninstallWinEventHooks();
    ClearTasks();

    if (g_singleInstanceMutex) {
        ReleaseMutex(g_singleInstanceMutex);
        CloseHandle(g_singleInstanceMutex);
    }

    return result;
}