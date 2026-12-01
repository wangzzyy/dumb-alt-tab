# dumb-alt-tab

A classical, compact Alt+Tab replacement for Windows 11. Lacks the defects
of the new, built-in Alt-Tab task switcher. Has a brief delay before the
options are shown, and minimized windows go to the bottom of the list.

## Build

    $ make
    $ make all   # build both variants

Set `VERSION` in `GNUmakefile` to update the version metadata embedded in
the application and installer EXEs.

There are two variants:

* `dumb_alt_tab.exe`: unprivileged user version. Cannot activate around
  elevated windows.

* `dumb_alt_tab_uiaccess.exe`: privileged by UIAccess-manifest. Can
  control elevated windows, but must be code-signed and installed in a
  system folder.

## Installers

The installers start the resident process and registers run on startup.
The uninstaller stops the resident process. So enable/disable is as easy
as install/uninstall. The unprivileged user installer installs into
AppData, and the privileged UIAccess installer installs into Program
Files.

    $ make installer-user
    $ make installer-uiaccess
    $ make installers           # build both variants

Building the installers requires an authenticated [aas-sign][]. To bypass,
build with `AAS=true`, though the UIAccess version will not work.

## Direct Use

Run `dumb_alt_tab.exe`, then use `Alt+Tab`, `Alt+Shift+Tab`, `Esc`, and
Alt release like the classic switcher. `Ctrl+Alt+Shift+Q` exits the
resident process.

The thumbnail build displays live DWM previews for normal windows, with
application icons as a fallback for minimized windows or when DWM cannot
provide a preview. Preview handles are released when the switcher closes.


[aas-sign]: https://github.com/skeeto/aas-sign
