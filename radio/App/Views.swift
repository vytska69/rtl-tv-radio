import SwiftUI
import AppKit

/// Pages of the app. Raw values are stored (AppStorage "section"); old values keep working.
enum Page: String, CaseIterable, Identifiable {
    case listen, bands, memories
    case adsb, ais, pocsag, acars, aprs, ism, tetra, meteor
    case fm, am, allband, spectrum
    var id: String { rawValue }
    var label: String {
        switch self {
        case .listen: return tr("Receiver")
        case .bands: return tr("Bands")
        case .memories: return tr("Memories")
        case .adsb: return tr("Aircraft (ADS-B)")
        case .ais: return tr("Ships (AIS)")
        case .pocsag: return tr("Pagers (POCSAG, FLEX)")
        case .acars: return tr("Aircraft messages (ACARS)")
        case .aprs: return tr("APRS")
        case .ism: return tr("Sensors and remotes (433 MHz)")
        case .tetra: return tr("TETRA networks")
        case .meteor: return tr("Weather satellite (Meteor)")
        case .fm: return tr("FM stations")
        case .am: return tr("AM stations")
        case .allband: return tr("All-band scan")
        case .spectrum: return tr("Spectrum scan")
        }
    }
    var icon: String {
        switch self {
        case .listen: return "dial.medium"
        case .bands: return "square.stack.3d.up"
        case .memories: return "star"
        case .adsb: return "airplane"
        case .ais: return "ferry"
        case .pocsag: return "message"
        case .acars: return "text.bubble"
        case .aprs: return "location"
        case .ism: return "thermometer.medium"
        case .tetra: return "antenna.radiowaves.left.and.right.circle"
        case .meteor: return "globe.europe.africa"
        case .fm: return "radio"
        case .am: return "antenna.radiowaves.left.and.right"
        case .allband: return "list.bullet.rectangle"
        case .spectrum: return "waveform.path.ecg"
        }
    }
    /// The decoder this page runs, if any.
    var decoder: Mode? {
        switch self {
        case .adsb: return .adsb
        case .ais: return .ais
        case .pocsag: return .pocsag
        case .acars: return .acars
        case .aprs: return .aprs
        case .ism: return .ism
        case .tetra: return .tetra
        case .meteor: return .lrpt
        default: return nil
        }
    }
    static let receiver: [Page] = [.listen, .bands, .memories]
    static let decoders: [Page] = [.adsb, .ais, .pocsag, .acars, .aprs, .ism, .tetra, .meteor]
    static let scanning: [Page] = [.fm, .am, .allband, .spectrum]
}

struct ContentView: View {
    @EnvironmentObject var r: RadioEngine
    @AppStorage("section") private var section: Page = .listen

    var body: some View {
        NavigationSplitView {
            List(selection: Binding(get: { section }, set: { if let s = $0 { section = s } })) {
                Section(tr("Receiver")) { ForEach(Page.receiver) { row($0) } }
                Section(tr("Decoders")) { ForEach(Page.decoders) { row($0) } }
                Section(tr("Scanning")) { ForEach(Page.scanning) { row($0) } }
            }
            .navigationSplitViewColumnWidth(min: 200, ideal: 230)
        } detail: {
            VStack(spacing: 0) {
                if r.deviceState != .ready { deviceMessage }
                else {
                    switch section {
                    case .listen: ListenView()
                    case .bands: BandsView(section: $section)
                    case .memories: MemoriesView(section: $section)
                    case .adsb, .ais, .pocsag, .acars, .aprs, .ism, .tetra, .meteor: DecoderPage(page: section)
                    case .allband: AllBandView(section: $section)
                    case .fm: FMView(section: $section)
                    case .am: AMView(section: $section)
                    case .spectrum: SpectrumScanView(section: $section)
                    }
                }
                HStack {
                    ProgressView(value: r.busy ? r.progress : 0).frame(width: 220)
                        .accessibilityLabel(r.busyText)
                        .accessibilityValue("\(Int(r.progress * 100)) %")
                    Text(r.busy ? r.busyText : " ").accessibilityHidden(true)
                    Spacer()
                    Button(tr("Stop")) { r.cancelBusy() }.disabled(!r.busy)
                }
                .padding(10)
                .background(.bar)
                .opacity(r.busy ? 1 : 0)
                .accessibilityHidden(!r.busy)
                .frame(height: r.busy ? nil : 0)
                .clipped()
                StatusBar()
            }
        }
        .navigationTitle(tr("RTL Radio"))
        .onAppear { syncDecoder(section) }
        .onChange(of: section) { _, p in syncDecoder(p) }
        .onChange(of: r.deviceState) { _, st in if st == .ready { syncDecoder(section) } }
    }

    private func row(_ p: Page) -> some View {
        Label(p.label, systemImage: p.icon).tag(p)
    }

    /// Decoder pages run their decoder; every other page listens (back to the previous station).
    private func syncDecoder(_ p: Page) {
        if let m = p.decoder { r.enterDecoder(m) }
        else if r.mode.isDecoder && p != .memories { r.leaveDecoder() }
    }

    @ViewBuilder var deviceMessage: some View {
        VStack(spacing: 12) {
            Spacer()
            switch r.deviceState {
            case .connecting: ProgressView()
            case .noDevice:
                Text(tr("No device")).font(.title2.bold())
                Text(tr("Connect the RTL-SDR and press Retry.")).foregroundStyle(.secondary)
                Button(tr("Retry")) { r.open() }
            case .busy:
                Text(tr("No device")).font(.title2.bold())
                Text(tr("The receiver is used by another program (for example RTL TV). Close it and press Retry.")).foregroundStyle(.secondary)
                Button(tr("Retry")) { r.open() }
            case .lost:
                Text(tr("The receiver was disconnected.")).font(.title2.bold())
                Button(tr("Retry")) { r.open() }
            case .ready: EmptyView()
            }
            Spacer()
        }
        .frame(maxWidth: .infinity)
        .padding()
    }
}

/// Always visible: frequency, station and signal, volume.
struct StatusBar: View {
    @EnvironmentObject var r: RadioEngine

    var body: some View {
        HStack(spacing: 12) {
            Text(formatFreq(r.freq)).font(.headline.monospacedDigit())
            Text(r.mode.label).foregroundStyle(.secondary)
            LivePS(live: r.live, wfm: r.mode == .wfm)
            LiveSignalMeter(live: r.live)
            Spacer()
            Label(tr("Record"), systemImage: "record.circle").foregroundStyle(.red)
                .opacity(r.recordingURL != nil ? 1 : 0)
                .accessibilityHidden(r.recordingURL == nil)
            Button { r.muted.toggle() } label: { Image(systemName: r.muted ? "speaker.slash.fill" : "speaker.wave.2.fill") }
                .buttonStyle(.borderless)
                .accessibilityLabel(r.muted ? tr("Unmute") : tr("Mute"))
            Slider(value: $r.volume, in: 0...1).frame(width: 110)
                .accessibilityLabel(tr("Volume")).accessibilityValue("\(Int(r.volume * 100)) %")
        }
        .padding(.horizontal, 14).padding(.vertical, 8)
        .background(.bar)
    }
}

struct SignalMeterView: View {
    let status: RadioStatus
    var body: some View {
        let bars = status.snr < 6 ? 0 : status.snr < 15 ? 1 : status.snr < 25 ? 2 : status.snr < 35 ? 3 : 4
        HStack(spacing: 4) {
            Image(systemName: "cellularbars", variableValue: Double(bars) / 4)
            Text(String(format: "%.0f dB", status.snr)).monospacedDigit()
            Text(tr("Stereo")).font(.caption.bold()).padding(.horizontal, 4).background(.quaternary, in: Capsule())
                .opacity(status.stereo ? 1 : 0)
            Image(systemName: "exclamationmark.triangle.fill").foregroundStyle(.orange).help(tr("Overload – lower the gain"))
                .opacity(status.overload ? 1 : 0)
        }
        .accessibilityElement(children: .ignore)
        .accessibilityLabel(tr("Signal"))
        .accessibilityValue("\(String(format: "%.0f", status.snr)) dB\(status.stereo ? ", " + tr("stereo") : "")\(status.overload ? ", " + tr("Overload – lower the gain") : "")")
    }
}

// MARK: - Listen

struct ListenView: View {
    @EnvironmentObject var r: RadioEngine
    @State private var entry = ""
    @FocusState private var dialFocus: Bool
    @FocusState private var entryFocus: Bool
    @AppStorage("freqUnit") private var unit = "auto"

    static let steps = [100, 500, 1_000, 5_000, 9_000, 10_000, 12_500, 25_000, 50_000, 100_000, 200_000, 1_000_000]

    var body: some View {
        ScrollView {
            VStack(alignment: .leading, spacing: 14) {
                dial
                HStack {
                    TextField(tr("e.g. 96.2 or 1413k"), text: $entry)
                        .textFieldStyle(.roundedBorder)
                        .frame(width: 200)
                        .focused($entryFocus)
                        .onSubmit { if let f = parseFreq(entry, unit: unit) { r.tuneSmart(f); entry = ""; dialFocus = true } }
                        .accessibilityLabel(tr("Enter frequency"))
                    Picker(tr("Unit"), selection: $unit) {
                        Text(tr("Auto")).tag("auto")
                        Text("Hz").tag("Hz")
                        Text("kHz").tag("kHz")
                        Text("MHz").tag("MHz")
                    }
                    .pickerStyle(.menu).fixedSize()
                    Picker(tr("Mode"), selection: Binding(get: { r.mode }, set: { r.setMode($0) })) {
                        ForEach(Mode.allCases.filter { !$0.isDecoder }) { Text($0.label).tag($0) }
                    }
                    .pickerStyle(.menu).fixedSize()
                    Picker(tr("Bandwidth"), selection: Binding(get: { r.bandwidth }, set: { r.setBandwidth($0) })) {
                        ForEach(r.mode.bandwidths, id: \.self) { Text(formatBW($0)).tag($0) }
                    }
                    .fixedSize()
                    Picker(tr("Step"), selection: Binding(get: { r.step }, set: { r.setStep($0) })) {
                        ForEach(Self.steps, id: \.self) { Text(formatBW($0)).tag($0) }
                    }
                    .fixedSize()
                }
                HStack(spacing: 16) {
                    Button(tr("Save to memories")) { r.saveMemory() }
                    Button(r.recordingURL == nil ? tr("Record") : tr("Stop recording")) { r.toggleRecording() }
                    if r.mode == .wfm { Toggle(tr("Stereo"), isOn: $r.stereoOn) }
                    if r.mode != .wfm {
                        HStack {
                            Text(tr("Squelch"))
                            Slider(value: $r.squelch, in: 0...40, step: 1).frame(width: 140)
                                .accessibilityLabel(tr("Squelch"))
                                .accessibilityValue(r.squelch == 0 ? tr("Off") : "\(Int(r.squelch)) dB")
                            Text(r.squelch == 0 ? tr("Off") : "\(Int(r.squelch)) dB").monospacedDigit().frame(width: 50)
                        }
                    }
                }
                DSPPanel()
                if r.freq < 500_000 {
                    Label(tr("Below 500 kHz the RTL-SDR Blog V4 is less sensitive (its HF input is specified from 500 kHz). Strong long-wave stations need a long wire antenna, 10 m or more, outdoors if possible."), systemImage: "exclamationmark.triangle")
                        .foregroundStyle(.orange)
                }
                if r.mode == .wfm { RDSPanel(live: r.live) }
                if !r.mode.isDecoder {
                    LiveSpectrum(live: r.live)
                        .frame(height: 170)
                        .onAppear { r.live.spectrumVisible = true }
                        .onDisappear { r.live.spectrumVisible = false }
                }
                Text(tr("Range of this receiver: 0.1–1766 MHz (below 0.5 MHz reduced sensitivity)."))
                    .font(.caption).foregroundStyle(.secondary)
            }
            .padding()
        }
        .onAppear { dialFocus = true }
    }

    var dial: some View {
        HStack(spacing: 14) {
            Button { r.seek(-1) } label: { Image(systemName: "backward.end.alt.fill").font(.title2) }
                .help(tr("Seek down")).accessibilityLabel(tr("Seek down"))
            Button { r.stepBy(-1) } label: { Image(systemName: "chevron.left").font(.title2) }
                .help(tr("Step down")).accessibilityLabel(tr("Step down"))
            VStack(spacing: 2) {
                Text(formatFreq(r.freq)).font(.system(size: 44, weight: .semibold, design: .rounded).monospacedDigit())
                Text(BandPlan.lookup(Double(r.freq)).0 + " · " + r.mode.label + " · " + formatBW(r.bandwidth))
                    .font(.callout).foregroundStyle(.secondary)
            }
            .frame(maxWidth: .infinity)
            .padding(.vertical, 8)
            .background(.quaternary.opacity(0.4), in: RoundedRectangle(cornerRadius: 12))
            .focusable()
            .focused($dialFocus)
            .onKeyPress { press in
                switch press.key {
                case .leftArrow: press.modifiers.contains(.option) ? r.seek(-1) : r.stepBy(-1); return .handled
                case .rightArrow: press.modifiers.contains(.option) ? r.seek(1) : r.stepBy(1); return .handled
                case .upArrow: r.seek(1); return .handled
                case .downArrow: r.seek(-1); return .handled
                default:
                    if let ch = press.characters.first, ch.isNumber || ch == "." {
                        entry = String(ch); entryFocus = true; return .handled
                    }
                    return .ignored
                }
            }
            .accessibilityElement(children: .ignore)
            .accessibilityLabel(tr("Frequency"))
            .accessibilityValue(formatFreq(r.freq) + ", " + r.mode.label)
            .accessibilityAdjustableAction { d in
                if d == .increment { r.stepBy(1) } else if d == .decrement { r.stepBy(-1) }
            }
            Button { r.stepBy(1) } label: { Image(systemName: "chevron.right").font(.title2) }
                .help(tr("Step up")).accessibilityLabel(tr("Step up"))
            Button { r.seek(1) } label: { Image(systemName: "forward.end.alt.fill").font(.title2) }
                .help(tr("Seek up")).accessibilityLabel(tr("Seek up"))
        }
        .buttonStyle(.borderless)
        .disabled(r.busy)
    }
}

struct DSPPanel: View {
    @EnvironmentObject var r: RadioEngine
    var body: some View {
        VStack(alignment: .leading, spacing: 8) {
            HStack(spacing: 18) {
                Button(tr("Optimize gain")) { r.optimizeGain() }
                    .disabled(r.busy)
                    .help(tr("Finds the gain with the best signal-to-noise for this station (less intermodulation)."))
                if r.mode == .wfm {
                    Toggle(tr("Adaptive FM (bandwidth, stereo blend, high-cut)"), isOn: $r.adaptiveFM)
                    LiveBandwidth(live: r.live)
                        .opacity(r.adaptiveFM && r.bandwidth >= 190_000 ? 1 : 0)
                        .accessibilityHidden(!(r.adaptiveFM && r.bandwidth >= 190_000))
                    Toggle(tr("EQ (multipath equalizer)"), isOn: $r.fmEQ)
                        .help(tr("Adaptive channel equalizer: cancels echoes (multipath). Used only when it makes the sound cleaner."))
                    Toggle(tr("iMS (multipath suppression)"), isOn: $r.fmIMS)
                        .help(tr("With multipath, blends to mono and cuts treble, like the TEF6686 iMS."))
                    Toggle(tr("Soft mute"), isOn: $r.softMute)
                    LiveFMQuality(live: r.live)
                } else {
                    Picker(tr("Noise reduction"), selection: $r.nrLevel) {
                        Text(tr("Off")).tag(0); Text(tr("Low")).tag(1); Text(tr("Medium")).tag(2); Text(tr("High")).tag(3)
                    }
                    .fixedSize()
                    Toggle(tr("Noise blanker"), isOn: $r.noiseBlanker)
                    if r.mode != .nfm {
                        Toggle(tr("Whistle filter (auto notch)"), isOn: $r.autoNotch)
                            .help(tr("Removes steady tones such as heterodyne whistles. Speech passes."))
                    }
                    if r.mode == .am {
                        Toggle(tr("Synchronous AM"), isOn: $r.syncAM)
                        if r.syncAM {
                            Picker(tr("Sideband"), selection: $r.amSideband) {
                                Text(tr("Both")).tag(0); Text(tr("Upper")).tag(1); Text(tr("Lower")).tag(2)
                            }
                            .fixedSize()
                            .help(tr("If a whistle or a neighbouring station is on one side, listen to the other sideband."))
                        }
                    }
                }
            }
        }
        .padding(10)
        .frame(maxWidth: .infinity, alignment: .leading)
        .background(.quaternary.opacity(0.25), in: RoundedRectangle(cornerRadius: 10))
        .accessibilityElement(children: .contain)
    }
}

struct RDSPanel: View {
    @ObservedObject var live: LiveModel
    var body: some View {
        let d = live.rds
        let name = d.ps.isEmpty ? d.psPartial : d.ps
        let placeholder = live.status.snr > 20 ? tr("Searching RDS…") : tr("No RDS")
        VStack(alignment: .leading, spacing: 6) {
            HStack(alignment: .firstTextBaseline) {
                Text(name.isEmpty ? placeholder : name)
                    .font(name.isEmpty ? .body : .system(size: 30, weight: .bold, design: .monospaced))
                    .foregroundStyle(name.isEmpty ? .secondary : .primary)
                    .accessibilityLabel(tr("Station name") + ": " + (name.isEmpty ? placeholder : name))
                Text(d.pty > 0 ? ptyName(d.pty) : "").foregroundStyle(.secondary)
                    .accessibilityLabel(tr("Programme type") + ": " + (d.pty > 0 ? ptyName(d.pty) : "–"))
                Spacer()
                Text(d.hasPI ? String(format: "PI %04X", d.pi) : "").font(.caption.monospaced()).foregroundStyle(.secondary)
                    .accessibilityHidden(true)
                Text(d.tp ? (d.ta ? "TA" : "TP") : "").font(.caption.bold()).accessibilityHidden(!d.tp)
                    .accessibilityLabel(tr("Traffic"))
            }
            Text(d.rt.isEmpty ? " " : d.rt).font(.title3).textSelection(.enabled)
                .accessibilityLabel(tr("Radio text") + ": " + (d.rt.isEmpty ? "–" : d.rt))
            Text((d.clock.isEmpty ? "" : tr("Clock") + ": " + d.clock + "   ")
                 + (d.af.isEmpty ? "" : tr("Alternative frequencies") + ": " + d.af.prefix(12).map { String(format: "%.1f", Double($0) / 1000) }.joined(separator: ", ")))
                .font(.caption).foregroundStyle(.secondary).lineLimit(2)
                .accessibilityHidden(d.clock.isEmpty && d.af.isEmpty)
        }
        .padding(12)
        .frame(maxWidth: .infinity, alignment: .leading)
        .background(.quaternary.opacity(0.35), in: RoundedRectangle(cornerRadius: 10))
        .accessibilityElement(children: .contain)
    }
}

/// Live output of a digital decoder: aircraft (ADS-B), ships (AIS) or a pager message log (POCSAG).
struct DecodePanel: View {
    @EnvironmentObject var r: RadioEngine
    var body: some View {
        VStack(alignment: .leading, spacing: 8) {
            switch r.mode {
            case .adsb: aircraftView
            case .ais: shipsView
            case .pocsag, .acars, .aprs, .tetra: messagesView
            case .lrpt: satelliteView; messagesView
            case .ism: sensorsView; messagesView
            default: EmptyView()
            }
        }
    }

    private var aircraftView: some View {
        VStack(alignment: .leading, spacing: 8) {
            Text(tr("Aircraft (ADS-B, 1090 MHz)")).font(.headline)
            if r.aircraft.isEmpty {
                Text(tr("Listening… aircraft appear as they transmit. A 1090 MHz antenna with a clear view of the sky helps a lot."))
                    .foregroundStyle(.secondary)
            } else {
                Text("\(r.aircraft.count) " + tr("aircraft")).foregroundStyle(.secondary)
                Table(r.aircraft) {
                    TableColumn(tr("Flight")) { Text($0.flight.isEmpty ? $0.hex : $0.flight).bold() }.width(90)
                    TableColumn(tr("ICAO")) { Text($0.hex).monospaced() }.width(70)
                    TableColumn(tr("Altitude")) { Text($0.altitude > 0 ? "\($0.altitude) ft" : "–").monospacedDigit() }.width(80)
                    TableColumn(tr("Speed")) { Text($0.speed > 0 ? "\($0.speed) kt" : "–").monospacedDigit() }.width(70)
                    TableColumn(tr("Track")) { Text($0.speed > 0 ? "\($0.track)°" : "–").monospacedDigit() }.width(60)
                    TableColumn(tr("Position")) { Text($0.hasPos ? String(format: "%.3f, %.3f", $0.lat, $0.lon) : "–").monospacedDigit() }
                }
                .frame(minHeight: 220)
            }
        }
    }

    private var shipsView: some View {
        VStack(alignment: .leading, spacing: 8) {
            Text(tr("Ships (AIS, 162 MHz)")).font(.headline)
            if r.ships.isEmpty {
                Text(tr("Listening… ships appear as they transmit. Needs a VHF marine antenna and line of sight to the water."))
                    .foregroundStyle(.secondary)
            } else {
                Text("\(r.ships.count) " + tr("ships")).foregroundStyle(.secondary)
                Table(r.ships) {
                    TableColumn(tr("Name")) { Text($0.name.isEmpty ? "—" : $0.name).bold() }.width(120)
                    TableColumn("MMSI") { Text(String($0.mmsi)).monospacedDigit() }.width(100)
                    TableColumn(tr("Speed")) { Text($0.speed >= 0 ? String(format: "%.1f kn", $0.speed) : "–").monospacedDigit() }.width(70)
                    TableColumn(tr("Course")) { Text($0.course >= 0 ? String(format: "%.0f°", $0.course) : "–").monospacedDigit() }.width(60)
                    TableColumn(tr("Position")) { Text($0.hasPos ? String(format: "%.4f, %.4f", $0.lat, $0.lon) : "–").monospacedDigit() }
                }
                .frame(minHeight: 220)
            }
        }
    }

    private var sensorsView: some View {
        VStack(alignment: .leading, spacing: 8) {
            Text(tr("Sensors (433/868 MHz)")).font(.headline)
            if r.sensors.isEmpty {
                Text(tr("No thermometers heard yet. Most send every 30–60 seconds.")).foregroundStyle(.secondary)
            } else {
                Table(r.sensors) {
                    TableColumn(tr("Device")) { Text($0.name).bold() }.width(140)
                    TableColumn(tr("Temperature")) { Text($0.temp.map { String(format: "%.1f °C", $0) } ?? "–").monospacedDigit() }.width(100)
                    TableColumn(tr("Humidity")) { Text($0.humidity.map { "\($0) %" } ?? "–").monospacedDigit() }.width(80)
                    TableColumn(tr("Last heard")) { Text($0.updated, style: .time) }
                }
                .frame(minHeight: 140)
            }
        }
    }

    private var logTitle: String {
        switch r.mode {
        case .ism: return tr("Devices heard (ISM)")
        case .acars: return tr("Aircraft messages (ACARS)")
        case .aprs: return tr("Packet radio (APRS)")
        case .tetra: return tr("TETRA base stations")
        case .lrpt: return tr("Satellite signal")
        default: return tr("Pager messages (POCSAG, FLEX)")
        }
    }

    private var logHint: String {
        switch r.mode {
        case .acars: return tr("Europe: 131.525 and 131.725 MHz. Messages appear newest first.")
        case .aprs: return tr("Europe: 144.800 MHz. Stations, positions and messages appear newest first.")
        case .ism: return tr("433.92 MHz: remotes, door and motion sensors, thermometers. Unknown devices are shown with their raw code and timing. 868 MHz devices: tune to 868.3 MHz.")
        case .lrpt: return tr("Status of the satellite signal, updated every 30 seconds while the satellite is above the horizon.")
        case .tetra: return tr("Tune to a TETRA carrier (380 to 400 MHz in Europe). Network codes, location area and services are shown when a base station is heard.")
        default: return tr("Tune to a known pager channel (varies by country). Messages appear newest first.")
        }
    }

    private var satelliteView: some View {
        VStack(alignment: .leading, spacing: 8) {
            Text(tr("Pictures")).font(.headline)
            if r.satImages.isEmpty {
                Text(tr("No picture yet. Meteor-M passes over a few times a day; a pass lasts about 12 minutes. An antenna for 137 MHz (V-dipole or QFH) outdoors works best.")).foregroundStyle(.secondary)
            } else {
                ForEach(r.satImages) { im in
                    HStack {
                        Text("\(im.name): " + String(format: tr("%d lines"), im.rows / 8))
                        Spacer()
                        if let u = im.url {
                            Button(tr("Open")) { NSWorkspace.shared.open(u) }
                            Button(tr("Show in Finder")) { NSWorkspace.shared.activateFileViewerSelecting([u]) }
                        }
                    }
                    .accessibilityElement(children: .combine)
                }
                Button(tr("Save pictures now")) { r.saveSatelliteNow() }
            }
        }
    }

    private var messagesView: some View {
        VStack(alignment: .leading, spacing: 8) {
            Text(logTitle).font(.headline)
            Text(logHint).font(.caption).foregroundStyle(.secondary)
            if r.messages.isEmpty {
                Text(tr("Listening…")).foregroundStyle(.secondary)
            } else {
                Table(r.messages) {
                    TableColumn(r.mode == .pocsag ? tr("Address") : tr("From")) { Text($0.tag).monospaced() }.width(100)
                    TableColumn(tr("Message")) { Text($0.text) }
                }
                .frame(minHeight: 240)
            }
        }
    }
}

struct LiveSpectrum: View {
    @EnvironmentObject var r: RadioEngine
    @ObservedObject var live: LiveModel
    var body: some View {
        GeometryReader { geo in
            Canvas { ctx, size in
                let sp = live.spectrum
                guard sp.count > 1 else { return }
                let lo: Float = -110, hi: Float = -20
                var path = Path()
                for (i, v) in sp.enumerated() {
                    let x = CGFloat(i) / CGFloat(sp.count - 1) * size.width
                    let y = size.height * CGFloat(1 - (min(max(v, lo), hi) - lo) / (hi - lo))
                    if i == 0 { path.move(to: CGPoint(x: x, y: y)) } else { path.addLine(to: CGPoint(x: x, y: y)) }
                }
                var fill = path
                fill.addLine(to: CGPoint(x: size.width, y: size.height))
                fill.addLine(to: CGPoint(x: 0, y: size.height))
                ctx.fill(fill, with: .color(.accentColor.opacity(0.18)))
                ctx.stroke(path, with: .color(.accentColor), lineWidth: 1.2)
                // channel marker
                let bwFrac = CGFloat(r.bandwidth) / 1_920_000 * size.width
                ctx.fill(Path(CGRect(x: size.width / 2 - bwFrac / 2, y: 0, width: max(bwFrac, 1), height: size.height)), with: .color(.orange.opacity(0.18)))
                ctx.stroke(Path { p in p.move(to: CGPoint(x: size.width / 2, y: 0)); p.addLine(to: CGPoint(x: size.width / 2, y: size.height)) },
                           with: .color(.orange), lineWidth: 1)
                // scale
                for k in stride(from: -0.8, through: 0.8, by: 0.4) {
                    let x = size.width / 2 + CGFloat(k / 1.92) * size.width
                    let f = Double(r.freq) + k * 1e6
                    ctx.draw(Text(formatFreq(UInt32(max(f, 0)))).font(.system(size: 9)).foregroundStyle(.secondary), at: CGPoint(x: x, y: size.height - 6))
                }
            }
            .background(Color.black.opacity(0.85), in: RoundedRectangle(cornerRadius: 8))
            .contentShape(Rectangle())
            .onTapGesture(count: 1, coordinateSpace: .local) { p in
                let off = (Double(p.x) / Double(geo.size.width) - 0.5) * 1_920_000
                let s = Double(max(r.step, 1))
                r.tune(UInt32(max(100_000, ((Double(r.freq) + off) / s).rounded() * s)))
            }
        }
        .accessibilityHidden(true)
    }

    var spectrumSummary: String {
        let sp = live.spectrum
        guard sp.count > 8 else { return "" }
        let sorted = sp.sorted()
        let noise = sorted[sorted.count / 4]
        var peaks: [String] = []
        for i in 1..<(sp.count - 1) where sp[i] > noise + 15 && sp[i] >= sp[i - 1] && sp[i] >= sp[i + 1] {
            let f = Double(r.freq) + (Double(i) / Double(sp.count - 1) - 0.5) * 1_920_000
            guard f >= 1_000 else { continue }   // left edge is below 0 Hz when tuned to LW/MW
            peaks.append(formatFreq(UInt32(f)))
            if peaks.count >= 6 { break }
        }
        return peaks.joined(separator: ", ")
    }
}

// MARK: - FM stations

struct FMView: View {
    @EnvironmentObject var r: RadioEngine
    @Binding var section: Page
    @State private var selection: UInt32?

    var body: some View {
        VStack(alignment: .leading, spacing: 8) {
            HStack {
                Button(tr("Scan")) { r.scanFM() }.disabled(r.busy).keyboardShortcut(.defaultAction)
                Button(tr("Save all to memories")) {
                    for s in r.fmStations { r.memories.append(Memory(name: s.ps.isEmpty ? formatFreq(s.freq) : s.ps, freq: s.freq, mode: .wfm, bandwidth: 200_000)) }
                    r.persistMemories()
                }
                .disabled(r.fmStations.isEmpty)
                Spacer()
                Text(trf("Found %d stations", r.fmStations.count)).foregroundStyle(.secondary)
            }
            Table(r.fmStations, selection: $selection) {
                TableColumn(tr("Frequency")) { Text(formatFreq($0.freq)).monospacedDigit() }.width(90)
                TableColumn(tr("Station name")) { Text($0.ps).bold() }.width(110)
                TableColumn(tr("Programme type")) { Text(ptyName($0.pty)) }.width(130)
                TableColumn(tr("Signal")) { Text(String(format: "%.0f dB", $0.level)).monospacedDigit() }.width(60)
                TableColumn(tr("Stereo")) { Text($0.stereo ? tr("Stereo") : tr("Mono")) }.width(60)
                TableColumn(tr("Radio text")) { Text($0.rt).lineLimit(1) }
            }
            .contextMenu(forSelectionType: UInt32.self) { _ in } primaryAction: { ids in
                if let f = ids.first { r.tune(f, mode: .wfm); section = .listen }
            }
            .onKeyPress(.return) { if let f = selection { r.tune(f, mode: .wfm); section = .listen }; return .handled }
            .accessibilityLabel(tr("FM stations"))
            HStack {
                Button(tr("Listen to selected")) { if let f = selection { r.tune(f, mode: .wfm); section = .listen } }.disabled(selection == nil)
            }
        }
        .padding()
    }
}

// MARK: - AM stations

struct AMView: View {
    @EnvironmentObject var r: RadioEngine
    @Binding var section: Page
    @AppStorage("amBand") private var bandID = "mw"
    @State private var selection: UInt32?

    var body: some View {
        let band = AMBand.all.first { $0.id == bandID } ?? AMBand.all[1]
        VStack(alignment: .leading, spacing: 8) {
            HStack {
                Picker(tr("Band"), selection: $bandID) { ForEach(AMBand.all) { Text($0.name).tag($0.id) } }.fixedSize()
                Button(tr("Scan")) { r.scanAM(band) }.disabled(r.busy).keyboardShortcut(.defaultAction)
                Spacer()
                Text(trf("Found %d stations", r.amStations.count)).foregroundStyle(.secondary)
            }
            Table(r.amStations, selection: $selection) {
                TableColumn(tr("Frequency")) { Text(formatFreq($0.freq)).monospacedDigit() }.width(110)
                TableColumn(tr("Signal-to-noise")) { Text(String(format: "%.0f dB", $0.snr)).monospacedDigit() }.width(140)
                TableColumn(tr("Band")) { Text(BandPlan.lookup(Double($0.freq)).0) }
            }
            .contextMenu(forSelectionType: UInt32.self) { _ in } primaryAction: { ids in
                if let f = ids.first { listen(f) }
            }
            .onKeyPress(.return) { if let f = selection { listen(f) }; return .handled }
            .accessibilityLabel(tr("AM stations"))
            Button(tr("Listen to selected")) { if let f = selection { listen(f) } }.disabled(selection == nil)
        }
        .padding()
    }

    func listen(_ f: UInt32) {
        r.tune(f, mode: .am)
        r.setStep(bandID == "sw" ? 5_000 : bandID == "mw10" ? 10_000 : 9_000)
        section = .listen
    }
}

// MARK: - Spectrum scan

struct SpectrumScanView: View {
    @EnvironmentObject var r: RadioEngine
    @Binding var section: Page
    @AppStorage("scanFrom") private var from = 24.0
    @AppStorage("scanTo") private var to = 1766.0
    @AppStorage("scanThreshold") private var threshold = 12.0
    @AppStorage("hideSpurs") private var hideSpurs = true
    @AppStorage("sortStrongest") private var strongest = false
    @State private var selection: UInt32?

    static let presets: [(String, Double, Double)] = [
        ("Full range", 0.5, 1766), ("All HF 0.5–28.8 MHz", 0.5, 28.8), ("FM broadcast", 87.5, 108), ("Airband", 118, 137),
        ("Amateur 2 m", 144, 146), ("Marine", 156, 162.05), ("Digital radio DAB / TV band III", 174, 240),
        ("Amateur 70 cm", 430, 440), ("PMR446 walkie-talkies", 446, 446.2), ("TV / DVB-T", 470, 790),
        ("Mobile phones", 790, 960), ("Aircraft transponders (ADS-B)", 1085, 1095),
    ]

    var shown: [Signal] {
        var s = r.signals.filter { !hideSpurs || !$0.spur }
        if strongest { s.sort { $0.level > $1.level } }
        return s
    }

    var body: some View {
        VStack(alignment: .leading, spacing: 8) {
            HStack {
                Menu(tr("Presets")) {
                    ForEach(Self.presets, id: \.0) { p in Button(tr(p.0)) { from = p.1; to = p.2 } }
                }
                .fixedSize()
                TextField(tr("From (MHz)"), value: $from, format: .number).frame(width: 80).accessibilityLabel(tr("From (MHz)"))
                Text("–")
                TextField(tr("To (MHz)"), value: $to, format: .number).frame(width: 80).accessibilityLabel(tr("To (MHz)"))
                Text("MHz")
                Stepper("\(tr("Threshold (dB)")) \(Int(threshold))", value: $threshold, in: 5...40)
                Button(tr("Scan")) {
                    r.spectrumScan(from: max(0.1, from) * 1e6, to: min(1766, to) * 1e6, threshold: threshold)
                }
                .disabled(r.busy || to <= from)
                .keyboardShortcut(.defaultAction)
            }
            SweepPlot(onTune: { f in tuneTo(f) })
                .frame(height: 160)
            HStack {
                Toggle(tr("Receiver interference"), isOn: Binding(get: { !hideSpurs }, set: { hideSpurs = !$0 }))
                Picker(tr("Sort"), selection: $strongest) {
                    Text(tr("By frequency")).tag(false)
                    Text(tr("Strongest first")).tag(true)
                }
                .pickerStyle(.menu).fixedSize()
                Spacer()
                Text(trf("Found %d signals", shown.count)).foregroundStyle(.secondary)
                Button(tr("Export CSV…")) { export() }.disabled(r.signals.isEmpty)
            }
            Table(shown, selection: $selection) {
                TableColumn(tr("Frequency")) { Text(formatFreq($0.freq)).monospacedDigit() }.width(110)
                TableColumn(tr("Level")) { Text(String(format: "%.0f dB", $0.level)).monospacedDigit() }.width(60)
                TableColumn(tr("Width")) { Text(formatBW(Int($0.width))) }.width(80)
                TableColumn(tr("Band")) { s in Text(s.spur ? tr("Receiver interference") : s.band) }
                TableColumn(tr("Mode")) { Text($0.mode.label) }.width(50)
            }
            .contextMenu(forSelectionType: UInt32.self) { _ in } primaryAction: { ids in
                if let f = ids.first, let s = r.signals.first(where: { $0.freq == f }) { listen(s) }
            }
            .onKeyPress(.return) {
                if let f = selection, let s = r.signals.first(where: { $0.freq == f }) { listen(s) }
                return .handled
            }
            .accessibilityLabel(tr("Spectrum scan"))
            Button(tr("Listen to selected")) {
                if let f = selection, let s = r.signals.first(where: { $0.freq == f }) { listen(s) }
            }
            .disabled(selection == nil)
        }
        .padding()
    }

    func listen(_ s: Signal) {
        var f = s.freq
        if s.mode == .wfm { f = UInt32((Double(f) / 100_000).rounded() * 100_000) }
        else if f < 1_800_000 { f = UInt32((Double(f) / 9_000).rounded() * 9_000) }
        r.tune(f, mode: s.mode)
        section = .listen
    }

    func tuneTo(_ f: Double) {
        let (_, m) = BandPlan.lookup(f)
        r.tune(UInt32(max(100_000, min(f, 1_766_000_000))), mode: m)
        section = .listen
    }

    func export() {
        let p = NSSavePanel()
        p.nameFieldStringValue = "rtl-radio-signals.csv"
        guard p.runModal() == .OK, let u = p.url else { return }
        var s = "frequency_hz,level_db,width_hz,band,mode,receiver_spur\n"
        for x in r.signals { s += "\(x.freq),\(String(format: "%.1f", x.level)),\(Int(x.width)),\"\(x.band)\",\(x.mode.label),\(x.spur)\n" }
        try? s.write(to: u, atomically: true, encoding: .utf8)
    }
}

struct SweepPlot: View {
    @EnvironmentObject var r: RadioEngine
    var onTune: (Double) -> Void

    var body: some View {
        GeometryReader { geo in
            Canvas { ctx, size in
                let b = r.sweepBins
                guard b.count > 1 else { return }
                let cols = max(1, Int(size.width))
                var mx = [Float](repeating: -150, count: cols)
                for (i, v) in b.enumerated() { let c = min(cols - 1, i * cols / b.count); if v > mx[c] { mx[c] = v } }
                let sorted = b.sorted()
                let lo = sorted[sorted.count / 10] - 5, hi = (sorted.last ?? 0) + 3
                var path = Path()
                for (i, v) in mx.enumerated() {
                    let y = size.height * CGFloat(1 - (v - lo) / max(hi - lo, 1))
                    if i == 0 { path.move(to: CGPoint(x: 0, y: y)) } else { path.addLine(to: CGPoint(x: CGFloat(i), y: y)) }
                }
                ctx.stroke(path, with: .color(.green), lineWidth: 1)
                let start = r.sweepStart, span = Double(b.count) * r.sweepBin
                for k in 0...4 {
                    let f = start + span * Double(k) / 4
                    ctx.draw(Text(formatFreq(UInt32(max(0, min(f, 4e9))))).font(.system(size: 9)).foregroundStyle(.secondary),
                             at: CGPoint(x: min(max(CGFloat(k) / 4 * size.width, 30), size.width - 30), y: size.height - 6))
                }
            }
            .background(Color.black.opacity(0.85), in: RoundedRectangle(cornerRadius: 8))
            .contentShape(Rectangle())
            .onTapGesture(coordinateSpace: .local) { p in
                guard !r.sweepBins.isEmpty else { return }
                onTune(r.sweepStart + Double(p.x) / Double(geo.size.width) * Double(r.sweepBins.count) * r.sweepBin)
            }
        }
        .accessibilityHidden(true)
    }
}

// MARK: - Memories

struct MemoriesView: View {
    @EnvironmentObject var r: RadioEngine
    @Binding var section: Page
    @State private var selection: UUID?
    @State private var renaming: Memory?
    @State private var newName = ""

    var body: some View {
        VStack(alignment: .leading) {
            if r.memories.isEmpty {
                ContentUnavailableView(tr("No memories yet"), systemImage: "star")
            } else {
                List(selection: $selection) {
                    ForEach(r.memories) { m in
                        HStack {
                            Text(m.name).bold()
                            Spacer()
                            Text("\(formatFreq(m.freq)) \(m.mode.label)").monospacedDigit().foregroundStyle(.secondary)
                        }
                        .tag(m.id)
                        .accessibilityElement(children: .combine)
                        .contextMenu {
                            Button(tr("Listen")) { play(m) }
                            Button(tr("Rename…")) { newName = m.name; renaming = m }
                            Button(tr("Delete"), role: .destructive) { r.memories.removeAll { $0.id == m.id }; r.persistMemories() }
                        }
                    }
                    .onMove { r.memories.move(fromOffsets: $0, toOffset: $1); r.persistMemories() }
                    .onDelete { r.memories.remove(atOffsets: $0); r.persistMemories() }
                }
                .onKeyPress(.return) { if let id = selection, let m = r.memories.first(where: { $0.id == id }) { play(m) }; return .handled }
                .contextMenu(forSelectionType: UUID.self) { _ in } primaryAction: { ids in
                    if let id = ids.first, let m = r.memories.first(where: { $0.id == id }) { play(m) }
                }
            }
        }
        .padding()
        .alert(tr("Rename…"), isPresented: Binding(get: { renaming != nil }, set: { if !$0 { renaming = nil } })) {
            TextField(tr("Name"), text: $newName)
            Button(tr("Save")) {
                if let m = renaming, let i = r.memories.firstIndex(of: m) { r.memories[i].name = newName; r.persistMemories() }
                renaming = nil
            }
            Button(tr("Cancel"), role: .cancel) { renaming = nil }
        }
    }

    func play(_ m: Memory) {
        r.tune(m.freq, mode: m.mode, bandwidth: m.bandwidth)
        section = .listen
    }
}

// MARK: - Settings

struct SettingsView: View {
    @EnvironmentObject var r: RadioEngine
    @AppStorage("language") private var language = "system"
    @AppStorage("announce") private var announce = true
    @AppStorage("announceRT") private var announceRT = false
    @AppStorage("gainAuto") private var gainAuto = true
    @AppStorage("gainDB") private var gainDB = 30.0
    @AppStorage("ppm") private var ppm = 0
    @AppStorage("biasTee") private var bias = false
    @AppStorage("deemph") private var deemph = 50
    @AppStorage("recordingsPath") private var recPath = ""
    @AppStorage("shareEnabled") private var shareEnabled = false

    var body: some View {
        Form {
            Toggle(tr("Allow listening on iPhone (home network)"), isOn: $shareEnabled)
                .onChange(of: shareEnabled) { _, v in r.setSharing(v) }
            Text(RadioServer.ffmpegPath == nil ? tr("Needs ffmpeg (brew install ffmpeg).") : tr("Open the RTL Radio app on the iPhone; it finds this Mac by itself."))
                .font(.caption).foregroundStyle(.secondary)
            Picker(tr("Language"), selection: $language) {
                Text(tr("System")).tag("system"); Text("English").tag("en"); Text("Lietuvių").tag("lt")
            }
            Toggle(tr("Announce with VoiceOver"), isOn: $announce)
            Toggle(tr("Announce radio text changes"), isOn: $announceRT)
            Picker(tr("FM de-emphasis"), selection: $deemph) {
                Text(tr("50 µs (Europe)")).tag(50); Text(tr("75 µs (Americas)")).tag(75); Text(tr("Off")).tag(0)
            }
            .onChange(of: deemph) { _, _ in r.applyDeemph() }
            Toggle(tr("Automatic gain"), isOn: $gainAuto).onChange(of: gainAuto) { _, _ in r.applyGain() }
            HStack {
                Slider(value: $gainDB, in: 0...73.5, step: 0.5) { Text(tr("Gain")) }
                    .onChange(of: gainDB) { _, _ in r.applyGain() }
                Text(String(format: "%.1f dB", gainDB)).monospacedDigit().frame(width: 60)
            }
            .disabled(gainAuto)
            HStack {
                Button(tr("Maximum gain (49.6 dB)")) { gainAuto = false; gainDB = 49.6; r.applyGain() }
                Button(tr("Extra maximum (73.5 dB)")) { gainAuto = false; gainDB = 73.5; r.applyGain() }
            }
            Text(tr("Above 49.6 dB the tuner's IF amplifier is raised. It helps very weak signals reach the ADC, but it also amplifies noise; with strong stations nearby it can overload (the warning sign appears).")).font(.caption).foregroundStyle(.secondary)
            Stepper("\(tr("Frequency correction (ppm)")): \(ppm)", value: $ppm, in: -100...100).onChange(of: ppm) { _, _ in r.applyPPM() }
            Toggle(tr("Antenna power (bias-tee, 4.5 V)"), isOn: $bias).onChange(of: bias) { _, _ in r.applyBias() }
            HStack {
                Text(tr("Recordings folder"))
                Spacer()
                Text(r.recordingsFolder.path).lineLimit(1).truncationMode(.middle).foregroundStyle(.secondary)
                Button(tr("Choose…")) {
                    let p = NSOpenPanel(); p.canChooseDirectories = true; p.canChooseFiles = false; p.canCreateDirectories = true
                    if p.runModal() == .OK, let u = p.url { recPath = u.path }
                }
            }
            LiveSignalMeter(live: r.live)
        }
        .padding()
        .frame(width: 560)
    }
}


// MARK: - All-band station scan

struct AllBandView: View {
    @EnvironmentObject var r: RadioEngine
    @Binding var section: Page
    @AppStorage("abHF") private var hf = true
    @AppStorage("abVHF") private var vhfuhf = true
    @AppStorage("abRDS") private var rds = true
    @AppStorage("abDigital") private var showDigital = false
    @AppStorage("abThreshold") private var threshold = 12.0
    @State private var selection: UInt32?

    var shown: [Station] { r.stations.filter { showDigital || $0.listenable } }

    var body: some View {
        VStack(alignment: .leading, spacing: 8) {
            HStack(spacing: 14) {
                Toggle(tr("HF 0.5–30 MHz (MW, SW, CB, amateur)"), isOn: $hf)
                Toggle(tr("VHF/UHF 30–1766 MHz"), isOn: $vhfuhf)
            }
            HStack(spacing: 14) {
                Toggle(tr("Read FM station names (RDS)"), isOn: $rds)
                Stepper("\(tr("Threshold (dB)")) \(Int(threshold))", value: $threshold, in: 6...40)
                Spacer()
                Button(tr("Scan")) { r.scanAllBands(hf: hf, vhfuhf: vhfuhf, readRDS: rds, threshold: threshold) }
                    .disabled(r.busy || (!hf && !vhfuhf))
                    .keyboardShortcut(.defaultAction)
            }
            HStack {
                Toggle(tr("Show digital signals (TV, DAB, mobile, TETRA)"), isOn: $showDigital)
                Spacer()
                Text(trf("Found %d stations", shown.count)).foregroundStyle(.secondary)
                Button(tr("Save all to memories")) {
                    for s in shown where s.listenable { r.memories.append(Memory(name: s.title, freq: s.freq, mode: s.mode, bandwidth: s.mode.defaultBandwidth)) }
                    r.persistMemories()
                }
                .disabled(shown.isEmpty)
            }
            Table(shown, selection: $selection) {
                TableColumn(tr("Frequency")) { Text(formatFreq($0.freq)).monospacedDigit() }.width(110)
                TableColumn(tr("Station name")) { Text($0.name).bold() }.width(120)
                TableColumn(tr("Band")) { s in Text(s.listenable ? s.band : s.band + " – " + tr("digital, cannot be listened to")) }
                TableColumn(tr("Mode")) { Text($0.listenable ? $0.mode.label : "–") }.width(50)
                TableColumn(tr("Level")) { Text(String(format: "%.0f dB", $0.level)).monospacedDigit() }.width(60)
            }
            .contextMenu(forSelectionType: UInt32.self) { _ in } primaryAction: { ids in
                if let f = ids.first, let s = r.stations.first(where: { $0.freq == f }) { listen(s) }
            }
            .onKeyPress(.return) {
                if let f = selection, let s = r.stations.first(where: { $0.freq == f }) { listen(s) }
                return .handled
            }
            .accessibilityLabel(tr("All-band scan"))
            Button(tr("Listen to selected")) {
                if let f = selection, let s = r.stations.first(where: { $0.freq == f }) { listen(s) }
            }
            .disabled(selection == nil)
        }
        .padding()
    }

    func listen(_ s: Station) {
        guard s.listenable else { return }
        r.tune(s.freq, mode: s.mode)
        if s.mode == .wfm { r.setStep(100_000) } else if s.freq < 1_800_000 { r.setStep(9_000) } else if s.freq < 30_000_000 { r.setStep(5_000) }
        section = .listen
    }
}


// Small views observing only the fast-changing LiveModel

struct LiveSignalMeter: View {
    @ObservedObject var live: LiveModel
    var body: some View { SignalMeterView(status: live.status) }
}

struct LivePS: View {
    @ObservedObject var live: LiveModel
    let wfm: Bool
    var body: some View {
        Text(wfm ? live.rds.ps : "").bold()
            .accessibilityHidden(!wfm || live.rds.ps.isEmpty)
    }
}

/// TEF-style readings: multipath (WAM), ultrasonic noise (USN), frequency offset
struct LiveFMQuality: View {
    @ObservedObject var live: LiveModel
    var body: some View {
        let s = live.status
        Text(trf("Multipath %d %%, USN %d %%, offset %@ kHz", Int(s.multipath.rounded()), Int(s.usn.rounded()), String(format: "%+.1f", s.offsetKHz)))
            .foregroundStyle(.secondary).monospacedDigit()
    }
}

struct LiveBandwidth: View {
    @ObservedObject var live: LiveModel
    var body: some View {
        Text("\(tr("Bandwidth")): \(formatBW(live.fmBandwidthNow))").foregroundStyle(.secondary).monospacedDigit()
    }
}
