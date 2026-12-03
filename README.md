# RTL TV & RTL Radio

Free, accessible TV and radio apps for cheap **RTL-SDR** USB dongles (RTL2832U with R820T/R828D tuner, e.g. RTL-SDR Blog V3/V4).
Built with blind and visually impaired users in mind: full **VoiceOver / NVDA / JAWS / Narrator / TalkBack** support, keyboard control,
spoken announcements, and Lithuanian + English interface.

*Lietuviškai – žemiau.*

| App | Platforms | What it does |
|---|---|---|
| **RTL TV** | macOS (Apple Silicon), Windows 10/11 x64, Android 7+ | Digital terrestrial TV (DVB-T): scan, watch, TV guide, record |
| **RTL Radio** | macOS (Apple Silicon), Android 8+ | Radio receiver 0.5–1766 MHz: FM with RDS, AM, SSB, NFM, all-band scan, spectrum scan |
| `rtltv` | macOS command line | DVB-T in the terminal, antenna aiming mode |

Downloads: see **Releases**.

## How it works

No TV drivers are needed on any platform. The apps switch the RTL2832U into its built-in DVB-T demodulator mode in user space
(register values from the Linux `rtl2832` / `rtl28xxu` drivers), drive the tuner with librtlsdr (RTL-SDR Blog fork, V4 supported),
read the MPEG transport stream over USB and parse PAT/PMT/SDT/NIT/EIT themselves.

* macOS: libusb + FFmpeg player (deinterlacing, DVB subtitles), CoreAudio.
* Windows: same engine cross-compiled with mingw-w64, WPF interface; USB access through **WinUSB**, installed silently with one click (libwdi, the same driver Zadig installs), with the signed **UsbDk** driver as a fallback.
* Android: no root and no driver – the app opens the dongle through the Android USB host API (`libusb_wrap_sys_device`); playback with LibVLC.
* RTL Radio: SDR mode, own DSP – WFM stereo + RDS decoder, AM / synchronous AM, NFM, SSB, CW, noise reduction, noise blanker,
  adaptive FM bandwidth / stereo blend / high-cut, automatic gain optimisation, wideband sweeps.

Limits of the hardware: DVB-T2, DVB-C and DVB-S cannot be received with an RTL2832U (no demodulator, and 3.2 MS/s is too narrow
for software decoding). The RTL-SDR Blog V4 tunes 0.5–1766 MHz; long wave (below 500 kHz) is practically not received.

## Features

**Signal boost (RTL TV)**: for weak multiplexes the app tunes the receiver itself – tuner gain stages, image rejection,
LO offset, IF filter and demodulator loops – keeps what lowers the errors and remembers it per frequency (Cmd/Ctrl+B or automatic).

**RTL TV**: automatic scan (Europe / Australia, VHF/UHF, custom), radio-style manual tuner (step / seek, spoken results, preview),
antenna aiming with spoken signal quality, picture in the app window or full screen, audio tracks (audio description), DVB subtitles,
7-day TV guide and "now on all channels", guide update for all multiplexes, recording to `.ts`, favourites, rename / reorder,
device report for unsupported dongles, keeps the display awake while watching.

**RTL Radio**: listening with a tuning dial (arrows, seek, typed frequency), live spectrum, RDS (PS, RT, PTY, PI, CT, AF),
FM station scan with names, AM scan (LW/MW/SW), all-band station scan, spectrum scan with band identification and CSV export,
memories, WAV recording, gain up to 73.5 dB, gain optimiser.

## Building

macOS apps (needs Xcode, Homebrew: `brew install libusb ffmpeg xcodegen`):

    cd app   && ./scripts/package.sh     # RTL TV  -> dist/
    cd radio && ./scripts/package.sh     # RTL Radio -> dist/

Windows (cross-built on macOS/Linux; `brew install mingw-w64 dotnet sevenzip makensis`):

    cd win && ./scripts/fetch_deps.sh && ./scripts/package.sh   # zip, portable exe, installer

Android (JDK 17, Android SDK API 36, NDK 28, CMake 3.22.1, Gradle 9):

    cd android && ./scripts/fetch_deps.sh
    # create android/keystore.properties with storeFile, storePassword, keyAlias, keyPassword of your own key
    ./scripts/build.sh

Command line tool: `make` in the repository root.

## License

GPL-2.0-or-later. Includes librtlsdr (GPL-2.0+, RTL-SDR Blog fork), register values from the Linux kernel
drivers (GPL-2.0+), FFmpeg (LGPL/GPL), libusb (LGPL-2.1), LibVLC (LGPL-2.1, Android), UsbDk (Apache-2.0, Windows), libwdi wdi-simple (LGPL-3.0, Windows WinUSB installer),
RDS character table from redsea (MIT).

---

# Lietuviškai

Nemokamos, prieinamos TV ir radijo programos pigiems **RTL-SDR** USB imtuvams (RTL2832U su R820T/R828D, pvz. RTL-SDR Blog V3/V4).
Sukurtos galvojant apie aklus ir silpnaregius: pilnas **VoiceOver / NVDA / JAWS / Diktoriaus / TalkBack** palaikymas,
valdymas klaviatūra, balsiniai pranešimai, lietuvių ir anglų kalbos.

* **RTL TV** (macOS, Windows, Android) – skaitmeninė antžeminė televizija (DVB-T): paieška, žiūrėjimas, TV programa, įrašymas.
* **RTL Radio** (macOS, Android) – radijo imtuvas 0,5–1766 MHz: FM su RDS, AM, SSB, NFM, visų dažnių paieška, spektro skenavimas.

Tvarkyklių nereikia: programos pačios perjungia RTL2832U lustą į DVB-T režimą. Windows sistemoje USB prieigai vienu paspaudimu
įdiegiama pasirašyta UsbDk tvarkyklė; Android telefone nereikia nei tvarkyklės, nei root – imtuvas jungiamas per USB OTG adapterį.

Atsisiuntimai – skiltyje **Releases**:

* macOS: `.dmg` – nutempkite programą į „Applications“; pirmą kartą atidarykite dešiniu pelės mygtuku → „Open“.
* Windows: `RTL-TV-Setup-1.0.exe` (diegimo programa su tvarkykle) arba `RTL-TV-1.0-portable.exe`.
  SmartScreen įspėjimui: „Daugiau informacijos“ → „Vis tiek paleisti“.
* Android: `RTL-TV-1.0-android.apk` ir `RTL-Radio-1.0-android.apk` – leiskite diegti iš nežinomų šaltinių; imtuvą junkite per OTG adapterį.

Ribos: DVB-T2, DVB-C ir DVB-S su RTL2832U priimti neįmanoma. RTL-SDR Blog V4 derinamas 0,5–1766 MHz; ilgųjų bangų (žemiau 500 kHz) praktiškai negirdi.
Jei jūsų imtuvas nepalaikomas – programoje paspauskite „Kopijuoti įrenginio ataskaitą“ ir atsiųskite ją (GitHub „Issues“).
