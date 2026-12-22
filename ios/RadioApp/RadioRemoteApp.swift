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
    "27 MHz citizens band": "27 MHz piliečių ryšys",
    "AM radio": "AM radijas",
    "APRS": "APRS",
    "Air traffic control": "Skrydžių valdymas",
    "Aircraft tracking": "Lėktuvų sekimas",
    "All": "Visi",
    "Amateur positions and messages": "Radijo mėgėjų pozicijos ir pranešimai",
    "Amateur radio": "Radijo mėgėjai",
    "CB radio": "CB radijas",
    "Cancel": "Atšaukti",
    "Choose a programme": "Pasirinkite programą",
    "DAB+ digital radio": "DAB+ skaitmeninis radijas",
    "Decode": "Dekoduoti",
    "Decoding": "Dekoduojama",
    "Digital radio programmes on 174–240 MHz, with now-playing text": "Skaitmeninio radijo programos 174–240 MHz ruože su grojamo kūrinio tekstu",
    "Discover": "Atrasti signalus",
    "Done": "Baigta",
    "Events": "Įvykiai",
    "Explore": "Atrasti",
    "FM radio": "FM radijas",
    "Favourites": "Mėgstamiausios",
    "Find AM stations": "Rasti AM stotis",
    "Find FM stations": "Rasti FM stotis",
    "Find everything": "Rasti viską",
    "Flights, heights and positions (ADS-B, 1090 MHz)": "Skrydžiai, aukščiai ir pozicijos (ADS-B, 1090 MHz)",
    "International broadcasts from far away": "Tarptautinės laidos iš toli",
    "Library": "Biblioteka",
    "Licence-free handheld radios": "Nelicencijuojamos racijos",
    "Live": "Gyvai",
    "Long and medium wave broadcasts": "Ilgųjų ir vidutinių bangų laidos",
    "Marine radio": "Jūrinis radijas",
    "Meteor-M pictures on 137 MHz": "Meteor-M nuotraukos 137 MHz",
    "Mobile networks": "Mobilieji tinklai",
    "Music, news and talk on 87.5–108 MHz": "Muzika, žinios ir pokalbiai 87,5–108 MHz",
    "Name": "Pavadinimas",
    "Next programme": "Kita programa",
    "Now playing": "Groja dabar",
    "PMR446 walkie-talkies": "PMR446 racijos",
    "Pilots and controllers, 118–137 MHz": "Pilotai ir dispečeriai, 118–137 MHz",
    "Previous programme": "Ankstesnė programa",
    "Radio amateurs on 2 m": "Radijo mėgėjai 2 m juostoje",
    "Record": "Įrašyti garsą",
    "Save": "Išsaugoti",
    "Scan medium wave for stations": "Skenuoti vidutines bangas",
    "Scan the FM band and read station names": "Skenuoti FM juostą ir nuskaityti stočių pavadinimus",
    "See every signal in a range": "Matyti visus signalus ruože",
    "Sensors and remotes": "Jutikliai ir pulteliai",
    "Settings": "Nustatymai",
    "Ship names and positions (AIS)": "Laivų pavadinimai ir pozicijos (AIS)",
    "Ships": "Laivai",
    "Ships and harbours, VHF channel 16": "Laivai ir uostai, VHF 16 kanalas",
    "Show": "Rodyti",
    "Spectrum analyser": "Spektro analizatorius",
    "Squelch": "Triukšmo slopintuvas",
    "Stop decoding": "Stabdyti dekodavimą",
    "Stop recording": "Stabdyti įrašymą",
    "Sweep the whole range for stations": "Perbėgti visą ruožą ieškant stočių",
    "Vaisala RS41 radiosondes: position, altitude, climb rate": "Vaisala RS41 radiozondai: padėtis, aukštis, kilimo greitis",
    "Weather balloons (radiosondes)": "Meteorologiniai zondai (radiozondai)",
    "Weather satellite": "Orų palydovas",
    "Weather stations and remotes, 433/868 MHz": "Orų stotelės ir pulteliai, 433/868 MHz",
    "Which phone networks are on the air": "Kokie mobilieji tinklai eteryje",
    "%@, %@: %d dB above the noise": "%@, %@: %d dB virš triukšmo",
    "%d aircraft": "Lėktuvų: %d",
    "%d ships": "Laivų: %d",
    "Decoder": "Dekoderis",
    "Found signals": "Rasti signalai",
    "No decoder is running. Start one:": "Joks dekoderis neveikia. Paleiskite:",
    "Nothing here yet. Run a scan from Explore.": "Kol kas tuščia. Paleiskite paiešką skiltyje Naršyti.",
    "Picture: %@, %d lines": "Nuotrauka: %@, %d eilučių",
    "Range": "Diapazonas",
    "Rename": "Pervadinti",
    "Found": "Rasta", "Mobile": "Mobilieji", "Search the library": "Ieškoti bibliotekoje",
    "Save pictures": "Išsaugoti nuotraukas",
    "Scan DAB+": "Ieškoti DAB+",
    "Searching for DAB+…": "Ieškoma DAB+…",
    "Strongest signals": "Stipriausi signalai",
    "The Mac is running a decoder whose output is not shown on the phone.": "Mac kompiuteryje veikia dekoderis, kurio duomenys telefone nerodomi.",
    "Waiting for signals…": "Laukiama signalų…",
]

// MARK: - client

struct RS: Decodable {
    struct Sig: Decodable { var snr: Double?; var level: Double?; var stereo: Bool?; var overload: Bool?; var multipath: Double?; var usn: Double?; var offset: Double? }
    struct R: Decodable { var ps: String?; var rt: String?; var pty: String?; var clock: String?; var pi: String? }
    struct Set: Decodable { var gainAuto: Bool?; var gainDB: Double?; var biasTee: Bool?; var nr: Int?; var nb: Bool?; var sam: Bool?
        var eq: Bool?; var ims: Bool?; var softmute: Bool?; var adaptive: Bool?; var stereo: Bool?; var macMuted: Bool?; var squelch: Double? }
    struct Mem: Decodable, Identifiable { var id: String; var name: String; var freq: String; var mode: String }
    struct Res: Decodable, Identifiable, Equatable { var hz: Int; var m: Int; var title: String; var info: Bool?; var id: Int { hz } }
    var device: String?; var hz: Int?; var freq: String?; var mode: Int?; var modeName: String?
    var bw: Int?; var bws: [Int]?; var step: Int?; var fmBwNow: Int?
    var busy: Bool?; var busyText: String?; var progress: Double?
    var signal: Sig?; var rds: R?; var settings: Set?; var memories: [Mem]?; var results: [Res]?; var status: String?
    struct Msg: Decodable, Identifiable { var t: Double; var tag: String; var text: String; var id: String { "\(t)\(tag)\(text)" } }
    struct Plane: Decodable, Identifiable {
        var hex: String; var flight: String; var alt: Int; var speed: Int; var track: Int; var lat: Double; var lon: Double; var pos: Bool
        var id: String { hex }
        var text: String {
            var t = flight.isEmpty ? "ICAO \(hex)" : flight
            if alt != 0 { t += ", \(alt) ft" }
            if speed != 0 { t += ", \(speed) kt, \(track)°" }
            if pos { t += String(format: ", %.3f, %.3f", lat, lon) }
            return t
        }
    }
    struct Boat: Decodable, Identifiable {
        var mmsi: UInt32; var name: String; var speed: Double; var course: Double; var lat: Double; var lon: Double; var pos: Bool
        var id: UInt32 { mmsi }
        var text: String {
            var t = name.isEmpty ? "MMSI \(mmsi)" : name
            if speed > 0 { t += String(format: ", %.1f kn", speed) }
            if course > 0 { t += ", \(Int(course))°" }
            if pos { t += String(format: ", %.3f, %.3f", lat, lon) }
            return t
        }
    }
    struct Sensor: Decodable, Identifiable { var name: String; var reading: String; var id: String { name } }
    struct Pic: Decodable, Identifiable { var apid: Int; var rows: Int; var name: String; var id: Int { apid } }
    struct DabS: Decodable, Identifiable, Equatable {
        var sid: UInt32; var label: String; var bitrate: Int; var plus: Bool; var hz: UInt32; var block: String
        var id: String { "\(hz)-\(sid)" }
        var text: String { "\(label), \(plus ? "DAB+" : "DAB"), \(bitrate) kbit/s, \(block)" }
    }
    struct Dab: Decodable { var sync: Int?; var ensemble: String?; var selected: UInt32?; var dls: String?; var audio: String?; var quality: Int?; var services: [DabS]? }
    struct Sig2: Decodable, Identifiable { var hz: Int; var level: Double; var band: String; var m: Int; var id: Int { hz } }
    var decoder: Int?; var messages: [Msg]?; var aircraft: [Plane]?; var ships: [Boat]?; var sensors: [Sensor]?; var pictures: [Pic]?
    var dab: Dab?; var dabFound: [DabS]?; var recording: Bool?; var canRecord: Bool?; var signals: [Sig2]?
    var freqText: String { freq ?? "" }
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
    @Published var tab = UserDefaults.standard.integer(forKey: "radioTab") { didSet { UserDefaults.standard.set(tab, forKey: "radioTab") } }
    @Published var filter = UserDefaults.standard.integer(forKey: "radioFilter") { didSet { UserDefaults.standard.set(filter, forKey: "radioFilter") } }
    @Published var showSpectrum = false
    var decoder: Int { s.decoder ?? -1 }
    var currentDab: RS.DabS? {
        guard decoder == Activity.dabMode, let sel = s.dab?.selected, sel != 0 else { return nil }
        return (s.dab?.services ?? []).first { $0.sid == sel } ?? (s.dabFound ?? []).first { $0.sid == sel }
    }
    func playDab(_ d: RS.DabS) { send("/api/dab/play", ["sid": "\(d.sid)", "hz": "\(d.hz)"]) }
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
            let ps = st.decoder == Activity.dabMode ? (st.dab?.services ?? []).first { $0.sid == st.dab?.selected }?.label ?? "" : st.rds?.ps ?? ""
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
        rc.nextTrackCommand.addTarget { [weak self] _ in self?.skip(1); return .success }
        rc.previousTrackCommand.addTarget { [weak self] _ in self?.skip(-1); return .success }
    }

    /// next / previous: DAB+ programme while DAB runs, otherwise seek
    func skip(_ dir: Int) { send(decoder == Activity.dabMode ? "/api/dab/step" : "/api/seek", ["dir": "\(dir)"]) }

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
    @State private var settings = false
    var body: some View {
        TabView(selection: $c.tab) {
            NowPlayingView().tabItem { Label(tr("Now playing"), systemImage: "play.circle") }.tag(0)
            ExploreView().tabItem { Label(tr("Explore"), systemImage: "square.grid.2x2") }.tag(1)
            LibraryView().tabItem { Label(tr("Library"), systemImage: "books.vertical") }.tag(2)
            EventsView().tabItem { Label(tr("Events"), systemImage: "list.bullet.rectangle") }.tag(3)
        }
        .navigationTitle(c.serverName)
        .navigationBarTitleDisplayMode(.inline)
        .toolbar {
            ToolbarItem(placement: .topBarLeading) { Button(tr("Disconnect")) { c.disconnect() } }
            ToolbarItem(placement: .topBarTrailing) { Button(tr("Settings")) { settings = true } }
        }
        .sheet(isPresented: $settings) { NavigationStack { SettingsView().toolbar { Button(tr("Done")) { settings = false } } } }
        .sheet(isPresented: $c.showSpectrum) { NavigationStack { SpectrumView().toolbar { Button(tr("Done")) { c.showSpectrum = false } } } }
    }
}

/// Busy bar shown at the top of every tab while a scan runs on the Mac.
struct BusyRow: View {
    @EnvironmentObject var c: RadioClient
    var body: some View {
        if c.s.busy == true {
            ProgressView(value: c.s.progress ?? 0) { Text(c.s.busyText ?? "") }
            Button(tr("Stop")) { c.send("/api/cancel") }
        }
        if !c.message.isEmpty { Text(c.message) }
    }
}

// MARK: - Now playing

struct NowPlayingView: View {
    @EnvironmentObject var c: RadioClient
    @State private var entry = ""
    @State private var unit = "auto"
    @State private var naming = false
    @State private var name = ""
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
        let s = c.s, sig = s.signal
        let wfm = (s.mode ?? 0) == 0
        let dec = c.decoder >= 0
        List {
            Section {
                VStack(alignment: .leading, spacing: 4) {
                    if c.decoder == Activity.dabMode {
                        Text((c.currentDab?.label ?? tr("DAB+ digital radio")) + "  " + (s.freq ?? "")).font(.title2.bold())
                        if let d = s.dab, let dls = d.dls, !dls.isEmpty { Text(dls) }
                    } else if dec {
                        Text(tr("Decoding") + ": " + Activity.title(decoder: c.decoder)).font(.title2.bold())
                    } else {
                        Text("\(s.freq ?? "") \(s.modeName ?? "")\(s.rds?.ps?.isEmpty == false ? "  " + s.rds!.ps! : "")").font(.title2.bold())
                    }
                    Text(trf("Signal %@ dB", String(format: "%.0f", sig?.snr ?? 0))
                         + (!dec && sig?.stereo == true ? ", " + tr("stereo") : "") + (sig?.overload == true ? ", " + tr("overload") : ""))
                    if wfm && !dec { Text(trf("multipath %d %%, USN %d %%, offset %@ kHz", Int(sig?.multipath ?? 0), Int(sig?.usn ?? 0), String(format: "%+.1f", sig?.offset ?? 0))).font(.caption) }
                    if !dec, let pty = s.rds?.pty, !pty.isEmpty { Text(pty).font(.caption) }
                    if !dec, let rt = s.rds?.rt, !rt.isEmpty { Text(rt).font(.callout) }
                }
                .accessibilityElement(children: .combine)
                Button(c.listening ? tr("Stop listening") : tr("Listen")) { c.listening ? c.stopListening() : c.listen() }.font(.headline)
                if dec { Button(tr("Stop decoding")) { c.send("/api/decoder/stop") } }
                BusyRow()
            }
            if !dec {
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
            }
            Section {
                Button(tr("Save this station")) { name = c.currentDab?.label ?? s.rds?.ps ?? ""; naming = true }
                if s.recording == true || s.canRecord == true {
                    Button(s.recording == true ? tr("Stop recording") : tr("Record")) { c.send("/api/record") }
                }
                Button(tr("Status")) { c.announce(s.status ?? "") }
            }
        }
        .alert(tr("Save this station"), isPresented: $naming) {
            TextField(tr("Name"), text: $name)
            Button(tr("Save")) { c.send("/api/memory/save", ["name": name]) }
            Button(tr("Cancel"), role: .cancel) { }
        }
    }
}

// MARK: - Explore (same activities as the Mac and Android apps; pager, voice-radio and phone-network decoders are not offered on the phone)

enum Activity: CaseIterable, Identifiable {
    case fm, am, dab, sw, air, marine, amateur, pmr, cb
    case aircraft, ships, aprs, sensors, sondes, satellite
    case findFM, findAM, findAll, mobile, spectrum
    var id: Self { self }
    static let dabMode = 17
    enum Kind { case listen, decode, discover }
    var kind: Kind {
        switch self {
        case .fm, .am, .dab, .sw, .air, .marine, .amateur, .pmr, .cb: return .listen
        case .aircraft, .ships, .aprs, .sensors, .sondes, .satellite: return .decode
        default: return .discover
        }
    }
    var title: String {
        switch self {
        case .fm: return tr("FM radio")
        case .am: return tr("AM radio")
        case .dab: return tr("DAB+ digital radio")
        case .sw: return tr("Short wave")
        case .air: return tr("Air traffic control")
        case .marine: return tr("Marine radio")
        case .amateur: return tr("Amateur radio")
        case .pmr: return tr("PMR446 walkie-talkies")
        case .cb: return tr("CB radio")
        case .aircraft: return tr("Aircraft tracking")
        case .ships: return tr("Ships")
        case .aprs: return tr("APRS")
        case .sensors: return tr("Sensors and remotes")
        case .sondes: return tr("Weather balloons (radiosondes)")
        case .satellite: return tr("Weather satellite")
        case .findFM: return tr("Find FM stations")
        case .findAM: return tr("Find AM stations")
        case .findAll: return tr("Find everything")
        case .mobile: return tr("Mobile networks")
        case .spectrum: return tr("Spectrum analyser")
        }
    }
    var subtitle: String {
        switch self {
        case .fm: return tr("Music, news and talk on 87.5–108 MHz")
        case .am: return tr("Long and medium wave broadcasts")
        case .dab: return tr("Digital radio programmes on 174–240 MHz, with now-playing text")
        case .sw: return tr("International broadcasts from far away")
        case .air: return tr("Pilots and controllers, 118–137 MHz")
        case .marine: return tr("Ships and harbours, VHF channel 16")
        case .amateur: return tr("Radio amateurs on 2 m")
        case .pmr: return tr("Licence-free handheld radios")
        case .cb: return tr("27 MHz citizens band")
        case .aircraft: return tr("Flights, heights and positions (ADS-B, 1090 MHz)")
        case .ships: return tr("Ship names and positions (AIS)")
        case .aprs: return tr("Amateur positions and messages")
        case .sensors: return tr("Weather stations and remotes, 433/868 MHz")
        case .sondes: return tr("Vaisala RS41 radiosondes: position, altitude, climb rate")
        case .satellite: return tr("Meteor-M pictures on 137 MHz")
        case .findFM: return tr("Scan the FM band and read station names")
        case .findAM: return tr("Scan medium wave for stations")
        case .findAll: return tr("Sweep the whole range for stations")
        case .mobile: return tr("Which phone networks are on the air")
        case .spectrum: return tr("See every signal in a range")
        }
    }
    var icon: String {
        switch self {
        case .fm: return "radio"
        case .am: return "antenna.radiowaves.left.and.right"
        case .dab: return "dot.radiowaves.left.and.right"
        case .sw: return "globe"
        case .air: return "headphones"
        case .marine: return "sailboat"
        case .amateur: return "person.wave.2"
        case .pmr: return "flipphone"
        case .cb: return "car"
        case .aircraft: return "airplane"
        case .ships: return "ferry"
        case .aprs: return "location"
        case .sensors: return "thermometer.medium"
        case .sondes: return "balloon"
        case .satellite: return "globe.europe.africa"
        case .findFM: return "magnifyingglass"
        case .findAM: return "magnifyingglass.circle"
        case .findAll: return "scope"
        case .mobile: return "cellularbars"
        case .spectrum: return "waveform.path.ecg"
        }
    }
    /// sdr mode numbers of the Mac core
    var decoder: Int? {
        switch self {
        case .dab: return 17
        case .aircraft: return 6
        case .ships: return 7
        case .aprs: return 10
        case .sensors: return 11
        case .sondes: return 15
        case .satellite: return 13
        default: return nil
        }
    }
    static func title(decoder d: Int) -> String { allCases.first { $0.decoder == d }?.title ?? tr("Decoder") }

    @MainActor func start(_ c: RadioClient) {
        if let d = decoder { c.send("/api/decoder", ["m": "\(d)"]); c.tab = 3; return }
        func listen(_ hz: Int, _ m: Int, _ st: Int) { c.send("/api/listen", ["hz": "\(hz)", "m": "\(m)", "step": "\(st)"]); c.tab = 0 }
        switch self {
        case .fm: listen(c.s.results?.first { $0.m == 0 && $0.hz >= 87_500_000 && $0.hz <= 108_000_000 }?.hz ?? 96_200_000, 0, 100_000)
        case .am: listen(c.s.results?.first { $0.m == 2 && $0.hz < 1_800_000 }?.hz ?? 531_000, 2, 9_000)
        case .sw: listen(5_900_000, 2, 5_000)
        case .air: listen(118_000_000, 2, 25_000)
        case .marine: listen(156_800_000, 1, 25_000)
        case .amateur: listen(145_500_000, 1, 12_500)
        case .pmr: listen(446_006_250, 1, 12_500)
        case .cb: listen(27_065_000, 1, 10_000)
        case .findFM: c.send("/api/scan/fm"); c.filter = 2; c.tab = 2
        case .findAM: c.send("/api/scan/am", ["band": "mw"]); c.filter = 3; c.tab = 2
        case .findAll: c.send("/api/scan/all", ["vhf": "1", "hf": "1"]); c.filter = 4; c.tab = 2
        case .mobile: c.send("/api/scan/mobile"); c.filter = 4; c.tab = 2
        case .spectrum: c.showSpectrum = true
        default: break
        }
    }
}

struct ActivityRow: View {
    @EnvironmentObject var c: RadioClient
    let a: Activity
    var body: some View {
        Button { a.start(c) } label: {
            Label { VStack(alignment: .leading) { Text(a.title).font(.headline); Text(a.subtitle).font(.caption).foregroundStyle(.secondary) } }
                icon: { Image(systemName: a.icon) }
        }
        .accessibilityElement(children: .ignore)
        .accessibilityLabel(a.title + ". " + a.subtitle)
        .accessibilityAddTraits(.isButton)
    }
}

struct ExploreView: View {
    var body: some View {
        List {
            BusyRow()
            Section(tr("Listen")) { ForEach(Activity.allCases.filter { $0.kind == .listen }) { ActivityRow(a: $0) } }
            Section(tr("Decode")) { ForEach(Activity.allCases.filter { $0.kind == .decode }) { ActivityRow(a: $0) } }
            Section(tr("Discover")) { ForEach(Activity.allCases.filter { $0.kind == .discover }) { ActivityRow(a: $0) } }
        }
    }
}

// MARK: - Library

struct LibraryView: View {
    @EnvironmentObject var c: RadioClient
    @State private var renaming: RS.Mem?
    @State private var search = ""
    @State private var name = ""
    static let filters = ["All", "Favourites", "FM", "AM", "Found", "Mobile", "DAB+"]

    var body: some View {
        let f = c.filter, res = c.s.results ?? []
        let q = search.trimmingCharacters(in: .whitespaces).lowercased()
        let hits = q.isEmpty ? res : res.filter { $0.title.lowercased().contains(q) }
        let fm = hits.filter { $0.m == 0 && $0.hz >= 87_500_000 && $0.hz <= 108_000_000 }
        let mob = hits.filter { $0.info == true }
        let am = hits.filter { $0.m == 2 && !fm.contains($0) && !mob.contains($0) }
        let other = hits.filter { !fm.contains($0) && !am.contains($0) && !mob.contains($0) }
        let mem = (c.s.memories ?? []).filter { q.isEmpty || "\($0.name) \($0.freq)".lowercased().contains(q) }
        let dabs = (c.s.dabFound ?? []).filter { q.isEmpty || $0.text.lowercased().contains(q) }
        let empty: Bool = [mem.isEmpty && hits.isEmpty && dabs.isEmpty, mem.isEmpty, fm.isEmpty, am.isEmpty, other.isEmpty, mob.isEmpty, dabs.isEmpty][min(max(f, 0), 6)]
        List {
            BusyRow()
            Picker(tr("Show"), selection: $c.filter) { ForEach(0..<7) { Text(tr(Self.filters[$0])).tag($0) } }
            Button(f == 3 ? tr("Find AM stations") : f == 4 ? tr("Find everything") : f == 5 ? tr("Mobile networks") : f == 6 ? tr("Scan DAB+") : tr("Find FM stations")) {
                switch f {
                case 3: c.send("/api/scan/am", ["band": "mw"])
                case 4: c.send("/api/scan/all", ["vhf": "1", "hf": "1"])
                case 5: c.send("/api/scan/mobile")
                case 6: c.send("/api/scan/dab")
                default: c.send("/api/scan/fm")
                }
            }.disabled(c.s.busy == true)
            if f == 0 || f == 1, !mem.isEmpty {
                Section(tr("Favourites")) {
                    ForEach(mem) { m in
                        Button("\(m.name), \(m.freq), \(m.mode)") { c.send("/api/memory/play", ["id": m.id]); c.tab = 0 }
                            .swipeActions { Button(role: .destructive) { c.send("/api/memory/delete", ["id": m.id]) } label: { Text(tr("Delete")) } }
                            .accessibilityAction(named: tr("Rename")) { name = m.name; renaming = m }
                            .accessibilityAction(named: tr("Delete")) { c.send("/api/memory/delete", ["id": m.id]) }
                    }
                }
            }
            if f == 0 || f == 2, !fm.isEmpty { Section("FM") { rows(fm) } }
            if f == 0 || f == 3, !am.isEmpty { Section("AM") { rows(am) } }
            if f == 0 || f == 4, !other.isEmpty { Section(tr("Found")) { rows(other) } }
            if f == 0 || f == 5, !mob.isEmpty { Section(tr("Mobile")) { ForEach(mob) { r in Button(r.title) { c.announce(r.title) } } } }
            if f == 0 || f == 6, !dabs.isEmpty {
                Section("DAB+") { ForEach(dabs) { s in Button(s.text) { c.playDab(s); c.tab = 3 } } }
            }
            if empty { Text(tr("Nothing here yet. Run a scan from Explore.")) }
        }
        .searchable(text: $search, prompt: tr("Search the library"))
        .alert(tr("Rename"), isPresented: Binding(get: { renaming != nil }, set: { if !$0 { renaming = nil } })) {
            TextField(tr("Name"), text: $name)
            Button(tr("Save")) { if let m = renaming { c.send("/api/memory/rename", ["id": m.id, "name": name]) }; renaming = nil }
            Button(tr("Cancel"), role: .cancel) { renaming = nil }
        }
    }

    private func rows(_ l: [RS.Res]) -> some View {
        ForEach(l) { r in Button(r.title) { c.send("/api/play", ["hz": "\(r.hz)", "m": "\(r.m)"]); c.tab = 0 } }
    }
}

// MARK: - Events (live decoder output)

struct EventsView: View {
    @EnvironmentObject var c: RadioClient
    var body: some View {
        let s = c.s, d = c.decoder
        List {
            BusyRow()
            if d == -2 {
                Text(tr("The Mac is running a decoder whose output is not shown on the phone."))
                Button(tr("Stop decoding")) { c.send("/api/decoder/stop") }
            } else if d < 0 {
                Text(tr("No decoder is running. Start one:"))
                ForEach(Activity.allCases.filter { $0.kind == .decode || $0 == .dab }) { ActivityRow(a: $0) }
            } else {
                Section {
                    VStack(alignment: .leading, spacing: 4) {
                        Text(hero).font(.title2.bold())
                        Text(Activity.title(decoder: d) + " · " + tr("Live") + " · " + s.freqText)
                        if let h = hint, !h.isEmpty { Text(h).font(.callout) }
                    }.accessibilityElement(children: .combine)
                    if d == Activity.dabMode {
                        HStack {
                            Button(tr("Previous programme")) { c.send("/api/dab/step", ["dir": "-1"]) }
                            Spacer()
                            Button(tr("Next programme")) { c.send("/api/dab/step", ["dir": "1"]) }
                        }.buttonStyle(.bordered)
                        Button(tr("Scan DAB+")) { c.send("/api/scan/dab") }.disabled(s.busy == true)
                        Button(s.recording == true ? tr("Stop recording") : tr("Record")) { c.send("/api/record") }
                    }
                    if d == 13, !(s.pictures ?? []).isEmpty { Button(tr("Save pictures")) { c.send("/api/satellite/save") } }
                    Button(tr("Stop decoding")) { c.send("/api/decoder/stop") }
                }
                Section(tr("Live")) { feed(d) }
            }
        }
    }

    private var hero: String {
        let s = c.s
        switch c.decoder {
        case Activity.dabMode: return c.currentDab?.label ?? ((s.dab?.sync ?? 0) == 0 ? tr("Searching for DAB+…") : tr("Choose a programme"))
        case 6: return trf("%d aircraft", s.aircraft?.count ?? 0)
        case 7: return trf("%d ships", s.ships?.count ?? 0)
        default: return Activity.title(decoder: c.decoder)
        }
    }

    private var hint: String? {
        guard c.decoder == Activity.dabMode, let d = c.s.dab else { return nil }
        return [d.ensemble ?? "", d.audio ?? "", d.dls ?? ""].filter { !$0.isEmpty }.joined(separator: "\n")
    }

    @ViewBuilder private func feed(_ d: Int) -> some View {
        let s = c.s
        switch d {
        case Activity.dabMode:
            let list = (s.dab?.services ?? []).isEmpty ? (s.dabFound ?? []) : (s.dab?.services ?? [])
            ForEach(list) { sv in Button((sv.sid == s.dab?.selected ? "▶ " : "") + sv.text) { c.playDab(sv) } }
        case 6:
            ForEach(s.aircraft ?? []) { a in Text(a.text) }
        case 7:
            ForEach(s.ships ?? []) { sh in Text(sh.text) }
        case 13:
            ForEach(s.pictures ?? []) { p in Text(trf("Picture: %@, %d lines", p.name, p.rows / 8)) }
            messages
        case 11:
            ForEach(s.sensors ?? []) { x in Text("\(x.name): \(x.reading)") }
            messages
        default:
            messages
        }
        if isEmpty(d) { Text(tr("Waiting for signals…")) }
    }

    private func isEmpty(_ d: Int) -> Bool {
        let s = c.s
        switch d {
        case Activity.dabMode: return (s.dab?.services ?? []).isEmpty && (s.dabFound ?? []).isEmpty
        case 6: return (s.aircraft ?? []).isEmpty
        case 7: return (s.ships ?? []).isEmpty
        default: return (s.messages ?? []).isEmpty && (s.sensors ?? []).isEmpty && (s.pictures ?? []).isEmpty
        }
    }

    private var messages: some View {
        ForEach(c.s.messages ?? []) { m in
            Text(Date(timeIntervalSince1970: m.t).formatted(date: .omitted, time: .standard) + "  " + (m.tag.isEmpty ? "" : m.tag + ": ") + m.text)
        }
    }
}

// MARK: - Spectrum

struct SpectrumView: View {
    @EnvironmentObject var c: RadioClient
    static let ranges: [(String, Double, Double)] = [
        ("FM 87.5–108 MHz", 87.5e6, 108e6), ("Air 118–137 MHz", 118e6, 137e6), ("2 m 144–146 MHz", 144e6, 146e6),
        ("Marine 156–163 MHz", 156e6, 163e6), ("DAB 174–240 MHz", 174e6, 240e6), ("70 cm 430–440 MHz", 430e6, 440e6),
        ("PMR446", 446e6, 446.2e6), ("HF 0.5–30 MHz", 0.5e6, 30e6), ("VHF/UHF 30–1766 MHz", 30e6, 1766e6)]
    var body: some View {
        List {
            BusyRow()
            Section(tr("Range")) {
                ForEach(Self.ranges, id: \.0) { r in Button(r.0) { c.send("/api/spectrum", ["from": "\(Int(r.1))", "to": "\(Int(r.2))"]) }.disabled(c.s.busy == true) }
            }
            Section(tr("Strongest signals")) {
                ForEach(c.s.signals ?? []) { g in
                    Button(trf("%@, %@: %d dB above the noise", fmtHz(g.hz), g.band, Int(g.level))) {
                        c.send("/api/play", ["hz": "\(g.hz)", "m": "\(g.m)"]); c.showSpectrum = false; c.tab = 0
                    }
                }
            }
        }
        .navigationTitle(tr("Spectrum analyser"))
    }
}

func fmtHz(_ hz: Int) -> String { hz >= 1_000_000 ? String(format: "%.3f MHz", Double(hz) / 1e6) : String(format: "%.0f kHz", Double(hz) / 1e3) }

// MARK: - Settings

struct SettingsView: View {
    @EnvironmentObject var c: RadioClient
    @State private var gain = 30.0
    @State private var editingGain = false
    var body: some View {
        let st = c.s.settings
        let wfm = (c.s.mode ?? 0) == 0
        List {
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
                Picker(tr("Squelch"), selection: Binding(get: { Int(st?.squelch ?? 0) }, set: { c.send("/api/set", ["squelch": "\($0)"]) })) {
                    Text(tr("Off")).tag(0); Text("6 dB").tag(6); Text("10 dB").tag(10); Text("15 dB").tag(15)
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
        .navigationTitle(tr("Settings"))
        .onAppear { gain = st?.gainDB ?? 30 }
        .onChange(of: c.s.settings?.gainDB) { _, v in if !editingGain, let v { gain = v } }
    }

    private func bind(_ v: Bool, _ key: String) -> Binding<Bool> {
        Binding(get: { v }, set: { c.send("/api/set", [key: $0 ? "1" : "0"]) })
    }
}
