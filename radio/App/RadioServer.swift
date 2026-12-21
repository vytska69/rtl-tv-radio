import Foundation
import Network

/// Lets the iPhone app listen and control the radio over the home network (Bonjour "_rtlradio._tcp", port 8643).
///   GET /stream.mp3      continuous MP3 audio (like an internet radio station)
///   GET /api/state       frequency, mode, signal, RDS, settings, memories, scan results
///   GET /api/...         tune, step, seek, mode, bandwidth, step size, scans, memories, settings
final class RadioServer {
    static let port: UInt16 = 8643
    private weak var engine: RadioEngine?
    private var listener: NWListener?
    private let q = DispatchQueue(label: "rtlradio.share")
    private var ffmpeg: Process?
    private var inPipe: Pipe?
    private var outPipe: Pipe?
    private var listeners: [NWConnection] = []
    private var lastListener = Date()
    private var idleTimer: Timer?

    init(engine: RadioEngine) { self.engine = engine }

    static var ffmpegPath: String? {
        for p in ["/opt/homebrew/bin/ffmpeg", "/usr/local/bin/ffmpeg"] where FileManager.default.isExecutableFile(atPath: p) { return p }
        return nil
    }

    func start() {
        guard listener == nil else { return }
        do {
            let l = try NWListener(using: .tcp, on: NWEndpoint.Port(rawValue: Self.port)!)
            l.service = NWListener.Service(name: Host.current().localizedName ?? "RTL Radio", type: "_rtlradio._tcp")
            l.newConnectionHandler = { [weak self] c in self?.accept(c) }
            l.start(queue: q)
            listener = l
        } catch { NSLog("radio server: \(error)") }
        idleTimer = Timer.scheduledTimer(withTimeInterval: 10, repeats: true) { [weak self] _ in
            guard let self else { return }
            self.q.async { if self.ffmpeg != nil && self.listeners.isEmpty && Date().timeIntervalSince(self.lastListener) > 20 { self.stopEncoder() } }
        }
    }

    func stop() {
        idleTimer?.invalidate(); idleTimer = nil
        listener?.cancel(); listener = nil
        q.async { self.listeners.forEach { $0.cancel() }; self.listeners.removeAll(); self.stopEncoder() }
    }

    // MARK: audio stream

    private func startEncoder() {
        guard ffmpeg == nil, let ff = Self.ffmpegPath, let e = engine else { return }
        let p = Process()
        p.executableURL = URL(fileURLWithPath: ff)
        p.arguments = ["-hide_banner", "-loglevel", "error", "-f", "s16le", "-ar", "48000", "-ac", "2", "-i", "pipe:0",
                       "-c:a", "libmp3lame", "-b:a", "192k", "-write_xing", "0", "-flush_packets", "1", "-f", "mp3", "pipe:1"]
        let i = Pipe(), o = Pipe()
        p.standardInput = i; p.standardOutput = o; p.standardError = FileHandle.nullDevice
        do { try p.run() } catch { return }
        signal(SIGPIPE, SIG_IGN)
        let fd = i.fileHandleForWriting.fileDescriptor
        _ = fcntl(fd, F_SETFL, fcntl(fd, F_GETFL) | O_NONBLOCK)
        o.fileHandleForReading.readabilityHandler = { [weak self] h in
            let d = h.availableData
            guard let self, !d.isEmpty else { return }
            self.q.async { self.broadcast(d) }
        }
        ffmpeg = p; inPipe = i; outPipe = o
        e.setAudioTap(fd: fd)
    }

    private func stopEncoder() {
        engine?.setAudioTap(fd: -1)
        outPipe?.fileHandleForReading.readabilityHandler = nil
        ffmpeg?.terminate()
        try? inPipe?.fileHandleForWriting.close()
        ffmpeg = nil; inPipe = nil; outPipe = nil
    }

    private func broadcast(_ d: Data) {
        for c in listeners {
            c.send(content: d, completion: .contentProcessed { [weak self] err in
                if err != nil { self?.q.async { self?.drop(c) } }
            })
        }
    }

    private func drop(_ c: NWConnection) {
        c.cancel()
        listeners.removeAll { $0 === c }
        if listeners.isEmpty { lastListener = Date() }
    }

    // MARK: HTTP

    private func accept(_ c: NWConnection) {
        c.start(queue: q)
        receive(c, Data())
    }

    private func receive(_ c: NWConnection, _ buffer: Data) {
        c.receive(minimumIncompleteLength: 1, maximumLength: 16384) { [weak self] data, _, done, err in
            guard let self else { c.cancel(); return }
            var buf = buffer
            if let data { buf.append(data) }
            if let r = buf.range(of: Data("\r\n\r\n".utf8)) {
                let line = String(decoding: buf[..<r.lowerBound], as: UTF8.self).split(separator: "\r\n").first.map(String.init) ?? ""
                let parts = line.split(separator: " ")
                let path = parts.count > 1 ? String(parts[1]) : "/"
                if path.hasPrefix("/stream") {
                    let h = "HTTP/1.0 200 OK\r\nContent-Type: audio/mpeg\r\nCache-Control: no-cache\r\nicy-name: RTL Radio\r\nConnection: close\r\n\r\n"
                    c.send(content: Data(h.utf8), completion: .contentProcessed { _ in })
                    self.listeners.append(c)
                    self.startEncoder()
                    return
                }
                self.handle(path) { status, type, body in
                    var h = "HTTP/1.1 \(status)\r\nContent-Type: \(type)\r\nContent-Length: \(body.count)\r\n"
                    h += "Cache-Control: no-cache\r\nConnection: close\r\n\r\n"
                    var out = Data(h.utf8); out.append(body)
                    c.send(content: out, completion: .contentProcessed { _ in c.cancel() })
                }
                return
            }
            if done || err != nil || buf.count > 65536 { c.cancel(); return }
            self.receive(c, buf)
        }
    }

    private func json(_ o: Any) -> Data { (try? JSONSerialization.data(withJSONObject: o)) ?? Data("{}".utf8) }

    private func handle(_ path: String, reply: @escaping (String, String, Data) -> Void) {
        let comps = URLComponents(string: path)
        let p = comps?.path ?? path
        let qy = Dictionary((comps?.queryItems ?? []).map { ($0.name, $0.value ?? "") }, uniquingKeysWith: { a, _ in a })
        func b(_ k: String) -> Bool? { qy[k].map { $0 == "1" || $0 == "true" } }
        DispatchQueue.main.async {
            guard let e = self.engine else { return }
            let d = UserDefaults.standard
            switch p {
            case "/api/tune": if let hz = qy["hz"].flatMap(UInt32.init) { e.tuneSmart(hz) }
            case "/api/step": e.stepBy(Int(qy["dir"] ?? "1") ?? 1)
            case "/api/seek": e.seek(Int(qy["dir"] ?? "1") ?? 1)
            case "/api/mode": if let m = qy["m"].flatMap(Int.init).flatMap(Mode.init(rawValue:)) { e.setMode(m) }
            case "/api/bw": if let v = qy["hz"].flatMap(Int.init) { e.setBandwidth(v) }
            case "/api/stepsize": if let v = qy["hz"].flatMap(Int.init) { e.setStep(v) }
            case "/api/scan/fm": e.scanFM()
            case "/api/scan/am": if let band = AMBand.all.first(where: { $0.id == qy["band"] }) { e.scanAM(band) }
            case "/api/scan/all": e.scanAllBands(hf: b("hf") ?? false, vhfuhf: b("vhf") ?? true, readRDS: true, threshold: 12)
            case "/api/scan/digital": if let m = qy["m"].flatMap(Int.init).flatMap(Mode.init(rawValue:)) { e.scanDigital(m) }
            case "/api/scan/mobile": e.scanMobile()
            case "/api/cancel": e.cancelBusy()
            case "/api/optimizegain": e.optimizeGain()
            case "/api/memory/save": e.saveMemory(name: (qy["name"] ?? "").isEmpty ? nil : qy["name"])
            case "/api/memory/play":
                if let m = e.memories.first(where: { $0.id.uuidString == qy["id"] }) { e.tune(m.freq, mode: m.mode, bandwidth: m.bandwidth) }
            case "/api/memory/delete":
                e.memories.removeAll { $0.id.uuidString == qy["id"] }; e.persistMemories()
            case "/api/play":   // a scan result: frequency + mode
                if let hz = qy["hz"].flatMap(UInt32.init) { e.tune(hz, mode: qy["m"].flatMap(Int.init).flatMap(Mode.init(rawValue:))) }
            case "/api/set":
                if let v = b("gainAuto") { d.set(v, forKey: "gainAuto") }
                if let v = qy["gainDB"].flatMap(Double.init) { d.set(min(max(v, 0), 73.5), forKey: "gainDB") }
                if qy["gainAuto"] != nil || qy["gainDB"] != nil { e.applyGain() }
                if let v = b("biasTee") { d.set(v, forKey: "biasTee"); e.applyBias() }
                if let v = qy["nr"].flatMap(Int.init) { e.nrLevel = min(max(v, 0), 3) }
                if let v = b("nb") { e.noiseBlanker = v }
                if let v = b("sam") { e.syncAM = v }
                if let v = b("eq") { e.fmEQ = v }
                if let v = b("ims") { e.fmIMS = v }
                if let v = b("softmute") { e.softMute = v }
                if let s = qy["hiss"], let v = Int(s) { e.fmHiss = max(0, min(2, v)) }
                if let v = b("adaptive") { e.adaptiveFM = v }
                if let v = b("stereo") { e.stereoOn = v }
                if let v = b("macMuted") { e.muted = v }
                if let v = qy["squelch"].flatMap(Double.init) { e.squelch = v }
            case "/api/state": break
            default:
                self.q.async { reply("404 Not Found", "text/plain", Data()) }
                return
            }
            let s = e.status, r = e.rds
            let results: [[String: Any]] =
                !e.stations.isEmpty ? e.stations.filter(\.listenable).map { ["hz": $0.freq, "m": $0.mode.rawValue, "title": "\(formatFreq($0.freq)) \($0.name)".trimmingCharacters(in: .whitespaces)] }
                : !e.fmStations.isEmpty ? e.fmStations.map { ["hz": $0.freq, "m": Mode.wfm.rawValue, "title": $0.title] }
                : e.amStations.map { ["hz": $0.freq, "m": Mode.am.rawValue, "title": "\(formatFreq($0.freq)), \(Int($0.snr)) dB"] }
            let o: [String: Any] = [
                "device": "\(e.deviceState)",
                "hz": e.freq, "freq": formatFreq(e.freq), "mode": e.mode.rawValue, "modeName": e.mode.label,
                "bw": e.bandwidth, "bws": e.mode.bandwidths, "step": e.step, "fmBwNow": e.fmBandwidthNow,
                "busy": e.busy, "busyText": e.busyText, "progress": e.progress,
                "signal": ["snr": s.snr, "level": s.level, "stereo": s.stereo, "overload": s.overload,
                           "multipath": s.multipath, "usn": s.usn, "offset": s.offsetKHz],
                "rds": ["ps": r.ps, "rt": r.rt, "pty": ptyName(r.pty), "clock": r.clock, "pi": r.hasPI ? String(format: "%04X", r.pi) : ""],
                "settings": ["gainAuto": d.object(forKey: "gainAuto") as? Bool ?? true, "gainDB": d.object(forKey: "gainDB") as? Double ?? 30,
                             "biasTee": d.bool(forKey: "biasTee"), "nr": e.nrLevel, "nb": e.noiseBlanker, "sam": e.syncAM,
                             "eq": e.fmEQ, "ims": e.fmIMS, "softmute": e.softMute, "hiss": e.fmHiss, "adaptive": e.adaptiveFM, "stereo": e.stereoOn,
                             "macMuted": e.muted, "squelch": e.squelch],
                "memories": e.memories.map { ["id": $0.id.uuidString, "name": $0.name, "freq": formatFreq($0.freq), "mode": $0.mode.label] },
                "results": results,
                "messages": e.messages.prefix(30).map { ["tag": $0.tag, "text": $0.text] },
                "digital": e.digitalStations.map { ["hz": $0.freq, "title": $0.title, "detail": $0.detail, "clear": $0.clear, "decoded": $0.decoded, "level": $0.level] as [String: Any] },
                "stations": e.stations.map { ["hz": $0.freq, "band": $0.band, "level": $0.level, "listenable": $0.listenable] },
                "status": e.statusText(),
            ]
            self.q.async { reply("200 OK", "application/json", self.json(o)) }
        }
    }
}
