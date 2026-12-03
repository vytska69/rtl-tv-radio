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
                       "-map", "0:v:0?", "-map", "0:a:0?",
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
                    ["id": ch.id, "number": i + 1, "name": ch.name, "radio": ch.isRadio, "scrambled": ch.scrambled, "weak": ch.isWeakMux]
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
                    if let n = nn.now { o["now"] = n.title; o["nowText"] = n.text }
                    if let x = nn.next { o["next"] = x.title; o["nextStart"] = Int(x.start.timeIntervalSince1970) }
                }
                self.q.async { reply("200 OK", "application/json", self.json(o)) }
            }
            return
        }
        if p == "/api/play" {
            let id = query["id"] ?? ""
            DispatchQueue.main.async {
                guard let e = self.engine, let ch = e.channels.first(where: { $0.id == id }) else {
                    self.q.async { reply("404 Not Found", "application/json", self.json(["error": "no such channel"])) }
                    return
                }
                if e.currentID != ch.id { e.play(ch) }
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
}
