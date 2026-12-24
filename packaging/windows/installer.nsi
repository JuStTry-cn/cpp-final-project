Unicode true
RequestExecutionLevel user
SetCompressor /SOLID zlib
!include "MUI2.nsh"
!include "x64.nsh"
!define PRODUCT "AgentTrace"
!define UNKEY "Software\Microsoft\Windows\CurrentVersion\Uninstall\AgentTrace"
Name "${PRODUCT} ${VERSION}"
OutFile "${OUTPUT}"
InstallDir "$LOCALAPPDATA\Programs\AgentTrace"
BrandingText "AgentTrace ${VERSION}"
VIProductVersion "${VERSION}.0"
VIAddVersionKey "ProductName" "AgentTrace"
VIAddVersionKey "ProductVersion" "${VERSION}"
VIAddVersionKey "FileVersion" "${VERSION}"
VIAddVersionKey "FileDescription" "AgentTrace 安装程序"
VIAddVersionKey "LegalCopyright" "AgentTrace contributors"
!insertmacro MUI_PAGE_DIRECTORY
!insertmacro MUI_PAGE_INSTFILES
!insertmacro MUI_UNPAGE_CONFIRM
!insertmacro MUI_UNPAGE_INSTFILES
!insertmacro MUI_LANGUAGE "SimpChinese"

Function .onInit
  ${IfNot} ${RunningX64}
    MessageBox MB_OK|MB_ICONSTOP "需要 64 位 Windows。" /SD IDOK
    SetErrorLevel 2
    Abort
  ${EndIf}
  SetRegView 64
  SetShellVarContext current
FunctionEnd

Section "AgentTrace"
  ; Do not take over another installation, shortcut, or existing file.
  ReadRegStr $0 HKCU "${UNKEY}" "InstallLocation"
  StrCmp $0 "" 0 conflict
  IfFileExists "$INSTDIR\AgentTrace.exe" conflict
  IfFileExists "$INSTDIR\agenttrace_cli.exe" conflict
  IfFileExists "$INSTDIR\THIRD_PARTY_NOTICES.txt" conflict
  IfFileExists "$INSTDIR\Uninstall.exe" conflict
  IfFileExists "$SMPROGRAMS\AgentTrace.lnk" conflict
  IfFileExists "$DESKTOP\AgentTrace.lnk" conflict
  ClearErrors
  SetOutPath "$INSTDIR"
  IfErrors failed
  SetOverwrite off
  File "${STAGE}/AgentTrace.exe"
  File "${STAGE}/agenttrace_cli.exe"
  File "${STAGE}/THIRD_PARTY_NOTICES.txt"
  WriteUninstaller "$INSTDIR\Uninstall.exe"
  IfErrors failed
  CreateShortcut "$SMPROGRAMS\AgentTrace.lnk" "$INSTDIR\AgentTrace.exe"
  CreateShortcut "$DESKTOP\AgentTrace.lnk" "$INSTDIR\AgentTrace.exe"
  WriteRegStr HKCU "${UNKEY}" "DisplayName" "${PRODUCT}"
  WriteRegStr HKCU "${UNKEY}" "DisplayVersion" "${VERSION}"
  WriteRegStr HKCU "${UNKEY}" "DisplayIcon" "$INSTDIR\AgentTrace.exe"
  WriteRegStr HKCU "${UNKEY}" "InstallLocation" "$INSTDIR"
  WriteRegStr HKCU "${UNKEY}" "UninstallString" '$\"$INSTDIR\Uninstall.exe$\"'
  WriteRegStr HKCU "${UNKEY}" "QuietUninstallString" '$\"$INSTDIR\Uninstall.exe$\" /S'
  WriteRegDWORD HKCU "${UNKEY}" "NoModify" 1
  WriteRegDWORD HKCU "${UNKEY}" "NoRepair" 1
  IfErrors failed
  Goto done
conflict:
  MessageBox MB_OK|MB_ICONSTOP "安装位置或快捷方式已存在，请先卸载旧版或选择空目录。" /SD IDOK
  SetErrorLevel 3
  Abort
failed:
  MessageBox MB_OK|MB_ICONSTOP "安装未完成，请检查目录权限。" /SD IDOK
  SetErrorLevel 4
  Abort
done:
SectionEnd

Section "Uninstall"
  SetRegView 64
  SetShellVarContext current
  ReadRegStr $0 HKCU "${UNKEY}" "InstallLocation"
  StrCmp $0 "$INSTDIR" owned
  SetErrorLevel 5
  Abort
owned:
  ClearErrors
  Delete "$INSTDIR\AgentTrace.exe"
  Delete "$INSTDIR\agenttrace_cli.exe"
  Delete "$INSTDIR\THIRD_PARTY_NOTICES.txt"
  IfErrors busy
  Delete "$SMPROGRAMS\AgentTrace.lnk"
  Delete "$DESKTOP\AgentTrace.lnk"
  Delete "$INSTDIR\Uninstall.exe"
  IfErrors busy
  DeleteRegKey HKCU "${UNKEY}"
  ; Non-recursive: user data, if any, is deliberately preserved.
  RMDir "$INSTDIR"
  Goto done
busy:
  MessageBox MB_OK|MB_ICONSTOP "文件正在使用，请关闭 AgentTrace 后重试。" /SD IDOK
  SetErrorLevel 6
  Abort
done:
SectionEnd
