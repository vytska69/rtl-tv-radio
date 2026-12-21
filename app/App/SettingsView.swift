import SwiftUI
import AppKit

struct SettingsView: View {
    var body: some View {
        TabView {
            GeneralSettings().tabItem { Label(tr("General"), systemImage: "gearshape") }
            ReceiverSettings().tabItem { Label(tr("Receiver"), systemImage: "antenna.radiowaves.left.and.right") }
        }
        .frame(width: 560, height: 380)
    }
}

struct GeneralSettings: View {
    @EnvironmentObject var engine: TVEngine
    @AppStorage("language") private var language = "system"
    @AppStorage("announce") private var announce = true
    @AppStorage("startLast") private var startLast = true
    @AppStorage("audioLanguage") private var audioLanguage = L10n.isLithuanian ? "lit" : "eng"
    @AppStorage("subtitlesDefault") private var subtitles = false
    @AppStorage("deinterlace") private var deinterlace = true
    @AppStorage("recordingsPath") private var recordingsPath = ""

    var body: some View {
        Form {
            Picker(tr("Language"), selection: $language) {
                Text(tr("System")).tag("system")
                Text("English").tag("en")
                Text("Lietuvių").tag("lt")
            }
            Toggle(tr("Announce channel changes with VoiceOver"), isOn: $announce)
            Toggle(tr("Start with the last watched channel"), isOn: $startLast)
            TextField(tr("Preferred audio language (ISO 639-2, e.g. lit, eng)"), text: $audioLanguage)
            Toggle(tr("Show subtitles by default"), isOn: $subtitles)
            Toggle(tr("Read screen text automatically"), isOn: $engine.autoReadText)
                .help(tr("Reads new text that appears in the picture (adverts, captions, subtitles). Read it on demand with Command-E."))
            Toggle(tr("Deinterlace (smoother motion)"), isOn: $deinterlace)
                .onChange(of: deinterlace) { _, v in engine.setDeinterlace(v) }
            HStack {
                Text(tr("Recordings folder"))
                Spacer()
                Text(engine.recordingsFolder.path).lineLimit(1).truncationMode(.middle).foregroundStyle(.secondary)
                Button(tr("Choose…")) {
                    let p = NSOpenPanel()
                    p.canChooseDirectories = true
                    p.canChooseFiles = false
                    p.canCreateDirectories = true
                    if p.runModal() == .OK, let u = p.url { recordingsPath = u.path }
                }
            }
            Text(tr("Recordings are saved as .ts files and can be played with VLC or IINA.")).font(.caption).foregroundStyle(.secondary)
        }
        .padding()
    }
}

struct ReceiverSettings: View {
    @EnvironmentObject var engine: TVEngine
    @AppStorage("deviceIndex") private var deviceIndex = 0
    @AppStorage("gainAuto") private var gainAuto = true
    @AppStorage("autoBoost") private var autoBoost = false
    @AppStorage("shareEnabled") private var shareEnabled = false
    @AppStorage("gainDB") private var gainDB = 40.2
    @AppStorage("biasTee") private var biasTee = false

    var body: some View {
        Form {
            HStack {
                Picker(tr("Device"), selection: $deviceIndex) {
                    if engine.devices.isEmpty { Text("–").tag(0) }
                    ForEach(engine.devices.indices, id: \.self) { i in
                        let d = engine.devices[i]
                        Text("\(cString(d.product).isEmpty ? cString(d.name) : cString(d.product)) \(cString(d.serial))").tag(i)
                    }
                }
                Button(tr("Refresh")) { engine.refreshDevices() }
                Button(tr("Reconnect")) { engine.openDevice() }
            }
            Toggle(tr("Boost weak channels automatically"), isOn: $autoBoost)
            Toggle(tr("Allow watching on iPhone (home network)"), isOn: $shareEnabled)
                .onChange(of: shareEnabled) { _, v in engine.setSharing(v) }
            Text(ShareServer.ffmpegPath == nil ? tr("Needs ffmpeg (brew install ffmpeg).") : trf("Server port %d. Open the RTL TV app on the iPhone; it finds this Mac by itself.", Int(ShareServer.port)))
                .foregroundStyle(.secondary).font(.caption)
            Toggle(tr("Automatic gain"), isOn: $gainAuto)
                .onChange(of: gainAuto) { _, _ in engine.applyGain() }
            HStack {
                Slider(value: $gainDB, in: 0...49.6, step: 0.1) { Text(tr("Gain")) }
                    .onChange(of: gainDB) { _, _ in engine.applyGain() }
                Text(String(format: "%.1f dB", gainDB)).monospacedDigit().frame(width: 64)
            }
            .disabled(gainAuto)
            .accessibilityElement(children: .contain)
            Toggle(tr("Antenna power (bias-tee, 4.5 V)"), isOn: $biasTee)
                .onChange(of: biasTee) { _, _ in engine.applyBias() }
            Text(tr("Only for active antennas or amplifiers. Never with a DC-shorted antenna.")).font(.caption).foregroundStyle(.secondary)
            Divider()
            HStack {
                Text(tr("Frequency correction"))
                Spacer()
                Stepper(value: Binding(get: { engine.ppm }, set: { engine.setPPM($0) }), in: -200...200) {
                    Text("\(engine.ppm) ppm").monospacedDigit()
                }
                .accessibilityLabel(tr("Frequency correction (ppm)"))
                .accessibilityValue("\(engine.ppm)")
                if engine.calibrating {
                    ProgressView(value: Double(engine.calibrateProgress), total: 100).frame(width: 80)
                    Button(tr("Cancel")) { engine.cancelCalibrate() }
                } else {
                    Button(tr("Calibrate")) { engine.calibratePPM() }
                        .disabled(engine.current == nil || engine.deviceState != .ready)
                }
            }
            Text(tr("Corrects the dongle's crystal error. Tune to a strong channel, then Calibrate. On a TCXO receiver (e.g. RTL-SDR Blog V4) this is usually near zero.")).font(.caption).foregroundStyle(.secondary)
            Button(tr("Copy device report")) { engine.makeDeviceReport() }
            Text(tr("Send this report so support for your receiver can be added.")).font(.caption).foregroundStyle(.secondary)
            Divider()
            SignalMeter(signal: engine.signal)
        }
        .padding()
        .onAppear { engine.refreshDevices() }
    }
}
