import SwiftUI
import Network
import AVFoundation
import MediaPlayer
import UIKit

func tr(_ s: String) -> String { (Locale.preferredLanguages.first?.hasPrefix("lt") ?? false) ? (LT[s] ?? s) : s }
func trf(_ s: String, _ a: CVarArg...) -> String { String(format: tr(s), arguments: a) }

let LT: [String: String] = [
    "Searching for the Mac with RTL Radio…": "Ieškomas Mac su RTL Radio…",
    "Servers": "Serveriai", "Other server": "Kitas serveris", "Address (e.g. 192.168.1.20)": "Adresas (pvz. 192.168.1.20)",
    "Connect": "Prisijungti", "Disconnect": "Atsijungti",
    "On the Mac open RTL Radio, Settings, and turn on “Allow listening on iPhone”.": "Mac kompiuteryje atidarykite RTL Radio, Nustatymai, ir įjunkite „Leisti klausytis per iPhone“.",
    "Cannot reach the Mac. Is RTL Radio open there with iPhone sharing on?": "Nepavyksta pasiekti Mac. Ar ten atidaryta RTL Radio ir įjungtas klausymas per iPhone?",
    "Listen": "Klausytis", "Stop listening": "Nebeklausyti", "Radio": "Radijas", "Tuning": "Derinimas",
    "Step down": "Žingsnis žemyn", "Step up": "Žingsnis aukštyn", "Seek down": "Ieškoti žemyn", "Seek up": "Ieškoti aukštyn",
    "Frequency": "Dažnis", "Unit": "Vienetai", "Auto": "Automatiškai", "Tune": "Derinti", "Mode": "Režimas",
    "Bandwidth": "Juostos plotis", "Step": "Žingsnis", "Scans": "Paieška", "FM scan": "FM paieška",
    "Long wave": "Ilgosios bangos", "Medium wave": "Vidutinės bangos", "Short wave": "Trumposios bangos",
    "All bands (VHF/UHF)": "Visi dažniai (UKB)", "All bands with short wave": "Visi dažniai su trumposiomis bangomis",
    "Stop": "Stabdyti", "Found stations": "Rastos stotys", "Saved stations": "Išsaugotos stotys",
    "Save this station": "Išsaugoti šią stotį", "Delete": "Ištrinti", "Sound processing": "Garso apdorojimas",
    "Stereo": "Stereo", "Adaptive FM (bandwidth, stereo blend, high-cut)": "Prisitaikantis FM (juostos plotis, stereo, aukštų dažnių slopinimas)",
    "EQ (multipath equalizer)": "EQ (daugiakelio sklidimo ekvalaizeris)", "iMS (multipath suppression)": "iMS (daugiakelio sklidimo slopinimas)",
    "Soft mute": "Švelnus nutildymas", "Noise reduction": "Triukšmo mažinimas", "Off": "Išjungta", "Low": "Mažas", "Medium": "Vidutinis", "High": "Didelis",
    "Noise blanker": "Impulsinių trukdžių slopintuvas", "Synchronous AM": "Sinchroninis AM", "Receiver": "Imtuvas",
    "Automatic gain": "Automatinis stiprinimas", "Gain": "Stiprinimas", "Find the best gain": "Rasti geriausią stiprinimą",
    "Bias-T (antenna amplifier power)": "Bias-T (antenos stiprintuvo maitinimas)", "Mute on the Mac": "Nutildyti Mac kompiuteryje",
    "Signal %@ dB": "Signalas %@ dB", "stereo": "stereo", "overload": "perkrova",
    "multipath %d %%, USN %d %%, offset %@ kHz": "daugiakelis %d %%, USN %d %%, poslinkis %@ kHz",
    "Status": "Būsena", "Connecting…": "Jungiamasi…", "Invalid frequency": "Neteisingas dažnis",
]

// MARK: - client

struct RS: Decodable {
    struct Sig: Decodable { var snr: Double?; var level: Double?; var stereo: Bool?; var overload: Bool?; var multipath: Double?; var usn: Double?; var offset: Double? }
    struct R: Decodable { var ps: String?; var rt: String?; var pty: String?; var clock: String?; var pi: String? }
    struct Set: Decodable { var gainAuto: Bool?; var gainDB: Double?; var biasTee: Bool?; var nr: Int?; var nb: Bool?; var sam: Bool?
        var eq: Bool?; var ims: Bool?; var softmute: Bool?; var adaptive: Bool?; var stereo: Bool?; var macMuted: Bool?; var squelch: Double? }
    struct Mem: Decodable, Identifiable { var id: String; var name: String; var freq: String; var mode: String }
    struct Res: Decodable, Identifiable { var hz: Int; var m: Int; var title: String; var id: Int { hz } }
    var device: String?; var hz: Int?; var freq: String?; var mode: Int?; var modeName: String?
    var bw: Int?; var bws: [Int]?; var step: Int?; var fmBwNow: Int?
    var busy: Bool?; var busyText: String?; var progress: Double?
    var signal: Sig?; var rds: R?; var settings: Set?; var memories: [Mem]?; var results: [Res]?; var status: String?
}

struct Found: Identifiable, Hashable { let name: String; let endpoint: NWEndpoint; var id: String { name } }

@MainActor
final class RadioClient: ObservableObject {
    @Published var servers: [Found] = []
    @Published var base: URL?
    @Published var serverName = ""
    @Published var s = RS()
    @Published var message = ""
    @Published var listening = false
    let player = AVPlayer()
    private var browser: NWBrowser?
    private var poll: Task<Void, Never>?
    private var lastPS = ""

    func browse() {
        guard browser == nil else { return }
        let b = NWBrowser(for: .bonjour(type: "_rtlradio._tcp", domain: nil), using: .tcp)
        b.browseResultsChangedHandler = { [weak self] results, _ in
            let list = results.compactMap { r -> Found? in
                if case let .service(name, _, _, _) = r.endpoint { return Found(name: name, endpoint: r.endpoint) }
                return nil
            }
            Task { @MainActor in
                self?.servers = list
                if let self, self.base == nil, list.count == 1 { self.connect(list[0]) }
            }
        }
        b.start(queue: .main)
        browser = b
    }

    func connect(_ f: Found) {
        message = tr("Connecting…")
        let c = NWConnection(to: f.endpoint, using: .tcp)
        c.stateUpdateHandler = { [weak self] st in
            if case .ready = st, case let .hostPort(host, port)? = c.currentPath?.remoteEndpoint {
                var h = "\(host)"
                if let i = h.firstIndex(of: "%") { h = String(h[..<i]) }
                if h.contains(":") { h = "[\(h)]" }
                c.cancel()
                Task { @MainActor in self?.serverName = f.name; self?.use(URL(string: "http://\(h):\(port.rawValue)")) }
            } else if case .failed = st {
                c.cancel()
                Task { @MainActor in self?.message = tr("Cannot reach the Mac. Is RTL Radio open there with iPhone sharing on?") }
            }
        }
        c.start(queue: .main)
    }

    func connect(address: String) {
        var a = address.trimmingCharacters(in: .whitespaces)
        guard !a.isEmpty else { return }
        if !a.contains("://") { a = "http://" + a }
        guard var cp = URLComponents(string: a) else { return }
        if cp.port == nil { cp.port = 8643 }
        UserDefaults.standard.set(address, forKey: "radioAddress")
        serverName = cp.host ?? address
        use(cp.url)
    }

    private func use(_ u: URL?) {
        base = u
        message = ""
        poll?.cancel()
        poll = Task { [weak self] in
            while !Task.isCancelled {
                await self?.refresh()
                try? await Task.sleep(nanoseconds: 1_000_000_000)
            }
        }
    }

    func disconnect() { stopListening(); poll?.cancel(); base = nil }

    func refresh() async { await call("/api/state") }

    func call(_ path: String, _ q: [String: String] = [:]) async {
        guard let base else { return }
        var c = URLComponents(); c.path = path
        if !q.isEmpty { c.queryItems = q.map { URLQueryItem(name: $0.key, value: $0.value) } }
        guard let rel = c.string, let url = URL(string: rel, relativeTo: base) else { return }
        var r = URLRequest(url: url); r.timeoutInterval = 6
        do {
            let (d, _) = try await URLSession.shared.data(for: r)
            let st = try JSONDecoder().decode(RS.self, from: d)
            let ps = st.rds?.ps ?? ""
            if !ps.isEmpty && ps != lastPS { lastPS = ps; announce(ps) }
            if st.hz != s.hz { lastPS = "" }
            s = st
            message = ""
            updateNowPlaying()
        } catch {
            message = tr("Cannot reach the Mac. Is RTL Radio open there with iPhone sharing on?")
        }
    }

    func send(_ path: String, _ q: [String: String] = [:]) { Task { await call(path, q) } }

    func listen() {
        guard let base, let u = URL(string: "/stream.mp3", relativeTo: base) else { return }
        try? AVAudioSession.sharedInstance().setCategory(.playback)
        try? AVAudioSession.sharedInstance().setActive(true)
        player.replaceCurrentItem(with: AVPlayerItem(url: u.absoluteURL))
        player.play()
        listening = true
        setupRemote()
    }

    func stopListening() {
        player.pause()
        player.replaceCurrentItem(with: nil)
        listening = false
    }

    func announce(_ t: String) { UIAccessibility.post(notification: .announcement, argument: t) }

    /// lock screen / headphone buttons: next/previous = seek
    private var remoteSet = false
    private func setupRemote() {
        guard !remoteSet else { return }
        remoteSet = true
        let rc = MPRemoteCommandCenter.shared()
        rc.playCommand.addTarget { [weak self] _ in self?.listen(); return .success }
        rc.pauseCommand.addTarget { [weak self] _ in self?.stopListening(); return .success }
        rc.nextTrackCommand.addTarget { [weak self] _ in self?.send("/api/seek", ["dir": "1"]); return .success }
        rc.previousTrackCommand.addTarget { [weak self] _ in self?.send("/api/seek", ["dir": "-1"]); return .success }
    }

    private func updateNowPlaying() {
        guard listening else { return }
        var info: [String: Any] = [MPMediaItemPropertyTitle: (s.rds?.ps?.isEmpty == false ? s.rds!.ps! : s.freq ?? "RTL Radio")]
        info[MPMediaItemPropertyArtist] = (s.rds?.rt?.isEmpty == false ? s.rds!.rt! : (s.freq ?? ""))
        info[MPNowPlayingInfoPropertyIsLiveStream] = true
        MPNowPlayingInfoCenter.default().nowPlayingInfo = info
    }
}

// MARK: - views

@main
struct RTLRadioRemoteApp: App {
    @StateObject private var c = RadioClient()
    var body: some Scene {
        WindowGroup {
            NavigationStack {
                if c.base == nil { ServerList() } else { RadioView() }
            }
            .environmentObject(c)
            .onAppear { c.browse() }
        }
    }
}

struct ServerList: View {
    @EnvironmentObject var c: RadioClient
    @State private var address = UserDefaults.standard.string(forKey: "radioAddress") ?? ""
    var body: some View {
        List {
            Section {
                if c.servers.isEmpty { HStack { ProgressView(); Text(tr("Searching for the Mac with RTL Radio…")) }.accessibilityElement(children: .combine) }
                ForEach(c.servers) { s in Button(s.name) { c.connect(s) } }
            } header: { Text(tr("Servers")) } footer: { Text(tr("On the Mac open RTL Radio, Settings, and turn on “Allow listening on iPhone”.")) }
            Section(tr("Other server")) {
                TextField(tr("Address (e.g. 192.168.1.20)"), text: $address).keyboardType(.URL)
                    .textInputAutocapitalization(.never).autocorrectionDisabled().onSubmit { c.connect(address: address) }
                Button(tr("Connect")) { c.connect(address: address) }.disabled(address.isEmpty)
            }
            if !c.message.isEmpty { Text(c.message) }
        }
        .navigationTitle("RTL Radio")
    }
}

func fmtBW(_ hz: Int) -> String { hz >= 1000 ? (hz % 1000 == 0 ? "\(hz / 1000) kHz" : String(format: "%.1f kHz", Double(hz) / 1000)) : "\(hz) Hz" }

struct RadioView: View {
    @EnvironmentObject var c: RadioClient
    @State private var entry = ""
    @State private var unit = "auto"
    @State private var gain = 30.0
    @State private var editingGain = false
    static let modes = ["WFM", "NFM", "AM", "USB", "LSB", "CW"]
    static let steps = [100, 500, 1_000, 5_000, 9_000, 10_000, 12_500, 25_000, 50_000, 100_000, 200_000, 1_000_000]

    func parse(_ t: String) -> Int? {
        let v = Double(t.replacingOccurrences(of: ",", with: ".").trimmingCharacters(in: .whitespaces)) ?? -1
        guard v > 0 else { return nil }
        let m: Double
        switch unit {
        case "Hz": m = 1
        case "kHz": m = 1e3
        case "MHz": m = 1e6
        default: m = t.contains(".") || t.contains(",") ? 1e6 : (v >= 100_000 ? 1 : (v >= 150 && v < 30_000 ? 1e3 : 1e6))
        }
        let hz = v * m
        return hz >= 100_000 && hz <= 1_800_000_000 ? Int(hz.rounded()) : nil
    }

    var body: some View {
        let s = c.s, sig = s.signal, st = s.settings
        let wfm = (s.mode ?? 0) == 0
        List {
            Section {
                VStack(alignment: .leading, spacing: 4) {
                    Text("\(s.freq ?? "") \(s.modeName ?? "")\(s.rds?.ps?.isEmpty == false ? "  " + s.rds!.ps! : "")").font(.title2.bold())
                    Text(trf("Signal %@ dB", String(format: "%.0f", sig?.snr ?? 0))
                         + (sig?.stereo == true ? ", " + tr("stereo") : "") + (sig?.overload == true ? ", " + tr("overload") : ""))
                    if wfm { Text(trf("multipath %d %%, USN %d %%, offset %@ kHz", Int(sig?.multipath ?? 0), Int(sig?.usn ?? 0), String(format: "%+.1f", sig?.offset ?? 0))).font(.caption) }
                    if let pty = s.rds?.pty, !pty.isEmpty { Text(pty).font(.caption) }
                    if let rt = s.rds?.rt, !rt.isEmpty { Text(rt).font(.callout) }
                }
                .accessibilityElement(children: .combine)
                Button(c.listening ? tr("Stop listening") : tr("Listen")) { c.listening ? c.stopListening() : c.listen() }
                    .font(.headline)
                if s.busy == true {
                    ProgressView(value: s.progress ?? 0) { Text(s.busyText ?? "") }
                    Button(tr("Stop")) { c.send("/api/cancel") }
                }
                if !c.message.isEmpty { Text(c.message) }
            }
            Section(tr("Tuning")) {
                HStack {
                    Button(tr("Step down")) { c.send("/api/step", ["dir": "-1"]) }
                    Spacer()
                    Button(tr("Step up")) { c.send("/api/step", ["dir": "1"]) }
                }.buttonStyle(.bordered)
                HStack {
                    Button(tr("Seek down")) { c.send("/api/seek", ["dir": "-1"]) }
                    Spacer()
                    Button(tr("Seek up")) { c.send("/api/seek", ["dir": "1"]) }
                }.buttonStyle(.bordered)
                HStack {
                    TextField(tr("Frequency"), text: $entry).keyboardType(.decimalPad)
                    Picker(tr("Unit"), selection: $unit) {
                        Text(tr("Auto")).tag("auto"); Text("Hz").tag("Hz"); Text("kHz").tag("kHz"); Text("MHz").tag("MHz")
                    }.labelsHidden().fixedSize()
                    Button(tr("Tune")) {
                        if let hz = parse(entry) { c.send("/api/tune", ["hz": "\(hz)"]); entry = "" } else { c.announce(tr("Invalid frequency")) }
                    }
                }
                Picker(tr("Mode"), selection: Binding(get: { s.mode ?? 0 }, set: { c.send("/api/mode", ["m": "\($0)"]) })) {
                    ForEach(0..<6) { Text(Self.modes[$0]).tag($0) }
                }
                Picker(tr("Bandwidth"), selection: Binding(get: { s.bw ?? 0 }, set: { c.send("/api/bw", ["hz": "\($0)"]) })) {
                    ForEach(s.bws ?? [], id: \.self) { Text(fmtBW($0)).tag($0) }
                }
                Picker(tr("Step"), selection: Binding(get: { s.step ?? 100_000 }, set: { c.send("/api/stepsize", ["hz": "\($0)"]) })) {
                    ForEach(Self.steps, id: \.self) { Text(fmtBW($0)).tag($0) }
                }
            }
            Section(tr("Saved stations")) {
                Button(tr("Save this station")) { c.send("/api/memory/save") }
                ForEach(s.memories ?? []) { m in
                    Button("\(m.name), \(m.freq), \(m.mode)") { c.send("/api/memory/play", ["id": m.id]) }
                        .swipeActions { Button(role: .destructive) { c.send("/api/memory/delete", ["id": m.id]) } label: { Text(tr("Delete")) } }
                        .accessibilityAction(named: tr("Delete")) { c.send("/api/memory/delete", ["id": m.id]) }
                }
            }
            Section(tr("Scans")) {
                Button(tr("FM scan")) { c.send("/api/scan/fm") }
                Button(tr("Long wave")) { c.send("/api/scan/am", ["band": "lw"]) }
                Button(tr("Medium wave")) { c.send("/api/scan/am", ["band": "mw"]) }
                Button(tr("Short wave")) { c.send("/api/scan/am", ["band": "sw"]) }
                Button(tr("All bands (VHF/UHF)")) { c.send("/api/scan/all", ["vhf": "1"]) }
                Button(tr("All bands with short wave")) { c.send("/api/scan/all", ["vhf": "1", "hf": "1"]) }
            }
            if let res = s.results, !res.isEmpty {
                Section(tr("Found stations")) {
                    ForEach(res) { r in Button(r.title) { c.send("/api/play", ["hz": "\(r.hz)", "m": "\(r.m)"]) } }
                }
            }
            Section(tr("Sound processing")) {
                if wfm {
                    Toggle(tr("Stereo"), isOn: bind(st?.stereo ?? true, "stereo"))
                    Toggle(tr("Adaptive FM (bandwidth, stereo blend, high-cut)"), isOn: bind(st?.adaptive ?? true, "adaptive"))
                    Toggle(tr("EQ (multipath equalizer)"), isOn: bind(st?.eq ?? true, "eq"))
                    Toggle(tr("iMS (multipath suppression)"), isOn: bind(st?.ims ?? true, "ims"))
                    Toggle(tr("Soft mute"), isOn: bind(st?.softmute ?? false, "softmute"))
                } else {
                    Picker(tr("Noise reduction"), selection: Binding(get: { st?.nr ?? 0 }, set: { c.send("/api/set", ["nr": "\($0)"]) })) {
                        Text(tr("Off")).tag(0); Text(tr("Low")).tag(1); Text(tr("Medium")).tag(2); Text(tr("High")).tag(3)
                    }
                    Toggle(tr("Noise blanker"), isOn: bind(st?.nb ?? false, "nb"))
                    Toggle(tr("Synchronous AM"), isOn: bind(st?.sam ?? true, "sam"))
                }
            }
            Section(tr("Receiver")) {
                Toggle(tr("Automatic gain"), isOn: bind(st?.gainAuto ?? true, "gainAuto"))
                if !(st?.gainAuto ?? true) {
                    Slider(value: $gain, in: 0...73.5, step: 0.5) { Text(tr("Gain")) } onEditingChanged: { e in
                        editingGain = e
                        if !e { c.send("/api/set", ["gainDB": String(format: "%.1f", gain)]) }
                    }
                    .accessibilityValue(String(format: "%.1f dB", gain))
                }
                Button(tr("Find the best gain")) { c.send("/api/optimizegain") }
                Toggle(tr("Bias-T (antenna amplifier power)"), isOn: bind(st?.biasTee ?? false, "biasTee"))
                Toggle(tr("Mute on the Mac"), isOn: bind(st?.macMuted ?? false, "macMuted"))
            }
        }
        .navigationTitle(c.serverName)
        .navigationBarTitleDisplayMode(.inline)
        .toolbar { ToolbarItem(placement: .topBarLeading) { Button(tr("Disconnect")) { c.disconnect() } } }
        .onChange(of: c.s.settings?.gainDB) { _, v in if !editingGain, let v { gain = v } }
    }

    private func bind(_ v: Bool, _ key: String) -> Binding<Bool> {
        Binding(get: { v }, set: { c.send("/api/set", [key: $0 ? "1" : "0"]) })
    }
}
