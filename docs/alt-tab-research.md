# Win32 API Reference: Implementing a Classic-Style Alt-Tab Switcher on Windows 10/11

## TL;DR

- A classic-style replacement requires four loosely-coupled subsystems: **(1) a top-level window enumerator** that mimics the shell's heuristic (`EnumWindows` + the `WS_EX_TOOLWINDOW`/`WS_EX_APPWINDOW` rule + `GA_ROOTOWNER`/`GetLastActivePopup` walk + a `DWMWA_CLOAKED` check for UWP/virtual-desktop windows); **(2) an MRU tracker** maintained out-of-process via `SetWinEventHook(EVENT_SYSTEM_FOREGROUND, …)`; **(3) a `WH_KEYBOARD_LL` hook** running on a dedicated message-pump thread to intercept Alt+Tab (the only viable option — `RegisterHotKey` cannot register Alt+Tab because it is system-reserved); **(4) a `WS_EX_TOPMOST | WS_EX_LAYERED | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE` overlay** that hosts live previews via `DwmRegisterThumbnail`/`DwmUpdateThumbnailProperties` (or static snapshots via `PrintWindow(PW_RENDERFULLCONTENT)` for DWM-composited / DirectX windows).
- Activation must combine three primitives: `ShowWindow(SW_RESTORE)` if `IsIconic`, `SetWindowPos(HWND_TOP, …, SWP_NOSIZE|SWP_NOMOVE|SWP_NOACTIVATE)` for z-order, and a `SetForegroundWindow` call that defeats the foreground-lock — typically by an `AttachThreadInput` to the foreground thread, by synthesizing a transient `VK_MENU` keystroke via `SendInput` (the documented "ALT releases the foreground lock" trick from `LockSetForegroundWindow`'s remarks), or by calling the undocumented-but-shipped `SwitchToThisWindow(hwnd, TRUE)` which is essentially what the shell uses.
- Major non-obvious traps: low-level keyboard hooks have a `LowLevelHooksTimeout` (registry `HKCU\Control Panel\Desktop`, capped at 1000 ms on Win10 1709+) and on Windows 7+ are silently unhooked when they exceed it — so the hook proc must do *zero* synchronous UI work and `PostMessage` to a worker thread; UIPI prevents a non-elevated/non-UIAccess switcher from observing keys destined for elevated windows or the secure desktop (UAC/Ctrl+Alt+Del); and `IVirtualDesktopManager` exposes only `IsWindowOnCurrentVirtualDesktop`/`GetWindowDesktopId`/`MoveWindowToDesktop` publicly — anything richer (enumerating desktops, moving foreign windows, reacting to desktop switches) requires the undocumented `IVirtualDesktopManagerInternal` whose IID *changes between Windows 10/11 builds and 24H2*, so any production switcher must version-detect and ship multiple interface definitions.

---

## Key Findings

| Concern | Primary APIs | Header / Library |
|---|---|---|
| Top-level enumeration | `EnumWindows`, `IsWindowVisible`, `GetWindowLongPtr(GWL_EXSTYLE)`, `GetWindow(GW_OWNER)`, `GetAncestor(GA_ROOTOWNER)`, `GetLastActivePopup`, `DwmGetWindowAttribute(DWMWA_CLOAKED)` | `winuser.h`, `dwmapi.h` / `user32.lib`, `dwmapi.lib` |
| Activation | `SetForegroundWindow`, `SwitchToThisWindow`, `AttachThreadInput`, `AllowSetForegroundWindow`, `LockSetForegroundWindow`, `SystemParametersInfo(SPI_GETFOREGROUNDLOCKTIMEOUT/SPI_SETFOREGROUNDLOCKTIMEOUT)`, `ShowWindow(SW_RESTORE)`, `IsIconic`, `SetWindowPos(HWND_TOP, …)`, `BringWindowToTop`, `SendInput` | `winuser.h` / `user32.lib` |
| Hotkey capture | `SetWindowsHookEx(WH_KEYBOARD_LL)`, `LowLevelKeyboardProc`, `KBDLLHOOKSTRUCT.flags & LLKHF_ALTDOWN`, `CallNextHookEx`, `UnhookWindowsHookEx` (NOT `RegisterHotKey` for Alt+Tab) | `winuser.h` / `user32.lib` |
| Overlay window | `CreateWindowEx(WS_EX_TOPMOST \| WS_EX_LAYERED \| WS_EX_TOOLWINDOW \| WS_EX_NOACTIVATE, …)`, `SetLayeredWindowAttributes`/`UpdateLayeredWindow` | `winuser.h` |
| Live thumbnails | `DwmRegisterThumbnail`, `DwmUpdateThumbnailProperties` (`DWM_THUMBNAIL_PROPERTIES`), `DwmQueryThumbnailSourceSize`, `DwmUnregisterThumbnail` | `dwmapi.h` / `dwmapi.lib` |
| Snapshot fallback | `PrintWindow(hwnd, hdc, PW_RENDERFULLCONTENT)` (the `0x00000002` flag introduced in Windows 8.1 to capture DWM/DirectX-rendered content) | `winuser.h` |
| Icons & titles | `WM_GETICON` (with `SendMessageTimeout`/`SMTO_ABORTIFHUNG`), `GetClassLongPtr(GCLP_HICON / GCLP_HICONSM)`, `ExtractIconEx`, `GetWindowText`, `GetWindowTextLength` | `winuser.h`, `shellapi.h` |
| MRU tracking | `SetWinEventHook(EVENT_SYSTEM_FOREGROUND, …, WINEVENT_OUTOFCONTEXT \| WINEVENT_SKIPOWNPROCESS)`, optionally `EVENT_OBJECT_CLOAKED`/`EVENT_OBJECT_UNCLOAKED`, `EVENT_SYSTEM_MINIMIZESTART`/`MINIMIZEEND` | `winuser.h` |
| Virtual desktops | `IVirtualDesktopManager` (`CLSID_VirtualDesktopManager` `{AA509086-…}`, IID `{A5CD92FF-…}`); methods `IsWindowOnCurrentVirtualDesktop`, `GetWindowDesktopId`, `MoveWindowToDesktop`. For more, the undocumented `IVirtualDesktopManagerInternal` obtained from the Immersive Shell service provider (`CLSID_ImmersiveShell` `{C2F03A33-…}`) | `shobjidl_core.h` |
| Foreground / focus state | `GetForegroundWindow`, `GetGUIThreadInfo` | `winuser.h` |
| DPI | `SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2)`, `GetDpiForWindow`, `GetSystemMetricsForDpi`, `WM_DPICHANGED` | `winuser.h` |

---

## Details

### 1. Window Enumeration — what is "alt-tabbable"

The starting point is `EnumWindows` (or `EnumDesktopWindows` if you also want windows on inactive desktops, which you generally do *not*). For each enumerated `HWND`, apply the **shell's representative-window algorithm**, documented (and explicitly described as an implementation detail) by Raymond Chen in *"Which windows appear in the Alt+Tab list?"*:

```text
For each visible top-level window:
  hwndWalk = GetAncestor(hwnd, GA_ROOTOWNER);
  // Walk the visible-last-active-popup chain
  while ((hwndTry = GetLastActivePopup(hwndWalk)) != hwndTry) {
      if (IsWindowVisible(hwndTry)) break;
      hwndWalk = hwndTry;
  }
  return (hwndWalk == hwnd);
```

On top of that, apply the explicit style rules:

- **Reject** if `!IsWindowVisible(hwnd)` (note: `IsWindowVisible` returns TRUE for cloaked windows; see below).
- **Reject** if `(GetWindowLongPtr(hwnd, GWL_EXSTYLE) & WS_EX_TOOLWINDOW)` and not `WS_EX_APPWINDOW`. Per Chen: `WS_EX_TOOLWINDOW` is treated as if not visible; `WS_EX_APPWINDOW` is treated as if it has no owner.
- **Reject** owned windows (`GetWindow(hwnd, GW_OWNER) != NULL`) unless they have `WS_EX_APPWINDOW`.
- Optionally reject `WS_EX_NOACTIVATE` windows (they cannot be activated anyway).

**Cloaked windows (the modern Windows 10/11 wrinkle).** UWP/Store apps, suspended apps, and windows on other virtual desktops remain `WS_VISIBLE` but are *cloaked* by DWM or the shell. You must additionally call:

```c
BOOL cloaked = FALSE;
DwmGetWindowAttribute(hwnd, DWMWA_CLOAKED, &cloaked, sizeof(cloaked));
// cloaked is one of DWM_CLOAKED_APP (1), DWM_CLOAKED_SHELL (2),
// DWM_CLOAKED_INHERITED (4); nonzero ⇒ exclude from the Alt+Tab list
```

`DWM_CLOAKED_SHELL` is set for windows on a non-current virtual desktop and for suspended UWP apps; `DWM_CLOAKED_APP` indicates the owning app deliberately hid the window. Chromium, Windows Terminal, and several open-source switchers all gate enumeration on this attribute. Per the Old New Thing follow-up: a window can have `WS_VISIBLE`, valid coordinates, a non-empty clipping region, and still be "not really visible" — the DWM cloak attribute is the only reliable signal.

**UWP-specific gotcha.** Modern UWP windows are hosted by `ApplicationFrameHost.exe`; the visible window's owner relationship to its app process is not a normal `GW_OWNER` link. The `ApplicationFrameWindow` class is the Alt-tab-able representative; the inner `Windows.UI.Core.CoreWindow` should be filtered out. Title resolution often requires walking children or using UI Automation when the window is not foreground.

**Helper APIs in this group.** `GetClassName` (to filter known shell windows like `Shell_TrayWnd`, `Progman`, `WorkerW`, `Windows.UI.Core.CoreWindow`, `ApplicationFrameWindow` parent of nothing); `GetWindowThreadProcessId` (correlate with process); `IsHungAppWindow` (skip / mark hung apps).

### 2. Activation with Full Z-order Semantics

The classic switcher must (a) restore minimized windows, (b) raise z-order, and (c) defeat the foreground lock. There is no single API that does all three reliably; pick a layered strategy.

**Detect minimized state and restore.** `IsIconic(hwnd)` is the canonical test; restore with `ShowWindow(hwnd, SW_RESTORE)`. Do *not* use `SW_SHOW` (it does not undo minimization) or `SW_SHOWNORMAL` (it can clobber a maximized state — `SW_RESTORE` correctly restores to either normal or maximized depending on `WINDOWPLACEMENT.flags`).

**The foreground lock.** Per `SetForegroundWindow` documentation, a process can only steal foreground if at least one of these holds: it is the foreground process, it was started by the foreground process, it received the last input event, no foreground window exists, or the foreground process is being debugged, or the foreground lock timeout (`SPI_GETFOREGROUNDLOCKTIMEOUT`) has expired. Otherwise the call merely flashes the taskbar button.

Because the user just pressed Alt+Tab — a real user input event — your hook process *does* receive the last input event and `SetForegroundWindow` typically succeeds *if* you call it on the same thread that owns the hook and within the same input "tick." The key documented escape hatch is in `LockSetForegroundWindow`'s remarks: **"The system automatically enables calls to SetForegroundWindow if the user presses the ALT key …"** — which is itself the fundamental reason Alt+Tab works at all. Several mitigations stack from least to most invasive:

1. **`SwitchToThisWindow(hwnd, TRUE)`** — undocumented historically (originated as the MS-DOS VM coordinator from Windows 3/95) but documented in the SDK since Windows XP SP1. Per Chen, it "just does a `SetForegroundWindow` on the window you're switching to, possibly posting it a `WM_…` message"; the second `BOOL fAltTab` parameter, when `TRUE`, tells it to behave as if the switch came from Alt+Tab — including restoring minimized windows. The doc page warns "this function is deprecated and not intended for general use," but it has been in every Windows release for 25 years and is exactly what the shell uses internally. Many production switchers (AltTab, AltTabber, AltSnap-style tools) call it as the first attempt.

2. **`AttachThreadInput` trick.** Attach your thread to the current foreground thread's input queue, then `SetForegroundWindow`, then detach. While attached, your thread "looks like" the foreground thread to the input subsystem, satisfying the last-input-event criterion. Caveats: fails if the foreground thread has no message queue (e.g., a console app), and is slightly racy — never leave threads attached.

3. **Synthetic Alt key.** Per the `LockSetForegroundWindow` remarks, the system unconditionally re-enables foreground-changing on any Alt keypress. `SendInput` with a `VK_MENU` down/up pair (or a `keybd_event` pair) before `SetForegroundWindow` defeats even an active `LockSetForegroundWindow`. Set `LLKHF_INJECTED` consideration: your own LL keyboard hook will see the synthetic Alt — guard against re-entry by checking `(KBDLLHOOKSTRUCT.flags & LLKHF_INJECTED)` and ignoring injected events.

4. **`AllowSetForegroundWindow(ASFW_ANY)`** — only works if the *calling* process is already permitted to set the foreground window; useful when one helper process needs to delegate the privilege to a worker.

5. **Foreground lock timeout swap.** Read with `SystemParametersInfo(SPI_GETFOREGROUNDLOCKTIMEOUT)`, set to 0, call `SetForegroundWindow`, restore. Use `SPIF_SENDWININICHANGE` not `SPIF_UPDATEINIFILE` if you do not want the change persisted across sessions. This is the original "SetForegroundWindow workaround" technique.

**Z-order without activation.** For preview hover (the user is hovering a candidate but has not committed yet), `SetWindowPos(hwnd, HWND_TOP, 0,0,0,0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE)` raises a candidate visually without activating it. `BringWindowToTop` is similar but always activates a top-level window — useful for the final commit but not for preview.

**The shell's actual sequence (observed; not contractual).** The classic shell switcher essentially does: `ShowWindow(SW_RESTORE)` if `IsIconic`, then `SwitchToThisWindow(hwnd, TRUE)` (or moral equivalent), then a `SetWindowPos(HWND_TOP)` cleanup. Chen has confirmed that the alt-tab order tracks z-order with last-active-popup walking, not a separate MRU list.

### 3. Low-level Keyboard Hook to Intercept Alt+Tab

**`RegisterHotKey` is not viable for Alt+Tab.** The function explicitly fails for keys "already registered for another hot key," and Alt+Tab/Alt+Shift+Tab are reserved by the system as system hotkeys (along with Win+Tab, Ctrl+Esc, Ctrl+Alt+Del, etc.). The Emacs-on-Windows source documents this explicitly; the only way to receive Alt+Tab in your process is the low-level keyboard hook.

**The hook.**
```c
HHOOK h = SetWindowsHookEx(WH_KEYBOARD_LL, LowLevelKeyboardProc,
                           hInstance, /*dwThreadId=*/0);
```
The hook is *global* (across all desktop processes at your integrity level), but unlike legacy `WH_KEYBOARD`, it does **not** require a DLL — the hook proc executes in your process, and the system marshals each keystroke to your installer thread. That installer thread *must* have a message loop (`GetMessage`/`DispatchMessage`); the hook callback is delivered as a synchronous SendMessage-style call from the user input thread.

In `LowLevelKeyboardProc`:
- `nCode == HC_ACTION` is the only action code; bail to `CallNextHookEx` for negative `nCode`.
- `wParam` is one of `WM_KEYDOWN`, `WM_KEYUP`, `WM_SYSKEYDOWN`, `WM_SYSKEYUP` (Alt+Tab arrives as `WM_SYSKEYDOWN` because Alt is held).
- `lParam` is `KBDLLHOOKSTRUCT*` with `vkCode`, `scanCode`, `flags`, `time`, `dwExtraInfo`.
- `flags & LLKHF_ALTDOWN` is set if Alt is currently down (for syskey events). `LLKHF_INJECTED` (bit 4) and `LLKHF_LOWER_IL_INJECTED` (bit 1) tell you the event came from `SendInput` — essential to ignore your own synthetic Alt during the foreground-lock workaround.
- **Swallow** the keystroke by `return 1`. **Pass it through** by calling `CallNextHookEx(NULL, nCode, wParam, lParam)` (`hhk` parameter is ignored on modern Windows but pass it for hygiene).

The canonical pattern (from KB and many sources):
```c
if (nCode == HC_ACTION) {
    KBDLLHOOKSTRUCT* p = (KBDLLHOOKSTRUCT*)lParam;
    if (p->vkCode == VK_TAB && (p->flags & LLKHF_ALTDOWN)) {
        // Alt+Tab pressed (or Alt+Shift+Tab — check VK_SHIFT via GetKeyState)
        PostThreadMessage(g_uiThreadId, WM_USER_ALTTAB, ...);
        return 1; // swallow, prevent the default switcher
    }
}
return CallNextHookEx(NULL, nCode, wParam, lParam);
```

**Critical timeout gotcha.** `LowLevelKeyboardProc` documentation: the hook must process each event in less than `LowLevelHooksTimeout` ms (registry `HKCU\Control Panel\Desktop`, default 300 ms on Win10, capped at 1000 ms since 1709). On Windows 7+, **a hook that times out is silently uninstalled** — your switcher will mysteriously stop working until the user logs off. Microsoft's official guidance is: *"the application must run the hooks on a dedicated thread that passes the work off to a worker thread and then immediately returns."* Practical implementation: the hook proc does nothing more than a `PostMessage`/`PostThreadMessage` to a UI worker, then returns `1` or calls `CallNextHookEx`. Never paint, allocate, or block from the hook itself.

**Detecting cycle and commit.** While Alt is held, each `VK_TAB` keydown is a "cycle next" event (use `GetKeyState(VK_SHIFT) & 0x8000` to detect Shift for reverse direction). The commit point is the `WM_KEYUP`/`WM_SYSKEYUP` for `VK_MENU` (`vkCode == VK_LMENU` or `VK_RMENU` — note `VK_MENU` itself is a generic value that does not appear as a vkCode; you'll see the L/R variants). Cancel on `VK_ESCAPE` while the overlay is shown.

**UIPI / elevation gotchas.**
- A non-elevated, non-UIAccess hook *will* see keys typed at standard-integrity windows but **cannot** receive keys directed to elevated/High-integrity windows. UIPI blocks lower-integrity processes from installing hooks that observe higher-integrity input.
- The **secure desktop** (where the UAC consent prompt lives, and the Ctrl+Alt+Del SAS screen) is a separate desktop entirely; *no* user-mode hook in your interactive desktop sees those keystrokes.
- Ctrl+Alt+Del is a SAS (Secure Attention Sequence) handled by `winlogon.exe`; you cannot intercept it from user mode at all.
- Your switcher should ship with a manifest declaring `requestedExecutionLevel level="asInvoker" uiAccess="false"` for normal use, or `uiAccess="true"` (which requires Authenticode signing and installation under `Program Files`) if you need to drive elevated apps.

**Why not Raw Input.** `RegisterRawInputDevices` with `RIDEV_INPUTSINK` lets you observe keystrokes in the background, but Raw Input is *receive-only*: it cannot suppress the keystroke from reaching its target. Windows will still process Alt+Tab and show its own switcher. Raw Input is appropriate when you want to *augment* (e.g., distinguish multiple keyboards) but never to *replace* a system shortcut.

### 4. Topmost Overlay UI

**Window styles.** Create a single overlay window per monitor (or a single one spanning the virtual screen) with:
- `WS_POPUP` (no caption, no frame) as the base style.
- `WS_EX_TOPMOST` — keep it above normal windows.
- `WS_EX_LAYERED` — required for per-pixel alpha and `UpdateLayeredWindow`/`SetLayeredWindowAttributes`. Also necessary for the DWM thumbnail compositor in some scenarios.
- `WS_EX_TOOLWINDOW` — this is what keeps your overlay *out of the alt-tab list and the taskbar*, per the same rule you used in §1.
- `WS_EX_NOACTIVATE` — the window does not take focus when shown via `SetWindowPos`/`ShowWindow(SW_SHOWNA)`. Critical: if your overlay grabs activation, the foreground window changes to your overlay, and the user's "previously active window" semantics break.

Show with `ShowWindow(hwnd, SW_SHOWNA)` (no activation) or `SetWindowPos(hwnd, HWND_TOPMOST, x,y,w,h, SWP_SHOWWINDOW | SWP_NOACTIVATE)`.

**Live thumbnails — the DWM thumbnail API.** This is exactly what the real Vista/7 alt-tab switcher used:

```c
HTHUMBNAIL th;
DwmRegisterThumbnail(hwndOverlay /*destination*/, hwndSource, &th);
DWM_THUMBNAIL_PROPERTIES p = {0};
p.dwFlags = DWM_TNP_RECTDESTINATION | DWM_TNP_VISIBLE
          | DWM_TNP_OPACITY | DWM_TNP_SOURCECLIENTAREAONLY;
p.rcDestination  = (RECT){x, y, x+w, y+h};
p.fSourceClientAreaOnly = FALSE;
p.fVisible       = TRUE;
p.opacity        = 255;
DwmUpdateThumbnailProperties(th, &p);
// Optionally call DwmQueryThumbnailSourceSize(th, &sz) to get the natural
// source size so you can preserve aspect ratio.
DwmUnregisterThumbnail(th); // when done
```

Constraints: the destination HWND must be owned by the calling process (or be the desktop window — which is special-cased), and `hwndSource` must be a top-level window. The thumbnail handle is per-process. The DWM updates the thumbnail live with no work from you — minimized windows show their last-cached frame (or nothing, depending on DWM heuristics).

`DWM_TNP_*` flag constants live in `<dwmapi.h>` and gate which fields of `DWM_THUMBNAIL_PROPERTIES` are honored: `DWM_TNP_RECTDESTINATION`, `DWM_TNP_RECTSOURCE`, `DWM_TNP_OPACITY`, `DWM_TNP_VISIBLE`, `DWM_TNP_SOURCECLIENTAREAONLY`.

**Minimized-window thumbnails.** When a window is minimized, the DWM may have no recent frame to draw. Two options: rely on the cached "iconic representation" (set by the source process via `DwmSetWindowAttribute(DWMWA_FORCE_ICONIC_REPRESENTATION)` + `DWMWA_HAS_ICONIC_BITMAP` + responding to `WM_DWMSENDICONICTHUMBNAIL`) — but you cannot set this on foreign windows. The pragmatic alternative is to fall back to the window's icon for minimized targets.

**Static snapshot fallback — `PrintWindow(PW_RENDERFULLCONTENT)`.** For DWM-composited windows that the legacy `PrintWindow(hwnd, hdc, 0)` cannot capture (Chromium-based browsers, DirectX-rendered games, anything with `WS_EX_LAYERED` content), Windows 8.1 introduced `PW_RENDERFULLCONTENT = 0x00000002`. It tells `PrintWindow` to walk the DWM redirection surface rather than the legacy GDI message path. Pre-8.1 there is no general-purpose alternative short of `BitBlt`-from-screen (only works for unobscured windows) or capturing the DWM shared surface via `IDCompositionDevice` — both substantially more complex. For a Win10/11-only switcher, `PW_RENDERFULLCONTENT` is the right answer when you need a *snapshot* (e.g., to render in software, to a `Direct2D` texture, or to persist while the source window is being destroyed).

`PW_CLIENTONLY = 0x00000001` (long-standing) restricts the print to the client area.

**Window icons.** Best-effort cascade (most reliable to least):
1. `SendMessageTimeout(hwnd, WM_GETICON, ICON_BIG, 0, SMTO_ABORTIFHUNG, 100, &hIcon)` — modern apps, large icon.
2. `WM_GETICON, ICON_SMALL2` — undocumented but in `winuser.h`; modern small icon.
3. `WM_GETICON, ICON_SMALL` — legacy small icon.
4. `(HICON)GetClassLongPtr(hwnd, GCLP_HICON)` — class-registered big icon.
5. `(HICON)GetClassLongPtr(hwnd, GCLP_HICONSM)` — class small icon.
6. `ExtractIconEx` on the executable path obtained via `GetWindowThreadProcessId` + `QueryFullProcessImageName` — last resort.

Always use `SendMessageTimeout` not `SendMessage` — a hung target window will deadlock your hook thread and trigger the `LowLevelHooksTimeout` fatality. Use `GetClassLongPtr`/`GCLP_HICON` (not the 32-bit `GetClassLong`/`GCL_HICON`) for 64-bit correctness.

For UWP apps, `WM_GETICON` typically returns nothing useful; pull the package logo via the package family name from `GetApplicationUserModelId` + Windows.Management.Deployment, or settle for the executable icon from `ApplicationFrameHost`.

**Window titles.** `int len = GetWindowTextLength(hwnd); GetWindowText(hwnd, buf, len+1);`. Same `SendMessageTimeout` warning applies internally — `GetWindowText` is safe for windows in *your* process but for cross-process windows it sends `WM_GETTEXT` and can hang on hung apps. There is no timeout variant in the public API; some switchers use `InternalGetWindowText` (an undocumented user32 export that reads the cached title from the kernel-side window object without sending a message) to avoid this — note this is undocumented.

**DPI awareness.** A switcher *must* be Per-Monitor V2 aware (`DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2`), set early via `SetProcessDpiAwarenessContext` (Windows 10 1703+) or via the manifest (`dpiAwareness = PerMonitorV2`). Without this, your overlay will be bitmap-stretched on high-DPI monitors and thumbnails will look wrong. Use `GetDpiForWindow(overlayHwnd)` for layout math; `GetSystemMetricsForDpi`, `AdjustWindowRectExForDpi`, `SystemParametersInfoForDpi` for DPI-correct system metrics. Handle `WM_DPICHANGED` to reflow when the user drags the overlay or when the monitor configuration changes. For multi-monitor placement, `MonitorFromPoint`/`MonitorFromWindow` + `GetMonitorInfo` (then `GetDpiForMonitor`).

### 5. MRU Tracking, Foreground Events, and Glue

**The shell's order.** Per Chen, the alt-tab list is in z-order, not a separate MRU. When a window is activated, the system raises it in z-order; when minimized, it goes to the bottom. So `EnumWindows` returns top-level windows in z-order from front to back, and that *is* effectively the MRU.

For a custom switcher, two strategies:
- **Trust z-order.** `EnumWindows` already returns front-to-back. Filter through the rules in §1 and you have a usable list. Simple, no state.
- **Maintain an explicit MRU.** Hook foreground changes, push activations to the front. Survives windows being temporarily filtered out (e.g., briefly cloaked) better.

**`SetWinEventHook` for foreground tracking.**
```c
HWINEVENTHOOK h = SetWinEventHook(
    EVENT_SYSTEM_FOREGROUND, EVENT_SYSTEM_FOREGROUND,
    NULL,                       // no DLL, out-of-context callback
    WinEventProc,
    0, 0,                       // all processes, all threads
    WINEVENT_OUTOFCONTEXT | WINEVENT_SKIPOWNPROCESS);
```
The callback gets `(hWinEventHook, event, hwnd, idObject, idChild, dwEventThread, dwmsEventTime)`. For foreground events, `idObject == OBJID_WINDOW (0)` and `idChild == CHILDID_SELF (0)` — filter accordingly. **Out-of-context hooks require a message loop on the installing thread.** `WINEVENT_SKIPOWNPROCESS` prevents loops from your own overlay activations.

Other useful events:
- `EVENT_SYSTEM_MINIMIZESTART` / `EVENT_SYSTEM_MINIMIZEEND` — sync the MRU when windows are minimized/restored outside your switcher.
- `EVENT_OBJECT_CLOAKED` / `EVENT_OBJECT_UNCLOAKED` — track virtual-desktop transitions and UWP suspends without polling `DWMWA_CLOAKED`.
- `EVENT_OBJECT_DESTROY` — purge dead HWNDs from the MRU.
- `EVENT_OBJECT_SHOW` / `EVENT_OBJECT_HIDE` — track window lifecycle.
- `EVENT_OBJECT_NAMECHANGE` — if you cache titles.

**Other glue.**
- `GetForegroundWindow()` — returns the window the user is currently working with; your switcher should compare against this for its starting point.
- `GetGUIThreadInfo(threadId, &gti)` with `gti.cbSize = sizeof(gti)` — returns `hwndActive`, `hwndFocus`, `hwndCapture`, `hwndCaret`, etc. Useful when `GetForegroundWindow` returns NULL (e.g., during a transition) or when you need to know *focus* within an active window. Pass NULL for `idThread` to query the current foreground thread.
- `GetWindowThreadProcessId` — needed for `AttachThreadInput` and for determining process identity of a window.

### 6. Virtual Desktops

Public API (since Windows 10 1607): `IVirtualDesktopManager`, `CLSID_VirtualDesktopManager` = `{AA509086-5CA9-4C25-8F95-589D3C07B48A}`, IID = `{A5CD92FF-29BE-454C-8D04-D82879FB3F1B}`.

Three methods only:
- `IsWindowOnCurrentVirtualDesktop(HWND hwnd, BOOL* out)` — primary filter.
- `GetWindowDesktopId(HWND, GUID*)` — desktop ID GUID.
- `MoveWindowToDesktop(HWND, REFGUID)` — only works on windows owned by the calling process. Cannot move foreign windows via the public API.

Usage:
```c
IVirtualDesktopManager* p;
CoCreateInstance(CLSID_VirtualDesktopManager, NULL, CLSCTX_INPROC_SERVER,
                 IID_IVirtualDesktopManager, (void**)&p);
BOOL onCurrent;
p->IsWindowOnCurrentVirtualDesktop(hwnd, &onCurrent);
```

This trio is enough for the basic alt-tab semantic ("show me only windows on this desktop"). The `DWMWA_CLOAKED == DWM_CLOAKED_SHELL` check covers the same case at lower cost, so most enumerators do not actually need `IVirtualDesktopManager`.

**Beyond this is undocumented.** Enumerating all desktops, listening for desktop-switch notifications, moving foreign windows, pinning windows/apps to "all desktops" require `IVirtualDesktopManagerInternal` (and friends like `IApplicationViewCollection`, `IVirtualDesktopPinnedApps`) obtained from the Immersive Shell service provider (`CLSID_ImmersiveShell` `{C2F03A33-21F5-47FA-B4BB-156362A2F239}`). **The IIDs of these internal interfaces change between Windows 10 builds, between Windows 10 and 11, and again with 24H2.** The MScholtes/VirtualDesktop project on GitHub maintains separate implementation files (`VirtualDesktop.cs`, `VirtualDesktop11.cs`, `VirtualDesktop11-24H2.cs`, `VirtualDesktopServer2022.cs`) and version-detects at startup. A production switcher that wants richer integration will follow the same pattern, but for a classic-style alt-tab you almost certainly only need the public `IVirtualDesktopManager`.

### 7. Practical Architecture (How It All Fits)

Recommended thread layout:

- **Hook thread.** Owns the `WH_KEYBOARD_LL` hook, runs a `GetMessage` pump, holds *no* GDI/Direct2D state. The hook proc does only: extract `vkCode` and modifier state from `KBDLLHOOKSTRUCT`, decide intercept-or-pass, `PostThreadMessage` to the UI thread, return `1` (intercept) or call `CallNextHookEx` (pass). This is mandatory to stay under `LowLevelHooksTimeout`.
- **UI / overlay thread.** Owns the layered topmost overlay window, the DWM thumbnail handles, Direct2D/Direct3D device for icons and chrome, and a `SetWinEventHook` for `EVENT_SYSTEM_FOREGROUND` and friends to maintain the MRU. Runs a normal pump (`GetMessage`/`Translate`/`Dispatch`). All `EnumWindows`, `DwmRegister/UpdateThumbnailProperties`, `SetForegroundWindow`/`SwitchToThisWindow` happen here.
- (Optional) **Worker thread** for icon extraction and `SendMessageTimeout(WM_GETICON)` calls so the UI thread itself never blocks on a hung target.

State machine on the UI thread:

1. **Idle.** Maintain MRU via `EVENT_SYSTEM_FOREGROUND`. Overlay hidden.
2. **Alt+Tab keydown received** (from hook). Snapshot the current candidate set (`EnumWindows` + filter rules + cloak check + virtual-desktop filter). Sort by MRU. Initialize the cycle index to 1 (next-most-recent). Show the overlay (`SetWindowPos(HWND_TOPMOST, …, SWP_NOACTIVATE | SWP_SHOWWINDOW)`); register `DwmRegisterThumbnail` for each visible candidate; start a paint loop or single repaint.
3. **Tab keydown while Alt held.** Increment cycle index (decrement if Shift held — check `GetKeyState(VK_SHIFT)`). Repaint highlighting.
4. **Esc keydown while Alt held.** Cancel: hide overlay, unregister thumbnails, do not change foreground.
5. **Alt keyup (`VK_LMENU`/`VK_RMENU` keyup with `wParam == WM_KEYUP`).** Commit: hide overlay; unregister thumbnails; if target `IsIconic`, `ShowWindow(SW_RESTORE)`; then `SwitchToThisWindow(target, TRUE)` *or* the `AttachThreadInput`-bracketed `SetForegroundWindow` *or* the synthetic-Alt + `SetForegroundWindow` route; finally `SetWindowPos(target, HWND_TOP, 0,0,0,0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE)` as a defensive z-order fix-up. Push the target to the front of the MRU.

Manifest: declare `dpiAwareness = PerMonitorV2`, `requestedExecutionLevel = asInvoker`, optionally `uiAccess = true` (with the attendant signing/installation requirements) if you must work over UAC prompts and on the desktops of elevated apps. Mark the binary `longPathAware = true` is irrelevant here but harmless.

---

## Caveats

- **`SwitchToThisWindow` is officially documented as deprecated** ("This function is not intended for general use. It may be altered or unavailable in subsequent versions of Windows."). Chen's blog explains it has lived for 25+ years for backward compatibility and remains the same one-liner internally; it has not actually been removed in any shipped Windows release as of Windows 11 24H2 (May 2026). If you ship it, also implement the `AttachThreadInput`-based fallback so a hypothetical future removal does not brick your app.
- **The exact alt-tab inclusion algorithm is explicitly documented as an implementation detail subject to change.** Chen states the spirit (representative of each owner cluster) is preserved but specific rules are tweaked across releases. Treat the rule in §1 as a starting heuristic and be prepared to add per-class exclusions (e.g., the "Settings charm" class names that have changed several times during Windows 10's lifecycle).
- **`IVirtualDesktopManagerInternal` is unsupported and IIDs change.** Anything beyond the three documented `IVirtualDesktopManager` methods is at-your-own-risk and requires per-build interface definitions. Several open-source projects (MScholtes/VirtualDesktop, Ciantic/VirtualDesktopAccessor) carry the canonical IIDs but must be updated for each major Windows release.
- **`PW_RENDERFULLCONTENT` is documented sparsely.** It works on Windows 8.1 and later in practice, but the official `PrintWindow` reference page does not enumerate the flag; it is in the SDK headers. For Direct3D-rendered fullscreen swap chains it still may produce a black bitmap because the swap chain is not in the redirection bitmap; in those cases you must use `Windows.Graphics.Capture` (UWP/WinRT API, available to Win32 since Windows 10 1903) or `Magnification` API for a proper capture.
- **Low-level keyboard hooks have inherent UIPI limits.** A non-elevated hook will not see input destined for elevated processes. If your switcher is `asInvoker` and the user has an elevated Notepad open, your hook will not receive the Alt+Tab keystroke that occurs *while the elevated window has focus*. The standard mitigation is to ship as `uiAccess="true"` (which requires Authenticode signing and installation under `Program Files\` or `Windows\System32\`). The Project Zero "Bypassing Administrator Protection by Abusing UI Access" article (2026) is the current authoritative explanation of the security model and is worth reading before adopting `uiAccess`.
- **`LowLevelHooksTimeout` silently uninstalls your hook on Windows 7+.** There is no notification. The only defense is to make the hook callback *trivially* fast and to periodically re-install the hook from a watchdog (some switchers re-install every N seconds defensively, though this will reset hook chain ordering). Microsoft's own docs recommend Raw Input "in most cases" — but as noted, Raw Input cannot suppress, so it is unsuitable for an Alt+Tab replacement.
- **Foreground-stealing behavior varies with focus assist / "Foreground Lock" group policy.** Even with all the workarounds, some enterprise-managed machines have `ForegroundLockTimeout` set high and `LockSetForegroundWindow` aggressively engaged. The synthetic-Alt approach is the most robust because it leans on a guarantee specifically called out in `LockSetForegroundWindow`'s remarks ("the system automatically enables calls to SetForegroundWindow if the user presses the ALT key").
- **Per-process DPI awareness mismatches** can cause `DwmRegisterThumbnail` to render the source window at incorrect sizes. Always set `DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2` *before* creating the overlay and *before* calling DWM thumbnail APIs; mid-process awareness changes are messy.
- **MRU stored as `HWND` is fragile.** HWNDs are recycled. Use `EVENT_OBJECT_DESTROY` to evict, and sanity-check with `IsWindow` before activation. Do not store HWNDs as integer keys across sessions.
- The user asked not to consider Raymond Chen's exact wording on `SwitchToThisWindow` as a contract — it explicitly is not one. Treat all of: the alt-tab inclusion algorithm, `SwitchToThisWindow`, `IVirtualDesktopManagerInternal`, `InternalGetWindowText`, the `WM_GETICON ICON_SMALL2` value, and `PW_RENDERFULLCONTENT` as *de facto* APIs that are stable in practice but uncontracted, and architect your switcher with fallbacks for each.