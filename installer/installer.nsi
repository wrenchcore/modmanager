; The installer of the mod manager: puts what WDModManager.zip holds into the bin folder of Watch Dogs 2, and gives
; each install its own entry in Windows' list of installed apps.
; makensis -DVERSION=<version> -DBUILD=<build folder> -DOUT=<setup.exe> installer.nsi, which `make dist` runs.
;
;   find       the game's folder from the launchers' uninstall entries, both registry views; another folder by hand
;   install    bin\WDModManager.asi, bin\dinput8.dll unless one is there already, and the mods folder; the
;              uninstaller and LICENSES.txt in ProgramData\WDModManager\<id>, one id per game folder, recorded under
;              the uninstall key WDModManager-<id> with the game's folder as InstallLocation
;   uninstall  the plugin, modmanager-bus.log, patch3 only while its marker patch3.modmanager says it is the manager's,
;              the registry entry and the install's ProgramData folder; dinput8.dll and the mods folder stay

Unicode true
ManifestDPIAware true
!include "MUI2.nsh"
!include "FileFunc.nsh"
!include "LogicLib.nsh"
!include "Sections.nsh"

!define PRODUCT "Watch Dogs Mod Manager"
!define GAME "Watch Dogs 2"
!define GAME_EXE "WatchDogs2.exe"
!define UNINSTALL_KEY "Software\Microsoft\Windows\CurrentVersion\Uninstall"
; Each install's key is ${KEY_PREFIX}<id>, and its uninstaller lives in ProgramData\WDModManager\<id>.
!define KEY_PREFIX "WDModManager-"

Name "${PRODUCT}"
OutFile "${OUT}"
RequestExecutionLevel admin
SetCompressor /SOLID lzma
BrandingText "${PRODUCT} ${VERSION}"
VIProductVersion "${VERSION}.0"
VIAddVersionKey "ProductName" "${PRODUCT}"
VIAddVersionKey "ProductVersion" "${VERSION}"
VIAddVersionKey "FileVersion" "${VERSION}"
VIAddVersionKey "FileDescription" "${PRODUCT} installer"
VIAddVersionKey "LegalCopyright" "The wrenchcore authors, MIT License"

; The game's folder the launchers recorded, empty when none was found.
Var GameDir
; The install the uninstaller removes: its id, and its own folder.
Var InstallId
Var UninstallDir

!define MUI_ABORTWARNING
!define MUI_COMPONENTSPAGE_TEXT_TOP "Choose where to install the mod manager. A game folder not found here can be chosen by hand."
!define MUI_FINISHPAGE_TEXT "The mod manager is installed. Start the game once: it creates the mods folder. Put each mod into a folder of its own inside it."
!insertmacro MUI_PAGE_LICENSE "${BUILD}\LICENSES.txt"
!insertmacro MUI_PAGE_COMPONENTS
!define MUI_PAGE_CUSTOMFUNCTION_PRE SkipOtherFolder
!define MUI_DIRECTORYPAGE_TEXT_TOP "Choose the folder of ${GAME}: the one that holds bin and data_win64."
!insertmacro MUI_PAGE_DIRECTORY
!insertmacro MUI_PAGE_INSTFILES
!insertmacro MUI_PAGE_FINISH
!insertmacro MUI_UNPAGE_CONFIRM
!insertmacro MUI_UNPAGE_INSTFILES
!insertmacro MUI_LANGUAGE "English"

Section "${GAME}" SecFound
  StrCpy $0 $GameDir
  Call InstallInto
SectionEnd

Section /o "Another game folder" SecOther
  StrCpy $0 $INSTDIR
  Call InstallInto
SectionEnd

; Game launchers list each game they installed under the uninstall key with its folder in InstallLocation; 32-bit
; launchers write into the 32-bit view, so both views are read. The first folder holding the game is taken.
Function FindGameInView
  StrCpy $R0 0
  ${Do}
    EnumRegKey $R2 HKLM "${UNINSTALL_KEY}" $R0
    ${If} $R2 == ""
    ${OrIf} $GameDir != ""
      ${Break}
    ${EndIf}
    ReadRegStr $1 HKLM "${UNINSTALL_KEY}\$R2" "InstallLocation"
    ${If} $1 != ""
    ${AndIf} ${FileExists} "$1\bin\${GAME_EXE}"
      StrCpy $GameDir $1
    ${EndIf}
    IntOp $R0 $R0 + 1
  ${Loop}
FunctionEnd

Function .onInit
  SetRegView 32
  Call FindGameInView
  SetRegView 64
  Call FindGameInView
  ${If} $GameDir == ""
    SectionSetText ${SecFound} "${GAME} (not found)"
    !insertmacro UnselectSection ${SecFound}
    !insertmacro SetSectionFlag ${SecFound} ${SF_RO}
    !insertmacro SelectSection ${SecOther}
  ${Else}
    SectionSetText ${SecFound} "${GAME}: $GameDir"
  ${EndIf}
FunctionEnd

; The folder page is for the other folder only.
Function SkipOtherFolder
  ${IfNot} ${SectionIsSelected} ${SecOther}
    Abort
  ${EndIf}
FunctionEnd

Function .onVerifyInstDir
  ${IfNot} ${FileExists} "$INSTDIR\bin\${GAME_EXE}"
    Abort
  ${EndIf}
FunctionEnd

; Sets $InstallId to the id of the install in folder $0: the one recorded already, or a new one.
Function FindInstallId
  SetRegView 64
  StrCpy $R0 0
  ${Do}
    EnumRegKey $R2 HKLM "${UNINSTALL_KEY}" $R0
    ${If} $R2 == ""
      ${Break}
    ${EndIf}
    StrCpy $R3 $R2 13
    ${If} $R3 == "${KEY_PREFIX}"
      ReadRegStr $R4 HKLM "${UNINSTALL_KEY}\$R2" "InstallLocation"
      ${If} $R4 == $0
        StrCpy $InstallId $R2 "" 13
        Return
      ${EndIf}
    ${EndIf}
    IntOp $R0 $R0 + 1
  ${Loop}
  System::Call 'ole32::CoCreateGuid(g .R5)'
  StrCpy $InstallId $R5 36 1
FunctionEnd

; Installs into the game folder $0.
Function InstallInto
  ${IfNot} ${FileExists} "$0\bin\${GAME_EXE}"
    DetailPrint "Skipped $0: it does not hold ${GAME}."
    Return
  ${EndIf}
  DetailPrint "${GAME}: $0"
  SetOutPath "$0\bin"
  File "${BUILD}\WDModManager.asi"
  ; Another mod may have brought the loader already; that one stays.
  SetOverwrite off
  File "${BUILD}\ual\dinput8.dll"
  SetOverwrite on
  CreateDirectory "$0\mods"
  ; The game's folder keeps only the plugin; the uninstaller and the licenses go to the machine's data.
  Call FindInstallId
  StrCpy $1 "$COMMONPROGRAMDATA\WDModManager\$InstallId"
  SetOutPath $1
  File "/oname=LICENSES.txt" "${BUILD}\LICENSES.txt"
  WriteUninstaller "$1\uninstall.exe"
  StrCpy $2 "${UNINSTALL_KEY}\${KEY_PREFIX}$InstallId"
  WriteRegStr HKLM $2 "DisplayName" "${PRODUCT} for ${GAME}"
  WriteRegStr HKLM $2 "DisplayVersion" "${VERSION}"
  WriteRegStr HKLM $2 "Publisher" "The wrenchcore authors"
  WriteRegStr HKLM $2 "InstallLocation" "$0"
  WriteRegStr HKLM $2 "UninstallString" '"$1\uninstall.exe"'
  WriteRegDWORD HKLM $2 "NoModify" 1
  WriteRegDWORD HKLM $2 "NoRepair" 1
FunctionEnd

Function un.onInit
  SetRegView 64
  ; The uninstaller lives in ProgramData\WDModManager\<id>, where $INSTDIR starts; the game's folder is in the
  ; install's registry entry.
  StrCpy $UninstallDir $INSTDIR
  ${GetFileName} "$UninstallDir" $InstallId
  ReadRegStr $INSTDIR HKLM "${UNINSTALL_KEY}\${KEY_PREFIX}$InstallId" "InstallLocation"
  ${If} $INSTDIR == ""
  ${OrIfNot} ${FileExists} "$INSTDIR\bin\${GAME_EXE}"
    MessageBox MB_OK|MB_ICONSTOP "The game's folder is not recorded or does not hold ${GAME} any more. Delete WDModManager.asi from the game's bin folder by hand."
    Abort
  ${EndIf}
FunctionEnd

Section "Uninstall"
  Delete "$INSTDIR\bin\WDModManager.asi"
  Delete "$INSTDIR\bin\WD2WrenchcoreSDK\modmanager-bus.log"
  ; patch3 is the mod manager's own archive while its marker is beside it.
  ${If} ${FileExists} "$INSTDIR\data_win64\patch3.modmanager"
    Delete "$INSTDIR\data_win64\patch3.fat"
    Delete "$INSTDIR\data_win64\patch3.dat"
    Delete "$INSTDIR\data_win64\patch3.modmanager"
  ${EndIf}
  DeleteRegKey HKLM "${UNINSTALL_KEY}\${KEY_PREFIX}$InstallId"
  RMDir /r "$UninstallDir"
  RMDir "$COMMONPROGRAMDATA\WDModManager"
SectionEnd
