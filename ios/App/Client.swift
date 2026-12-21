import Foundation
import Network
import SwiftUI
import UIKit

func tr(_ s: String) -> String { L10n.lt ? (L10n.table[s] ?? s) : s }
func trf(_ s: String, _ a: CVarArg...) -> String { String(format: tr(s), arguments: a) }

enum L10n {
    static var lt: Bool { Locale.preferredLanguages.first?.hasPrefix("lt") ?? false }
    static let table: [String: String] = [
        "Scheduled recordings": "Suplanuoti įrašymai",
        "Nothing scheduled. Pick a programme in the TV guide.": "Nieko nesuplanuota. Pasirinkite laidą TV programoje.",
        "Cancel recording": "Atšaukti įrašymą",
        "Record this programme": "Įrašyti šią laidą",
        "Recording scheduled": "Įrašymas suplanuotas",
        "Frequency correction (ppm)": "Dažnio korekcija (ppm)",
        "Calibrate": "Kalibruoti",
        "Measuring the frequency error, this takes about half a minute…": "Matuojama dažnio paklaida, tai užtrunka apie pusę minutės…",
        "Corrects the dongle's crystal error. Tune to a strong channel, then Calibrate. On a TCXO receiver (e.g. RTL-SDR Blog V4) this is usually near zero.": "Pataiso imtuvo kvarco paklaidą. Prisiderinkite prie stipraus kanalo ir spauskite Kalibruoti. TCXO imtuve (pvz. RTL-SDR Blog V4) ji paprastai artima nuliui.",
        "Audio track": "Garso takelis",
        "TV guide": "TV programa",
        "Scan": "Paieška",
        "Receiver": "Imtuvas",
        "Channel": "Kanalas",
        "Quality": "Kokybė",
        "Errors": "Klaidos",
        "Strength": "Stiprumas",
        "State": "Būsena",
        "Modulation": "Moduliacija",
        "Frequency": "Dažnis",
        "No signal": "Nėra signalo",
        "Gain": "Stiprinimas",
        "Automatic gain": "Automatinis stiprinimas",
        "Bias-T (antenna amplifier power)": "Bias-T (antenos stiprintuvo maitinimas)",
        "Signal boost": "Signalo stiprinimas",
        "Boosting: %d percent": "Stiprinama: %d procentų",
        "Stop signal boost": "Stabdyti signalo stiprinimą",
        "Boost signal": "Stiprinti signalą",
        "Remove signal boost": "Pašalinti signalo stiprinimą",
        "Boost weak channels automatically": "Automatiškai stiprinti silpnus kanalus",
        "Recording on the Mac": "Įrašymas Mac kompiuteryje",
        "Record": "Įrašyti",
        "Stop recording": "Stabdyti įrašymą",
        "Recording since %@": "Įrašoma nuo %@",
        "Mac sound": "Mac garsas",
        "Mute on the Mac": "Nutildyti Mac kompiuteryje",
        "Reconnect": "Prisijungti iš naujo",
        "Device report": "Įrenginio ataskaita",
        "Device report copied.": "Įrenginio ataskaita nukopijuota.",
        "Ready": "Paruoštas",
        "No receiver connected to the Mac": "Prie Mac neprijungtas imtuvas",
        "Receiver busy": "Imtuvas užimtas",
        "Unsupported receiver": "Nepalaikomas imtuvas",
        "Receiver disconnected": "Imtuvas atjungtas",
        "Automatic scan": "Automatinė paieška",
        "Region": "Regionas",
        "Europe": "Europa",
        "Australia": "Australija",
        "Keep channels on frequencies that are not found": "Palikti kanalus dažniuose, kurių nerasta",
        "Scanning…": "Ieškoma…",
        "Stop": "Stabdyti",
        "Start scan": "Pradėti paiešką",
        "Manual tuning (like a radio)": "Rankinis derinimas (kaip radijas)",
        "Channel %@": "Kanalas %@",
        "Previous": "Ankstesnis",
        "Seek down": "Ieškoti žemyn",
        "Seek up": "Ieškoti aukštyn",
        "Frequency, MHz": "Dažnis, MHz",
        "Bandwidth": "Juostos plotis",
        "Tune": "Derinti",
        "saved": "išsaugota",
        "Save": "Išsaugoti",
        "Save all": "Išsaugoti visus",
        "Day": "Diena",
        "Updating guide… %d of %d": "Atnaujinama programa… %d iš %d",
        "Update guide for all channels": "Atnaujinti visų kanalų programą",
        "No programme information": "Nėra programos informacijos",
        "Watch": "Žiūrėti",
        "Close": "Uždaryti",
        "Today": "Šiandien",
        "Tomorrow": "Rytoj",
        "Delete": "Ištrinti",
        "Rename": "Pervadinti",
        "Move up": "Perkelti aukštyn",
        "Move down": "Perkelti žemyn",
        "Name": "Pavadinimas",
        "Cancel": "Atšaukti",
        "Searching for the Mac with RTL TV…": "Ieškomas Mac su RTL TV…",
        "Servers": "Serveriai",
        "Address (e.g. 192.168.1.20)": "Adresas (pvz. 192.168.1.20)",
        "Connect": "Prisijungti",
        "Channels": "Kanalai",
        "Refresh": "Atnaujinti",
        "Radio": "Radijas",
        "scrambled": "užkoduotas",
        "weak signal": "silpnas signalas",
        "Connecting…": "Jungiamasi…",
        "Starting the channel…": "Įjungiamas kanalas…",
        "No signal on this channel.": "Šiame kanale nėra signalo.",
        "Cannot reach the Mac. Is RTL TV open there with iPhone sharing on?": "Nepavyksta pasiekti Mac. Ar ten atidaryta RTL TV ir įjungta „Leisti žiūrėti per iPhone“?",
        "The receiver on the Mac is not ready.": "Imtuvas Mac kompiuteryje neparuoštas.",
        "Next channel": "Kitas kanalas",
        "Previous channel": "Ankstesnis kanalas",
        "Now": "Dabar",
        "Next": "Toliau",
        "Signal %@ dB, errors %d %%": "Signalas %@ dB, klaidos %d %%",
        "Other server": "Kitas serveris",
        "No channels on the Mac yet. Scan for channels there first.": "Mac kompiuteryje dar nėra kanalų. Pirmiausia ten atlikite kanalų paiešką.",
        "Disconnect": "Atsijungti",
        "Signal": "Signalas",
        "favorite": "mėgstamas",
        "All": "Visi",
        "TV": "TV",
        "Favorites": "Mėgstami",
        "Search channels": "Ieškoti kanalų",
        "Add to favorites": "Įtraukti į mėgstamus",
        "Remove from favorites": "Pašalinti iš mėgstamų",
        "%d min left": "liko %d min",
        "Unmute on the Mac": "Įjungti garsą Mac kompiuteryje",
        "Channel info": "Kanalo informacija",
        "No channels yet": "Kanalų dar nėra",
        "Recording": "Įrašoma",
        "Off": "Išjungta",
        "Video": "Vaizdas",
        "More": "Daugiau",
        "On the Mac open RTL TV, Settings, Receiver, and turn on “Allow watching on iPhone”.": "Mac kompiuteryje atidarykite RTL TV, Nustatymai, Imtuvas, ir įjunkite „Leisti žiūrėti per iPhone“.",
    ]
}

struct RemoteChannel: Identifiable, Hashable, Decodable {
    let id: String
    let number: Int
    let name: String
    let radio: Bool
    let scrambled: Bool
    let weak: Bool
    var favorite: Bool? = nil
    var now: String? = nil
    var isFavorite: Bool { favorite ?? false }
    var label: String {
        var s = "\(number). \(name)"
        if radio { s += ", " + tr("Radio") }
        if isFavorite { s += ", " + tr("favorite") }
        if scrambled { s += ", " + tr("scrambled") }
        if weak { s += ", " + tr("weak signal") }
        return s
    }
    /// label plus the programme on air (channel list rows)
    var rowLabel: String {
        guard let now, !now.isEmpty else { return label }
        return label + ", " + tr("Now") + ": " + now
    }
}

struct RemoteStatus: Decodable {
    var session: String?
    var channel: String?
    var name: String?
    var number: Int?
    var cnr: Double?
    var errors: Int?
    var locked: Bool?
    var hasSignal: Bool?
    var now: String?
    var nowText: String?
    var next: String?
    var nextStart: Double?
    var nowStart: Double?
    var nowEnd: Double?
}

struct FoundServer: Identifiable, Hashable {
    let name: String
    let endpoint: NWEndpoint
    var id: String { name }
}

@MainActor
final class Client: ObservableObject {
    @Published var servers: [FoundServer] = []
    @Published var base: URL?
    @Published var serverName = ""
    @Published var channels: [RemoteChannel] = []
    @Published var message = ""
    @Published var status = RemoteStatus()
    @Published var playURL: URL?
    @Published var currentID: String?
    @Published var busy = false
    @Published var state = RState()
    private var browser: NWBrowser?
    private var statusTask: Task<Void, Never>?

    var extra: RemoteChannel?
    var current: RemoteChannel? { channels.first { $0.id == currentID } ?? (extra?.id == currentID ? extra : nil) }

    func startBrowsing() {
        guard browser == nil else { return }
        let b = NWBrowser(for: .bonjour(type: "_rtltv._tcp", domain: nil), using: .tcp)
        b.browseResultsChangedHandler = { [weak self] results, _ in
            let list = results.compactMap { r -> FoundServer? in
                if case let .service(name, _, _, _) = r.endpoint { return FoundServer(name: name, endpoint: r.endpoint) }
                return nil
            }
            Task { @MainActor in
                self?.servers = list.sorted { $0.name < $1.name }
                // connect automatically when there is exactly one Mac and nothing chosen yet
                if let self, self.base == nil, list.count == 1, let only = list.first { self.connect(only) }
            }
        }
        b.start(queue: .main)
        browser = b
        // last manual address
        if base == nil, let s = UserDefaults.standard.string(forKey: "lastAddress"), !s.isEmpty, servers.isEmpty {
            Task { try? await Task.sleep(nanoseconds: 2_500_000_000); if self.base == nil && self.servers.isEmpty { self.connect(address: s) } }
        }
    }

    /// resolve a Bonjour service to host:port with a short TCP connection
    func connect(_ s: FoundServer) {
        message = tr("Connecting…")
        let c = NWConnection(to: s.endpoint, using: .tcp)
        c.stateUpdateHandler = { [weak self] st in
            if case .ready = st, let ep = c.currentPath?.remoteEndpoint, case let .hostPort(host, port) = ep {
                var h = "\(host)"
                if let i = h.firstIndex(of: "%") { h = String(h[..<i]) }          // drop IPv6 zone
                if h.contains(":") { h = "[\(h)]" }
                c.cancel()
                Task { @MainActor in
                    self?.serverName = s.name
                    self?.useBase(URL(string: "http://\(h):\(port.rawValue)"))
                }
            } else if case .failed = st {
                c.cancel()
                Task { @MainActor in self?.message = tr("Cannot reach the Mac. Is RTL TV open there with iPhone sharing on?") }
            }
        }
        c.start(queue: .main)
    }

    func connect(address: String) {
        var a = address.trimmingCharacters(in: .whitespaces)
        if a.isEmpty { return }
        if !a.contains("://") { a = "http://" + a }
        guard var comps = URLComponents(string: a) else { return }
        if comps.port == nil { comps.port = 8642 }
        UserDefaults.standard.set(address, forKey: "lastAddress")
        serverName = comps.host ?? address
        useBase(comps.url)
    }

    private func useBase(_ url: URL?) {
        base = url
        Task { await loadChannels() }
        statusTask?.cancel()
        statusTask = Task { [weak self] in
            while !Task.isCancelled {
                await self?.pollStatus()
                try? await Task.sleep(nanoseconds: 1_500_000_000)
            }
        }
    }

    func disconnect() {
        statusTask?.cancel()
        base = nil; channels = []; playURL = nil; currentID = nil; message = ""
    }

    func getPublic<T: Decodable>(_ path: String) async throws -> T { try await get(path) }

    func text(_ path: String) async throws -> String {
        guard let base, let url = URL(string: path, relativeTo: base) else { throw URLError(.badURL) }
        let (d, _) = try await URLSession.shared.data(from: url)
        return String(decoding: d, as: UTF8.self)
    }

    /// play something that is not in the saved list (a channel found by the manual tuner)
    func playRemote(id: String, name: String) {
        if let ch = channels.first(where: { $0.id == id }) { play(ch); return }
        let tmp = RemoteChannel(id: id, number: 0, name: name, radio: false, scrambled: false, weak: false)
        extra = tmp
        play(tmp)
    }

    func get<T: Decodable>(_ path: String, timeout: TimeInterval = 8) async throws -> T {
        guard let base, let url = URL(string: path, relativeTo: base) else { throw URLError(.badURL) }
        var r = URLRequest(url: url)
        r.timeoutInterval = timeout
        let (d, resp) = try await URLSession.shared.data(for: r)
        if let h = resp as? HTTPURLResponse, h.statusCode == 504 { throw URLError(.cannotLoadFromNetwork) }
        return try JSONDecoder().decode(T.self, from: d)
    }

    struct ChannelsReply: Decodable { let ready: Bool; let server: String; let channels: [RemoteChannel] }
    struct PlayReply: Decodable { let url: String?; let session: String?; let error: String? }

    func loadChannels() async {
        do {
            let r: ChannelsReply = try await get("/api/channels")
            channels = r.channels
            if !r.server.isEmpty { serverName = r.server }
            message = !r.ready ? tr("The receiver on the Mac is not ready.")
                : r.channels.isEmpty ? tr("No channels on the Mac yet. Scan for channels there first.") : ""
        } catch {
            message = tr("Cannot reach the Mac. Is RTL TV open there with iPhone sharing on?")
        }
    }

    func play(_ ch: RemoteChannel) {
        currentID = ch.id
        playURL = nil
        busy = true
        message = tr("Starting the channel…")
        announce(ch.label)
        let id = ch.id.addingPercentEncoding(withAllowedCharacters: .urlQueryAllowed) ?? ch.id
        Task {
            do {
                let r: PlayReply = try await get("/api/play?id=\(id)", timeout: 40)
                guard currentID == ch.id else { return }
                busy = false
                if let u = r.url, let base, let full = URL(string: u, relativeTo: base) {
                    playURL = full.absoluteURL
                    status.session = r.session
                    message = ""
                } else {
                    message = tr("No signal on this channel."); announce(message)
                }
            } catch {
                guard currentID == ch.id else { return }
                busy = false
                message = (error as? URLError)?.code == .cannotLoadFromNetwork ? tr("No signal on this channel.")
                    : tr("Cannot reach the Mac. Is RTL TV open there with iPhone sharing on?")
                announce(message)
            }
        }
    }

    func step(_ d: Int) {
        let list = channels.filter { !$0.weak }
        guard !list.isEmpty else { return }
        let i = list.firstIndex { $0.id == currentID } ?? -1
        play(list[(i + d + list.count) % list.count])
    }

    func pollStatus() async {
        guard base != nil else { return }
        if let st: RState = try? await get("/api/state", timeout: 5) {
            let savedChanged = (st.channel?.saved == true) != (state.channel?.saved == true)
            let scanEnded = state.scanning == true && st.scanning != true
            let tunerSaved = (st.tuner?.services ?? []).filter { $0.saved == true }.count != (state.tuner?.services ?? []).filter { $0.saved == true }.count
            state = st
            if savedChanged || scanEnded || tunerSaved { await loadChannels() }
        }
        if let s: RemoteStatus = try? await get("/api/status", timeout: 5) {
            let oldSession = status.session
            status = s
            // the Mac switched channel itself (or the stream was rebuilt): follow it
            if playURL != nil, let cur = currentID, s.channel != nil, s.channel != cur, let ch = channels.first(where: { $0.id == s.channel }) {
                play(ch)
            } else if playURL != nil, let os = oldSession, !os.isEmpty, (s.session ?? "").isEmpty, let ch = current {
                play(ch)
            }
        }
    }

    /// switch the audio track of the stream: the Mac restarts the stream with that track
    func selectAudio(_ n: Int) {
        guard let ch = current else { return }
        Task {
            let _: RState? = try? await get("/api/audio?n=\(n)", timeout: 10)
            try? await Task.sleep(nanoseconds: 400_000_000)
            play(ch)
        }
    }

    func announce(_ text: String) {
        UIAccessibility.post(notification: .announcement, argument: text)
    }
}
