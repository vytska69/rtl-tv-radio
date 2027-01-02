# RTL TV & RTL Radio

Two free apps for cheap **RTL-SDR** USB receivers (RTL2832U with an R820T / R828D tuner, for example the RTL-SDR Blog V3 or V4):

* **RTL TV** – watch and record digital terrestrial television (DVB-T).
* **RTL Radio** – a radio receiver for 0.5–1766 MHz: FM with RDS, AM, short wave, DAB+, air band, marine, amateur radio,
  and decoders for aircraft, ships, weather balloons, sensors and weather satellites.

Both apps are made for blind and visually impaired people first. Every control has a spoken label for VoiceOver, TalkBack,
NVDA, JAWS and Narrator, everything works from the keyboard, and important changes (station name, scan results, signal
quality) are announced. The interface is in English and Lithuanian.

Downloads are on the **Releases** page.

## Platforms

| | macOS (Apple Silicon, 14+) | Windows 10/11 x64, 11 ARM64 | Android 7+ / 8+ | iPhone (iOS 17+) |
|---|---|---|---|---|
| **RTL TV** | full app | full app | full app (Android 7+) | remote for the Mac app |
| **RTL Radio** | full app | – | full app (Android 8+) | remote for the Mac app |

* The iPhone cannot drive a USB receiver, so the iPhone apps are remotes: the Mac does the receiving and streams the picture
  or sound to the phone over the home network (found automatically with Bonjour). Everything the Mac app can do can be
  controlled from the phone.
* There is no Windows version of RTL Radio.
* `rtltv` is a small macOS command line tool for DVB-T with an antenna aiming mode (`make` in the repository root).

Only the macOS apps are tested with real hardware by the author. The Windows, Android and iPhone builds are compiled from the
same code and checked to build, but have not been tested on those devices for every release – please report problems.

## RTL TV

The same features on macOS, Windows and Android; the iPhone remote controls all of them on the Mac.

* **Scanning:** automatic scan (Europe / Australia channel plans, VHF and UHF, or your own range) and a manual tuner that
  works like a radio: step or seek, results are spoken, with a preview of the channels found.
* **Weak signals:** weak multiplexes stay in the list and their channels are filled in from the network tables of the strong
  ones. Choosing one keeps listening and starts the picture as soon as the signal allows. The demodulator no longer resets
  while error correction can still fix the stream.
* **Antenna aiming:** spoken signal quality, an aiming tone whose pitch follows the quality, and voice aiming that says the
  share of error-free packets every two seconds – it hears reflections that an average signal level hides.
* **Signal boost:** per-multiplex receiver tuning (gain stages, image rejection, LO offset, IF filter, demodulator loops),
  remembered for each frequency. It helps against overload; it cannot add signal the antenna does not deliver.
* **Watching:** window or full screen, deinterlacing, audio track choice (languages, audio description), DVB subtitles,
  favourites, rename and reorder channels, the display stays awake while watching.
* **TV guide:** 7 days, "now on all channels", programme details.
* **Recording:** record the current channel to a `.ts` file, or pick a programme in the TV guide and choose
  "Record this programme" – the receiver tunes and records it when it starts.
* **Frequency calibration:** measures the receiver's crystal error (ppm) on a strong channel and corrects it, or set the
  ppm by hand. On a receiver with a TCXO, such as the RTL-SDR Blog V4, it is usually close to zero.
* **Device report** for receivers that do not work, to help add support.

## RTL Radio

The app is organised by what you want to do, in four tabs, the same on macOS, Android and the iPhone remote:

* **Now playing** – frequency, station name and radio text, signal, tuning (step, seek, typed frequency in Hz / kHz / MHz),
  mode, bandwidth, volume, favourites and recording.
* **Explore** – everything the app can do, as a list of activities:
  * *Listen:* FM radio, AM radio, DAB+ digital radio, short wave, air traffic control, marine radio, amateur radio,
    PMR446 walkie-talkies, CB radio.
  * *Decode:* aircraft tracking (ADS-B), ships (AIS), APRS, sensors and remotes (433/868 MHz), weather balloons
    (Vaisala RS41 radiosondes), weather satellite pictures (Meteor-M LRPT).
  * *Discover:* find FM stations, find AM stations, find everything, mobile networks (which networks are on the air, by
    band and width only), spectrum analyser with a list of the strongest signals.
* **Library** – favourites and scan results, filtered as All, Favourites, FM, AM, Found, Mobile and DAB+, with search.
* **Events** – the live output of the running decoder: aircraft with heights and positions, ships, sensor readings,
  satellite pictures, or the DAB+ programme list with now-playing text.

Sound and reception:

* **FM:** stereo, RDS (station name, radio text, programme type, clock, alternative frequencies), IF bandwidths
  56–236 kHz with automatic narrowing, adaptive equaliser against multipath, stereo blend and high-cut driven by
  multipath, soft mute, and readings of multipath, noise and frequency offset.
* **AM, SSB, CW, NFM** with noise reduction, noise blanker and synchronous AM.
* **DAB+:** Band III scan, programme list, next / previous programme (also with headphone buttons), now-playing text that
  can be spoken.
* Automatic gain or a gain optimiser, bias-T for antenna amplifiers, squelch, ppm correction.
* **WAV recording** of broadcast stations only (FM, the AM broadcast bands and DAB+).
* Android keeps playing with the screen off.

### What the phones do not show

The macOS app also contains decoders for pagers, aircraft text messages (ACARS), TETRA, DMR, GSM and LTE. These carry
private communications of other people, so **the Android app and the iPhone remote do not offer them**: the Android core
refuses to start them, and the Mac does not send their output to the phone. No version of the apps decrypts anything.

## How it works

No TV or SDR drivers are needed on macOS and Android, and no root on Android.

* **DVB-T:** the RTL2832U has a DVB-T demodulator built in. The apps switch it on from user space (register values from
  the Linux `rtl2832` / `rtl28xxu` drivers), drive the tuner with librtlsdr (RTL-SDR Blog fork, V4 supported), read the
  MPEG transport stream over USB and parse the channel and guide tables (PAT, PMT, SDT, NIT, EIT) themselves.
  Playback uses FFmpeg on macOS and Windows and LibVLC on Android.
* **Radio:** the receiver runs in SDR mode and all signal processing is done by the apps' own C core (`radio/Core`),
  shared by macOS and Android.
* **Windows:** the same TV engine cross-compiled with mingw-w64 and a WPF interface. USB access uses WinUSB, installed with
  one click (libwdi, the same driver Zadig installs), with the signed UsbDk driver as a fallback on x64.
* **Android:** the receiver is opened through the Android USB host API (`libusb_wrap_sys_device`); radio audio uses AAudio.
* **iPhone:** RTL TV on the Mac streams the selected channel as HLS (H.264 + AAC, hardware encoder), RTL Radio streams its
  sound; both accept remote control over HTTP. Turn on "Allow watching / listening on iPhone" in the Mac app's settings.
  The iPhone apps use the system player, so VoiceOver, AirPlay, background audio and lock screen controls work.

Hardware limits: DVB-T2, DVB-C and DVB-S cannot be received with an RTL2832U. The RTL-SDR Blog V4 tunes 0.5–1766 MHz;
long wave below 500 kHz is practically not received. DVB-T 64-QAM 2/3 needs a fairly strong signal (about 21–22 dB MER).

## Installing

* **macOS:** open the `.dmg` and drag the app to Applications.
* **Windows:** run the installer or the portable `.exe` (on a Windows on ARM computer the files with `arm64` in the name); the first start offers to install the USB driver.
* **Android:** install the `.apk` (allow installing from this source), plug in the receiver with a USB OTG adapter and allow
  access when asked.
* **iPhone:** the `.ipa` files are unsigned; install them with AltStore, SideStore or your own developer account.

## Building

macOS apps (Xcode, and `brew install libusb ffmpeg xcodegen`):

    cd app   && ./scripts/package.sh     # RTL TV    -> dist/
    cd radio && ./scripts/package.sh     # RTL Radio -> dist/

Windows, cross-built on macOS or Linux (`brew install mingw-w64 dotnet sevenzip makensis`):

    cd win && ./scripts/fetch_deps.sh && ./scripts/package.sh   # zip, portable exe, installer

Windows on ARM64 needs [llvm-mingw](https://github.com/mstorsjo/llvm-mingw) in `PATH` in place of mingw-w64:

    cd win && ./scripts/fetch_deps.sh arm64 && ./scripts/package.sh arm64

`.github/workflows/windows.yml` builds both on GitHub and tries the ARM64 build on a Windows 11 ARM64 machine.

Android (JDK 17, Android SDK API 36, NDK 28, CMake 3.22.1, Gradle 9), builds RTL TV and RTL Radio:

    cd android && ./scripts/fetch_deps.sh
    # create android/keystore.properties with storeFile, storePassword, keyAlias and keyPassword of your own key
    ./scripts/build.sh

iPhone (unsigned `.ipa` files):

    cd ios && ./scripts/build_ipa.sh

Version numbers come from the projects (`project.yml`, the `.csproj`, `build.gradle`), so the packages are named after them.
Experiments and measurements are in `app/tests/` (DVB-T) and `radio/tests/` (FM signal processing).

## Licence

GPL-3.0-or-later (until 2026-12-21 the project was GPL-2.0-or-later).

Included third-party code: librtlsdr (GPL-2.0-or-later, RTL-SDR Blog fork), register values from the Linux kernel drivers
(GPL-2.0-or-later), FFmpeg (LGPL / GPL), libusb (LGPL-2.1), LibVLC (LGPL-2.1, Android), UsbDk (Apache-2.0, Windows),
libwdi wdi-simple (LGPL-3.0, Windows driver installer), the RDS character table from redsea (MIT), device decoders from
rtl_433 (GPL-2.0-or-later, `vendor/rtl_433`), FAAD2 2.11.4 for DAB+ audio (GPL-2.0-or-later, `vendor/faad2`; "Code from
FAAD2 is copyright (c) Nero AG, www.nero.com"), and mbelib (ISC, `radio/Core/mbe`, see `COPYRIGHT-mbelib.txt`) with the
AMBE interleave table from DSD (ISC). All of these licences are compatible with GPL-3.0-or-later.
