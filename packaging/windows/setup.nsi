Unicode true
!include "MUI2.nsh"
!include "x64.nsh"
!include "LogicLib.nsh"
!include "FileFunc.nsh"
!include "WordFunc.nsh"
!include "Win\COM.nsh"
!include "${PAYLOAD}"
!define UNINSTALL_KEY "Software\Microsoft\Windows\CurrentVersion\Uninstall\Krug"
!define VERSION "1.2.1"
Var Updating
Var Installed
Var InstalledVersion
Var Stage
Var Destination
Var Extracting
Var RestoreFailed

Name "Доскорд"
OutFile "${OUTPUT}"
RequestExecutionLevel user
InstallDir "$LOCALAPPDATA\Programs\Krug"
SetCompressor /SOLID lzma
SetCompressorDictSize 32
ShowInstDetails nevershow
AllowSkipFiles off
VIProductVersion "${VERSION}.0"
VIAddVersionKey "ProductName" "Доскорд"
VIAddVersionKey "ProductVersion" "${VERSION}"
VIAddVersionKey "FileVersion" "${VERSION}.0"
VIAddVersionKey "FileDescription" "Установка приложения «Доскорд»"
VIAddVersionKey "LegalCopyright" "Доскорд"

!define MUI_ICON "..\..\client\Krug.ico"
!define MUI_UNICON "..\..\client\Krug.ico"
!define MUI_WELCOMEFINISHPAGE_BITMAP "wizard.bmp"
!define MUI_WELCOMEPAGE_TITLE "Установка приложения «Доскорд»"
!define MUI_WELCOMEPAGE_TEXT "Чат, звонки и показ экрана для своей компании.$\r$\n$\r$\nПриложение установится для вашей учётной записи. Ярлыки появятся на рабочем столе и в меню «Пуск».$\r$\n$\r$\nЕсли «Доскорд» уже открыт, закройте его перед установкой."
!define MUI_PAGE_CUSTOMFUNCTION_PRE SkipInstalled
!insertmacro MUI_PAGE_WELCOME
!define MUI_DIRECTORYPAGE_TEXT_TOP "Выберите новую или пустую папку. Для установки без прав администратора нужна папка, доступная вашей учётной записи."
!define MUI_PAGE_CUSTOMFUNCTION_PRE SkipInstalled
!define MUI_PAGE_CUSTOMFUNCTION_LEAVE ValidateDestination
!insertmacro MUI_PAGE_DIRECTORY
!insertmacro MUI_PAGE_INSTFILES
!define MUI_FINISHPAGE_TITLE "«Доскорд» установлен"
!define MUI_FINISHPAGE_TEXT "Папка приложения$\r$\n$INSTDIR$\r$\n$\r$\nДля первого входа вставьте ссылку приглашения в поле адреса сервера."
!define MUI_FINISHPAGE_RUN "$INSTDIR\Krug.exe"
!define MUI_FINISHPAGE_RUN_TEXT "Открыть Доскорд"
!insertmacro MUI_PAGE_FINISH
!insertmacro MUI_UNPAGE_CONFIRM
!insertmacro MUI_UNPAGE_INSTFILES
!insertmacro MUI_LANGUAGE "Russian"

Function .onInit
  ${IfNot} ${RunningX64}
    MessageBox MB_OK|MB_ICONSTOP "Для установки нужна 64-разрядная Windows."
    Abort
  ${EndIf}
  ; Keep the handle open for the duration of this installer process.
  System::Call 'kernel32::CreateMutexW(p 0, i 0, w "Local\KrugSetup") p.r0 ?e'
  Pop $1
  ${If} $0 == 0
  ${OrIf} $1 == 183
    MessageBox MB_OK|MB_ICONSTOP "Установка приложения «Доскорд» уже запущена или недоступна."
    Abort
  ${EndIf}

  ; The application passes one argument. Manual setup still shows the normal wizard.
  ${GetParameters} $0
  StrCpy $1 $0 12
  StrCmp $1 "/KRUGUPDATE=" 0 done
  StrCpy $0 $0 "" 12
  IntFmt $1 "%u" $0
  StrCmp $1 $0 0 invalid
  StrCmp $0 0 invalid
  ; SYNCHRONIZE only. No process is ever terminated by the installer.
  System::Call 'kernel32::OpenProcess(i 0x00100000, i 0, i r0) p.r1 ?e'
  Pop $2
  ${If} $1 == 0
    ; ERROR_INVALID_PARAMETER: the original process may already be gone.
    StrCmp $2 87 ready invalid
  ${EndIf}
  System::Call 'kernel32::WaitForSingleObject(p r1, i 30000) i.r2'
  System::Call 'kernel32::CloseHandle(p r1)'
  StrCmp $2 0 ready
  invalid:
    MessageBox MB_OK|MB_ICONSTOP "Приложение «Доскорд» не закрылось. Закройте приложение и запустите установщик вручную."
    Abort
  ready:
    StrCpy $INSTDIR "$LOCALAPPDATA\Programs\Krug"
    StrCpy $Updating 1
    SetSilent silent
  done:
    Call FindInstalled
FunctionEnd


Function SkipInstalled
  StrCmp $Installed "" +2
  Abort
FunctionEnd

; A stale registry key alone is not proof of an installation. In particular,
; an unpacked portable copy has no NSIS uninstaller and is never replaced.
Function FindInstalled
  ReadRegStr $Installed HKCU "${UNINSTALL_KEY}" "InstallLocation"
  ReadRegStr $InstalledVersion HKCU "${UNINSTALL_KEY}" "DisplayVersion"
  ReadRegStr $0 HKCU "${UNINSTALL_KEY}" "DisplayName"
  StrCmp $Installed "" checkDefault
  StrCmp $0 "Доскорд" verify
  StrCmp $0 "Круг" verify stale
  verify:
    ReadRegStr $1 HKCU "${UNINSTALL_KEY}" "UninstallString"
    StrCmp $1 '"$Installed\Uninstall.exe"' 0 stale
    IfFileExists "$Installed\Krug.exe" 0 stale
    IfFileExists "$Installed\Uninstall.exe" 0 stale
    IfFileExists "$Installed\Qt6Core.dll" 0 stale
    IfFileExists "$Installed\platforms\qwindows.dll" 0 stale
    StrCmp $InstalledVersion "" stale
    ${VersionCompare} "$InstalledVersion" "${VERSION}" $2
    StrCmp $2 1 newer
    Goto found
  stale:
    StrCmp $Updating 1 invalid
    StrCpy $Installed ""
  checkDefault:
    ; Recover a legacy default installation if its registry entry was lost.
    IfFileExists "$LOCALAPPDATA\Programs\Krug\Krug.exe" 0 done
    IfFileExists "$LOCALAPPDATA\Programs\Krug\Uninstall.exe" 0 done
    IfFileExists "$LOCALAPPDATA\Programs\Krug\Qt6Core.dll" 0 done
    IfFileExists "$LOCALAPPDATA\Programs\Krug\platforms\qwindows.dll" 0 done
    StrCmp $Updating 1 invalid
    StrCpy $Installed "$LOCALAPPDATA\Programs\Krug"
    StrCpy $InstalledVersion "неизвестна"
  found:
    StrCpy $INSTDIR "$Installed"
    Call ValidateDestination
    StrCmp $Updating 1 done
    StrCpy $0 "Обновить эту копию до версии ${VERSION}?"
    StrCmp $InstalledVersion "${VERSION}" 0 +2
    StrCpy $0 "Переустановить приложение в этой же папке?"
    MessageBox MB_YESNO|MB_ICONQUESTION "«Доскорд» уже установлен. Версия $InstalledVersion.$\r$\n$INSTDIR$\r$\n$\r$\n$0" IDYES done
    Abort
  newer:
    MessageBox MB_OK|MB_ICONINFORMATION "Уже установлена более новая версия приложения «Доскорд» ($InstalledVersion)."
    Abort
  invalid:
    MessageBox MB_OK|MB_ICONSTOP "Не удалось подтвердить путь к установленной копии. Запустите установщик вручную."
    Abort
  done:
FunctionEnd

; Called when leaving the directory page and again just before writing.
Function ValidateDestination
  StrLen $0 $INSTDIR
  ${If} $0 <= 3
  ${OrIf} $0 > 190
    Goto invalid
  ${EndIf}
  StrCpy $0 $INSTDIR 2 1
  StrCmp $0 ":\" 0 invalid
  GetFullPathName $0 "$INSTDIR"
  StrCmp $0 $INSTDIR 0 invalid
  System::Call 'kernel32::GetFileAttributesW(w r0) i.r1 ?e'
  Pop $2
  ${If} $1 == -1
    StrCmp $Installed "" 0 invalid
    StrCmp $2 2 valid
    StrCmp $2 3 valid invalid
  ${EndIf}
  IntOp $1 $1 & 0x410
  IntCmp $1 16 directory invalid invalid
  directory:
    StrCmp $Installed "" fresh
    StrCmp $INSTDIR $Installed 0 invalid
    IfFileExists "$INSTDIR\Krug.exe" 0 invalid
    IfFileExists "$INSTDIR\Uninstall.exe" 0 invalid
    IfFileExists "$INSTDIR\Qt6Core.dll" 0 invalid
    IfFileExists "$INSTDIR\platforms\qwindows.dll" valid invalid
  fresh:
    System::Call 'shlwapi::PathIsDirectoryEmptyW(w r0) i.r1'
    StrCmp $1 1 valid
  invalid:
    MessageBox MB_OK|MB_ICONSTOP "Выберите новую или пустую папку на локальном диске. Путь должен быть не длиннее 190 символов. Корень диска и ссылки не подходят."
    Abort
  valid:
FunctionEnd

; Check for a second instance, including a portable client, in this session.
; PROCESSENTRY32W has different heap-pointer alignment on 32- and 64-bit installers.
Function CheckClientClosed
  System::Call 'kernel32::GetCurrentProcessId() i.r0'
  System::Call 'kernel32::ProcessIdToSessionId(i r0, *i .r7) i.r2'
  StrCmp $2 0 uncertain
  System::Call 'kernel32::CreateToolhelp32Snapshot(i 2, i 0) p.r0'
  StrCmp $0 -1 uncertain
  !if ${NSIS_PTR_SIZE} > 4
    System::Call '*(&l4,i,i,&v4,p,i,i,i,i,i,&w260,&v4) p.r1'
  !else
    System::Call '*(&l4,i,i,p,i,i,i,i,i,&w260) p.r1'
  !endif
  StrCmp $1 0 allocationError
  System::Call 'kernel32::Process32FirstW(p r0, p r1) i.r2 ?e'
  Pop $5
  checkName:
    StrCmp $2 0 endScan
    !if ${NSIS_PTR_SIZE} > 4
      System::Call '*$1(i,i,i.r3,&v4,p,i,i,i,i,i,&w260.r4)'
    !else
      System::Call '*$1(i,i,i.r3,p,i,i,i,i,i,&w260.r4)'
    !endif
    StrCmp $4 "Krug.exe" 0 next
    System::Call 'kernel32::ProcessIdToSessionId(i r3, *i .r6) i.r2'
    StrCmp $2 0 next
    StrCmp $6 $7 busy
  next:
    System::Call 'kernel32::Process32NextW(p r0, p r1) i.r2 ?e'
    Pop $5
    Goto checkName
  endScan:
    System::Free $1
    System::Call 'kernel32::CloseHandle(p r0)'
    StrCmp $5 18 done uncertain ; ERROR_NO_MORE_FILES
  busy:
    System::Free $1
    System::Call 'kernel32::CloseHandle(p r0)'
    MessageBox MB_OK|MB_ICONSTOP "«Доскорд» всё ещё открыт. Закройте все экземпляры приложения и повторите установку."
    Abort
  allocationError:
    System::Call 'kernel32::CloseHandle(p r0)'
  uncertain:
    MessageBox MB_OK|MB_ICONSTOP "Не удалось проверить, закрыт ли «Доскорд». Установка отменена."
    Abort
  done:
FunctionEnd

; Only replace names in the deployment manifest. Reject junctions and links,
; and keep the original files available until the entire new client is in place.
!macro PrepareFolder NAME
  StrCpy $0 "$INSTDIR\${NAME}"
  CreateDirectory "$0"
  IfErrors stageFailed
  System::Call 'kernel32::GetFileAttributesW(w r0) i.r1'
  IntOp $1 $1 & 0x410
  IntCmp $1 16 +1 stageFailed stageFailed
  CreateDirectory "$Stage\old\${NAME}"
  IfErrors stageFailed
!macroend

!macro BackupFile NAME
  StrCpy $0 "$INSTDIR\${NAME}"
  ${If} ${FileExists} "$0"
    StrCmp $Installed "" rollback
    System::Call 'kernel32::GetFileAttributesW(w r0) i.r1'
    IntOp $1 $1 & 0x410
    IntCmp $1 0 +1 rollback rollback
    Rename "$0" "$Stage\old\${NAME}"
    IfErrors rollback
  ${EndIf}
!macroend

!macro ReplaceFile NAME
  !insertmacro BackupFile "${NAME}"
  Rename "$Stage\new\${NAME}" "$INSTDIR\${NAME}"
  IfErrors rollback
!macroend

!macro RestoreFile NAME
  ClearErrors
  ${IfNot} ${FileExists} "$Stage\new\${NAME}"
    Rename "$INSTDIR\${NAME}" "$Stage\new\${NAME}"
  ${EndIf}
  ${If} ${FileExists} "$Stage\old\${NAME}"
    Rename "$Stage\old\${NAME}" "$INSTDIR\${NAME}"
  ${EndIf}
  ${If} ${Errors}
    StrCpy $RestoreFailed 1
  ${EndIf}
!macroend

; Never delete a shortcut just because its name matches. Check the target
; without resolving it over the network, and preserve custom arguments.
!macro RemoveOurLink PATH
  ${If} ${FileExists} "${PATH}"
    !insertmacro ComHlpr_CreateInProcInstance ${CLSID_ShellLink} ${IID_IShellLink} r0 ".r9"
    ${If} $9 = 0
      ${IUnknown::QueryInterface} $0 '("${IID_IPersistFile}",.r1).r9'
      ${If} $9 = 0
        ${IPersistFile::Load} $1 '("${PATH}",0).r9'
        ${IUnknown::Release} $1 ""
        ${If} $9 = 0
          ${IShellLink::GetPath} $0 '(.r2,${NSIS_MAX_STRLEN},0,4).r9'
          ${If} $9 = 0
          ${AndIf} $2 == "$INSTDIR\Krug.exe"
            ${IShellLink::GetArguments} $0 '(.r3,${NSIS_MAX_STRLEN}).r9'
            ${If} $9 = 0
            ${AndIf} $3 == ""
              Delete "${PATH}"
            ${EndIf}
          ${EndIf}
        ${EndIf}
      ${EndIf}
      ${IUnknown::Release} $0 ""
    ${EndIf}
  ${EndIf}
!macroend

!macro InstallLink DIR
  ${IfNot} ${FileExists} "${DIR}\Доскорд.lnk"
    ClearErrors
    CreateShortcut "${DIR}\Доскорд.lnk" "$INSTDIR\Krug.exe"
    ${IfNot} ${Errors}
    ${AndIf} $Installed != ""
      !insertmacro RemoveOurLink "${DIR}\Круг.lnk"
    ${EndIf}
  ${EndIf}
!macroend

Section
  Call CheckClientClosed
  Call ValidateDestination
  StrCpy $Destination "$INSTDIR"
  SetShellVarContext current
  SetOverwrite on
  ClearErrors
  CreateDirectory "$INSTDIR"
  IfErrors stageFailed
  GetTempFileName $0 "$INSTDIR"
  IfErrors stageFailed
  Delete "$0"
  IfErrors stageFailed
  System::Call 'kernel32::CreateDirectoryW(w r0, p 0) i.r1'
  StrCmp $1 0 stageFailed
  StrCpy $Stage "$0"
  CreateDirectory "$Stage\old"
  IfErrors stageFailed
  StrCpy $INSTDIR "$Stage\new"
  StrCpy $Extracting 1
  !insertmacro KRUG_INSTALL
  WriteUninstaller "$INSTDIR\Uninstall.exe"
  IfErrors stageFailed
  StrCpy $Extracting 0
  StrCpy $INSTDIR "$Destination"
  SetOutPath "$INSTDIR"
  IfErrors stageFailed
  !insertmacro KRUG_PREPARE
  !insertmacro BackupFile "Krug.exe"
  !insertmacro KRUG_REPLACE
  Rename "$Stage\new\Krug.exe" "$INSTDIR\Krug.exe"
  IfErrors rollback
  RMDir /r "$Stage"
  StrCpy $Stage ""
  !insertmacro InstallLink "$SMPROGRAMS"
  !insertmacro InstallLink "$DESKTOP"
  WriteRegStr HKCU "${UNINSTALL_KEY}" "DisplayName" "Доскорд"
  WriteRegStr HKCU "${UNINSTALL_KEY}" "DisplayVersion" "${VERSION}"
  WriteRegStr HKCU "${UNINSTALL_KEY}" "InstallLocation" "$INSTDIR"
  WriteRegStr HKCU "${UNINSTALL_KEY}" "DisplayIcon" "$INSTDIR\Krug.exe"
  WriteRegStr HKCU "${UNINSTALL_KEY}" "UninstallString" '"$INSTDIR\Uninstall.exe"'
  WriteRegDWORD HKCU "${UNINSTALL_KEY}" "NoModify" 1
  WriteRegDWORD HKCU "${UNINSTALL_KEY}" "NoRepair" 1
  Goto done

  rollback:
    !insertmacro KRUG_RESTORE
    !insertmacro RestoreFile "Krug.exe"
    ${If} $RestoreFailed == 1
      MessageBox MB_OK|MB_ICONSTOP "Не удалось восстановить все файлы. Резервная копия сохранена в папке $Stage\old."
      Abort
    ${EndIf}
  stageFailed:
    StrCpy $INSTDIR "$Destination"
    ${If} $Stage != ""
      SetOutPath "$INSTDIR"
      RMDir /r "$Stage"
      StrCpy $Stage ""
    ${EndIf}
    MessageBox MB_OK|MB_ICONSTOP "Установка не завершена. Закройте «Доскорд» и проверьте свободное место и доступ к папке $INSTDIR."
    Abort
  done:
SectionEnd

; A failed File instruction can abort the script directly, e.g. on disk full.
; Clean up only the private staging tree, never a backup during replacement.
Function .onInstFailed
  ${If} $Extracting == 1
  ${AndIf} $Stage != ""
    SetOutPath "$Destination"
    RMDir /r "$Stage"
    MessageBox MB_OK|MB_ICONSTOP "Не удалось распаковать обновление. Проверьте свободное место и повторите установку."
  ${EndIf}
FunctionEnd

Function .onInstSuccess
  ${If} $Updating == 1
    ClearErrors
    Exec '"$INSTDIR\Krug.exe"'
    ${If} ${Errors}
      MessageBox MB_OK|MB_ICONEXCLAMATION "Обновление установлено. Откройте «Доскорд» через меню «Пуск»."
    ${EndIf}
  ${EndIf}
FunctionEnd

Section "Uninstall"
  SetShellVarContext current
  !insertmacro RemoveOurLink "$SMPROGRAMS\Доскорд.lnk"
  !insertmacro RemoveOurLink "$DESKTOP\Доскорд.lnk"
  !insertmacro KRUG_REMOVE
  Delete "$INSTDIR\Uninstall.exe"
  RMDir "$INSTDIR"
  DeleteRegKey HKCU "${UNINSTALL_KEY}"
SectionEnd
