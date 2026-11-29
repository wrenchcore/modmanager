; The installer of the mod manager: puts what WDModManager.zip holds into the bin folder of each Watch Dogs game
; chosen, and gives each install its own entry in Windows' list of installed apps.
; makensis -DVERSION=<version> -DBUILD=<build folder> -DOUT=<setup.exe> installer.nsi, which `make dist` runs.

Unicode true
ManifestDPIAware true
!include "MUI2.nsh"
!include "FileFunc.nsh"
!include "LogicLib.nsh"
!include "Sections.nsh"
!include "TextFunc.nsh"

!define PRODUCT "Watch Dogs Mod Manager"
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

; The game a folder holds, by its executable in bin: its short name (WD1, WD2, WDL) and its title.
Var Game
Var Title
; The folders of the installed games found, empty for a game not found.
Var DirWD1
Var DirWD2
Var DirWDL
; The install the uninstaller removes: its id, and its own folder.
Var InstallId
Var UninstallDir

!define MUI_ABORTWARNING
!define MUI_COMPONENTSPAGE_TEXT_TOP "Choose the games to install the mod manager into. A game not found here can be chosen by its folder."
!define MUI_FINISHPAGE_TEXT "The mod manager is installed. Start each game once: it creates the mods folder. Put each mod into a folder of its own inside it."
!insertmacro MUI_PAGE_LICENSE "${BUILD}\LICENSES.txt"
!insertmacro MUI_PAGE_COMPONENTS
!define MUI_PAGE_CUSTOMFUNCTION_PRE SkipOtherFolder
!define MUI_DIRECTORYPAGE_TEXT_TOP "Choose the folder of the other game: the one that holds bin and data_win64."
!insertmacro MUI_PAGE_DIRECTORY
!insertmacro MUI_PAGE_INSTFILES
!insertmacro MUI_PAGE_FINISH
!insertmacro MUI_UNPAGE_CONFIRM
!insertmacro MUI_UNPAGE_INSTFILES
!insertmacro MUI_LANGUAGE "English"

; Sets $Game and $Title from the executable in $0\bin; $Game is empty when the folder holds none of the games.
!macro FIND_GAME UN
Function ${UN}FindGame
  StrCpy $Game ""
  ${If} ${FileExists} "$0\bin\watch_dogs.exe"
    StrCpy $Game "WD1"
    StrCpy $Title "Watch Dogs"
  ${ElseIf} ${FileExists} "$0\bin\WatchDogs2.exe"
    StrCpy $Game "WD2"
    StrCpy $Title "Watch Dogs 2"
  ${ElseIf} ${FileExists} "$0\bin\WatchDogsLegion.exe"
    StrCpy $Game "WDL"
    StrCpy $Title "Watch Dogs: Legion"
  ${EndIf}
FunctionEnd
!macroend
!insertmacro FIND_GAME ""
!insertmacro FIND_GAME "un."

Section "Watch Dogs" SecWD1
  StrCpy $0 $DirWD1
  Call InstallInto
SectionEnd

Section "Watch Dogs 2" SecWD2
  StrCpy $0 $DirWD2
  Call InstallInto
SectionEnd

Section "Watch Dogs: Legion" SecWDL
  StrCpy $0 $DirWDL
  Call InstallInto
SectionEnd

Section /o "Another game folder" SecOther
  StrCpy $0 $INSTDIR
  Call InstallInto
SectionEnd

; Notes the folder $1 for the game it holds, unless a folder was found for that game already.
Function NoteGame
  StrCpy $0 $1
  Call FindGame
  ${If} $Game == "WD1"
  ${AndIf} $DirWD1 == ""
    StrCpy $DirWD1 $1
  ${ElseIf} $Game == "WD2"
  ${AndIf} $DirWD2 == ""
    StrCpy $DirWD2 $1
  ${ElseIf} $Game == "WDL"
  ${AndIf} $DirWDL == ""
    StrCpy $DirWDL $1
  ${EndIf}
FunctionEnd

; Game launchers list each game they installed under the uninstall key with its folder in InstallLocation; 32-bit
; launchers write into the 32-bit view, so both views are read.
Function NoteGamesInView
  StrCpy $R0 0
  ${Do}
    EnumRegKey $R2 HKLM "${UNINSTALL_KEY}" $R0
    ${If} $R2 == ""
      ${Break}
    ${EndIf}
    ReadRegStr $1 HKLM "${UNINSTALL_KEY}\$R2" "InstallLocation"
    ${If} $1 != ""
      Call NoteGame
    ${EndIf}
    IntOp $R0 $R0 + 1
  ${Loop}
FunctionEnd

Function FindInstalledGames
  SetRegView 32
  Call NoteGamesInView
  SetRegView 64
  Call NoteGamesInView
FunctionEnd

; Shows a found game with its folder, or leaves it unchosen and fixed when it was not found.
!macro OFFER_GAME SECTION DIR TITLE
  ${If} ${DIR} == ""
    SectionSetText ${SECTION} "${TITLE} (not found)"
    !insertmacro UnselectSection ${SECTION}
    !insertmacro SetSectionFlag ${SECTION} ${SF_RO}
  ${Else}
    SectionSetText ${SECTION} "${TITLE}: ${DIR}"
  ${EndIf}
!macroend

Function .onInit
  Call FindInstalledGames
  !insertmacro OFFER_GAME ${SecWD1} $DirWD1 "Watch Dogs"
  !insertmacro OFFER_GAME ${SecWD2} $DirWD2 "Watch Dogs 2"
  !insertmacro OFFER_GAME ${SecWDL} $DirWDL "Watch Dogs: Legion"
  ${If} $DirWD1 == ""
  ${AndIf} $DirWD2 == ""
  ${AndIf} $DirWDL == ""
    !insertmacro SelectSection ${SecOther}
  ${EndIf}
FunctionEnd

; The folder page is for the other game only.
Function SkipOtherFolder
  ${IfNot} ${SectionIsSelected} ${SecOther}
    Abort
  ${EndIf}
FunctionEnd

Function .onVerifyInstDir
  StrCpy $0 $INSTDIR
  Call FindGame
  ${If} $Game == ""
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
  Call FindGame
  ${If} $Game == ""
    DetailPrint "Skipped $0: it holds no Watch Dogs game."
    Return
  ${EndIf}
  DetailPrint "$Title: $0"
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
  WriteRegStr HKLM $2 "DisplayName" "${PRODUCT} for $Title"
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
  StrCpy $0 $INSTDIR
  Call un.FindGame
  ${If} $INSTDIR == ""
  ${OrIf} $Game == ""
    MessageBox MB_OK|MB_ICONSTOP "The game's folder is not recorded or holds no Watch Dogs game any more. Delete WDModManager.asi from the game's bin folder by hand."
    Abort
  ${EndIf}
FunctionEnd

; Puts the game's own archive back in Watch Dogs and Legion, where the mods sit in it ($1, the slot, as the plugin's
; game profile names it): the index from <slot>.original.fat, and the .dat cut back to the game's bytes, the "base"
; line of the marker <slot>.modmanager. The marker ends with "built <index size> <.dat size>" once the plugin wrote
; the slot, or "pending" while it was writing; files that match neither were written by the game since, by an update
; or a file check, and are the game's own already.
Function un.RestoreArchive
  StrCpy $2 "$INSTDIR\data_win64\$1"
  StrCpy $3 ""
  StrCpy $4 ""
  StrCpy $5 0
  ClearErrors
  FileOpen $6 "$2.modmanager" r
  ${IfNot} ${Errors}
    ${Do}
      FileRead $6 $7
      ${If} ${Errors}
        ${Break}
      ${EndIf}
      ${TrimNewLines} "$7" $7
      StrCpy $8 $7 5
      StrCpy $9 $7 6
      ${If} $8 == "base$\t"
        StrCpy $3 $7 "" 5
      ${ElseIf} $9 == "built$\t"
        StrCpy $4 $7 "" 6
      ${ElseIf} $7 == "pending"
        StrCpy $5 1
      ${EndIf}
    ${Loop}
    FileClose $6
  ${ElseIf} ${FileExists} "$2.original.fat"
    ; Without the marker the game's size of the .dat is unknown; the kept index stays for a repair by hand.
    MessageBox MB_OK|MB_ICONEXCLAMATION "The record of the game's $1 archive is missing, so it cannot be put back. Check the game's files in its launcher."
    Return
  ${EndIf}
  ${If} $3 != ""
  ${AndIf} ${FileExists} "$2.original.fat"
  ${AndIf} $5 == 0
    Push "$2.fat"
    Call un.FileSize
    Pop $7
    Push "$2.dat"
    Call un.FileSize
    Pop $8
    ${If} "$7$\t$8" != $4
      StrCpy $3 ""
    ${EndIf}
  ${EndIf}
  ; Without the kept index there is nothing to put back; the game's files are its own, as the plugin also takes them.
  ${IfNot} ${FileExists} "$2.original.fat"
    StrCpy $3 ""
  ${EndIf}
  ${If} $3 != ""
    ClearErrors
    CopyFiles /SILENT "$2.original.fat" "$2.fat"
    ${If} ${Errors}
      MessageBox MB_OK|MB_ICONSTOP "The game's $1 archive could not be put back. Close the game and uninstall again."
      Abort
    ${EndIf}
    ; The index is the game's again; only then is the .dat cut back to the game's bytes.
    System::Call 'kernel32::CreateFileW(w "$2.dat", i 0x40000000, i 0, p 0, i 3, i 0, p 0) p.r6'
    ${If} $6 == -1
      MessageBox MB_OK|MB_ICONSTOP "The game's $1.dat could not be opened. Close the game and uninstall again."
      Abort
    ${EndIf}
    System::Call 'kernel32::SetFilePointerEx(p r6, l r3, p 0, i 0) i.r7'
    System::Call 'kernel32::SetEndOfFile(p r6) i.r8'
    System::Call 'kernel32::CloseHandle(p r6)'
    ${If} $7 == 0
    ${OrIf} $8 == 0
      MessageBox MB_OK|MB_ICONSTOP "The game's $1.dat could not be cut back. Close the game and uninstall again."
      Abort
    ${EndIf}
  ${EndIf}
  Delete "$2.original.fat"
  Delete "$2.modmanager"
FunctionEnd

; The size of the file whose path is on the stack, 64-bit, back on the stack; -1 when it cannot be opened.
Function un.FileSize
  Exch $0
  Push $1
  Push $2
  System::Call 'kernel32::CreateFileW(w r0, i 0x80000000, i 7, p 0, i 3, i 0, p 0) p.r1'
  StrCpy $0 -1
  ${If} $1 != -1
    System::Call 'kernel32::GetFileSizeEx(p r1, *l .r2) i'
    System::Call 'kernel32::CloseHandle(p r1)'
    StrCpy $0 $2
  ${EndIf}
  Pop $2
  Pop $1
  Exch $0
FunctionEnd

Section "Uninstall"
  ${If} $Game == "WD1"
    StrCpy $1 "patch1"
    Call un.RestoreArchive
  ${ElseIf} $Game == "WDL"
    StrCpy $1 "patch"
    Call un.RestoreArchive
  ${EndIf}
  Delete "$INSTDIR\bin\WDModManager.asi"
  Delete "$INSTDIR\bin\WD2WrenchcoreSDK\modmanager-bus.log"
  ; Watch Dogs 2's patch3 is the mod manager's own archive while its marker is beside it.
  ${If} ${FileExists} "$INSTDIR\data_win64\patch3.modmanager"
    Delete "$INSTDIR\data_win64\patch3.fat"
    Delete "$INSTDIR\data_win64\patch3.dat"
    Delete "$INSTDIR\data_win64\patch3.modmanager"
  ${EndIf}
  DeleteRegKey HKLM "${UNINSTALL_KEY}\${KEY_PREFIX}$InstallId"
  RMDir /r "$UninstallDir"
  RMDir "$COMMONPROGRAMDATA\WDModManager"
SectionEnd
