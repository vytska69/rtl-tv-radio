; RTL TV installer (NSIS). Built with: makensis [-DARCH=arm64] installer.nsi
Unicode true
!include "MUI2.nsh"
!include "x64.nsh"

!define APPNAME "RTL TV"
!ifndef VERSION
  !define VERSION "2.1"
!endif
!ifndef ARCH
  !define ARCH "x64"
!endif
Name "${APPNAME} ${VERSION}"
!if ${ARCH} == "arm64"
  OutFile "..\dist\RTL-TV-Setup-${VERSION}-arm64.exe"
!else
  OutFile "..\dist\RTL-TV-Setup-${VERSION}.exe"
!endif
InstallDir "$PROGRAMFILES64\${APPNAME}"
InstallDirRegKey HKLM "Software\${APPNAME}" "InstallDir"
RequestExecutionLevel admin
SetCompressor /SOLID lzma
Icon "RTLTV\app.ico"
UninstallIcon "RTLTV\app.ico"
BrandingText "${APPNAME} ${VERSION}"

!define MUI_ICON "RTLTV\app.ico"
!define MUI_UNICON "RTLTV\app.ico"
!define MUI_ABORTWARNING
!define MUI_FINISHPAGE_RUN "$INSTDIR\RTLTV.exe"
!insertmacro MUI_PAGE_WELCOME
!insertmacro MUI_PAGE_COMPONENTS
!insertmacro MUI_PAGE_DIRECTORY
!insertmacro MUI_PAGE_INSTFILES
!insertmacro MUI_PAGE_FINISH
!insertmacro MUI_UNPAGE_CONFIRM
!insertmacro MUI_UNPAGE_INSTFILES
!insertmacro MUI_LANGUAGE "English"
!insertmacro MUI_LANGUAGE "Lithuanian"

LangString SecApp ${LANG_ENGLISH} "RTL TV (required)"
LangString SecApp ${LANG_LITHUANIAN} "RTL TV (būtina)"
!if ${ARCH} == "arm64"
LangString SecDrv ${LANG_ENGLISH} "USB driver for RTL-SDR (WinUSB)"
LangString SecDrv ${LANG_LITHUANIAN} "USB tvarkyklė RTL-SDR imtuvui (WinUSB)"
LangString DrvWait ${LANG_ENGLISH} "Installing the USB driver, this can take a minute..."
LangString DrvWait ${LANG_LITHUANIAN} "Diegiama USB tvarkyklė, tai gali užtrukti minutę..."
LangString DrvFail ${LANG_ENGLISH} "The USB driver was not installed. Press Install driver in RTL TV."
LangString DrvFail ${LANG_LITHUANIAN} "USB tvarkyklė neįdiegta. Programoje RTL TV spauskite „Įdiegti tvarkyklę“."
LangString NeedArch ${LANG_ENGLISH} "This version is for Windows on ARM. Please download the x64 version of RTL TV."
LangString NeedArch ${LANG_LITHUANIAN} "Ši versija skirta ARM kompiuteriams. Atsisiųskite RTL TV x64 versiją."
!else
LangString SecDrv ${LANG_ENGLISH} "USB driver for RTL-SDR (WinUSB; UsbDk if no dongle is connected)"
LangString SecDrv ${LANG_LITHUANIAN} "USB tvarkyklė RTL-SDR imtuvui (WinUSB; jei imtuvas neprijungtas – UsbDk)"
!endif
LangString SecDesk ${LANG_ENGLISH} "Desktop shortcut"
LangString SecDesk ${LANG_LITHUANIAN} "Nuoroda darbalaukyje"
LangString Need64 ${LANG_ENGLISH} "RTL TV needs 64-bit Windows 10 or 11."
LangString Need64 ${LANG_LITHUANIAN} "RTL TV reikia 64 bitų Windows 10 arba 11."

Function .onInit
  ${IfNot} ${RunningX64}
    MessageBox MB_ICONSTOP "$(Need64)"
    Abort
  ${EndIf}
!if ${ARCH} == "arm64"
  ${IfNot} ${IsNativeARM64}
    MessageBox MB_ICONSTOP "$(NeedArch)" /SD IDOK
    Abort
  ${EndIf}
!endif
  SetRegView 64
  !insertmacro MUI_LANGDLL_DISPLAY
FunctionEnd

Section "$(SecApp)" SEC_APP
  SectionIn RO
  SetOutPath "$INSTDIR"
  File /r "publish\RTL-TV\*.*"
  WriteUninstaller "$INSTDIR\Uninstall.exe"
  CreateDirectory "$SMPROGRAMS\${APPNAME}"
  CreateShortCut "$SMPROGRAMS\${APPNAME}\${APPNAME}.lnk" "$INSTDIR\RTLTV.exe"
  CreateShortCut "$SMPROGRAMS\${APPNAME}\Uninstall ${APPNAME}.lnk" "$INSTDIR\Uninstall.exe"
  WriteRegStr HKLM "Software\${APPNAME}" "InstallDir" "$INSTDIR"
  WriteRegStr HKLM "Software\Microsoft\Windows\CurrentVersion\Uninstall\${APPNAME}" "DisplayName" "${APPNAME}"
  WriteRegStr HKLM "Software\Microsoft\Windows\CurrentVersion\Uninstall\${APPNAME}" "DisplayVersion" "${VERSION}"
  WriteRegStr HKLM "Software\Microsoft\Windows\CurrentVersion\Uninstall\${APPNAME}" "DisplayIcon" "$INSTDIR\RTLTV.exe"
  WriteRegStr HKLM "Software\Microsoft\Windows\CurrentVersion\Uninstall\${APPNAME}" "UninstallString" '"$INSTDIR\Uninstall.exe"'
  WriteRegStr HKLM "Software\Microsoft\Windows\CurrentVersion\Uninstall\${APPNAME}" "Publisher" "RTL TV"
  WriteRegDWORD HKLM "Software\Microsoft\Windows\CurrentVersion\Uninstall\${APPNAME}" "NoModify" 1
  WriteRegDWORD HKLM "Software\Microsoft\Windows\CurrentVersion\Uninstall\${APPNAME}" "NoRepair" 1
SectionEnd

Section "$(SecDrv)" SEC_DRV
!if ${ARCH} == "arm64"
  ; WinUSB for every known receiver (driver\rtl-sdr.inf, signed and stored by libwdi wdi-simple), connected now or later
  Delete "$INSTDIR\driver\UsbDk*.msi" ; left by an x64 version installed here before
  DetailPrint "$(DrvWait)"
  nsExec::ExecToLog '"$SYSDIR\cmd.exe" /c "cd /d "$INSTDIR\driver" && wdi-simple.exe --external rtl-sdr.inf --vid 0x0BDA --pid 0x2838 --iid 0 --name "RTL-SDR (RTL2832U)" --type 0 --dest "$WINDIR\Temp\rtltv-driver" --stealth-cert --timeout 120000 --log 0 >"$INSTDIR\driver\setup-driver.log" 2>&1"'
  Pop $0
  ${If} $0 == "0"
    ; give it to the receivers that are connected (setup is a 32-bit program, pnputil is in the real System32)
    nsExec::ExecToLog '"$SYSDIR\cmd.exe" /c ""$WINDIR\Sysnative\pnputil.exe" /add-driver "$WINDIR\Temp\rtltv-driver\rtl-sdr.inf" /install >>"$INSTDIR\driver\setup-driver.log" 2>&1"'
    Pop $0
  ${Else}
    DetailPrint "$(DrvFail)"
  ${EndIf}
!else
  ; 1) WinUSB for a connected RTL-SDR (libwdi wdi-simple, the same driver Zadig installs)
  StrCpy $1 '--name "RTL-SDR (RTL2832U)" --manufacturer "RTL TV" --type 0 --dest "$TEMP\rtltv-driver" --stealth-cert --timeout 120000 --log 0'
  ; interface 0 = TV/SDR data (needed); interface 1 = infrared remote (MI_01, only so Device Manager shows no unknown device)
  nsExec::ExecToLog '"$SYSDIR\cmd.exe" /c ""$INSTDIR\driver\wdi-simple.exe" --vid 0x0BDA --pid 0x2838 --iid 0 $1 >>"$INSTDIR\driver\setup-driver.log" 2>&1"'
  Pop $0
  StrCmp $0 "0" 0 try2832
  nsExec::ExecToLog '"$SYSDIR\cmd.exe" /c ""$INSTDIR\driver\wdi-simple.exe" --vid 0x0BDA --pid 0x2838 --iid 1 $1 >>"$INSTDIR\driver\setup-driver.log" 2>&1"'
  Pop $0
  Goto done
  try2832:
  nsExec::ExecToLog '"$SYSDIR\cmd.exe" /c ""$INSTDIR\driver\wdi-simple.exe" --vid 0x0BDA --pid 0x2832 --iid 0 $1 >>"$INSTDIR\driver\setup-driver.log" 2>&1"'
  Pop $0
  StrCmp $0 "0" 0 dk
  nsExec::ExecToLog '"$SYSDIR\cmd.exe" /c ""$INSTDIR\driver\wdi-simple.exe" --vid 0x0BDA --pid 0x2832 --iid 1 $1 >>"$INSTDIR\driver\setup-driver.log" 2>&1"'
  Pop $0
  Goto done
  dk:
  ; 2) otherwise the signed UsbDk driver (works for dongles plugged in later)
  ReadRegStr $0 HKLM "SYSTEM\CurrentControlSet\Services\UsbDk" "ImagePath"
  StrCmp $0 "" 0 done
  ExecWait '"$SYSDIR\msiexec.exe" /i "$INSTDIR\driver\UsbDk_1.0.22_x64.msi" /passive /norestart'
  done:
!endif
SectionEnd

Section "$(SecDesk)" SEC_DESK
  CreateShortCut "$DESKTOP\${APPNAME}.lnk" "$INSTDIR\RTLTV.exe"
SectionEnd

Section "Uninstall"
  SetRegView 64
  Delete "$DESKTOP\${APPNAME}.lnk"
  RMDir /r "$SMPROGRAMS\${APPNAME}"
  RMDir /r "$INSTDIR"
  DeleteRegKey HKLM "Software\Microsoft\Windows\CurrentVersion\Uninstall\${APPNAME}"
  DeleteRegKey HKLM "Software\${APPNAME}"
SectionEnd
