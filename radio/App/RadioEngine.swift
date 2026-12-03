import Foundation
import AppKit
import AVFoundation

enum DeviceState: Equatable { case connecting, ready, noDevice, busy, lost }

final class Backend: @unchecked Sendable {
    let q = DispatchQueue(label: "rtlradio.backend", qos: .userInitiated)
    var ctx: OpaquePointer?
    let cancelPtr: UnsafeMutablePointer<Int32> = {
        let p = UnsafeMutablePointer<Int32>.allocate(capacity: 1)
        p.pointee = 0
        return p
    }()
    var cancel: Int32 {
        get { cancelPtr.pointee }
        set { cancelPtr.pointee = newValue }
    }
}

final class RadioEngine: ObservableObject {
    @Published var deviceState: DeviceState = .connecting { didSet { updateSleepPrevention() } }
    @Published var freq: UInt32 = UInt32(UserDefaults.standard.integer(forKey: "freq") > 0 ? UserDefaults.standard.integer(forKey: "freq") : 96_200_000)
    @Published var mode: Mode = Mode(rawValue: UserDefaults.standard.integer(forKey: "mode")) ?? .wfm
    @Published var bandwidth: Int = UserDefaults.standard.integer(forKey: "bandwidth")
    @Published var step: Int = UserDefaults.standard.object(forKey: "step") as? Int ?? 100_000
    @Published var volume: Double = UserDefaults.standard.object(forKey: "volume") as? Double ?? 0.35 { didSet { applyVolume() } }
    @Published var muted = false { didSet { applyVolume(); updateSleepPrevention() } }
    @Published var squelch: Double = 0 { didSet { let s = squelch; be.q.async { if let c = self.be.ctx { sdr_set_squelch(c, s) } } } }
    @Published var stereoOn = true { didSet { let s = stereoOn; be.q.async { if let c = self.be.ctx { sdr_set_stereo(c, s ? 1 : 0) } } } }
    @Published var nrLevel: Int = UserDefaults.standard.integer(forKey: "nrLevel") { didSet { UserDefaults.standard.set(nrLevel, forKey: "nrLevel"); applyDSP() } }
    @Published var noiseBlanker: Bool = UserDefaults.standard.bool(forKey: "nbOn") { didSet { UserDefaults.standard.set(noiseBlanker, forKey: "nbOn"); applyDSP() } }
    @Published var syncAM: Bool = UserDefaults.standard.object(forKey: "samOn") as? Bool ?? true { didSet { UserDefaults.standard.set(syncAM, forKey: "samOn"); applyDSP() } }
    @Published var fmEQ: Bool = UserDefaults.standard.object(forKey: "fmEQ") as? Bool ?? true { didSet { UserDefaults.standard.set(fmEQ, forKey: "fmEQ"); applyDSP() } }
    @Published var fmIMS: Bool = UserDefaults.standard.object(forKey: "fmIMS") as? Bool ?? true { didSet { UserDefaults.standard.set(fmIMS, forKey: "fmIMS"); applyDSP() } }
    @Published var softMute: Bool = UserDefaults.standard.bool(forKey: "softMute") { didSet { UserDefaults.standard.set(softMute, forKey: "softMute"); applyDSP() } }
    @Published var adaptiveFM: Bool = UserDefaults.standard.object(forKey: "adaptiveFM") as? Bool ?? true { didSet { UserDefaults.standard.set(adaptiveFM, forKey: "adaptiveFM"); applyDSP() } }
    /// Fast-changing values live in a separate model so only the small views that show them redraw
    /// (redrawing the whole window several times a second made the VoiceOver cursor jump).
    let live = LiveModel()
    var fmBandwidthNow: Int { get { live.fmBandwidthNow } set { live.fmBandwidthNow = newValue } }
    var status: RadioStatus { get { live.status } set { live.status = newValue } }
    var rds: RDSInfo { get { live.rds } set { live.rds = newValue } }
    var spectrum: [Float] { get { live.spectrum } set { live.spectrum = newValue } }
    @Published var recordingURL: URL? { didSet { updateSleepPrevention() } }
    @Published var busy = false          // seek / scan running
    @Published var busyText = ""
    @Published var progress = 0.0

    @Published var fmStations: [FMStation] = []
    @Published var amStations: [AMStation] = []
    @Published var sweepBins: [Float] = []
    @Published var sweepStart = 0.0
    @Published var sweepBin = 1.0
    @Published var signals: [Signal] = []
    @Published var memories: [Memory] = []
    @Published var stations: [Station] = []

    private let be = Backend()
    private var timer: Timer?
    private var announceWork: DispatchWorkItem?
    private var lastPS = "", lastRT = ""
    private let speech = AVSpeechSynthesizer()

    var announce: Bool { UserDefaults.standard.object(forKey: "announce") as? Bool ?? true }
    var announceRT: Bool { UserDefaults.standard.bool(forKey: "announceRT") }

    private var supportDir: URL {
        let d = FileManager.default.urls(for: .applicationSupportDirectory, in: .userDomainMask)[0].appendingPathComponent("RTL Radio")
        try? FileManager.default.createDirectory(at: d, withIntermediateDirectories: true)
        return d
    }

    // MARK: keep the computer awake while listening (the display may sleep)

    private var sleepActivity: NSObjectProtocol?

    private func updateSleepPrevention() {
        let listening = deviceState == .ready && (!muted || recordingURL != nil)
        if listening && sleepActivity == nil {
            sleepActivity = ProcessInfo.processInfo.beginActivity(options: [.idleSystemSleepDisabled, .userInitiated],
                                                                  reason: "Listening to the radio")
        } else if !listening, let a = sleepActivity {
            ProcessInfo.processInfo.endActivity(a)
            sleepActivity = nil
        }
    }

    // MARK: lifecycle

    private var started = false
    func start() {
        guard !started else { return }
        started = true
        if bandwidth == 0 { bandwidth = mode.defaultBandwidth }
        // bandwidth lists changed (TEF-style FM steps): snap an old saved value to the nearest one
        if UserDefaults.standard.bool(forKey: "shareEnabled") { setSharing(true) }
        if !mode.bandwidths.contains(bandwidth) {
            bandwidth = mode.bandwidths.min(by: { abs($0 - bandwidth) < abs($1 - bandwidth) }) ?? mode.defaultBandwidth
        }
        if let d = try? Data(contentsOf: supportDir.appendingPathComponent("memories.json")),
           let m = try? JSONDecoder().decode([Memory].self, from: d) { memories = m }
        if let d = try? Data(contentsOf: supportDir.appendingPathComponent("fm.json")),
           let m = try? JSONDecoder().decode([FMStation].self, from: d) { fmStations = m }
        open()
        timer = Timer.scheduledTimer(withTimeInterval: 0.25, repeats: true) { [weak self] _ in self?.poll() }
        NotificationCenter.default.addObserver(forName: NSApplication.willTerminateNotification, object: nil, queue: nil) { [weak self] _ in
            self?.shutdown()
        }
    }

    // MARK: iPhone sharing

    var server: RadioServer?
    func setSharing(_ on: Bool) {
        UserDefaults.standard.set(on, forKey: "shareEnabled")
        if on { if server == nil { server = RadioServer(engine: self) }; server?.start() } else { server?.stop() }
    }
    /// connect (fd >= 0) or disconnect (-1) the iPhone audio stream
    func setAudioTap(fd: Int32) { be.q.async { if let c = self.be.ctx { sdr_set_audio_tap(c, fd) } } }

    func shutdown() {
        be.q.sync { if let c = be.ctx { sdr_close(c); be.ctx = nil } }
    }

    func open() {
        deviceState = .connecting
        let gainAuto = UserDefaults.standard.object(forKey: "gainAuto") as? Bool ?? true
        let gain = UserDefaults.standard.object(forKey: "gainDB") as? Double ?? 30
        let ppm = UserDefaults.standard.integer(forKey: "ppm")
        let bias = UserDefaults.standard.bool(forKey: "biasTee")
        let de = UserDefaults.standard.object(forKey: "deemph") as? Int ?? 50
        let f = freq, m = mode, bw = bandwidth, v = Float(volume), sq = squelch, st = stereoOn
        be.q.async {
            if let c = self.be.ctx { sdr_close(c); self.be.ctx = nil }
            var err = [CChar](repeating: 0, count: 64)
            let c = sdr_open(0, &err, err.count)
            let e = String(cString: err)
            if let c {
                sdr_set_gain(c, gainAuto ? -1 : Int32(gain * 10))
                if ppm != 0 { sdr_set_ppm(c, Int32(ppm)) }
                if bias { sdr_set_bias_tee(c, 1) }
                sdr_set_deemphasis(c, Int32(de))
                sdr_set_mode(c, Int32(m.rawValue), Int32(bw))
                sdr_set_volume(c, v)
                sdr_set_squelch(c, sq)
                sdr_set_stereo(c, st ? 1 : 0)
                sdr_tune(c, f)
            }
            DispatchQueue.main.async { self.applyDSP() }
            self.be.ctx = c
            DispatchQueue.main.async {
                self.deviceState = c != nil ? .ready : (e == "busy" ? .busy : .noDevice)
                if c != nil { self.scheduleAnnounce() }
            }
        }
    }

    func applyGain() {
        let gainAuto = UserDefaults.standard.object(forKey: "gainAuto") as? Bool ?? true
        let gain = UserDefaults.standard.object(forKey: "gainDB") as? Double ?? 30
        be.q.async { if let c = self.be.ctx { sdr_set_gain(c, gainAuto ? -1 : Int32(gain * 10)) } }
    }
    func setMaxGain() {
        UserDefaults.standard.set(false, forKey: "gainAuto")
        UserDefaults.standard.set(49.6, forKey: "gainDB")
        applyGain()
        say(tr("Maximum gain (49.6 dB)"))
    }

    func setExtraGain() {
        UserDefaults.standard.set(false, forKey: "gainAuto")
        UserDefaults.standard.set(73.5, forKey: "gainDB")
        applyGain()
        say(tr("Extra maximum (73.5 dB)"))
    }

    func gainStep(_ d: Double) {
        let cur = UserDefaults.standard.object(forKey: "gainDB") as? Double ?? 30
        let v = min(73.5, max(0, cur + d))
        UserDefaults.standard.set(false, forKey: "gainAuto")
        UserDefaults.standard.set(v, forKey: "gainDB")
        applyGain()
        say(trf("%@ dB", String(format: "%.1f", v)))
    }

    func setAutoGain() {
        UserDefaults.standard.set(true, forKey: "gainAuto")
        applyGain()
        say(tr("Automatic gain"))
    }

    func applyBias() { let b = UserDefaults.standard.bool(forKey: "biasTee"); be.q.async { if let c = self.be.ctx { sdr_set_bias_tee(c, b ? 1 : 0) } } }
    func applyPPM() { let p = UserDefaults.standard.integer(forKey: "ppm"); be.q.async { if let c = self.be.ctx { sdr_set_ppm(c, Int32(p)) } } }
    func applyDeemph() { let d = UserDefaults.standard.object(forKey: "deemph") as? Int ?? 50; be.q.async { if let c = self.be.ctx { sdr_set_deemphasis(c, Int32(d)) } } }

    func applyDSP() {
        let nr = nrLevel, nb = noiseBlanker, sam = syncAM, afm = adaptiveFM, eq = fmEQ, ims = fmIMS, sm = softMute
        be.q.async {
            guard let c = self.be.ctx else { return }
            sdr_set_fm_eq(c, eq ? 1 : 0)
            sdr_set_fm_ims(c, ims ? 1 : 0)
            sdr_set_softmute(c, sm ? 1 : 0)
            sdr_set_noise_reduction(c, Int32(nr))
            sdr_set_noise_blanker(c, nb ? 1 : 0)
            sdr_set_sync_am(c, sam ? 1 : 0)
            sdr_set_adaptive_fm(c, afm ? 1 : 0)
        }
    }

    /// Find the tuner gain with the best signal-to-noise for the current station.
    func optimizeGain() {
        guard !busy else { return }
        busy = true
        busyText = tr("Optimizing gain…")
        progress = 0
        be.cancel = 0
        say(tr("Optimizing gain…"))
        be.q.async {
            guard let c = self.be.ctx else { DispatchQueue.main.async { self.busy = false }; return }
            let g = sdr_optimize_gain(c, self.be.cancelPtr)
            var s = sdr_status()
            usleep(600_000)
            sdr_get_status(c, &s)
            DispatchQueue.main.async {
                self.busy = false
                if g >= 0 {
                    UserDefaults.standard.set(false, forKey: "gainAuto")
                    UserDefaults.standard.set(Double(g) / 10, forKey: "gainDB")
                    self.say(trf("Best gain %@ dB, signal %@ dB", String(format: "%.1f", Double(g) / 10), String(format: "%.0f", s.snr_db)))
                }
            }
        }
    }

    /// Lower the radio while VoiceOver speaks our announcements, so speech is not drowned.
    private var duckWork: DispatchWorkItem?
    private var ducking = false

    private func duck(for text: String) {
        duckWork?.cancel()
        ducking = true
        applyVolume()
        let w = DispatchWorkItem { [weak self] in self?.ducking = false; self?.applyVolume() }
        duckWork = w
        DispatchQueue.main.asyncAfter(deadline: .now() + 1.0 + Double(text.count) * 0.07, execute: w)
    }

    private func applyVolume() {
        UserDefaults.standard.set(volume, forKey: "volume")
        let v = Float(volume) * (ducking ? 0.2 : 1), m = muted
        be.q.async { if let c = self.be.ctx { sdr_set_volume(c, v); sdr_set_muted(c, m ? 1 : 0) } }
    }

    // MARK: tuning

    func tune(_ f: UInt32, mode newMode: Mode? = nil, bandwidth bw: Int? = nil, announce doAnnounce: Bool = true) {
        let clamped = min(max(f, 100_000), 1_766_000_000)
        freq = clamped
        if let newMode { setMode(newMode, bandwidth: bw) }
        UserDefaults.standard.set(Int(clamped), forKey: "freq")
        rds = RDSInfo()
        lastPS = ""; lastRT = ""
        be.q.async { if let c = self.be.ctx { sdr_tune(c, clamped) } }
        if doAnnounce { scheduleAnnounce() }
    }

    func setMode(_ m: Mode, bandwidth bw: Int? = nil) {
        mode = m
        bandwidth = bw ?? m.defaultBandwidth
        UserDefaults.standard.set(m.rawValue, forKey: "mode")
        UserDefaults.standard.set(bandwidth, forKey: "bandwidth")
        let b = bandwidth
        be.q.async { if let c = self.be.ctx { sdr_set_mode(c, Int32(m.rawValue), Int32(b)) } }
        if step > 200_000 || (m != .wfm && step == 100_000 && freq < 30_000_000) { setStep(m == .am ? 9_000 : 5_000) }
    }

    func setBandwidth(_ b: Int) { setMode(mode, bandwidth: b) }
    func setStep(_ s: Int) { step = s; UserDefaults.standard.set(s, forKey: "step") }

    func stepBy(_ dir: Int) {
        var f = Int64(freq) + Int64(dir * step)
        // snap to the step grid
        f = (f / Int64(step)) * Int64(step) + (dir < 0 && f % Int64(step) != 0 ? Int64(step) : 0)
        tune(UInt32(max(100_000, f)))
    }

    /// Automatic mode for a frequency when the user types it in.
    func tuneSmart(_ f: UInt32) {
        let (_, m) = BandPlan.lookup(Double(f))
        let keep = (mode == .wfm && m == .wfm) || (mode != .wfm && m != .wfm && !(f < 30_000_000 && mode == .nfm))
        tune(f, mode: keep ? nil : m)
        if m == .wfm { setStep(100_000) } else if f < 1_800_000 { setStep(9_000) } else if f < 30_000_000 { setStep(5_000) } else if step > 25_000 { setStep(12_500) }
    }

    // MARK: polling

    private func poll() {
        be.q.async {
            guard let c = self.be.ctx else { return }
            if sdr_alive(c) == 0 { DispatchQueue.main.async { self.deviceState = .lost }; return }
            var s = sdr_status()
            sdr_get_status(c, &s)
            var r = sdr_rds()
            sdr_get_rds(c, &r)
            var sp = [Float](repeating: -120, count: 512)
            let n = sdr_get_spectrum(c, &sp, 512, nil)
            let fmbw = Int(sdr_fm_bandwidth(c))
            let st = RadioStatus(level: s.level_db, snr: s.snr_db, stereo: s.stereo != 0, squelchOpen: s.squelch_open != 0, overload: s.overload != 0,
                                 multipath: s.multipath, usn: s.usn, offsetKHz: s.offset_khz)
            var info = RDSInfo()
            info.synced = r.synced != 0
            info.pi = r.pi
            info.hasPI = r.has_pi != 0
            info.pty = Int(r.pty)
            info.ps = cString(r.ps)
            info.psPartial = cString(r.ps_partial)
            info.rt = cString(r.rt)
            info.tp = r.tp != 0
            info.ta = r.ta != 0
            info.groups = r.groups > 0 ? 1 : 0
            if r.has_ct != 0 {
                var comps = DateComponents()
                comps.year = Int(r.ct_year); comps.month = Int(r.ct_month); comps.day = Int(r.ct_day)
                comps.hour = Int(r.ct_hour); comps.minute = Int(r.ct_min)
                comps.timeZone = TimeZone(secondsFromGMT: 0)
                if let d = Calendar(identifier: .gregorian).date(from: comps) {
                    info.clock = d.formatted(date: .abbreviated, time: .shortened)
                }
            }
            info.af = withUnsafeBytes(of: r.af) { Array($0.bindMemory(to: Int32.self).prefix(Int(r.naf))).map { Int($0) } }
            DispatchQueue.main.async {
                var rounded = st
                rounded.snr = st.snr.rounded()
                rounded.level = st.level.rounded()
                if rounded != self.status { self.status = rounded }
                if self.fmBandwidthNow != fmbw { self.fmBandwidthNow = fmbw }
                if self.mode == .wfm && info != self.rds { self.rds = info; self.rdsChanged(info) }
                if n > 0 && self.live.spectrumVisible { self.spectrum = sp }
            }
        }
    }

    private func rdsChanged(_ r: RDSInfo) {
        if !r.ps.isEmpty && r.ps != lastPS {
            let first = lastPS.isEmpty
            lastPS = r.ps
            if !first && announce { say(r.ps) }
        }
        if announceRT && !r.rt.isEmpty && r.rt != lastRT && r.rt.count > 3 {
            lastRT = r.rt
            say(r.rt)
        }
    }

    /// Speak frequency, station and signal shortly after tuning settles.
    private func scheduleAnnounce() {
        announceWork?.cancel()
        let w = DispatchWorkItem { [weak self] in
            guard let self, self.announce else { return }
            self.say(self.statusText())
        }
        announceWork = w
        DispatchQueue.main.asyncAfter(deadline: .now() + (mode == .wfm ? 2.5 : 1.2), execute: w)
    }

    func statusText() -> String {
        var parts = [formatFreq(freq) + " " + mode.label]
        if mode == .wfm {
            if !rds.ps.isEmpty { parts.append(rds.ps) }
            if status.stereo { parts.append(tr("stereo")) }
        }
        if status.snr < 6 { parts.append(tr("no signal")) }
        else { parts.append(trf("signal %@ dB", String(format: "%.0f", status.snr))) }
        if mode == .wfm && status.snr >= 6 {
            parts.append(trf("multipath %d percent, noise %d percent", Int(status.multipath.rounded()), Int(status.usn.rounded())))
        }
        if mode == .wfm && !rds.rt.isEmpty { parts.append(rds.rt) }
        return parts.joined(separator: ", ")
    }

    func say(_ text: String) {
        if NSWorkspace.shared.isVoiceOverEnabled {
            duck(for: text)
            NSAccessibility.post(element: NSApp as Any, notification: .announcementRequested,
                                 userInfo: [.announcement: text, .priority: NSAccessibilityPriorityLevel.high.rawValue])
        }
    }

    // MARK: recording

    var recordingsFolder: URL {
        if let p = UserDefaults.standard.string(forKey: "recordingsPath"), !p.isEmpty { return URL(fileURLWithPath: p) }
        return FileManager.default.urls(for: .musicDirectory, in: .userDomainMask)[0].appendingPathComponent("RTL Radio")
    }

    func toggleRecording() {
        if recordingURL != nil {
            recordingURL = nil
            be.q.async { if let c = self.be.ctx { sdr_record_stop(c) } }
            return
        }
        try? FileManager.default.createDirectory(at: recordingsFolder, withIntermediateDirectories: true)
        let df = DateFormatter(); df.dateFormat = "yyyy-MM-dd HH.mm.ss"
        var name = formatFreq(freq)
        if !rds.ps.isEmpty { name += " " + rds.ps }
        name = name.replacingOccurrences(of: "/", with: "-").replacingOccurrences(of: ":", with: ".")
        let url = recordingsFolder.appendingPathComponent("\(name) \(df.string(from: Date())).wav")
        be.q.async {
            guard let c = self.be.ctx else { return }
            let ok = sdr_record_start(c, url.path) == 0
            DispatchQueue.main.async { if ok { self.recordingURL = url } }
        }
    }

    // MARK: memories

    func saveMemory(name: String? = nil) {
        var n = name ?? (rds.ps.isEmpty ? formatFreq(freq) : rds.ps)
        if n.isEmpty { n = formatFreq(freq) }
        memories.append(Memory(name: n, freq: freq, mode: mode, bandwidth: bandwidth))
        persistMemories()
        say(n)
    }

    func persistMemories() {
        if let d = try? JSONEncoder().encode(memories) { try? d.write(to: supportDir.appendingPathComponent("memories.json")) }
    }

    // MARK: sweeps

    func cancelBusy() { be.cancel = 1 }

    /// Runs a sweep on the backend queue; result delivered on main.
    private func sweep(_ start: Double, _ stop: Double, res: Double, label: String, done: @escaping ([Float], Double, Double) -> Void) {
        busy = true
        busyText = label
        progress = 0
        be.cancel = 0
        let unmanaged = Unmanaged.passUnretained(self).toOpaque()
        be.q.async {
            guard let c = self.be.ctx else { DispatchQueue.main.async { self.busy = false }; return }
            var out: UnsafeMutablePointer<Float>?
            var first = 0.0, bin = 0.0
            let n = sdr_sweep(c, start, stop, res, &out, &first, &bin, self.be.cancelPtr, { frac, user in
                guard let user else { return }
                let e = Unmanaged<RadioEngine>.fromOpaque(user).takeUnretainedValue()
                DispatchQueue.main.async { e.progress = frac }
            }, unmanaged)
            var arr: [Float] = []
            if let out, n > 0 { arr = Array(UnsafeBufferPointer(start: out, count: Int(n))); sdr_free(out) }
            DispatchQueue.main.async { done(arr, first, bin) }
        }
    }

    /// Noise floor: 25th percentile in a sliding window.
    static func floorLevels(_ bins: [Float], window: Int) -> [Float] {
        guard !bins.isEmpty else { return [] }
        var out = [Float](repeating: 0, count: bins.count)
        let w = max(16, window)
        var i = 0
        while i < bins.count {
            let a = max(0, i - w / 2), b = min(bins.count, i + w / 2)
            let sorted = bins[a..<b].sorted()
            let v = sorted[sorted.count / 4]
            let end = min(bins.count, i + max(1, w / 8))
            for k in i..<end { out[k] = v }
            i = end
        }
        return out
    }

    func spectrumScan(from: Double, to: Double, threshold: Double) {
        let span = to - from
        let res = span > 200e6 ? 15_000.0 : span > 20e6 ? 4_000.0 : 1_000.0
        let prevMute = muted
        muted = true
        sweep(from, to, res: res, label: tr("Scanning…")) { bins, first, bin in
            self.muted = prevMute
            self.busy = false
            self.sweepBins = bins
            self.sweepStart = first
            self.sweepBin = bin
            self.signals = Self.detect(bins, first: first, bin: bin, threshold: Float(threshold))
            self.say(trf("Found %d signals", self.signals.count))
        }
    }

    static func detect(_ bins: [Float], first: Double, bin: Double, threshold: Float) -> [Signal] {
        let floor = floorLevels(bins, window: Int(1_000_000 / bin))
        var out: [Signal] = []
        var i = 0
        while i < bins.count {
            if bins[i] - floor[i] < threshold { i += 1; continue }
            var j = i, pk = i
            while j < bins.count && bins[j] - floor[j] > threshold - 6 { if bins[j] > bins[pk] { pk = j }; j += 1 }
            let f = first + (Double(pk) + 0.5) * bin
            let width = Double(j - i) * bin
            let (band, mode) = BandPlan.lookup(f)
            out.append(Signal(freq: UInt32(max(0, f.rounded())), level: Double(bins[pk] - floor[pk]), width: width, band: band, mode: mode,
                              spur: BandPlan.isSpur(f, width: width)))
            i = j + 1
        }
        if out.count > 800 { out = Array(out.sorted { $0.level > $1.level }.prefix(800)).sorted { $0.freq < $1.freq } }
        return out
    }

    /// FM band scan with RDS station names.
    func scanFM() {
        let prevFreq = freq, prevMode = mode
        let prevMute = muted
        muted = true
        sweep(87.5e6, 108.1e6, res: 5_000, label: tr("Scanning…")) { bins, first, bin in
            guard !bins.isEmpty else { self.busy = false; self.muted = prevMute; return }
            let floor = Self.floorLevels(bins, window: Int(2_000_000 / bin))
            var cands: [(UInt32, Double)] = []
            var f = 87_600_000.0
            var levels: [(UInt32, Double)] = []
            while f <= 108_000_000 {
                let a = Int((f - 60_000 - first) / bin), b = Int((f + 60_000 - first) / bin)
                var mx: Float = -200, fl: Float = 0
                for k in max(0, a)...min(bins.count - 1, b) where bins[k] > mx { mx = bins[k]; fl = floor[k] }
                levels.append((UInt32(f), Double(mx - fl)))
                f += 100_000
            }
            for k in levels.indices where levels[k].1 > 15 {
                let l = levels[k].1
                if (k == 0 || l >= levels[k - 1].1) && (k == levels.count - 1 || l >= levels[k + 1].1) { cands.append(levels[k]) }
            }
            self.setMode(.wfm)
            self.busyText = tr("Searching RDS…")
            self.be.q.async {
                guard let c = self.be.ctx else { return }
                var found: [FMStation] = []
                for (i, cand) in cands.enumerated() {
                    if self.be.cancel != 0 { break }
                    sdr_tune(c, cand.0)
                    var r = sdr_rds()
                    var t = 0
                    while t < 45 && self.be.cancel == 0 {
                        usleep(100_000); t += 1
                        sdr_get_rds(c, &r)
                        if r.ps.0 != 0 && t > 12 && r.groups > 10 { break }
                        if t == 20 && r.synced == 0 && r.groups == 0 { break } // no RDS
                    }
                    var s = sdr_status()
                    sdr_get_status(c, &s)
                    found.append(FMStation(freq: cand.0, level: cand.1, ps: cString(r.ps), rt: cString(r.rt), pty: Int(r.pty), pi: r.pi, stereo: s.stereo != 0))
                    let name = cString(r.ps)
                    DispatchQueue.main.async {
                        self.progress = Double(i + 1) / Double(max(cands.count, 1))
                        if !name.isEmpty { self.say(formatFreq(cand.0) + " " + name) }
                    }
                }
                DispatchQueue.main.async {
                    self.busy = false
                    self.muted = prevMute
                    self.fmStations = found
                    if let d = try? JSONEncoder().encode(found) { try? d.write(to: self.supportDir.appendingPathComponent("fm.json")) }
                    self.tune(prevFreq, mode: prevMode, announce: false)
                    self.say(trf("Found %d stations", found.count))
                }
            }
        }
    }

    /// Scan everything the receiver can tune and list listenable stations.
    func scanAllBands(hf: Bool, vhfuhf: Bool, readRDS: Bool, threshold: Double) {
        guard !busy else { return }
        let prevFreq = freq, prevMode = mode, prevMute = muted
        muted = true
        var results: [Station] = []

        func collect(_ bins: [Float], _ first: Double, _ bin: Double, window: Double) {
            let floor = Self.floorLevels(bins, window: Int(window / bin))
            var i = 0
            while i < bins.count {
                if bins[i] - floor[i] < Float(threshold) { i += 1; continue }
                var j = i, pk = i
                while j < bins.count && bins[j] - floor[j] > Float(threshold) - 6 { if bins[j] > bins[pk] { pk = j }; j += 1 }
                let f = first + (Double(pk) + 0.5) * bin
                let width = Double(j - i) * bin
                i = j + 1
                if f < 500_000 || BandPlan.isSpur(f, width: width) { continue }
                let digital = BandPlan.isDigital(f) || width > 300_000
                let ras = BandPlan.raster(f)
                let snapped = digital ? f : (f / ras).rounded() * ras
                let (band, mode) = BandPlan.lookup(snapped)
                let st = Station(freq: UInt32(snapped.rounded()), mode: mode, band: band, level: Double(bins[pk] - floor[pk]), name: "", listenable: !digital)
                if let k = results.firstIndex(where: { $0.freq == st.freq }) { if results[k].level < st.level { results[k] = st } }
                else { results.append(st) }
            }
        }

        func finish() {
            results.sort { $0.freq < $1.freq }
            let fm = results.enumerated().filter { $0.element.mode == .wfm && $0.element.listenable }
            guard readRDS, !fm.isEmpty, be.cancel == 0 else { done(); return }
            busyText = tr("Searching RDS…")
            progress = 0
            setMode(.wfm)
            be.q.async {
                guard let c = self.be.ctx else { return }
                for (n, item) in fm.enumerated() {
                    if self.be.cancel != 0 { break }
                    sdr_tune(c, item.element.freq)
                    var r = sdr_rds()
                    var t = 0
                    while t < 40 && self.be.cancel == 0 {
                        usleep(100_000); t += 1
                        sdr_get_rds(c, &r)
                        if r.ps.0 != 0 && t > 12 && r.groups > 10 { break }
                        if t == 20 && r.synced == 0 && r.groups == 0 { break }
                    }
                    let name = cString(r.ps)
                    DispatchQueue.main.async {
                        results[item.offset].name = name
                        self.progress = Double(n + 1) / Double(fm.count)
                        if !name.isEmpty { self.say(formatFreq(item.element.freq) + " " + name) }
                    }
                }
                DispatchQueue.main.async { done() }
            }
        }

        func done() {
            busy = false
            muted = prevMute
            stations = results
            tune(prevFreq, mode: prevMode, announce: false)
            say(trf("Found %d stations", results.filter(\.listenable).count))
        }

        func vhfStage() {
            guard vhfuhf, be.cancel == 0 else { finish(); return }
            sweep(30e6, 1766e6, res: 5_000, label: tr("Scanning…") + " 30–1766 MHz") { bins, first, bin in
                if !bins.isEmpty { collect(bins, first, bin, window: 2_000_000) }
                finish()
            }
        }

        if hf {
            sweep(500e3, 30e6, res: 500, label: tr("Scanning…") + " 0.5–30 MHz") { bins, first, bin in
                if !bins.isEmpty { collect(bins, first, bin, window: 200_000) }
                vhfStage()
            }
        } else {
            vhfStage()
        }
    }

    func scanAM(_ band: AMBand) {
        let lo = band.ranges.map(\.0).min()!, hi = band.ranges.map(\.1).max()!
        let prevMute = muted
        muted = true
        sweep(lo - 20_000, hi + 20_000, res: 500, label: tr("Scanning…")) { bins, first, bin in
            self.busy = false
            self.muted = prevMute
            guard !bins.isEmpty else { return }
            let floor = Self.floorLevels(bins, window: Int(100_000 / bin))
            var out: [AMStation] = []
            for r in band.ranges {
                var f = (r.0 / Double(band.spacing)).rounded(.up) * Double(band.spacing)
                while f <= r.1 {
                    let a = Int((f - 700 - first) / bin), b = Int((f + 700 - first) / bin)
                    var mx: Float = -200, fl: Float = 0
                    if a >= 0 && b < bins.count {
                        for k in a...b where bins[k] > mx { mx = bins[k]; fl = floor[k] }
                        let snr = Double(mx - fl)
                        if snr > 8 && !BandPlan.isSpur(f, width: 0) { out.append(AMStation(freq: UInt32(f), snr: snr)) }
                    }
                    f += Double(band.spacing)
                }
            }
            self.amStations = out
            self.say(trf("Found %d stations", out.count))
        }
    }

    /// Seek: find the next station in the given direction across the whole tuning range (0.5–1766 MHz).
    func seek(_ dir: Int) {
        guard !busy else { return }
        let origin = Double(freq)
        let prevMute = muted
        muted = true
        be.cancel = 0
        seekWindow(from: origin, dir: dir, origin: origin, prevMute: prevMute)
    }

    private func seekWindow(from: Double, dir: Int, origin: Double, prevMute: Bool) {
        let hfEdge = 30e6, minF = 500e3, maxF = 1_766e6
        let isHF = dir > 0 ? from < hfEdge : from <= hfEdge
        let width = isHF ? 1.5e6 : 8e6
        var lo: Double, hi: Double
        if dir > 0 { lo = from; hi = min(from + width, isHF ? hfEdge : maxF) }
        else { hi = from; lo = max(from - width, isHF ? minF : hfEdge) }
        let res = isHF ? 500.0 : 5_000.0
        let label = (dir > 0 ? tr("Seek up") : tr("Seek down")) + " " + formatFreq(UInt32(dir > 0 ? hi : lo))
        sweep(max(100e3, lo - 30_000), hi + 30_000, res: res, label: label) { bins, first, bin in
            var found: Double?
            if !bins.isEmpty {
                let floor = Self.floorLevels(bins, window: Int((isHF ? 200_000 : 2_000_000) / bin))
                let minSep = max(BandPlan.raster(origin) * 0.6, 3_000)
                var i = 0
                while i < bins.count {
                    let f0 = first + (Double(i) + 0.5) * bin
                    let fmBand = f0 >= 87.5e6 && f0 < 108e6
                    let thr: Float = fmBand ? 15 : 12
                    if bins[i] - floor[i] < thr { i += 1; continue }
                    var j = i, pk = i
                    while j < bins.count && bins[j] - floor[j] > thr - 6 { if bins[j] > bins[pk] { pk = j }; j += 1 }
                    let f = first + (Double(pk) + 0.5) * bin
                    let w = Double(j - i) * bin
                    i = j + 1
                    if f < minF || BandPlan.isSpur(f, width: w) || BandPlan.isDigital(f) || w > 300_000 { continue }
                    let ras = BandPlan.raster(f)
                    let snapped = (f / ras).rounded() * ras
                    guard snapped >= lo - 1, snapped <= hi + 1 else { continue }
                    if dir > 0 ? snapped <= origin + minSep : snapped >= origin - minSep { continue }
                    if found == nil || (dir > 0 ? snapped < found! : snapped > found!) { found = snapped }
                }
            }
            if let t = found {
                self.busy = false
                self.muted = prevMute
                let (_, m) = BandPlan.lookup(t)
                let target = UInt32(max(minF, min(t, maxF)))
                self.tune(target, mode: m)
                if m == .wfm { self.setStep(100_000) } else if t < 1_800_000 { self.setStep(9_000) }
                else if t < hfEdge { self.setStep(5_000) } else { self.setStep(12_500) }
                return
            }
            let atEnd = dir > 0 ? hi >= maxF - 1 : lo <= minF + 1
            if self.be.cancel != 0 || atEnd {
                self.busy = false
                self.muted = prevMute
                self.tune(self.freq)
                self.say(tr("no signal"))
                return
            }
            self.seekWindow(from: dir > 0 ? hi : lo, dir: dir, origin: origin, prevMute: prevMute)
        }
    }
}

func cString<T>(_ tuple: T) -> String {
    var t = tuple
    return withUnsafeBytes(of: &t) { raw in String(decoding: raw.prefix(while: { $0 != 0 }), as: UTF8.self) }
}


/// Values that change several times a second (observed only by the small views that display them).
final class LiveModel: ObservableObject {
    @Published var status = RadioStatus()
    @Published var rds = RDSInfo()
    @Published var spectrum: [Float] = []
    @Published var fmBandwidthNow = 200_000
    var spectrumVisible = false
}
