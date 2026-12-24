; scrcpy-tray NSIS installer script (per-user, no admin required)
Unicode true

!ifndef APP_VERSION
  !define APP_VERSION "1.0.2"
!endif
!ifndef DIST_DIR
  !define DIST_DIR "..\dist"
!endif
!ifndef ICON_PATH
  !define ICON_PATH "..\app\data\icon.ico"
!endif
!ifndef OUT_FILE
  !define OUT_FILE "..\out\scrcpy-tray-Setup-v${APP_VERSION}-win64.exe"
!endif

!define APP_NAME "scrcpy-tray"
!define APP_EXE "scrcpy-tray.exe"
!define APP_PUBLISHER "minjjKang"
!define APP_URL "https://github.com/minjjKang/scrcpy-tray"
!define UNINST_KEY "Software\Microsoft\Windows\CurrentVersion\Uninstall\${APP_NAME}"
!define RUN_KEY "Software\Microsoft\Windows\CurrentVersion\Run"

Name "${APP_NAME} ${APP_VERSION}"
OutFile "${OUT_FILE}"
InstallDir "$LOCALAPPDATA\Programs\${APP_NAME}"
InstallDirRegKey HKCU "${UNINST_KEY}" "InstallLocation"
RequestExecutionLevel user
SetCompressor /SOLID lzma
ShowInstDetails show
ShowUnInstDetails show

VIProductVersion "${APP_VERSION}.0"
VIAddVersionKey "ProductName" "${APP_NAME}"
VIAddVersionKey "FileDescription" "${APP_NAME} Installer"
VIAddVersionKey "FileVersion" "${APP_VERSION}"
VIAddVersionKey "ProductVersion" "${APP_VERSION}"
VIAddVersionKey "CompanyName" "${APP_PUBLISHER}"
VIAddVersionKey "LegalCopyright" "Apache-2.0 (based on Genymobile/scrcpy)"

!include "MUI2.nsh"
!include "FileFunc.nsh"
!include "LogicLib.nsh"

!define MUI_ICON "${ICON_PATH}"
!define MUI_UNICON "${ICON_PATH}"
!define MUI_ABORTWARNING
!define MUI_FINISHPAGE_RUN "$INSTDIR\${APP_EXE}"
!define MUI_FINISHPAGE_RUN_TEXT "Launch ${APP_NAME}"

!insertmacro MUI_PAGE_WELCOME
!insertmacro MUI_PAGE_COMPONENTS
!insertmacro MUI_PAGE_DIRECTORY
!insertmacro MUI_PAGE_INSTFILES
!insertmacro MUI_PAGE_FINISH

!insertmacro MUI_UNPAGE_CONFIRM
!insertmacro MUI_UNPAGE_INSTFILES

!insertmacro MUI_LANGUAGE "English"
!insertmacro MUI_LANGUAGE "Korean"

LangString DESC_SecMain ${LANG_ENGLISH} "Install ${APP_NAME} core files (required)."
LangString DESC_SecMain ${LANG_KOREAN} "${APP_NAME} 핵심 파일을 설치합니다 (필수)."
LangString DESC_SecStartMenu ${LANG_ENGLISH} "Create a Start Menu shortcut."
LangString DESC_SecStartMenu ${LANG_KOREAN} "시작 메뉴 바로가기를 생성합니다."
LangString DESC_SecDesktop ${LANG_ENGLISH} "Create a Desktop shortcut."
LangString DESC_SecDesktop ${LANG_KOREAN} "바탕화면 바로가기를 생성합니다."
LangString DESC_SecAutostart ${LANG_ENGLISH} "Start ${APP_NAME} minimized in the system tray when Windows starts."
LangString DESC_SecAutostart ${LANG_KOREAN} "Windows 시작 시 시스템 트레이에서 자동 실행합니다."

Var RelaunchAfterInstall

Function CloseRunningApp
  ; Ask any running instance to exit cleanly via registered window message
  System::Call 'user32::FindWindowW(w "ScrcpyTrayHostWindow", p 0) p .r0'
  ${If} $0 != 0
    System::Call 'user32::RegisterWindowMessageW(w "ScrcpyTrayShutdownForUpdate") i .r1'
    ${If} $1 != 0
      System::Call 'user32::PostMessageW(p r0, i r1, p 0, p 0) i .r2'
    ${EndIf}
  ${EndIf}
  ; Wait up to 5 seconds (10 x 500ms) for the executable to be unlocked
  ${If} ${FileExists} "$INSTDIR\${APP_EXE}"
    StrCpy $3 0
    ${DoWhile} $3 < 10
      ClearErrors
      FileOpen $4 "$INSTDIR\${APP_EXE}" a
      ${IfNot} ${Errors}
        FileClose $4
        ${Break}
      ${EndIf}
      Sleep 500
      IntOp $3 $3 + 1
    ${Loop}
  ${EndIf}
  ; If the bundled adb.exe is running and locked, stop adb server cleanly
  ${If} ${FileExists} "$INSTDIR\adb.exe"
    ClearErrors
    FileOpen $4 "$INSTDIR\adb.exe" a
    ${IfNot} ${Errors}
      FileClose $4
    ${Else}
      nsExec::Exec /TIMEOUT=5000 '"$INSTDIR\adb.exe" kill-server'
      Pop $0
      StrCpy $3 0
      ${DoWhile} $3 < 10
        ClearErrors
        FileOpen $4 "$INSTDIR\adb.exe" a
        ${IfNot} ${Errors}
          FileClose $4
          ${Break}
        ${EndIf}
        Sleep 500
        IntOp $3 $3 + 1
      ${Loop}
      ClearErrors
      FileOpen $4 "$INSTDIR\adb.exe" a
      ${IfNot} ${Errors}
        FileClose $4
      ${Else}
        nsExec::Exec /TIMEOUT=3000 'taskkill.exe /F /IM adb.exe'
        Pop $0
        StrCpy $3 0
        ${DoWhile} $3 < 5
          ClearErrors
          FileOpen $4 "$INSTDIR\adb.exe" a
          ${IfNot} ${Errors}
            FileClose $4
            ${Break}
          ${EndIf}
          Sleep 300
          IntOp $3 $3 + 1
        ${Loop}
      ${EndIf}
    ${EndIf}
  ${EndIf}
FunctionEnd

Function un.CloseRunningApp
  System::Call 'user32::FindWindowW(w "ScrcpyTrayHostWindow", p 0) p .r0'
  ${If} $0 != 0
    System::Call 'user32::RegisterWindowMessageW(w "ScrcpyTrayShutdownForUpdate") i .r1'
    ${If} $1 != 0
      System::Call 'user32::PostMessageW(p r0, i r1, p 0, p 0) i .r2'
    ${EndIf}
  ${EndIf}
  ${If} ${FileExists} "$INSTDIR\${APP_EXE}"
    StrCpy $3 0
    ${DoWhile} $3 < 10
      ClearErrors
      FileOpen $4 "$INSTDIR\${APP_EXE}" a
      ${IfNot} ${Errors}
        FileClose $4
        ${Break}
      ${EndIf}
      Sleep 500
      IntOp $3 $3 + 1
    ${Loop}
  ${EndIf}
  ${If} ${FileExists} "$INSTDIR\adb.exe"
    ClearErrors
    FileOpen $4 "$INSTDIR\adb.exe" a
    ${IfNot} ${Errors}
      FileClose $4
    ${Else}
      nsExec::Exec /TIMEOUT=5000 '"$INSTDIR\adb.exe" kill-server'
      Pop $0
      StrCpy $3 0
      ${DoWhile} $3 < 10
        ClearErrors
        FileOpen $4 "$INSTDIR\adb.exe" a
        ${IfNot} ${Errors}
          FileClose $4
          ${Break}
        ${EndIf}
        Sleep 500
        IntOp $3 $3 + 1
      ${Loop}
      ClearErrors
      FileOpen $4 "$INSTDIR\adb.exe" a
      ${IfNot} ${Errors}
        FileClose $4
      ${Else}
        nsExec::Exec /TIMEOUT=3000 'taskkill.exe /F /IM adb.exe'
        Pop $0
        StrCpy $3 0
        ${DoWhile} $3 < 5
          ClearErrors
          FileOpen $4 "$INSTDIR\adb.exe" a
          ${IfNot} ${Errors}
            FileClose $4
            ${Break}
          ${EndIf}
          Sleep 300
          IntOp $3 $3 + 1
        ${Loop}
      ${EndIf}
    ${EndIf}
  ${EndIf}
FunctionEnd

Function .onInit
  StrCpy $RelaunchAfterInstall "0"
  ${GetParameters} $R0
  ClearErrors
  ${GetOptions} $R0 "/RELAUNCH" $R1
  ${IfNot} ${Errors}
    StrCpy $RelaunchAfterInstall "1"
  ${EndIf}
FunctionEnd

Function .onInstSuccess
  ${If} $RelaunchAfterInstall == "1"
    Exec '"$INSTDIR\${APP_EXE}"'
  ${EndIf}
FunctionEnd

Section "${APP_NAME} (required)" SecMain
  SectionIn RO
  Call CloseRunningApp

  SetOutPath "$INSTDIR"
  File /r "${DIST_DIR}\*.*"

  WriteUninstaller "$INSTDIR\Uninstall.exe"

  ; Add/Remove Programs metadata (per-user HKCU)
  WriteRegStr HKCU "${UNINST_KEY}" "DisplayName" "${APP_NAME}"
  WriteRegStr HKCU "${UNINST_KEY}" "DisplayVersion" "${APP_VERSION}"
  WriteRegStr HKCU "${UNINST_KEY}" "Publisher" "${APP_PUBLISHER}"
  WriteRegStr HKCU "${UNINST_KEY}" "URLInfoAbout" "${APP_URL}"
  WriteRegStr HKCU "${UNINST_KEY}" "DisplayIcon" "$INSTDIR\${APP_EXE},0"
  WriteRegStr HKCU "${UNINST_KEY}" "InstallLocation" "$INSTDIR"
  WriteRegStr HKCU "${UNINST_KEY}" "UninstallString" '"$INSTDIR\Uninstall.exe"'
  WriteRegStr HKCU "${UNINST_KEY}" "QuietUninstallString" '"$INSTDIR\Uninstall.exe" /S'
  WriteRegDWORD HKCU "${UNINST_KEY}" "NoModify" 1
  WriteRegDWORD HKCU "${UNINST_KEY}" "NoRepair" 1

  ${GetSize} "$INSTDIR" "/S=0K" $0 $1 $2
  IntFmt $0 "0x%08X" $0
  WriteRegDWORD HKCU "${UNINST_KEY}" "EstimatedSize" $0
SectionEnd

Section "Start Menu Shortcut" SecStartMenu
  CreateDirectory "$SMPROGRAMS\${APP_NAME}"
  CreateShortcut "$SMPROGRAMS\${APP_NAME}\${APP_NAME}.lnk" "$INSTDIR\${APP_EXE}" "" "$INSTDIR\${APP_EXE}" 0
  CreateShortcut "$SMPROGRAMS\${APP_NAME}\Uninstall ${APP_NAME}.lnk" "$INSTDIR\Uninstall.exe"
SectionEnd

Section /o "Desktop Shortcut" SecDesktop
  CreateShortcut "$DESKTOP\${APP_NAME}.lnk" "$INSTDIR\${APP_EXE}" "" "$INSTDIR\${APP_EXE}" 0
SectionEnd

Section /o "Start with Windows (in tray)" SecAutostart
  WriteRegStr HKCU "${RUN_KEY}" "${APP_NAME}" '"$INSTDIR\${APP_EXE}" --start-in-tray'
SectionEnd

!insertmacro MUI_FUNCTION_DESCRIPTION_BEGIN
  !insertmacro MUI_DESCRIPTION_TEXT ${SecMain} $(DESC_SecMain)
  !insertmacro MUI_DESCRIPTION_TEXT ${SecStartMenu} $(DESC_SecStartMenu)
  !insertmacro MUI_DESCRIPTION_TEXT ${SecDesktop} $(DESC_SecDesktop)
  !insertmacro MUI_DESCRIPTION_TEXT ${SecAutostart} $(DESC_SecAutostart)
!insertmacro MUI_FUNCTION_DESCRIPTION_END

Section "Uninstall"
  Call un.CloseRunningApp

  DeleteRegValue HKCU "${RUN_KEY}" "${APP_NAME}"
  Delete "$DESKTOP\${APP_NAME}.lnk"
  Delete "$SMPROGRAMS\${APP_NAME}\${APP_NAME}.lnk"
  Delete "$SMPROGRAMS\${APP_NAME}\Uninstall ${APP_NAME}.lnk"
  RMDir "$SMPROGRAMS\${APP_NAME}"

  Delete "$INSTDIR\scrcpy-tray.exe"
  Delete "$INSTDIR\scrcpy-server"
  Delete "$INSTDIR\adb.exe"
  Delete "$INSTDIR\AdbWinApi.dll"
  Delete "$INSTDIR\AdbWinUsbApi.dll"
  Delete "$INSTDIR\SDL3.dll"
  Delete "$INSTDIR\avcodec-63.dll"
  Delete "$INSTDIR\avformat-63.dll"
  Delete "$INSTDIR\avutil-61.dll"
  Delete "$INSTDIR\swresample-7.dll"
  Delete "$INSTDIR\libusb-1.0.dll"
  Delete "$INSTDIR\scrcpy.png"
  Delete "$INSTDIR\disconnected.png"
  Delete "$INSTDIR\Uninstall.exe"
  RMDir /r "$INSTDIR"

  DeleteRegKey HKCU "${UNINST_KEY}"
SectionEnd
