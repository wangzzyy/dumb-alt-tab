Unicode true
RequestExecutionLevel admin

!include x64.nsh

!ifndef VERSION
!define VERSION "0.1.0"
!endif
!ifndef VERSION_FULL
!define VERSION_FULL "0.1.0.0"
!endif

!define APP_NAME "dumb-alt-tab"
!define APP_EXE "dumb_alt_tab.exe"
!define UIACCESS_EXE "dumb_alt_tab_uiaccess.exe"
!define REPO_ROOT ".."
!define RUN_NAME "dumb-alt-tab"
!define RUN_KEY "Software\Microsoft\Windows\CurrentVersion\Run"
!define APP_REG_KEY "Software\dumb-alt-tab"
!define UNINSTALL_KEY "Software\Microsoft\Windows\CurrentVersion\Uninstall\dumb-alt-tab"
!define START_MENU_DIR "dumb-alt-tab"

Name "${APP_NAME} UIAccess"
OutFile "${REPO_ROOT}\dumb_alt_tab_uiaccess_setup.exe"
InstallDir "$PROGRAMFILES\dumb-alt-tab"
InstallDirRegKey HKCU "${APP_REG_KEY}" "InstallDir"

VIProductVersion "${VERSION_FULL}"
VIAddVersionKey /LANG=1033 "CompanyName" "dumb-alt-tab"
VIAddVersionKey /LANG=1033 "FileDescription" "dumb-alt-tab UIAccess installer"
VIAddVersionKey /LANG=1033 "FileVersion" "${VERSION_FULL}"
VIAddVersionKey /LANG=1033 "LegalCopyright" "Public Domain"
VIAddVersionKey /LANG=1033 "ProductName" "${APP_NAME} UIAccess"
VIAddVersionKey /LANG=1033 "ProductVersion" "${VERSION_FULL}"

ShowInstDetails show
ShowUninstDetails show

Function .onInit
  SetShellVarContext current
  ${If} ${RunningX64}
    SetRegView 64
    StrCpy $INSTDIR "$PROGRAMFILES64\dumb-alt-tab"
  ${Else}
    StrCpy $INSTDIR "$PROGRAMFILES\dumb-alt-tab"
  ${EndIf}
FunctionEnd

Section "Install"
  SetShellVarContext current
  SetOutPath "$INSTDIR"

  DetailPrint "Stopping any running copy..."
  ExecWait 'taskkill /IM "${APP_EXE}" /F'
  ExecWait 'taskkill /IM "${UIACCESS_EXE}" /F'

  File /oname=${APP_EXE} "${REPO_ROOT}\${UIACCESS_EXE}"

  WriteUninstaller "$INSTDIR\Uninstall.exe"
  WriteRegStr HKCU "${APP_REG_KEY}" "InstallDir" "$INSTDIR"
  WriteRegStr HKCU "${RUN_KEY}" "${RUN_NAME}" '"$INSTDIR\${APP_EXE}"'
  WriteRegStr HKCU "${UNINSTALL_KEY}" "DisplayName" "${APP_NAME} UIAccess"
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

  Exec '"$WINDIR\explorer.exe" "$INSTDIR\${APP_EXE}"'
SectionEnd

Section "Uninstall"
  SetShellVarContext current

  DetailPrint "Stopping any running copy..."
  ExecWait 'taskkill /IM "${APP_EXE}" /F'
  ExecWait 'taskkill /IM "${UIACCESS_EXE}" /F'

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
