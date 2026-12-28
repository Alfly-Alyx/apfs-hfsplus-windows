; SPDX-License-Identifier: GPL-2.0-only
; Installateur du pilote APFS, HFS+ et HFS (x64). ENTREE : dossier de apfshfsd.sys signe, apfshfs-format.dll et apfshfs-disk.exe.
; makensis -DENTREE=dossier -DSORTIE=ApfsHfs-setup.exe apfshfs.nsi
; Option /S : silencieux.
Unicode true
!include "MUI2.nsh"
!include "x64.nsh"
!include "WinVer.nsh"

; Pas de nom d'editeur (Publisher) : voulu.
!define NOM     "APFS & HFS+ for Windows"
!define JOURNAL "SYSTEM\CurrentControlSet\Services\EventLog\System\apfshfsd"
!define CHKDSK  "Software\VolFormat\Checkers"
; Clic droit d'un lecteur : outils/menu.c porte le meme numero.
!define MENU    "Software\Classes\CLSID\{5D1C0F6B-8A3E-4C57-9B1D-2E7F4A6C9035}"
!define CLIC    "Software\Classes\Drive\shellex\ContextMenuHandlers\ApfsHfs"

!macro OPTIMISER FORMAT
    WriteRegStr HKLM "${CHKDSK}\${FORMAT}" "OptimizeProgram" "$INSTDIR\apfshfs-disk.exe"
    WriteRegStr HKLM "${CHKDSK}\${FORMAT}" "OptimizeArguments" "%1"
    WriteRegStr HKLM "${CHKDSK}\${FORMAT}" "OptimizeAnalyze" "%1 /A"
    WriteRegStr HKLM "${CHKDSK}\${FORMAT}" "OptimizeDefrag" "%1 /D"
    WriteRegStr HKLM "${CHKDSK}\${FORMAT}" "OptimizeTrim" "%1 /L"
!macroend

; Retire un fichier. En service, il est renomme, et c'est ce nom qui disparait au redemarrage : un fichier remis entre-temps a sa place reste.
!macro RETIRER DOSSIER FICHIER
    ClearErrors
    Delete "${DOSSIER}\${FICHIER}"
    ${If} ${Errors}
        GetTempFileName $R0 "${DOSSIER}"
        Delete $R0
        ClearErrors
        Rename "${DOSSIER}\${FICHIER}" $R0
        ${If} ${Errors}
            StrCpy $R0 "${DOSSIER}\${FICHIER}"
        ${EndIf}
        Delete /REBOOTOK $R0
    ${EndIf}
!macroend

; Remplace un fichier (redirection de System32 desactivee). Celui qui est en service sert jusqu'au redemarrage.
!macro REMPLACER DOSSIER FICHIER
    ClearErrors
    SetOverwrite try
    File "/oname=${DOSSIER}\${FICHIER}" "${ENTREE}\${FICHIER}"
    ${If} ${Errors}
        !insertmacro RETIRER "${DOSSIER}" "${FICHIER}"
        ClearErrors
        File "/oname=${DOSSIER}\${FICHIER}" "${ENTREE}\${FICHIER}"
        ${If} ${Errors}
            File "/oname=${DOSSIER}\${FICHIER}.new" "${ENTREE}\${FICHIER}"
            Rename /REBOOTOK "${DOSSIER}\${FICHIER}.new" "${DOSSIER}\${FICHIER}"
        ${EndIf}
        SetRebootFlag true
        DetailPrint "$(NeedRestart)"
    ${EndIf}
    SetOverwrite on
!macroend
!define DESINST "Software\Microsoft\Windows\CurrentVersion\Uninstall\ApfsHfs"
Name "${NOM} 0.3 (test)" "APFS && HFS+ for Windows 0.3 (test)"
OutFile "${SORTIE}"
RequestExecutionLevel admin
ShowInstDetails show
InstallDir "$PROGRAMFILES64\ApfsHfs"

!define MUI_ICON "${__FILEDIR__}/apfs-hfsplus.ico"
!define MUI_UNICON "${__FILEDIR__}/apfs-hfsplus.ico"
!define MUI_WELCOMEPAGE_TEXT "$(Welcome)"
!insertmacro MUI_PAGE_WELCOME
!insertmacro MUI_PAGE_INSTFILES
!insertmacro MUI_UNPAGE_CONFIRM
!insertmacro MUI_UNPAGE_INSTFILES
!insertmacro MUI_LANGUAGE "English"      ; la premiere sert pour les autres langues
!insertmacro MUI_LANGUAGE "French"

LangString Welcome ${LANG_ENGLISH} "Trial version of the APFS, HFS+ and HFS driver (read and write). Install it only on a test machine.$\r$\n$\r$\nIt is test-signed: Windows loads it only when test signing is enabled.$\r$\n$\r$\nIf VolFormat is missing, it is downloaded from GitHub and installed, to format as APFS, HFS+ and HFS."
LangString Welcome ${LANG_FRENCH} "Pilote APFS, HFS+ et HFS (lecture et écriture) en version d'essai, à installer seulement sur une machine de test.$\r$\n$\r$\nIl est signé pour les tests : Windows ne le charge que si la signature de test est autorisée.$\r$\n$\r$\nSi VolFormat est absent, il est téléchargé depuis GitHub et installé, pour formater en APFS, HFS+ et HFS."
LangString NeedX64 ${LANG_ENGLISH} "Windows 10 or 11, 64-bit (x64), is required."
LangString NeedX64 ${LANG_FRENCH} "Il faut Windows 10 ou 11 en 64 bits (x64)."
LangString NeedRestart ${LANG_ENGLISH} "The new driver will be used after a restart."
LangString NeedRestart ${LANG_FRENCH} "Le nouveau pilote sera utilisé après un redémarrage."
LangString NoService ${LANG_ENGLISH} "The driver service could not be created (error $0)."
LangString NoService ${LANG_FRENCH} "Le service du pilote n'a pas pu être créé (erreur $0)."
LangString RestartFirst ${LANG_ENGLISH} "The driver was uninstalled, and Windows removes it at the next restart. Restart the computer, then install it again."
LangString RestartFirst ${LANG_FRENCH} "Le pilote a été désinstallé, et Windows le retire au prochain redémarrage. Redémarrez l'ordinateur, puis installez-le de nouveau."
LangString NoTestSign ${LANG_ENGLISH} "Windows refused the driver: test signing is not enabled on this machine."
LangString NoTestSign ${LANG_FRENCH} "Windows a refusé le pilote : la signature de test n'est pas autorisée sur cette machine."
LangString NoStart ${LANG_ENGLISH} "The driver did not start (error $0)."
LangString NoStart ${LANG_FRENCH} "Le pilote n'a pas démarré (erreur $0)."
LangString NoTask ${LANG_ENGLISH} "Automatic optimization could not be scheduled (error $0)."
LangString NoTask ${LANG_FRENCH} "L'optimisation automatique n'a pas pu être programmée (erreur $0)."
LangString LookVF ${LANG_ENGLISH} "Looking for VolFormat..."
LangString LookVF ${LANG_FRENCH} "Recherche de VolFormat..."
LangString NoFormats ${LANG_ENGLISH} "The formats were not added to VolFormat (error $0)."
LangString NoFormats ${LANG_FRENCH} "Les formats n'ont pas été ajoutés à VolFormat (erreur $0)."
LangString NoVF ${LANG_ENGLISH} "VolFormat was not installed. The driver works without it."
LangString NoVF ${LANG_FRENCH} "VolFormat n'a pas été installé. Le pilote fonctionne sans lui."
LangString NoVFBox ${LANG_ENGLISH} "The driver is installed, but VolFormat could not be (see the details).$\r$\n$\r$\nTo be able to format, run this installer again with an Internet connection."
LangString NoVFBox ${LANG_FRENCH} "Le pilote est installé, mais VolFormat n'a pas pu l'être (voir les détails).$\r$\n$\r$\nPour pouvoir formater, relancer cet installateur avec une connexion à Internet."
LangString GoneAtRestart ${LANG_ENGLISH} "The driver will be gone after the next restart."
LangString GoneAtRestart ${LANG_FRENCH} "Le pilote disparaîtra au prochain redémarrage."

Function .onInit
    ${IfNot} ${IsNativeAMD64}
    ${OrIfNot} ${AtLeastWin10}
        MessageBox MB_ICONSTOP "$(NeedX64)" /SD IDOK
        SetErrorLevel 2
        Abort
    ${EndIf}
    ; Service encore en memoire, deja marque pour disparaitre : une installation faite maintenant disparaitrait avec lui.
    ReadRegDWORD $0 HKLM "SYSTEM\CurrentControlSet\Services\apfshfsd" "DeleteFlag"
    ${If} $0 == 1
        MessageBox MB_ICONEXCLAMATION "$(RestartFirst)" /SD IDOK
        SetErrorLevel 5
        Quit
    ${EndIf}
    SetRegView 64
    SetShellVarContext all
FunctionEnd
Function un.onInit
    SetRegView 64
    SetShellVarContext all
FunctionEnd

Section
    SetOutPath "$INSTDIR"
    ; Premieres versions d'essai, sous un autre nom : retirees d'abord. Leur pilote reste charge jusqu'au redemarrage.
    StrCpy $1 "$PROGRAMFILES64\OpenHfsPlus"
    ${If} ${FileExists} "$1\Desinstaller.exe"
        ExecWait '"$1\Desinstaller.exe" /S _?=$1'
        RMDir /r /REBOOTOK "$1"
    ${EndIf}
    File "${ENTREE}\apfshfs-format.dll"
    File "..\format\enregistrer.cmd"
    File /oname=LICENCE.txt "..\LICENSE"
    File "..\NOTICE.txt"
    File "volformat.ps1"
    File "optimisation.ps1"
    File "${ENTREE}\apfshfs-disk.exe"
    ; Pour chkdsk, par le uraw.dll de VolFormat (sdk/volchk.h de VolFormat) ; sans ce module, sans effet.
    WriteRegStr HKLM "${CHKDSK}\APFS" "Library" "$SYSDIR\uapfs.dll"
    WriteRegStr HKLM "${CHKDSK}\APFS" "Signatures" "32:4E585342"
    WriteRegStr HKLM "${CHKDSK}\HFS+" "Library" "$SYSDIR\uhfs+.dll"
    WriteRegStr HKLM "${CHKDSK}\HFS+" "Signatures" "1024:482B0004 1024:48580005 1024:4244+1148:482B"
    WriteRegStr HKLM "${CHKDSK}\HFS" "Library" "$SYSDIR\uhfs.dll"
    WriteRegStr HKLM "${CHKDSK}\HFS" "Signatures" "1024:4244+1148!482B+1148!4858"
    ; defrag.com commun de VolFormat, s'il est installe : notre outil, %1 devient "X:" (sdk/volopt.h)
    !insertmacro OPTIMISER "APFS"
    !insertmacro OPTIMISER "HFS+"
    !insertmacro OPTIMISER "HFS"
    WriteUninstaller "$INSTDIR\Desinstaller.exe"
    WriteRegStr HKLM "${DESINST}" "DisplayName" "${NOM} (test)"
    WriteRegStr HKLM "${DESINST}" "DisplayVersion" "0.3"
    WriteRegStr HKLM "${DESINST}" "UninstallString" '"$INSTDIR\Desinstaller.exe"'
    WriteRegStr HKLM "${DESINST}" "QuietUninstallString" '"$INSTDIR\Desinstaller.exe" /S'
    WriteRegDWORD HKLM "${DESINST}" "NoModify" 1
    WriteRegDWORD HKLM "${DESINST}" "NoRepair" 1

    ; Un pilote de systeme de fichiers ne se decharge pas : une mise a jour attend le redemarrage.
    ${DisableX64FSRedirection}
    !insertmacro REMPLACER "$SYSDIR\drivers" "apfshfsd.sys"
    ; La fenetre de reparation de Windows charge "U" + le nom du systeme de fichiers + ".dll", dans System32 seulement.
    !insertmacro REMPLACER "$SYSDIR" "uapfs.dll"
    !insertmacro REMPLACER "$SYSDIR" "uhfs+.dll"
    !insertmacro REMPLACER "$SYSDIR" "uhfs.dll"
    !insertmacro REMPLACER "$SYSDIR" "uapfscrypt.dll"       ; format X: /fs:APFSCRYPT
    !insertmacro REMPLACER "$INSTDIR" "apfshfs-menu.dll"    ; l'Explorateur peut s'en servir
    WriteRegStr HKLM "${MENU}" "" "${NOM}"
    WriteRegStr HKLM "${MENU}\InprocServer32" "" "$INSTDIR\apfshfs-menu.dll"
    WriteRegStr HKLM "${MENU}\InprocServer32" "ThreadingModel" "Apartment"
    WriteRegStr HKLM "${CLIC}" "" "{5D1C0F6B-8A3E-4C57-9B1D-2E7F4A6C9035}"
    Delete /REBOOTOK "$INSTDIR\u*.dll"      ; leur place dans les premieres versions
    ; Lance avec Windows, pour que les disques internes soient montes au demarrage comme en NTFS. Sans groupe : le
    ; mode sans echec charge le groupe "File System" ; ainsi il demarre sans ce pilote, meme si celui-ci est en defaut.
    nsExec::ExecToLog '"$SYSDIR\sc.exe" create apfshfsd type= filesys start= system binPath= System32\drivers\apfshfsd.sys DisplayName= "APFS & HFS+ for Windows"'
    Pop $0
    ${If} $0 == 1073                    ; existe deja : version precedente, lancee a la demande
        nsExec::ExecToLog '"$SYSDIR\sc.exe" config apfshfsd start= system group= ""'
        Pop $0
    ${EndIf}
    ${If} $0 != 0
        DetailPrint "$(NoService)"
        SetErrorLevel 3
    ${EndIf}
    ; Texte de l'evenement 55 (volume abime) dans l'Observateur d'evenements : celui de Windows.
    WriteRegExpandStr HKLM "${JOURNAL}" "EventMessageFile" "%SystemRoot%\System32\IoLogMsg.dll"
    WriteRegDWORD HKLM "${JOURNAL}" "TypesSupported" 7
    nsExec::ExecToLog '"$SYSDIR\sc.exe" query openhfsp'
    Pop $1
    ${If} $1 == 0                       ; jamais les deux pilotes a la fois
        DetailPrint "$(NeedRestart)"
        SetRebootFlag true
        StrCpy $0 0
    ${Else}
        nsExec::ExecToLog '"$SYSDIR\sc.exe" start apfshfsd'
        Pop $0
    ${EndIf}
    ${If} $0 == 577
        DetailPrint "$(NoTestSign)"
        MessageBox MB_ICONEXCLAMATION "$(NoTestSign)" /SD IDOK
        SetErrorLevel 4
    ${ElseIf} $0 != 0
    ${AndIf} $0 != 1056                 ; deja demarre
        DetailPrint "$(NoStart)"
        SetErrorLevel 4
    ${EndIf}

    nsExec::ExecToLog '"$SYSDIR\WindowsPowerShell\v1.0\powershell.exe" -NoProfile -NonInteractive -ExecutionPolicy Bypass -File "$INSTDIR\optimisation.ps1" -Dossier "$INSTDIR"'
    Pop $0
    ${If} $0 != 0
        DetailPrint "$(NoTask)"
    ${EndIf}

    DetailPrint "$(LookVF)"
    nsExec::ExecToLog '"$SYSDIR\WindowsPowerShell\v1.0\powershell.exe" -NoProfile -NonInteractive -ExecutionPolicy Bypass -File "$INSTDIR\volformat.ps1" -Dossier "$INSTDIR"'
    Pop $0
    ${If} $0 == 0
        nsExec::ExecToLog '"$SYSDIR\cmd.exe" /c ""$INSTDIR\enregistrer.cmd""'
        Pop $0
        ${If} $0 != 0
            DetailPrint "$(NoFormats)"
        ${EndIf}
    ${Else}                             ; sans VolFormat : le pilote seul, aucune entree
        nsExec::ExecToLog '"$SYSDIR\cmd.exe" /c ""$INSTDIR\enregistrer.cmd" retirer"'
        Pop $0
        DetailPrint "$(NoVF)"
        MessageBox MB_ICONINFORMATION "$(NoVFBox)" /SD IDOK
    ${EndIf}
    ${EnableX64FSRedirection}
SectionEnd

Section "Uninstall"
    ; VolFormat reste : d'autres pilotes peuvent s'en servir, et il a son propre desinstallateur.
    ${DisableX64FSRedirection}
    nsExec::ExecToLog '"$SYSDIR\cmd.exe" /c ""$INSTDIR\enregistrer.cmd" retirer"'
    Pop $0
    nsExec::ExecToLog '"$SYSDIR\WindowsPowerShell\v1.0\powershell.exe" -NoProfile -NonInteractive -ExecutionPolicy Bypass -File "$INSTDIR\optimisation.ps1" -Retirer'
    Pop $0
    nsExec::ExecToLog '"$SYSDIR\sc.exe" delete apfshfsd'
    Pop $0
    !insertmacro RETIRER "$SYSDIR\drivers" "apfshfsd.sys"
    !insertmacro RETIRER "$SYSDIR" "uapfs.dll"
    !insertmacro RETIRER "$SYSDIR" "uhfs+.dll"
    !insertmacro RETIRER "$SYSDIR" "uhfs.dll"
    !insertmacro RETIRER "$SYSDIR" "uapfscrypt.dll"
    ${EnableX64FSRedirection}
    DeleteRegKey HKLM "${CLIC}"
    DeleteRegKey HKLM "${MENU}"
    !insertmacro RETIRER "$INSTDIR" "apfshfs-menu.dll"
    DeleteRegKey HKLM "${JOURNAL}"
    DeleteRegKey HKLM "${CHKDSK}\APFS"
    DeleteRegKey HKLM "${CHKDSK}\HFS+"
    DeleteRegKey HKLM "${CHKDSK}\HFS"
    DeleteRegKey /ifempty HKLM "${CHKDSK}"
    DeleteRegKey /ifempty HKLM "Software\VolFormat\FileSystems"
    DeleteRegKey /ifempty HKLM "Software\VolFormat"
    !insertmacro RETIRER "$INSTDIR" "apfshfs-format.dll"
    Delete "$INSTDIR\enregistrer.cmd"
    Delete "$INSTDIR\volformat.ps1"
    Delete "$INSTDIR\optimisation.ps1"
    Delete "$INSTDIR\apfshfs-disk.exe"
    Delete "$INSTDIR\LICENCE.txt"
    Delete "$INSTDIR\NOTICE.txt"
    Delete "$INSTDIR\Desinstaller.exe"
    RMDir /REBOOTOK "$INSTDIR"
    DeleteRegKey HKLM "${DESINST}"
    ${If} ${RebootFlag}
        DetailPrint "$(GoneAtRestart)"
    ${EndIf}
SectionEnd
