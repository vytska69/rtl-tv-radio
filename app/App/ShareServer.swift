import Foundation
import Network

/// Lets the iPhone app watch: a small HTTP server on the home network (Bonjour "_rtltv._tcp").
///   GET /api/channels           channel list
///   GET /api/play?id=<id>       switch to a channel; answers when the stream is ready, with its playlist URL
///   GET /api/status             current channel, signal, now/next, stream session
///   GET /hls/<session>/...      HLS playlist and segments (H.264 deinterlaced + AAC, made by ffmpeg)
/// The selected service is copied from the tuner through the TS tee into ffmpeg's stdin.
final class ShareServer {
    static let port: UInt16 = 8642
    private weak var engine: TVEngine?
    private var listener: NWListener?
    private let q = DispatchQueue(label: "rtltv.share")
    private var ffmpeg: Process?
    private var pipe: Pipe?
    private(set) var session = ""
    private var sessionDir: URL?
    private var sessionChannel: String?
    private var lastRequest = Date()
    private var idleTimer: Timer?
    private let root: URL = FileManager.default.temporaryDirectory.appendingPathComponent("rtltv-hls", isDirectory: true)

    init(engine: TVEngine) { self.engine = engine }

    var running: Bool { listener != nil }

    func start() {
        guard listener == nil else { return }
        try? FileManager.default.removeItem(at: root)
        try? FileManager.default.createDirectory(at: root, withIntermediateDirectories: true)
        do {
            let l = try NWListener(using: .tcp, on: NWEndpoint.Port(rawValue: Self.port)!)
            l.service = NWListener.Service(name: Host.current().localizedName ?? "RTL TV", type: "_rtltv._tcp")
            l.newConnectionHandler = { [weak self] c in self?.accept(c) }
            l.stateUpdateHandler = { st in dlog("share listener \(st)") }
            l.start(queue: q)
            listener = l
        } catch { dlog("share listener failed: \(error)") }
        // stop converting when nobody has asked for anything for a while (phone closed the app)
        idleTimer = Timer.scheduledTimer(withTimeInterval: 10, repeats: true) { [weak self] _ in
            guard let self else { return }
            self.q.async { if self.ffmpeg != nil && Date().timeIntervalSince(self.lastRequest) > 45 { self.stopStream() } }
        }
    }

    func stop() {
        idleTimer?.invalidate(); idleTimer = nil
        listener?.cancel(); listener = nil
        q.async { self.stopStream() }
    }

    /// called on main when the Mac switches channel: the stream must be rebuilt (other PIDs)
    func channelChanged() {
        guard let e = engine else { return }
        let cur = e.currentID
        q.async { if self.ffmpeg != nil && cur != self.sessionChannel { self.stopStream() } }
    }

    // MARK: streaming

    static var ffmpegPath: String? {
        let bundled = Bundle.main.bundleURL.appendingPathComponent("Contents/MacOS/ffmpeg").path
        for p in [bundled, "/opt/homebrew/bin/ffmpeg", "/usr/local/bin/ffmpeg"] where FileManager.default.isExecutableFile(atPath: p) { return p }
        return nil
    }

    /// which audio stream (n-th audio track of the service) the iPhone stream carries
    private var hlsAudio = 0

    private func startStream(channelID: String) -> Bool {
        stopStream()
        guard let ff = Self.ffmpegPath, let e = engine else { return false }
        let sid = String(UUID().uuidString.prefix(8)).lowercased()
        let dir = root.appendingPathComponent(sid, isDirectory: true)
        try? FileManager.default.createDirectory(at: dir, withIntermediateDirectories: true)
        let p = Process()
        p.executableURL = URL(fileURLWithPath: ff)
        p.arguments = ["-hide_banner", "-loglevel", "warning", "-fflags", "+genpts", "-err_detect", "ignore_err", "-ec", "guess_mvs+deblock",
                       "-analyzeduration", "3000000", "-probesize", "3000000", "-f", "mpegts", "-i", "pipe:0",
                       "-map", "0:v:0?", "-map", "0:a:\(hlsAudio)?",
                       "-vf", "bwdif=mode=send_frame:deint=interlaced",
                       "-c:v", "h264_videotoolbox", "-realtime", "1", "-b:v", "3000k", "-maxrate", "4000k", "-g", "50",
                       "-af", "aresample=async=1000:first_pts=0", "-c:a", "aac", "-b:a", "160k", "-ac", "2", "-ar", "48000",
                       "-f", "hls", "-hls_time", "2", "-hls_list_size", "8",
                       "-hls_flags", "delete_segments+independent_segments+omit_endlist",
                       "-hls_segment_filename", dir.appendingPathComponent("seg%05d.ts").path,
                       dir.appendingPathComponent("index.m3u8").path]
        let pi = Pipe()
        p.standardInput = pi
        p.standardOutput = FileHandle.nullDevice
        let logURL = root.appendingPathComponent("ffmpeg.log")
        FileManager.default.createFile(atPath: logURL.path, contents: nil)
        p.standardError = (try? FileHandle(forWritingTo: logURL)) ?? FileHandle.nullDevice
        do { try p.run() } catch { dlog("ffmpeg failed: \(error)"); return false }
        let fd = pi.fileHandleForWriting.fileDescriptor
        _ = fcntl(fd, F_SETFL, fcntl(fd, F_GETFL) | O_NONBLOCK)
        signal(SIGPIPE, SIG_IGN)
        ffmpeg = p; pipe = pi; session = sid; sessionDir = dir; sessionChannel = channelID
        e.attachStreamer(fd: fd)
        return true
    }

    private func stopStream() {
        engine?.attachStreamer(fd: -1)
        if let p = ffmpeg { p.terminate() }
        try? pipe?.fileHandleForWriting.close()
        ffmpeg = nil; pipe = nil
        if let d = sessionDir { try? FileManager.default.removeItem(at: d) }
        sessionDir = nil; session = ""; sessionChannel = nil
    }

    // MARK: HTTP

    private func accept(_ c: NWConnection) {
        c.start(queue: q)
        receive(c, buffer: Data())
    }

    private func receive(_ c: NWConnection, buffer: Data) {
        c.receive(minimumIncompleteLength: 1, maximumLength: 16384) { [weak self] data, _, done, err in
            guard let self else { c.cancel(); return }
            var buf = buffer
            if let data { buf.append(data) }
            if let r = buf.range(of: Data("\r\n\r\n".utf8)) {
                let head = String(decoding: buf[..<r.lowerBound], as: UTF8.self)
                let line = head.split(separator: "\r\n").first.map(String.init) ?? ""
                let parts = line.split(separator: " ")
                let path = parts.count > 1 ? String(parts[1]) : "/"
                self.lastRequest = Date()
                self.handle(path) { status, type, body in
                    var h = "HTTP/1.1 \(status)\r\nContent-Type: \(type)\r\nContent-Length: \(body.count)\r\n"
                    h += "Cache-Control: no-cache\r\nAccess-Control-Allow-Origin: *\r\nConnection: close\r\n\r\n"
                    var out = Data(h.utf8); out.append(body)
                    c.send(content: out, completion: .contentProcessed { _ in c.cancel() })
                }
                return
            }
            if done || err != nil || buf.count > 65536 { c.cancel(); return }
            self.receive(c, buffer: buf)
        }
    }

    private func json(_ o: Any) -> Data { (try? JSONSerialization.data(withJSONObject: o)) ?? Data("{}".utf8) }

    private func handle(_ path: String, reply: @escaping (String, String, Data) -> Void) {
        let comps = URLComponents(string: path)
        let p = comps?.path ?? path
        let query = Dictionary((comps?.queryItems ?? []).map { ($0.name, $0.value ?? "") }, uniquingKeysWith: { a, _ in a })

        if p == "/api/channels" {
            DispatchQueue.main.async {
                guard let e = self.engine else { return }
                let list: [[String: Any]] = e.channels.enumerated().map { i, ch in
                    var o: [String: Any] = ["id": ch.id, "number": i + 1, "name": ch.name, "radio": ch.isRadio, "scrambled": ch.scrambled,
                                            "weak": ch.isWeakMux, "favorite": ch.favorite]
                    if let n = e.nowNext(ch).now { o["now"] = n.title }
                    return o
                }
                let ready = e.deviceState == .ready
                self.q.async { reply("200 OK", "application/json", self.json(["ready": ready, "server": Host.current().localizedName ?? "Mac", "channels": list])) }
            }
            return
        }
        if p == "/api/status" {
            DispatchQueue.main.async {
                guard let e = self.engine else { return }
                var o: [String: Any] = ["session": self.session, "channel": e.currentID ?? "", "state": "\(e.playState)",
                                        "tee": "\(e.teeStats)",
                                        "cnr": e.signal.cnr, "errors": e.signal.errorPercent, "locked": e.signal.locked, "hasSignal": e.signal.hasSignal]
                if let ch = e.current {
                    o["name"] = ch.name
                    o["number"] = e.number(of: ch)
                    let nn = e.nowNext(ch)
                    if let n = nn.now {
                        o["now"] = n.title; o["nowText"] = n.text
                        o["nowStart"] = Int(n.start.timeIntervalSince1970); o["nowEnd"] = Int(n.end.timeIntervalSince1970)
                    }
                    if let x = nn.next { o["next"] = x.title; o["nextStart"] = Int(x.start.timeIntervalSince1970) }
                }
                self.q.async { reply("200 OK", "application/json", self.json(o)) }
            }
            return
        }
        if p == "/api/play" {
            let id = query["id"] ?? ""
            DispatchQueue.main.async {
                guard let e = self.engine, let ch = e.channels.first(where: { $0.id == id })
                        ?? (e.previewChannel?.id == id ? e.previewChannel : nil)
                        ?? e.manualServices.first(where: { $0.id == id }) else {
                    self.q.async { reply("404 Not Found", "application/json", self.json(["error": "no such channel"])) }
                    return
                }
                if e.currentID != ch.id { e.play(ch, preview: !e.channels.contains(where: { $0.id == ch.id })) }
                self.q.async {
                    guard Self.ffmpegPath != nil else { reply("500 Internal Server Error", "application/json", self.json(["error": "ffmpeg missing"])); return }
                    if self.sessionChannel != ch.id || self.ffmpeg?.isRunning != true { _ = self.startStream(channelID: ch.id) }
                    let sid = self.session
                    // answer when the first segments exist (or after 15 s with an error)
                    func check(_ n: Int) {
                        let pl = self.root.appendingPathComponent(sid).appendingPathComponent("index.m3u8")
                        if let s = try? String(contentsOf: pl, encoding: .utf8), s.components(separatedBy: ".ts").count > 2 {
                            reply("200 OK", "application/json", self.json(["url": "/hls/\(sid)/index.m3u8", "session": sid]))
                        } else if n > 120 || sid != self.session {
                            reply("504 Gateway Timeout", "application/json", self.json(["error": "no signal"]))
                        } else {
                            self.q.asyncAfter(deadline: .now() + 0.25) { check(n + 1) }
                        }
                    }
                    check(0)
                }
            }
            return
        }
        if p.hasPrefix("/api/") && handleControl(p, query, reply) { return }
        if p == "/api/stop" {
            stopStream()
            reply("200 OK", "application/json", json(["ok": true]))
            return
        }
        if p.hasPrefix("/hls/") {
            let rel = String(p.dropFirst(5))
            guard !rel.contains(".."), let d = try? Data(contentsOf: root.appendingPathComponent(rel)) else {
                reply("404 Not Found", "text/plain", Data()); return
            }
            reply("200 OK", rel.hasSuffix(".m3u8") ? "application/vnd.apple.mpegurl" : "video/mp2t", d)
            return
        }
        reply("200 OK", "text/plain; charset=utf-8", Data("RTL TV server. Use the RTL TV iPhone app.\n".utf8))
    }

    // MARK: full remote control

    private func b(_ q: [String: String], _ k: String) -> Bool? { q[k].map { $0 == "1" || $0 == "true" } }

    private func channelJSON(_ e: TVEngine, _ ch: Channel) -> [String: Any] {
        ["id": ch.id, "name": ch.name, "radio": ch.isRadio, "scrambled": ch.scrambled, "weak": ch.isWeakMux,
         "mhz": ch.mhz, "saved": e.isSaved(ch), "favorite": ch.favorite]
    }

    /// state + control endpoints; runs the engine call on main, answers with the new state
    private func handleControl(_ p: String, _ q: [String: String], _ reply: @escaping (String, String, Data) -> Void) -> Bool {
        let known = ["/api/state", "/api/set", "/api/device/reconnect", "/api/scan/start", "/api/scan/stop",
                     "/api/tuner/plan", "/api/tuner/step", "/api/tuner/go", "/api/tuner/seek", "/api/tuner/exact", "/api/tuner/stop",
                     "/api/tuner/save", "/api/tuner/saveall", "/api/boost/start", "/api/boost/stop", "/api/boost/reset",
                     "/api/record/toggle", "/api/epg", "/api/epg/grab", "/api/epg/stop", "/api/channel/rename",
                     "/api/channel/delete", "/api/channel/favorite", "/api/channel/move", "/api/playback/stop", "/api/report",
                     "/api/ppm/set", "/api/ppm/calibrate", "/api/ppm/cancel", "/api/schedule/add", "/api/schedule/cancel", "/api/audio"]
        guard known.contains(p) else { return false }
        DispatchQueue.main.async {
            guard let e = self.engine else { return }
            let d = UserDefaults.standard
            func ch(_ id: String?) -> Channel? { e.channels.first { $0.id == id } }
            func plan() -> [ScanStep] {
                let region = ScanRegion(rawValue: q["region"] ?? "europe") ?? .europe
                return scanPlan(region: region, vhf: self.b(q, "vhf") ?? false, uhf: self.b(q, "uhf") ?? true,
                                from: Double(q["from"] ?? "") ?? 474, to: Double(q["to"] ?? "") ?? 858,
                                step: Double(q["step"] ?? "") ?? 8, bwMHz: Int(q["bw"] ?? "") ?? 8)
            }
            switch p {
            case "/api/set":
                if let v = self.b(q, "gainAuto") { d.set(v, forKey: "gainAuto") }
                if let v = q["gainDB"].flatMap(Double.init) { d.set(min(max(v, 0), 49.6), forKey: "gainDB") }
                if q["gainAuto"] != nil || q["gainDB"] != nil { e.applyGain() }
                if let v = self.b(q, "biasTee") { d.set(v, forKey: "biasTee"); e.applyBias() }
                if let v = self.b(q, "autoBoost") { d.set(v, forKey: "autoBoost") }
                if let v = q["volume"].flatMap(Double.init) { e.volume = min(max(v, 0), 1) }
                if let v = self.b(q, "muted") { e.muted = v }
            case "/api/device/reconnect": e.openDevice()
            case "/api/scan/start": e.autoScan(plan: plan(), keepOthers: self.b(q, "keep") ?? false)
            case "/api/scan/stop": e.cancelScan()
            case "/api/tuner/plan": e.setTunerPlan(plan())
            case "/api/tuner/step": if e.tunerPlan.isEmpty { e.setTunerPlan(plan()) }; e.tunerStep(Int(q["dir"] ?? "1") ?? 1)
            case "/api/tuner/go": if e.tunerPlan.isEmpty { e.setTunerPlan(plan()) }; e.tunerGo(Int(q["index"] ?? "0") ?? 0)
            case "/api/tuner/seek": if e.tunerPlan.isEmpty { e.setTunerPlan(plan()) }; e.tunerSeek(Int(q["dir"] ?? "1") ?? 1)
            case "/api/tuner/exact": e.tunerExact(freqMHz: Double(q["mhz"] ?? "") ?? 0, bwMHz: Int(q["bw"] ?? "8") ?? 8)
            case "/api/tuner/stop": e.tunerStop()
            case "/api/tuner/save": if let c = e.manualServices.first(where: { $0.id == q["id"] }) ?? e.previewChannel { e.save(c) }
            case "/api/tuner/saveall": e.addChannels(e.manualServices)
            case "/api/boost/start": e.boostSignal()
            case "/api/boost/stop": e.cancelBoost()
            case "/api/boost/reset": e.resetBoost()
            case "/api/record/toggle": e.toggleRecording()
            case "/api/epg/grab": e.grabEPG()
            case "/api/epg/stop": e.cancelLongTask()
            case "/api/channel/rename": if let c = ch(q["id"]), let n = q["name"], !n.isEmpty { e.rename(c, to: n) }
            case "/api/channel/delete": if let c = ch(q["id"]) { e.delete(c) }
            case "/api/channel/favorite": if let c = ch(q["id"]) { e.toggleFavorite(c) }
            case "/api/channel/move": if let c = ch(q["id"]) { e.move(c, by: Int(q["delta"] ?? "0") ?? 0) }
            case "/api/playback/stop": e.stopPlayback(); self.q.async { self.stopStream() }
            case "/api/report": if e.deviceReport.isEmpty { e.makeDeviceReport() }
            case "/api/ppm/set": if let v = q["ppm"].flatMap({ Int($0) }) { e.setPPM(v) }
            case "/api/ppm/calibrate": e.calibratePPM()
            case "/api/ppm/cancel": e.cancelCalibrate()
            case "/api/schedule/add":
                if let c = ch(q["id"]), let eid = q["event"].flatMap({ UInt16($0) }), let st = q["start"].flatMap({ Int($0) }),
                   let ev = (e.epg[c.epgKey] ?? []).first(where: { $0.eventId == eid && Int($0.start.timeIntervalSince1970) == st }) {
                    e.scheduleRecording(ev, c)
                }
            case "/api/schedule/cancel": if let sid = q["sid"], !sid.isEmpty { e.cancelScheduled(sid) }
            case "/api/audio":
                let n = max(0, Int(q["n"] ?? "0") ?? 0)
                let count = e.tracks.filter { $0.kind == 2 }.count
                if count == 0 || n < count {
                    // the local player follows too; the phone restarts its stream (new session) to hear the new track
                    if let t = e.tracks.filter({ $0.kind == 2 }).dropFirst(n).first { e.selectAudio(t.index) }
                    self.q.async { self.hlsAudio = n; self.stopStream() }
                }
            default: break
            }
            if p == "/api/epg" {
                guard let c = ch(q["id"]) else { self.q.async { reply("404 Not Found", "application/json", self.json([])) }; return }
                let day = Calendar.current.date(byAdding: .day, value: Int(q["day"] ?? "0") ?? 0, to: Date())!
                let list: [[String: Any]] = e.events(for: c, on: day).map { ev in
                    let sid = e.scheduled.first { $0.channelID == c.id && $0.eventId == ev.eventId && $0.start == ev.start }?.id
                    return ["start": Int(ev.start.timeIntervalSince1970), "duration": ev.duration, "title": ev.title, "text": ev.text,
                            "now": ev.isOn(at: Date()), "eventId": Int(ev.eventId), "scheduled": sid != nil, "sid": sid ?? ""]
                }
                self.q.async { reply("200 OK", "application/json", self.json(list)) }
                return
            }
            if p == "/api/report" {
                let r = e.deviceReport
                self.q.async { reply("200 OK", "text/plain; charset=utf-8", Data(r.utf8)) }
                return
            }
            // state after the action (actions run asynchronously; the phone keeps polling)
            let s = e.signal
            let cur = e.current
            let tunerStep: ScanStep? = e.tunerPlan.indices.contains(e.tunerIndex) ? e.tunerPlan[e.tunerIndex] : nil
            var o: [String: Any] = [
                "device": "\(e.deviceState)",
                "devices": e.devices.map { cString($0.product).isEmpty ? cString($0.name) : cString($0.product) },
                "playState": "\(e.playState)",
                "channel": cur.map { self.channelJSON(e, $0) } ?? NSNull(),
                "signal": ["locked": s.locked, "hasSignal": s.hasSignal, "cnr": s.cnr, "errors": s.errorPercent, "strength": s.strength,
                           "modulation": s.modulation, "codeRate": s.codeRate, "guard": s.guard_, "fft": s.fft, "verdict": s.verdict,
                           "mhz": Double(s.freq) / 1e6],
                "recording": e.recordingURL != nil,
                "recordingSince": e.recordingStart.map { Int($0.timeIntervalSince1970) } ?? 0,
                "boosting": e.boosting, "boostProgress": e.boostProgress,
                "boosted": cur.map { e.boostedFreqs.contains($0.freq) } ?? false,
                "scanning": e.scanning, "scanProgress": e.scanProgress, "scanLog": Array(e.scanLog.suffix(30)),
                "epgGrabbing": e.epgGrabbing, "epgProgress": [e.epgGrabProgress.0, e.epgGrabProgress.1],
                "tuner": ["count": e.tunerPlan.count, "index": e.tunerIndex, "label": tunerStep?.label ?? "",
                          "mhz": tunerStep.map { Double($0.freq) / 1e6 } ?? 0, "seeking": e.tunerSeeking,
                          "message": e.manualMessage, "services": e.manualServices.map { self.channelJSON(e, $0) }],
                "settings": ["gainAuto": e.gainAuto, "gainDB": e.gainDB, "biasTee": e.biasTee, "autoBoost": e.autoBoost,
                             "volume": e.volume, "muted": e.muted],
                "ppm": e.ppm, "calibrating": e.calibrating, "calibrateProgress": e.calibrateProgress,
                "scheduled": e.scheduled.map { ["sid": $0.id, "title": $0.title, "start": Int($0.start.timeIntervalSince1970),
                                                "end": Int($0.end.timeIntervalSince1970)] },
                "audioTracks": e.tracks.filter { $0.kind == 2 }.map { $0.label },
                "audio": self.hlsAudio,
                "session": self.session,
            ]
            if let c = cur {
                let nn = e.nowNext(c)
                if let n = nn.now { o["now"] = n.title }
                if let x = nn.next { o["next"] = x.title }
            }
            self.q.async { reply("200 OK", "application/json", self.json(o)) }
        }
        return true
    }
}
