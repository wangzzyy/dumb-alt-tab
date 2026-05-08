Unicode true
RequestExecutionLevel user

!ifndef VERSION
!define VERSION "0.1.0"
!endif
!ifndef VERSION_FULL
!define VERSION_FULL "0.1.0.0"
!endif

!define APP_NAME "dumb-alt-tab"
!define APP_EXE "dumb_alt_tab.exe"
!define REPO_ROOT ".."
!define RUN_NAME "dumb-alt-tab"
!define RUN_KEY "Software\Microsoft\Windows\CurrentVersion\Run"
!define APP_REG_KEY "Software\dumb-alt-tab"
!define UNINSTALL_KEY "Software\Microsoft\Windows\CurrentVersion\Uninstall\dumb-alt-tab"
!define START_MENU_DIR "dumb-alt-tab"

Name "${APP_NAME}"
OutFile "${REPO_ROOT}\dumb_alt_tab_user_setup.exe"
InstallDir "$LOCALAPPDATA\Programs\dumb-alt-tab"
InstallDirRegKey HKCU "${APP_REG_KEY}" "InstallDir"

VIProductVersion "${VERSION_FULL}"
VIAddVersionKey /LANG=1033 "CompanyName" "dumb-alt-tab"
VIAddVersionKey /LANG=1033 "FileDescription" "dumb-alt-tab per-user installer"
VIAddVersionKey /LANG=1033 "FileVersion" "${VERSION_FULL}"
VIAddVersionKey /LANG=1033 "LegalCopyright" "Public Domain"
VIAddVersionKey /LANG=1033 "ProductName" "${APP_NAME}"
VIAddVersionKey /LANG=1033 "ProductVersion" "${VERSION_FULL}"

ShowInstDetails show
ShowUninstDetails show

Function .onInit
  SetShellVarContext current
FunctionEnd

Section "Install"
  SetShellVarContext current
  SetOutPath "$INSTDIR"

  DetailPrint "Stopping any running copy..."
  ExecWait 'taskkill /IM "${APP_EXE}" /F'

  File "${REPO_ROOT}\${APP_EXE}"

  WriteUninstaller "$INSTDIR\Uninstall.exe"
  WriteRegStr HKCU "${APP_REG_KEY}" "InstallDir" "$INSTDIR"
  WriteRegStr HKCU "${RUN_KEY}" "${RUN_NAME}" '"$INSTDIR\${APP_EXE}"'
  WriteRegStr HKCU "${UNINSTALL_KEY}" "DisplayName" "${APP_NAME}"
  WriteRegStr HKCU "${UNINSTALL_KEY}" "DisplayVersion" "${VERSION}"
  WriteRegStr HKCU "${UNINSTALL_KEY}" "Publisher" "dumb-alt-tab"
  WriteRegStr HKCU "${UNINSTALL_KEY}" "InstallLocation" "$INSTDIR"
  WriteRegStr HKCU "${UNINSTALL_KEY}" "DisplayIcon" "$INSTDIR\${APP_EXE}"
  WriteRegStr HKCU "${UNINSTALL_KEY}" "UninstallString" '"$INSTDIR\Uninstall.exe"'
  WriteRegStr HKCU "${UNINSTALL_KEY}" "QuietUninstallString" '"$INSTDIR\Uninstall.exe" /S'
  WriteRegDWORD HKCU "${UNINSTALL_KEY}" "NoModify" 1
  WriteRegDWORD HKCU "${UNINSTALL_KEY}" "NoRepair" 1

  CreateDirectory "$SMPROGRAMS\${START_MENU_DIR}"
  CreateShortcut "$SMPROGRAMS\${START_MENU_DIR}\dumb-alt-tab.lnk" "$INSTDIR\${APP_EXE}"
  CreateShortcut "$SMPROGRAMS\${START_MENU_DIR}\Uninstall dumb-alt-tab.lnk" "$INSTDIR\Uninstall.exe"

  Exec '"$INSTDIR\${APP_EXE}"'
SectionEnd

Section "Uninstall"
  SetShellVarContext current

  DetailPrint "Stopping any running copy..."
  ExecWait 'taskkill /IM "${APP_EXE}" /F'

  DeleteRegValue HKCU "${RUN_KEY}" "${RUN_NAME}"
  DeleteRegKey HKCU "${APP_REG_KEY}"
  DeleteRegKey HKCU "${UNINSTALL_KEY}"

  Delete "$SMPROGRAMS\${START_MENU_DIR}\dumb-alt-tab.lnk"
  Delete "$SMPROGRAMS\${START_MENU_DIR}\Uninstall dumb-alt-tab.lnk"
  RMDir "$SMPROGRAMS\${START_MENU_DIR}"

  Delete "$INSTDIR\${APP_EXE}"
  Delete "$INSTDIR\Uninstall.exe"
  RMDir "$INSTDIR"
SectionEnd
