# RTL TV & RTL Radio

Free, accessible TV and radio apps for cheap **RTL-SDR** USB dongles (RTL2832U with R820T/R828D tuner, e.g. RTL-SDR Blog V3/V4).
Built for blind and visually impaired users first: full **VoiceOver / NVDA / JAWS / Narrator / TalkBack** support, keyboard control
and spoken announcements.

| App | Platforms | What it does |
|---|---|---|
| **RTL TV** | macOS (Apple Silicon), Windows 10/11 x64, Android 7+, iPhone (remote) | Digital terrestrial TV (DVB-T): scan, watch, TV guide, record |
| **RTL Radio** | macOS (Apple Silicon), Android 8+, iPhone (remote) | Radio receiver 0.5–1766 MHz: FM with RDS, AM, SSB, CW, NFM, scans |
| `rtltv` | macOS command line | DVB-T in the terminal, antenna aiming mode |

Downloads: see **Releases**.

## How it works

No TV drivers are needed. The apps switch the RTL2832U into its built-in DVB-T demodulator mode in user space
(register values from the Linux `rtl2832` / `rtl28xxu` drivers), drive the tuner with librtlsdr (RTL-SDR Blog fork, V4 supported),
read the MPEG transport stream over USB and parse PAT/PMT/SDT/NIT/EIT themselves.

* macOS: libusb + FFmpeg player (deinterlacing, DVB subtitles), CoreAudio.
* Windows: same engine cross-compiled with mingw-w64, WPF interface; USB access through **WinUSB**, installed with one click (libwdi,
  the same driver Zadig installs), with the signed **UsbDk** driver as a fallback. The driver installation writes a detailed log.
* Android: no root and no driver – the dongle is opened through the Android USB host API (`libusb_wrap_sys_device`); TV playback with
  LibVLC, radio audio with AAudio.
* iPhone: the Mac acts as the receiver. RTL TV streams the selected channel as HLS (deinterlaced H.264 + AAC, hardware encoder),
  RTL Radio streams its audio; both accept remote control over the home network (Bonjour). The iPhone apps use the system player
  (VoiceOver, AirPlay, background audio).
* RTL Radio: SDR mode with its own DSP – WFM stereo + RDS decoder, AM / synchronous AM, NFM, SSB, CW, noise reduction, noise blanker,
  adaptive FM bandwidth / stereo blend / high-cut, automatic gain optimisation, wideband sweeps.

Limits of the hardware: DVB-T2, DVB-C and DVB-S cannot be received with an RTL2832U (no demodulator, and 3.2 MS/s is too narrow for
software decoding). The RTL-SDR Blog V4 tunes 0.5–1766 MHz; long wave (below 500 kHz) is practically not received. DVB-T 64-QAM 2/3
needs a signal of about 21–22 dB MER with this chip.

## Features

**RTL TV**
* Automatic scan (Europe / Australia, VHF/UHF, custom range), radio-style manual tuner (step / seek, spoken results, preview).
* Weak multiplexes stay in the list; their channels are filled in from the network tables (NIT + SDT other) of the strong ones.
  Selecting a weak multiplex keeps watching it ("DX watch") and starts playing when the signal allows.
* Antenna aiming with spoken signal quality or an aiming tone (pitch follows quality, Android). Voice aiming (Android) says
  the share of error-free packets every 2 s: it hears multipath notches that the average signal level hides, so a spot a few
  centimetres away that turns a dead multiplex into a clean picture can be found by ear.
* Weak multiplexes do not drop out: the demodulator no longer resets itself while Reed-Solomon can still correct the stream.
* Signal boost: per-multiplex receiver optimisation (tuner gain stages, image rejection, LO offset, IF filter, demodulator loops and
  interference cancellers), stored per frequency. Helps against overload; it cannot add signal the antenna does not deliver.
* FFT mode / guard interval preset learned from a strong multiplex for weak ones.
* Picture in the window or full screen, audio tracks (languages, audio description — alternate tracks are picked up as soon as they
  carry data, so the menu no longer stays greyed out on a second language), DVB subtitles, 7-day TV guide, "now on all channels",
  recording to `.ts`, favourites, rename / reorder, device report for unsupported dongles, keeps the display awake while watching.
* Timer recording from the TV guide: pick a programme and "Record this programme"; the receiver tunes and records it at its start.
* Frequency (crystal) calibration: measures the dongle's ppm error on a strong channel and applies it, or set the ppm by hand
  (on a TCXO receiver such as the RTL-SDR Blog V4 it is usually near zero).
* iPhone remote, laid out like the Mac app: picture, now/next with progress, channel list with filter, search, favourites and the
  programme on air; control everything – channels, TV guide, automatic and manual scan, gain, bias-T, signal boost, recording on
  the Mac, receiver state and device report. Full screen in landscape.

**RTL Radio**
* Tuning dial (arrows, typed frequency with Hz / kHz / MHz), seek over the whole tuning range, live spectrum.
* FM: stereo, RDS (PS, RT, PTY, PI, CT, AF), TEF6686-style IF bandwidths 56–236 kHz with automatic narrowing,
  adaptive channel equalizer against multipath (used only when it makes the audio cleaner), multipath-driven stereo blend and
  high-cut (iMS), soft mute, multipath / USN / frequency offset readings.
* AM / SSB / CW / NFM with noise reduction, noise blanker and synchronous AM.
* FM scan with station names, AM scan (LW / MW / SW), all-band station scan, spectrum scan with band identification and CSV export.
* Memories, WAV recording (macOS), gain optimiser, listening with the screen off (Android).
* iPhone remote: listen on the iPhone and control frequency, seek, mode, bandwidth, scans, memories, DSP and gain.

## Building

macOS apps (Xcode, Homebrew: `brew install libusb ffmpeg xcodegen`):

    cd app   && ./scripts/package.sh     # RTL TV    -> dist/
    cd radio && ./scripts/package.sh     # RTL Radio -> dist/

Windows (cross-built on macOS/Linux; `brew install mingw-w64 dotnet sevenzip makensis`):

    cd win && ./scripts/fetch_deps.sh && ./scripts/package.sh   # zip, portable exe, installer

Android (JDK 17, Android SDK API 36, NDK 28, CMake 3.22.1, Gradle 9) – builds RTL TV and RTL Radio:

    cd android && ./scripts/fetch_deps.sh
    # create android/keystore.properties with storeFile, storePassword, keyAlias, keyPassword of your own key
    ./scripts/build.sh

iPhone (unsigned `.ipa` files; sign them with AltStore / SideStore or your own developer account):

    cd ios && ./scripts/build_ipa.sh

Command line tool: `make` in the repository root. Experiments and measurements: `app/tests/` (DVB-T), `radio/tests/` (FM DSP).

## License

GPL-3.0-or-later (until 2026-12-21 the project was GPL-2.0-or-later). Includes librtlsdr (GPL-2.0+, RTL-SDR Blog fork),
register values from the Linux kernel drivers (GPL-2.0+), FFmpeg (LGPL/GPL), libusb (LGPL-2.1), LibVLC (LGPL-2.1, Android),
UsbDk (Apache-2.0, Windows), libwdi wdi-simple (LGPL-3.0, Windows WinUSB installer), RDS character table from redsea (MIT).
RTL Radio decoders include device decoders from rtl_433 (GPL-2.0-or-later, `vendor/rtl_433`), FAAD2 2.11.4 for DAB+ audio
(GPL-2.0-or-later, `vendor/faad2`; "Code from FAAD2 is copyright (c) Nero AG, www.nero.com") and mbelib for DMR speech
(ISC, `radio/Core/mbe`, see `COPYRIGHT-mbelib.txt`); the DMR AMBE interleave table is from DSD (ISC).
All of these licences are compatible with GPL-3.0-or-later.

TETRA speech output (optional, off by default): clear TETRA calls can be turned into audio with the
OpenACELP codec (GPL-3.0-or-later, compatible with this project's licence). To build with it, put OpenACELP
in `vendor/openacelp`, add `../vendor/openacelp/src` to the sources and `../vendor/openacelp/include` to the
header paths in `radio/project.yml`, and define `TETRA_VOICE`.
