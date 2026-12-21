import SwiftUI

// MARK: - State of the Mac receiver (GET /api/state)

struct RState: Decodable {
    struct Sig: Decodable {
        var locked: Bool?; var hasSignal: Bool?; var cnr: Double?; var errors: Int?; var strength: Int?
        var modulation: String?; var codeRate: String?; var guard_: String?; var fft: String?; var verdict: String?; var mhz: Double?
        enum CodingKeys: String, CodingKey { case locked, hasSignal, cnr, errors, strength, modulation, codeRate, guard_ = "guard", fft, verdict, mhz }
    }
    struct Ch: Decodable, Identifiable, Hashable {
        var id: String; var name: String; var radio: Bool?; var scrambled: Bool?; var weak: Bool?; var mhz: String?; var saved: Bool?; var favorite: Bool?
    }
    struct Tuner: Decodable {
        var count: Int?; var index: Int?; var label: String?; var mhz: Double?; var seeking: Bool?; var message: String?; var services: [Ch]?
    }
    struct Settings: Decodable { var gainAuto: Bool?; var gainDB: Double?; var biasTee: Bool?; var autoBoost: Bool?; var volume: Double?; var muted: Bool? }
    var device: String?
    var devices: [String]?
    var playState: String?
    var channel: Ch?
    var signal: Sig?
    var recording: Bool?
    var recordingSince: Double?
    var boosting: Bool?
    var boostProgress: Int?
    var boosted: Bool?
    var scanning: Bool?
    var scanProgress: Double?
    var scanLog: [String]?
    var epgGrabbing: Bool?
    var epgProgress: [Int]?
    var tuner: Tuner?
    var settings: Settings?
    var session: String?
    var now: String?
    var next: String?
    struct Sched: Decodable, Identifiable { var sid: String; var title: String; var start: Double; var end: Double; var id: String { sid } }
    var ppm: Int?
    var calibrating: Bool?
    var calibrateProgress: Int?
    var scheduled: [Sched]?
    var audioTracks: [String]?
    var audio: Int?
}

struct REvent: Decodable, Identifiable {
    var start: Double; var duration: Int; var title: String; var text: String; var now: Bool
    var eventId: Int? = nil; var scheduled: Bool? = nil; var sid: String? = nil
    var id: String { "\(start)-\(title)" }
    var end: Double { start + Double(duration) }
    var time: String {
        let f = DateFormatter(); f.dateFormat = "HH:mm"
        let a = Date(timeIntervalSince1970: start), b = a.addingTimeInterval(Double(duration))
        return "\(f.string(from: a))–\(f.string(from: b))"
    }
}

extension Client {
    /// fire a control call; the state refreshes from its answer
    func call(_ path: String, _ q: [String: String] = [:]) {
        var c = URLComponents(); c.path = path
        if !q.isEmpty { c.queryItems = q.map { URLQueryItem(name: $0.key, value: $0.value) } }
        guard let rel = c.string else { return }
        Task {
            if let s: RState = try? await get(rel, timeout: 10) { state = s }
        }
    }
}

func schedTime(_ r: RState.Sched) -> String {
    let f = DateFormatter(); f.locale = Locale(identifier: L10n.lt ? "lt_LT" : "en_GB"); f.dateFormat = "EEE HH:mm"
    let g = DateFormatter(); g.dateFormat = "HH:mm"
    return "\(f.string(from: Date(timeIntervalSince1970: r.start)))–\(g.string(from: Date(timeIntervalSince1970: r.end)))"
}

// MARK: - Receiver tab: signal, gain, bias-T, boost, recording, device

struct ReceiverView: View {
    @EnvironmentObject var c: Client
    @State private var gain = 40.2
    @State private var editingGain = false
    @State private var report = ""

    var body: some View {
        let s = c.state
        let sig = s.signal
        List {
            Section(tr("Signal")) {
                if let ch = s.channel { LabeledContent(tr("Channel"), value: ch.name) }
                if sig?.hasSignal == true {
                    LabeledContent(tr("Quality"), value: String(format: "%.1f dB", sig?.cnr ?? 0))
                    LabeledContent(tr("Errors"), value: "\(sig?.errors ?? 0) %")
                    LabeledContent(tr("Strength"), value: "\(sig?.strength ?? 0) %")
                    LabeledContent(tr("State"), value: sig?.verdict ?? "")
                    if let m = sig?.modulation, !m.isEmpty {
                        LabeledContent(tr("Modulation"), value: "\(m) \(sig?.codeRate ?? "") \(sig?.fft ?? "") GI \(sig?.guard_ ?? "")")
                    }
                    if let mhz = sig?.mhz, mhz > 0 { LabeledContent(tr("Frequency"), value: String(format: "%.1f MHz", mhz)) }
                } else {
                    Text(sig?.verdict ?? tr("No signal"))
                }
            }
            Section(tr("Gain")) {
                Toggle(tr("Automatic gain"), isOn: Binding(get: { s.settings?.gainAuto ?? true },
                                                           set: { c.call("/api/set", ["gainAuto": $0 ? "1" : "0"]) }))
                if !(s.settings?.gainAuto ?? true) {
                    Slider(value: $gain, in: 0...49.6, step: 0.5) { Text(tr("Gain")) } onEditingChanged: { e in
                        editingGain = e
                        if !e { c.call("/api/set", ["gainDB": String(format: "%.1f", gain)]) }
                    }
                    .accessibilityValue(String(format: "%.1f dB", gain))
                    Text(String(format: "%.1f dB", gain)).accessibilityHidden(true)
                }
                Toggle(tr("Bias-T (antenna amplifier power)"), isOn: Binding(get: { s.settings?.biasTee ?? false },
                                                                              set: { c.call("/api/set", ["biasTee": $0 ? "1" : "0"]) }))
            }
            Section(tr("Signal boost")) {
                if s.boosting == true {
                    ProgressView(value: Double(s.boostProgress ?? 0), total: 100) { Text(trf("Boosting: %d percent", s.boostProgress ?? 0)) }
                    Button(tr("Stop signal boost")) { c.call("/api/boost/stop") }
                } else {
                    Button(tr("Boost signal")) { c.call("/api/boost/start") }.disabled(s.channel == nil)
                    if s.boosted == true { Button(tr("Remove signal boost")) { c.call("/api/boost/reset") } }
                }
                Toggle(tr("Boost weak channels automatically"), isOn: Binding(get: { s.settings?.autoBoost ?? false },
                                                                               set: { c.call("/api/set", ["autoBoost": $0 ? "1" : "0"]) }))
            }
            Section(tr("Recording on the Mac")) {
                Button(s.recording == true ? tr("Stop recording") : tr("Record")) { c.call("/api/record/toggle") }
                    .disabled(s.channel == nil)
                if s.recording == true, let since = s.recordingSince, since > 0 {
                    Text(trf("Recording since %@", DateFormatter.localizedString(from: Date(timeIntervalSince1970: since), dateStyle: .none, timeStyle: .short)))
                }
            }
            Section(tr("Scheduled recordings")) {
                let list = s.scheduled ?? []
                if list.isEmpty { Text(tr("Nothing scheduled. Pick a programme in the TV guide.")).foregroundStyle(.secondary) }
                ForEach(list) { r in
                    HStack {
                        VStack(alignment: .leading) {
                            Text(r.title)
                            Text(schedTime(r)).font(.caption).foregroundStyle(.secondary)
                        }
                        Spacer()
                        Button(tr("Cancel recording")) { c.call("/api/schedule/cancel", ["sid": r.sid]) }
                            .buttonStyle(.borderless)
                    }
                    .accessibilityElement(children: .combine)
                    .accessibilityAction(named: tr("Cancel recording")) { c.call("/api/schedule/cancel", ["sid": r.sid]) }
                }
            }
            Section(tr("Frequency correction (ppm)")) {
                let ppm = s.ppm ?? 0
                Stepper(value: Binding(get: { ppm }, set: { c.call("/api/ppm/set", ["ppm": String($0)]) }), in: -200...200) {
                    Text("\(ppm) ppm")
                }
                .accessibilityLabel(tr("Frequency correction (ppm)"))
                .accessibilityValue("\(ppm)")
                if s.calibrating == true {
                    ProgressView(value: Double(s.calibrateProgress ?? 0), total: 100) { Text(tr("Measuring the frequency error, this takes about half a minute…")) }
                    Button(tr("Cancel")) { c.call("/api/ppm/cancel") }
                } else {
                    Button(tr("Calibrate")) { c.call("/api/ppm/calibrate") }.disabled(s.channel == nil)
                }
                Text(tr("Corrects the dongle's crystal error. Tune to a strong channel, then Calibrate. On a TCXO receiver (e.g. RTL-SDR Blog V4) this is usually near zero."))
                    .font(.caption).foregroundStyle(.secondary)
            }
            Section(tr("Mac sound")) {
                Toggle(tr("Mute on the Mac"), isOn: Binding(get: { s.settings?.muted ?? false }, set: { c.call("/api/set", ["muted": $0 ? "1" : "0"]) }))
            }
            Section(tr("Receiver")) {
                LabeledContent(tr("State"), value: deviceText(s.device))
                ForEach(s.devices ?? [], id: \.self) { Text($0) }
                Button(tr("Reconnect")) { c.call("/api/device/reconnect") }
                Button(tr("Device report")) {
                    c.call("/api/report")
                    Task {
                        try? await Task.sleep(nanoseconds: 6_000_000_000)
                        if let r = try? await c.text("/api/report") { report = r; UIPasteboard.general.string = r; c.announce(tr("Device report copied.")) }
                    }
                }
                if !report.isEmpty { Text(report).font(.caption.monospaced()).textSelection(.enabled).lineLimit(12) }
            }
        }
        .onAppear { gain = c.state.settings?.gainDB ?? 40.2 }
        .onChange(of: c.state.settings?.gainDB) { _, v in if !editingGain, let v { gain = v } }
        .navigationTitle(tr("Receiver"))
    }

    func deviceText(_ d: String?) -> String {
        switch d {
        case "ready": return tr("Ready")
        case "connecting": return tr("Connecting…")
        case "noDevice": return tr("No receiver connected to the Mac")
        case "busy": return tr("Receiver busy")
        case "unsupported": return tr("Unsupported receiver")
        case "lost": return tr("Receiver disconnected")
        default: return d ?? ""
        }
    }
}

// MARK: - Scan tab: automatic scan + radio-style manual tuner

struct ScanRemoteView: View {
    @EnvironmentObject var c: Client
    @AppStorage("scanRegion") private var region = "europe"
    @AppStorage("scanVHF") private var vhf = false
    @AppStorage("scanUHF") private var uhf = true
    @AppStorage("scanKeep") private var keep = false
    @State private var mhz = ""
    @State private var bw = 8

    var planQuery: [String: String] { ["region": region, "vhf": vhf ? "1" : "0", "uhf": uhf ? "1" : "0"] }

    var body: some View {
        let s = c.state
        let t = s.tuner
        List {
            Section(tr("Automatic scan")) {
                Picker(tr("Region"), selection: $region) {
                    Text(tr("Europe")).tag("europe"); Text(tr("Australia")).tag("australia")
                }
                Toggle("VHF", isOn: $vhf)
                Toggle("UHF", isOn: $uhf)
                Toggle(tr("Keep channels on frequencies that are not found"), isOn: $keep)
                if s.scanning == true {
                    ProgressView(value: s.scanProgress ?? 0) { Text(tr("Scanning…")) }
                    Button(tr("Stop")) { c.call("/api/scan/stop") }
                } else {
                    Button(tr("Start scan")) {
                        var q = planQuery; q["keep"] = keep ? "1" : "0"
                        c.call("/api/scan/start", q)
                    }
                }
                ForEach(Array((s.scanLog ?? []).enumerated().reversed()), id: \.offset) { Text($0.element).font(.callout) }
            }
            Section(tr("Manual tuning (like a radio)")) {
                if let t, (t.count ?? 0) > 0 {
                    Text(t.label.map { $0.contains(".") ? String(format: "%.1f MHz", t.mhz ?? 0) : trf("Channel %@", $0) + String(format: ", %.1f MHz", t.mhz ?? 0) } ?? "")
                        .font(.headline)
                }
                HStack {
                    Button(tr("Previous")) { c.call("/api/tuner/step", planQuery.merging(["dir": "-1"]) { $1 }) }
                    Spacer()
                    Button(tr("Next")) { c.call("/api/tuner/step", planQuery.merging(["dir": "1"]) { $1 }) }
                }.buttonStyle(.bordered)
                HStack {
                    Button(tr("Seek down")) { c.call("/api/tuner/seek", planQuery.merging(["dir": "-1"]) { $1 }) }
                    Spacer()
                    Button(tr("Seek up")) { c.call("/api/tuner/seek", planQuery.merging(["dir": "1"]) { $1 }) }
                }.buttonStyle(.bordered)
                if t?.seeking == true { Button(tr("Stop")) { c.call("/api/tuner/stop") } }
                HStack {
                    TextField(tr("Frequency, MHz"), text: $mhz).keyboardType(.decimalPad)
                    Picker(tr("Bandwidth"), selection: $bw) { Text("8 MHz").tag(8); Text("7 MHz").tag(7); Text("6 MHz").tag(6) }
                        .labelsHidden().fixedSize()
                    Button(tr("Tune")) { c.call("/api/tuner/exact", ["mhz": mhz.replacingOccurrences(of: ",", with: "."), "bw": "\(bw)"]) }
                        .disabled(Double(mhz.replacingOccurrences(of: ",", with: ".")) == nil)
                }
                if let m = t?.message, !m.isEmpty { Text(m) }
                ForEach(t?.services ?? []) { ch in
                    HStack {
                        Button(ch.name) { c.playRemote(id: ch.id, name: ch.name) }
                        Spacer()
                        if ch.saved == true { Text(tr("saved")).foregroundStyle(.secondary) }
                        else { Button(tr("Save")) { c.call("/api/tuner/save", ["id": ch.id]) }.buttonStyle(.borderless) }
                    }
                }
                if (t?.services ?? []).contains(where: { $0.saved != true }) {
                    Button(tr("Save all")) { c.call("/api/tuner/saveall") }
                }
            }
        }
        .navigationTitle(tr("Scan"))
    }
}

// MARK: - Guide tab

struct GuideView: View {
    @EnvironmentObject var c: Client
    @State private var channelID = ""
    @State private var day = 0
    @State private var events: [REvent] = []
    @State private var open: REvent?

    var body: some View {
        let s = c.state
        List {
            Section {
                Picker(tr("Channel"), selection: $channelID) {
                    ForEach(c.channels.filter { !$0.weak }) { Text($0.label).tag($0.id) }
                }
                Picker(tr("Day"), selection: $day) {
                    ForEach(0..<8) { i in Text(dayLabel(i)).tag(i) }
                }
                if s.epgGrabbing == true {
                    Text(trf("Updating guide… %d of %d", s.epgProgress?.first ?? 0, s.epgProgress?.last ?? 0))
                    Button(tr("Stop")) { c.call("/api/epg/stop") }
                } else {
                    Button(tr("Update guide for all channels")) { c.call("/api/epg/grab") }
                }
            }
            Section {
                if events.isEmpty { Text(tr("No programme information")) }
                ForEach(events) { e in
                    Button { open = e } label: {
                        VStack(alignment: .leading) {
                            Text("\(e.time)  \(e.title)").fontWeight(e.now ? .semibold : .regular)
                            if e.now { Text(tr("Now")).font(.caption).foregroundStyle(.secondary) }
                            if e.scheduled == true { Text(tr("Recording scheduled")).font(.caption).foregroundStyle(.red) }
                        }
                    }
                    .accessibilityLabel("\(e.time), \(e.title)\(e.now ? ", " + tr("Now") : "")\(e.scheduled == true ? ", " + tr("Recording scheduled") : "")")
                }
            }
        }
        .navigationTitle(tr("TV guide"))
        .onAppear { if channelID.isEmpty { channelID = c.currentID ?? c.channels.first?.id ?? "" }; load() }
        .onChange(of: channelID) { _, _ in load() }
        .onChange(of: day) { _, _ in load() }
        .sheet(item: $open) { e in
            NavigationStack {
                ScrollView { VStack(alignment: .leading, spacing: 10) {
                    Text(e.time).foregroundStyle(.secondary)
                    Text(e.text.isEmpty ? e.title : e.text)
                    if e.now, let ch = c.channels.first(where: { $0.id == channelID }) {
                        Button(tr("Watch")) { open = nil; c.play(ch) }.buttonStyle(.borderedProminent)
                    }
                    if e.end > Date().timeIntervalSince1970, let eid = e.eventId {
                        if e.scheduled == true, let sid = e.sid, !sid.isEmpty {
                            Button(tr("Cancel recording")) { c.call("/api/schedule/cancel", ["sid": sid]); open = nil; reloadSoon() }
                                .buttonStyle(.bordered)
                        } else {
                            Button(tr("Record this programme")) {
                                c.call("/api/schedule/add", ["id": channelID, "event": String(eid), "start": String(Int(e.start))])
                                open = nil; reloadSoon()
                            }
                            .buttonStyle(.bordered)
                        }
                    }
                }.padding().frame(maxWidth: .infinity, alignment: .leading) }
                .navigationTitle(e.title)
                .toolbar { Button(tr("Close")) { open = nil } }
            }
        }
    }

    func dayLabel(_ i: Int) -> String {
        if i == 0 { return tr("Today") }
        if i == 1 { return tr("Tomorrow") }
        let f = DateFormatter()
        f.locale = Locale(identifier: L10n.lt ? "lt_LT" : "en_GB")
        f.dateFormat = "EEEE, MMM d"
        return f.string(from: Calendar.current.date(byAdding: .day, value: i, to: Date())!).capitalized
    }

    func reloadSoon() { Task { try? await Task.sleep(nanoseconds: 700_000_000); load() } }

    func load() {
        guard !channelID.isEmpty else { return }
        let id = channelID.addingPercentEncoding(withAllowedCharacters: .urlQueryAllowed) ?? channelID
        Task { events = (try? await c.getPublic("/api/epg?id=\(id)&day=\(day)")) ?? [] }
    }
}
