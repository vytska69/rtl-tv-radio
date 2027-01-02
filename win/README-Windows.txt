RTL TV for Windows (x64 and ARM64)                         Lietuviškai – žemiau
=========================

Watch terrestrial digital TV (DVB-T) with an RTL-SDR dongle (RTL2832U with R820T/R828D tuner,
e.g. RTL-SDR Blog V3/V4). Same features as the macOS version: automatic scan, radio-style manual
tuner with seek, TV guide (EPG), recording, audio tracks, DVB subtitles, NVDA/JAWS/Narrator support.

1. Unzip the folder anywhere and run RTLTV.exe (Windows 10/11, 64-bit).
   SmartScreen may warn because the app is not signed: "More info" -> "Run anyway".
2. USB driver. Windows has no driver that lets programs use the RTL-SDR directly. Two options:
   a) In RTL TV press "Install driver": installs WinUSB for the connected receiver; on x64 the signed
      UsbDk driver (Red Hat/Daynix) is the fallback. Windows asks for administrator permission.
   b) Or, if you already use SDR# / SDR++ etc., the WinUSB driver installed with Zadig works too.
3. Unsupported receiver? Use File -> "Copy device report" and send the report.

Keys: Ctrl+Up/Down channel, digits = channel number, Ctrl+G TV guide, Ctrl+I info, Ctrl+R record,
Ctrl+K scan, Ctrl+M mute, Ctrl+Alt+Up/Down volume, F11 fullscreen.
In the manual tuner: Left/Right (or Ctrl+Left/Right) = next frequency, Alt+Left/Right or
Ctrl+Alt+Left/Right = seek the next broadcast.

------------------------------------------------------------------------------------------------

RTL TV Windows sistemai (x64 ir ARM64)

1. Išskleiskite aplanką ir paleiskite RTLTV.exe (Windows 10/11, 64 bitų).
   SmartScreen gali įspėti (programa nepasirašyta): „Daugiau informacijos“ -> „Vis tiek paleisti“.
2. USB tvarkyklė: programoje spauskite „Įdiegti tvarkyklę“ (prijungtam imtuvui įdiegiama WinUSB tvarkyklė,
   reikės administratoriaus leidimo). Jei jau naudojate SDR# ar SDR++ su Zadig (WinUSB) – tinka ir ji.
3. Nepalaikomas imtuvas? Failas -> „Kopijuoti įrenginio ataskaitą“ ir atsiųskite ją.

Klavišai: Ctrl+↑/↓ kanalas, skaičiai – kanalo numeris, Ctrl+G TV programa, Ctrl+I informacija,
Ctrl+R įrašyti, Ctrl+K paieška, Ctrl+M nutildyti, Ctrl+Alt+↑/↓ garsumas, F11 visas ekranas.
Rankinėje paieškoje: ←/→ – kitas dažnis, Alt+←/→ – ieškoti kitos transliacijos.

License: GPL-3.0-or-later. Includes FFmpeg (LGPL), libusb (LGPL), UsbDk (Apache 2.0), .NET runtime (MIT).
