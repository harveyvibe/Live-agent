; Snippet per-user Windows installer (NSIS Modern UI 2)

!include "MUI2.nsh"
!include "FileFunc.nsh"

!ifndef APP_VERSION
  !define APP_VERSION "0.7.0"
!endif

!ifndef EXE_PATH
  !define EXE_PATH "${__FILEDIR__}\..\build\windows-msvc-release\snippet.exe"
!endif

!ifndef OUT_FILE
  !define OUT_FILE "${__FILEDIR__}\..\dist\Snippet-v${APP_VERSION}-win64-setup.exe"
!endif

!define APP_NAME "Snippet"
!define APP_PUBLISHER "Snippet C++ Contributors"
!define APP_URL "https://github.com/zavayu/snippet"
!define APP_UNINST_KEY "Software\Microsoft\Windows\CurrentVersion\Uninstall\Snippet"
!define APP_RUN_KEY "Software\Microsoft\Windows\CurrentVersion\Run"

Unicode true
SetCompressor /SOLID lzma

Name "${APP_NAME} ${APP_VERSION}"
OutFile "${OUT_FILE}"
InstallDir "$LOCALAPPDATA\Snippet"
InstallDirRegKey HKCU "${APP_UNINST_KEY}" "InstallLocation"
RequestExecutionLevel user
BrandingText "${APP_NAME} v${APP_VERSION}"

VIProductVersion "${APP_VERSION}.0"
VIAddVersionKey "ProductName" "${APP_NAME}"
VIAddVersionKey "CompanyName" "${APP_PUBLISHER}"
VIAddVersionKey "FileDescription" "${APP_NAME} Installer"
VIAddVersionKey "FileVersion" "${APP_VERSION}"
VIAddVersionKey "ProductVersion" "${APP_VERSION}"
VIAddVersionKey "LegalCopyright" "Copyright (c) 2026 ${APP_PUBLISHER}"

!define MUI_ICON "${__FILEDIR__}\..\src\resources\snippet.ico"
!define MUI_UNICON "${__FILEDIR__}\..\src\resources\snippet.ico"
!define MUI_ABORTWARNING
!define MUI_FINISHPAGE_RUN "$INSTDIR\snippet.exe"
!define MUI_FINISHPAGE_RUN_TEXT "Launch ${APP_NAME}"

!insertmacro MUI_PAGE_WELCOME
!insertmacro MUI_PAGE_LICENSE "${__FILEDIR__}\..\LICENSE"
!insertmacro MUI_PAGE_COMPONENTS
!insertmacro MUI_PAGE_DIRECTORY
!insertmacro MUI_PAGE_INSTFILES
!insertmacro MUI_PAGE_FINISH

!insertmacro MUI_UNPAGE_CONFIRM
!insertmacro MUI_UNPAGE_INSTFILES

!insertmacro MUI_LANGUAGE "English"

Section "${APP_NAME} (required)" SecMain
  SectionIn RO
  SetShellVarContext current
  SetOutPath "$INSTDIR"

  File "/oname=snippet.exe" "${EXE_PATH}"
  File "${__FILEDIR__}\..\README.md"
  File "${__FILEDIR__}\..\LICENSE"
  File "${__FILEDIR__}\..\CHANGELOG.md"

  WriteUninstaller "$INSTDIR\Uninstall.exe"

  CreateDirectory "$SMPROGRAMS\Snippet"
  CreateShortcut "$SMPROGRAMS\Snippet\Snippet.lnk" "$INSTDIR\snippet.exe" "" "$INSTDIR\snippet.exe" 0
  CreateShortcut "$SMPROGRAMS\Snippet\Uninstall Snippet.lnk" "$INSTDIR\Uninstall.exe"

  WriteRegStr HKCU "${APP_UNINST_KEY}" "DisplayName" "${APP_NAME}"
  WriteRegStr HKCU "${APP_UNINST_KEY}" "DisplayVersion" "${APP_VERSION}"
  WriteRegStr HKCU "${APP_UNINST_KEY}" "Publisher" "${APP_PUBLISHER}"
  WriteRegStr HKCU "${APP_UNINST_KEY}" "URLInfoAbout" "${APP_URL}"
  WriteRegStr HKCU "${APP_UNINST_KEY}" "DisplayIcon" "$INSTDIR\snippet.exe,0"
  WriteRegStr HKCU "${APP_UNINST_KEY}" "InstallLocation" "$INSTDIR"
  WriteRegStr HKCU "${APP_UNINST_KEY}" "UninstallString" '"$INSTDIR\Uninstall.exe"'
  WriteRegStr HKCU "${APP_UNINST_KEY}" "QuietUninstallString" '"$INSTDIR\Uninstall.exe" /S'
  WriteRegDWORD HKCU "${APP_UNINST_KEY}" "NoModify" 1
  WriteRegDWORD HKCU "${APP_UNINST_KEY}" "NoRepair" 1

  ${GetSize} "$INSTDIR" "/S=0K" $0 $1 $2
  IntFmt $0 "0x%08X" $0
  WriteRegDWORD HKCU "${APP_UNINST_KEY}" "EstimatedSize" "$0"
SectionEnd

Section /o "Desktop shortcut" SecDesktop
  SetShellVarContext current
  CreateShortcut "$DESKTOP\Snippet.lnk" "$INSTDIR\snippet.exe" "" "$INSTDIR\snippet.exe" 0
SectionEnd

Section /o "Launch Snippet at sign-in" SecAutostart
  WriteRegStr HKCU "${APP_RUN_KEY}" "${APP_NAME}" '"$INSTDIR\snippet.exe"'
SectionEnd

LangString DESC_SecMain ${LANG_ENGLISH} "Install Snippet executable, documentation, Start Menu shortcuts, and uninstaller."
LangString DESC_SecDesktop ${LANG_ENGLISH} "Create a shortcut to Snippet on the Desktop."
LangString DESC_SecAutostart ${LANG_ENGLISH} "Automatically launch Snippet when you sign in to Windows."

!insertmacro MUI_FUNCTION_DESCRIPTION_BEGIN
  !insertmacro MUI_DESCRIPTION_TEXT ${SecMain} $(DESC_SecMain)
  !insertmacro MUI_DESCRIPTION_TEXT ${SecDesktop} $(DESC_SecDesktop)
  !insertmacro MUI_DESCRIPTION_TEXT ${SecAutostart} $(DESC_SecAutostart)
!insertmacro MUI_FUNCTION_DESCRIPTION_END

Section "Uninstall"
  SetShellVarContext current

  Delete "$INSTDIR\snippet.exe"
  Delete "$INSTDIR\README.md"
  Delete "$INSTDIR\LICENSE"
  Delete "$INSTDIR\CHANGELOG.md"
  Delete "$INSTDIR\Uninstall.exe"
  RMDir "$INSTDIR"

  Delete "$SMPROGRAMS\Snippet\Snippet.lnk"
  Delete "$SMPROGRAMS\Snippet\Uninstall Snippet.lnk"
  RMDir "$SMPROGRAMS\Snippet"
  Delete "$DESKTOP\Snippet.lnk"

  DeleteRegValue HKCU "${APP_RUN_KEY}" "${APP_NAME}"
  DeleteRegKey HKCU "${APP_UNINST_KEY}"
SectionEnd
