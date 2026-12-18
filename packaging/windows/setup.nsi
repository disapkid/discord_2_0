Unicode true
!include "MUI2.nsh"
!include "x64.nsh"
!include "LogicLib.nsh"
!include "${PAYLOAD}"
!define UNINSTALL_KEY "Software\Microsoft\Windows\CurrentVersion\Uninstall\Krug"

Name "Круг"
OutFile "${OUTPUT}"
RequestExecutionLevel user
InstallDir "$LOCALAPPDATA\Programs\Krug"
SetCompressor /SOLID lzma
SetCompressorDictSize 32
ShowInstDetails nevershow
VIProductVersion "1.1.0.0"
VIAddVersionKey "ProductName" "Круг"
VIAddVersionKey "ProductVersion" "1.1.0"
VIAddVersionKey "FileVersion" "1.1.0.0"
VIAddVersionKey "FileDescription" "Установка приложения «Круг»"
VIAddVersionKey "LegalCopyright" "Круг"

!define MUI_ICON "..\..\client\Krug.ico"
!define MUI_UNICON "..\..\client\Krug.ico"
!define MUI_WELCOMEFINISHPAGE_BITMAP "wizard.bmp"
!define MUI_WELCOMEPAGE_TITLE "Установка приложения «Круг»"
!define MUI_WELCOMEPAGE_TEXT "Чат, звонки и показ экрана для своей компании.$\r$\n$\r$\nПриложение установится для вашей учётной записи. Ярлыки появятся на рабочем столе и в меню «Пуск».$\r$\n$\r$\nЕсли Круг уже открыт, закройте его перед установкой."
!insertmacro MUI_PAGE_WELCOME
!insertmacro MUI_PAGE_INSTFILES
!define MUI_FINISHPAGE_TITLE "Круг установлен"
!define MUI_FINISHPAGE_TEXT "Для первого входа вставьте ссылку приглашения в поле адреса сервера. Придумайте имя и пароль и создайте аккаунт."
!define MUI_FINISHPAGE_RUN "$INSTDIR\Krug.exe"
!define MUI_FINISHPAGE_RUN_TEXT "Открыть Круг"
!insertmacro MUI_PAGE_FINISH
!insertmacro MUI_UNPAGE_CONFIRM
!insertmacro MUI_UNPAGE_INSTFILES
!insertmacro MUI_LANGUAGE "Russian"

Function .onInit
  ${IfNot} ${RunningX64}
    MessageBox MB_OK|MB_ICONSTOP "Для установки нужна 64-разрядная Windows."
    Abort
  ${EndIf}
FunctionEnd

Section
  SetShellVarContext current
  SetOverwrite on
  !insertmacro KRUG_INSTALL
  SetOutPath "$INSTDIR"
  WriteUninstaller "$INSTDIR\Uninstall.exe"
  CreateShortcut "$SMPROGRAMS\Круг.lnk" "$INSTDIR\Krug.exe"
  CreateShortcut "$DESKTOP\Круг.lnk" "$INSTDIR\Krug.exe"
  WriteRegStr HKCU "${UNINSTALL_KEY}" "DisplayName" "Круг"
  WriteRegStr HKCU "${UNINSTALL_KEY}" "DisplayVersion" "1.1.0"
  WriteRegStr HKCU "${UNINSTALL_KEY}" "InstallLocation" "$INSTDIR"
  WriteRegStr HKCU "${UNINSTALL_KEY}" "DisplayIcon" "$INSTDIR\Krug.exe"
  WriteRegStr HKCU "${UNINSTALL_KEY}" "UninstallString" '"$INSTDIR\Uninstall.exe"'
  WriteRegDWORD HKCU "${UNINSTALL_KEY}" "NoModify" 1
  WriteRegDWORD HKCU "${UNINSTALL_KEY}" "NoRepair" 1
SectionEnd

Section "Uninstall"
  SetShellVarContext current
  Delete "$SMPROGRAMS\Круг.lnk"
  Delete "$DESKTOP\Круг.lnk"
  !insertmacro KRUG_REMOVE
  Delete "$INSTDIR\Uninstall.exe"
  RMDir "$INSTDIR"
  DeleteRegKey HKCU "${UNINSTALL_KEY}"
SectionEnd
