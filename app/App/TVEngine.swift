import Foundation
import AppKit
import AVFoundation
import CoreMedia

/// Displays CVPixelBuffers from the player in an AVSampleBufferDisplayLayer.
final class VideoSink: @unchecked Sendable {
    let layer = AVSampleBufferDisplayLayer()
    let previewLayer = AVSampleBufferDisplayLayer()
    var frames = 0
    /// reads text shown in the picture
    let text = ScreenTextReader()

    init() {
        layer.videoGravity = .resizeAspect
        layer.backgroundColor = NSColor.black.cgColor
        previewLayer.videoGravity = .resizeAspect
        previewLayer.backgroundColor = NSColor.black.cgColor
    }

    func enqueue(_ pb: CVPixelBuffer) {
        frames += 1
        if frames % 100 == 1 { dlog("video frame \(frames) \(CVPixelBufferGetWidth(pb))x\(CVPixelBufferGetHeight(pb)) layer=\(layer.status.rawValue)") }
        var fmt: CMVideoFormatDescription?
        guard CMVideoFormatDescriptionCreateForImageBuffer(allocator: nil, imageBuffer: pb, formatDescriptionOut: &fmt) == noErr,
              let fmt else { return }
        var timing = CMSampleTimingInfo(duration: .invalid,
                                        presentationTimeStamp: CMClockGetTime(CMClockGetHostTimeClock()),
                                        decodeTimeStamp: .invalid)
        var sb: CMSampleBuffer?
        guard CMSampleBufferCreateReadyWithImageBuffer(allocator: nil, imageBuffer: pb, formatDescription: fmt,
                                                       sampleTiming: &timing, sampleBufferOut: &sb) == noErr,
              let sb else { return }
        if let att = CMSampleBufferGetSampleAttachmentsArray(sb, createIfNecessary: true), CFArrayGetCount(att) > 0 {
            let dict = unsafeBitCast(CFArrayGetValueAtIndex(att, 0), to: CFMutableDictionary.self)
            CFDictionarySetValue(dict, Unmanaged.passUnretained(kCMSampleAttachmentKey_DisplayImmediately).toOpaque(),
                                 Unmanaged.passUnretained(kCFBooleanTrue).toOpaque())
        }
        if layer.status == .failed { layer.flush() }
        layer.enqueue(sb)
        text.offer(pb)
        if previewLayer.superlayer != nil {
            if previewLayer.status == .failed { previewLayer.flush() }
            previewLayer.enqueue(sb)
        }
    }

    func clear() {
        text.reset()
        DispatchQueue.main.async { self.layer.flushAndRemoveImage(); self.previewLayer.flushAndRemoveImage() }
    }
}

/// Everything that touches the C code lives here and is only used on `q`.
final class Backend: @unchecked Sendable {
    let q = DispatchQueue(label: "rtltv.backend", qos: .userInitiated)
    var ctx: OpaquePointer?
    var player: OpaquePointer?
    var tunedFreq: UInt32 = 0
    var tunedBW: UInt32 = 0
    var cancelScan = false
    let genLock = NSLock()
    var _gen = 0
    var gen: Int { genLock.lock(); defer { genLock.unlock() }; return _gen }
    func bump() -> Int { genLock.lock(); defer { genLock.unlock() }; _gen += 1; return _gen }
    var unlockedPolls = 0
    var energy = -1.0, energyAt = Date.distantPast, energyFreq: UInt32 = 0
    /// stream tee shared by the local player and the iPhone streamer
    let tee: UnsafeMutablePointer<ts_tee> = {
        let t = UnsafeMutablePointer<ts_tee>.allocate(capacity: 1)
        t.initialize(to: ts_tee(player: nil, fd: -1, dropped: 0, written: 0, calls: 0))
        return t
    }()
    /// cancel flag read by the C boost loop
    let boostCancel = UnsafeMutablePointer<Int32>.allocate(capacity: 1)
    /// per-frequency boost profiles (backend copy)
    var profiles: [UInt32: dvb_tuning] = [:]
    init() { boostCancel.pointee = 0 }
}

enum DeviceState: Equatable {
    case connecting, ready, noDevice, busy, unsupported, lost
}

enum PlayState: Equatable {
    case idle, tuning, playing, noSignal, scrambled
}

final class PlayerBridge {
    weak var engine: TVEngine?
    let sink: VideoSink
    init(sink: VideoSink) { self.sink = sink }
}

final class TVEngine: ObservableObject {
    // Device
    @Published var deviceState: DeviceState = .connecting
    @Published var devices: [dvb_devinfo] = []

    // Channels / playback
    @Published var channels: [Channel] = []
    @Published var currentID: String?
    @Published var playState: PlayState = .idle {
        didSet {
            updateSleepPrevention()
            guard playState != oldValue else { return }
            if playState == .noSignal { say(signal.hasSignal ? tr("Signal too weak") : tr("No signal")) }
            if playState == .scrambled { say(tr("Scrambled channel")) }
        }
    }
    @Published var signal = SignalInfo()
    @Published var tracks: [TrackInfo] = []
    @Published var audioIndex: Int = -1
    @Published var subtitleIndex: Int = -1
    @Published var videoSize: CGSize = .zero
    @Published var interlaced = false
    @Published var volume: Double = UserDefaults.standard.object(forKey: "volume") as? Double ?? 0.8 {
        didSet { UserDefaults.standard.set(volume, forKey: "volume"); applyVolume() }
    }
    @Published var muted = false { didSet { applyVolume() } }
    @Published var recordingURL: URL? { didSet { updateSleepPrevention() } }
    @Published var recordingStart: Date?
    @Published var scheduled: [ScheduledRecording] = []
    @Published var osdVisible = false

    // EPG
    @Published var epg: [String: [EPGEvent]] = [:]
    @Published var epgGrabbing = false
    @Published var epgGrabProgress = (0, 0)

    // Scan
    @Published var scanning = false { didSet { scanningFlag = scanning } }
    var scanningFlag = false
    @Published var scanProgress = 0.0
    @Published var scanLog: [String] = []
    @Published var manualServices: [Channel] = []
    @Published var manualMessage = ""
    @Published var previewChannel: Channel?
    @Published var tunerPlan: [ScanStep] = []
    @Published var tunerIndex = 0
    @Published var tunerSeeking = false
    var tunerSpeak = false
    /// iPhone sharing (HTTP/HLS server on the home network)
    var share: ShareServer?
    @Published var sharing = false
    @Published var boosting = false { didSet { boostingFlag = boosting } }
    var boostingFlag = false
    @Published var boostProgress = 0
    @Published var calibrating = false
    @Published var calibrateProgress = 0
    @Published var ppm = 0
    /// frequencies that have a saved boost profile
    @Published var boostedFreqs: Set<UInt32> = []
    private var autoBoostTried: Set<UInt32> = []
    private var weakSince: Date?
    @Published var showScan = false
    @Published var showInfo = false
    /// read new text in the picture aloud automatically (adverts, captions, subtitles)
    @Published var autoReadText: Bool = UserDefaults.standard.bool(forKey: "autoReadText") {
        didSet { UserDefaults.standard.set(autoReadText, forKey: "autoReadText"); _ = textHook; sink.text.setAuto(autoReadText) }
    }
    private lazy var textHook: Void = {
        sink.text.speak = { [weak self] t in DispatchQueue.main.async { self?.say(t) } }
        sink.text.noTextMessage = tr("No text on screen")
        sink.text.noPictureMessage = tr("No picture")
        sink.text.setAuto(autoReadText)
        sink.text.warmUp()
    }()
    /// read the text that is in the picture right now
    func readScreenText() { _ = textHook; sink.text.readNow() }

    let sink = VideoSink()
    private let be = Backend()
    private lazy var bridge: PlayerBridge = {
        let b = PlayerBridge(sink: sink)
        b.engine = self
        return b
    }()
    private var signalTimer: Timer?
    private var epgTimer: Timer?
    private var epgVersion: UInt32 = 0
    private var lostLockSince: Date?
    private var zapWork: DispatchWorkItem?
    private var saveEPGWork: DispatchWorkItem?
    private var speakTimer: Timer?
    private let speech = AVSpeechSynthesizer()
    /// antenna aiming tone; while on, the signal is read 3 times a second
    let aimTone = AimTone()
    private var aimTimer: Timer?
    @Published var aiming = false {
        didSet {
            aimTimer?.invalidate(); aimTimer = nil
            if aiming {
                aimTone.start()
                aimTimer = Timer.scheduledTimer(withTimeInterval: 0.33, repeats: true) { [weak self] _ in self?.pollSignal() }
            } else { aimTone.stop() }
        }
    }
    var speakSignal = false {
        didSet { speakTimer?.invalidate(); if speakSignal { startSpeaking() } }
    }

    // MARK: - Keep the display awake while watching

    private var sleepActivity: NSObjectProtocol?

    private func updateSleepPrevention() {
        let watching = playState == .playing || playState == .tuning || recordingURL != nil
        if watching && sleepActivity == nil {
            sleepActivity = ProcessInfo.processInfo.beginActivity(
                options: [.idleDisplaySleepDisabled, .idleSystemSleepDisabled, .userInitiated],
                reason: "Watching TV")
        } else if !watching, let a = sleepActivity {
            ProcessInfo.processInfo.endActivity(a)
            sleepActivity = nil
        }
    }

    // MARK: - Settings

    private var defaults: UserDefaults { .standard }
    var deviceIndex: Int { defaults.integer(forKey: "deviceIndex") }
    var gainAuto: Bool { defaults.object(forKey: "gainAuto") as? Bool ?? true }
    var gainDB: Double { defaults.object(forKey: "gainDB") as? Double ?? 40.2 }
    var biasTee: Bool { defaults.bool(forKey: "biasTee") }
    var deinterlace: Bool { defaults.object(forKey: "deinterlace") as? Bool ?? true }
    var subtitlesDefault: Bool { defaults.bool(forKey: "subtitlesDefault") }
    var audioLanguage: String {
        defaults.string(forKey: "audioLanguage") ?? (L10n.isLithuanian ? "lit" : "eng")
    }
    var announce: Bool { defaults.object(forKey: "announce") as? Bool ?? true }
    var autoBoost: Bool { defaults.object(forKey: "autoBoost") as? Bool ?? false }
    var startLast: Bool { defaults.object(forKey: "startLast") as? Bool ?? true }
    var recordingsFolder: URL {
        if let p = defaults.string(forKey: "recordingsPath"), !p.isEmpty { return URL(fileURLWithPath: p) }
        return FileManager.default.urls(for: .moviesDirectory, in: .userDomainMask)[0].appendingPathComponent("RTL TV")
    }

    private var supportDir: URL {
        let d = FileManager.default.urls(for: .applicationSupportDirectory, in: .userDomainMask)[0]
            .appendingPathComponent("RTL TV", isDirectory: true)
        try? FileManager.default.createDirectory(at: d, withIntermediateDirectories: true)
        return d
    }

    // MARK: - Lifecycle

    private var started = false

    func start() {
        guard !started else { return }
        started = true
        loadChannels()
        loadProfiles()
        if shareEnabled { setSharing(true) }
        loadEPG()
        loadScheduled()
        openDevice()
        signalTimer = Timer.scheduledTimer(withTimeInterval: 1.0, repeats: true) { [weak self] _ in self?.pollSignal() }
        epgTimer = Timer.scheduledTimer(withTimeInterval: 4.0, repeats: true) { [weak self] _ in self?.pollEPG(); self?.checkScheduled() }
        NotificationCenter.default.addObserver(forName: NSApplication.willTerminateNotification, object: nil, queue: nil) { [weak self] _ in
            self?.shutdown()
        }
    }

    func shutdown() {
        saveEPGNow()
        be.q.sync {
            if let c = be.ctx { dvb_record_stop(c); dvb_select_service(c, -1, nil, nil) }
            if let p = be.player { be.tee.pointee.player = nil; player_destroy(p); be.player = nil }
            if let c = be.ctx { dvb_close(c); be.ctx = nil }
        }
    }

    func refreshDevices() {
        be.q.async {
            var arr = [dvb_devinfo](repeating: dvb_devinfo(), count: 8)
            let n = Int(dvb_list_devices(&arr, 8))
            let list = Array(arr.prefix(n))
            DispatchQueue.main.async { self.devices = list }
        }
    }

    func openDevice() {
        deviceState = .connecting
        let idx = deviceIndex, gain = gainAuto ? -1 : Int32(gainDB * 10), bias = biasTee
        be.q.async {
            if let p = self.be.player { self.be.tee.pointee.player = nil; player_destroy(p); self.be.player = nil }
            if let c = self.be.ctx { dvb_close(c); self.be.ctx = nil }
            self.be.tunedFreq = 0
            var arr = [dvb_devinfo](repeating: dvb_devinfo(), count: 8)
            let n = Int(dvb_list_devices(&arr, 8))
            var err = [CChar](repeating: 0, count: 64)
            let c = dvb_open(Int32(n > idx ? idx : 0), Int32(gain), bias ? 1 : 0, &err, err.count)
            let errStr = String(cString: err)
            self.be.ctx = c
            let savedPPM = self.defaults.integer(forKey: "ppm")
            if let c = c, savedPPM != 0 { dvb_set_ppm(c, Int32(savedPPM)) }
            DispatchQueue.main.async {
                self.devices = Array(arr.prefix(n))
                self.ppm = savedPPM
                if c != nil {
                    self.deviceState = .ready
                    if ProcessInfo.processInfo.environment["RTLTV_TEST_TUNER"] != nil {
                        unsetenv("RTLTV_TEST_TUNER")
                        self.setTunerPlan(scanPlan(region: .europe, vhf: false, uhf: true, from: 0, to: 0, step: 0, bwMHz: 8))
                        self.tunerSeek(1)
                        return
                    }
                    if ProcessInfo.processInfo.environment["RTLTV_TEST_REPORT"] != nil {
                        unsetenv("RTLTV_TEST_REPORT")
                        self.makeDeviceReport()
                        return
                    }
                    if ProcessInfo.processInfo.environment["RTLTV_AUTOSCAN"] != nil, self.channels.isEmpty {
                        self.autoScan(plan: scanPlan(region: .europe, vhf: false, uhf: true, from: 0, to: 0, step: 0, bwMHz: 8), keepOthers: false)
                        return
                    }
                    self.resumePlayback()
                } else if errStr == "busy" {
                    self.deviceState = .busy
                } else if errStr == "unsupported-tuner" {
                    self.deviceState = .unsupported
                } else {
                    self.deviceState = .noDevice
                }
            }
        }
    }

    func applyGain() {
        let gain = gainAuto ? -1 : Int32(gainDB * 10)
        be.q.async { if let c = self.be.ctx { dvb_set_gain(c, gain) } }
    }

    func applyBias() {
        let on = biasTee
        be.q.async { if let c = self.be.ctx { dvb_set_bias_tee(c, on ? 1 : 0) } }
    }

    private func resumePlayback() {
        guard !channels.isEmpty else { return }
        var target = channels[0]
        if startLast, let last = defaults.string(forKey: "lastChannel"), let ch = channels.first(where: { $0.id == last }) {
            target = ch
        }
        play(target)
    }

    // MARK: - Channels persistence

    private func loadChannels() {
        let url = supportDir.appendingPathComponent("channels.json")
        if let d = try? Data(contentsOf: url), let list = try? JSONDecoder().decode([Channel].self, from: d) {
            channels = list
        }
    }

    func saveChannels() {
        let url = supportDir.appendingPathComponent("channels.json")
        if let d = try? JSONEncoder().encode(channels) { try? d.write(to: url, options: .atomic) }
    }

    var current: Channel? {
        channels.first { $0.id == currentID } ?? (previewChannel?.id == currentID ? previewChannel : nil)
    }
    func number(of ch: Channel) -> Int { (channels.firstIndex(of: ch) ?? 0) + 1 }

    func toggleFavorite(_ ch: Channel) {
        guard let i = channels.firstIndex(where: { $0.id == ch.id }) else { return }
        channels[i].favorite.toggle()
        saveChannels()
    }

    func rename(_ ch: Channel, to name: String) {
        guard let i = channels.firstIndex(where: { $0.id == ch.id }), !name.isEmpty else { return }
        channels[i].name = name
        saveChannels()
    }

    func delete(_ ch: Channel) {
        channels.removeAll { $0.id == ch.id }
        saveChannels()
        if currentID == ch.id { stopPlayback() }
    }

    func move(_ ch: Channel, by delta: Int) {
        guard let i = channels.firstIndex(where: { $0.id == ch.id }) else { return }
        let j = i + delta
        guard j >= 0, j < channels.count else { return }
        channels.swapAt(i, j)
        saveChannels()
    }

    // MARK: - Playback

    func play(_ ch: Channel, preview: Bool = false) {
        dlog("play \(ch.name) state=\(deviceState)")
        guard deviceState == .ready else { return }
        if boosting && currentID != ch.id { be.boostCancel.pointee = 1 }
        if !preview { previewChannel = nil }
        currentID = ch.id
        _ = textHook
        if !preview { defaults.set(ch.id, forKey: "lastChannel") }
        playState = .tuning
        tracks = []
        audioIndex = -1
        subtitleIndex = -1
        videoSize = .zero
        stopRecording()
        showOSD()
        if announce { announceChannel(ch) }
        // Debounce rapid zapping
        zapWork?.cancel()
        let work = DispatchWorkItem { [weak self] in self?.startChannel(ch) }
        zapWork = work
        be.q.asyncAfter(deadline: .now() + 0.15, execute: work)
    }

    /// tune with the saved boost profile for this frequency (or normal settings)
    private func tuneP(_ c: OpaquePointer, _ freq: UInt32, _ bw: UInt32, _ timeout: Int32) -> Int32 {
        if var t = be.profiles[freq] { t.valid = 1; dvb_set_tuning(c, &t) } else { dvb_set_tuning(c, nil) }
        return dvb_tune(c, freq, bw, timeout)
    }

    // MARK: - Signal boost

    private var profilesURL: URL { supportDir.appendingPathComponent("boost.json") }

    private func loadProfiles() {
        guard let d = try? Data(contentsOf: profilesURL),
              let dict = try? JSONDecoder().decode([String: [Double]].self, from: d) else { return }
        var p: [UInt32: dvb_tuning] = [:]
        for (k, v) in dict {
            guard let f = UInt32(k), v.count >= 18 else { continue }
            let nk = v.count >= Int(DVB_TUNING_NKNOBS) + 4 ? Int(DVB_TUNING_NKNOBS) : 14   // old profiles: 14 knobs
            var t = dvb_tuning()
            t.inc = 1; t.cci = 1; t.aci = 1; t.lg3 = 0x18
            withUnsafeMutablePointer(to: &t.lna) { ptr in
                for i in 0..<nk { ptr[i] = Int32(v[i]) }
            }
            t.cnr_before = v[nk]; t.per_before = v[nk + 1]; t.cnr_after = v[nk + 2]; t.per_after = v[nk + 3]
            t.valid = 1
            p[f] = t
        }
        be.q.async { self.be.profiles = p }
        boostedFreqs = Set(p.keys)
    }

    private func saveProfiles(_ p: [UInt32: dvb_tuning]) {
        var dict: [String: [Double]] = [:]
        for (f, t0) in p {
            var t = t0
            var v: [Double] = withUnsafeMutablePointer(to: &t.lna) { ptr in (0..<Int(DVB_TUNING_NKNOBS)).map { Double(ptr[$0]) } }
            v += [t.cnr_before, t.per_before, t.cnr_after, t.per_after]
            dict[String(f)] = v
        }
        if let d = try? JSONEncoder().encode(dict) { try? d.write(to: profilesURL) }
    }

    /// Optimise the receiver for the current multiplex (1–4 minutes). Playback pauses meanwhile.
    func boostSignal(automatic: Bool = false) {
        guard deviceState == .ready, !boosting, !scanning, let cur = current else { return }
        let freq = cur.freq, bw = cur.bw
        autoBoostTried.insert(freq)
        boosting = true
        boostProgress = 0
        say(automatic ? tr("The signal is weak. Boosting the signal, this takes a few minutes…")
                      : tr("Boosting the signal, this takes a few minutes…"))
        be.boostCancel.pointee = 0
        let wasPlaying = cur
        be.q.async {
            guard let c = self.be.ctx else { return }
            dvb_select_service(c, -1, nil, nil)
            if let p = self.be.player { self.be.tee.pointee.player = nil; player_destroy(p); self.be.player = nil }
            self.be.tunedFreq = 0
            var t = dvb_tuning()
            let me = Unmanaged.passUnretained(self).toOpaque()
            let r = dvb_boost(c, freq, bw, &t, self.be.boostCancel, { user, pct in
                guard let user else { return }
                let e = Unmanaged<TVEngine>.fromOpaque(user).takeUnretainedValue()
                DispatchQueue.main.async {
                    let old = e.boostProgress
                    e.boostProgress = Int(pct)
                    if Int(pct) / 25 > old / 25 && pct < 100 { e.say(trf("Boosting: %d percent", Int(pct))) }
                }
            }, me)
            if r == 1 { self.be.profiles[freq] = t }
            let profiles = self.be.profiles
            DispatchQueue.main.async {
                self.boosting = false
                self.boostedFreqs = Set(profiles.keys)
                if r == 1 {
                    self.saveProfiles(profiles)
                    self.say(trf("Signal boosted: before %@ dB and %d percent errors, now %@ dB and %d percent errors.",
                                 String(format: "%.0f", t.cnr_before), Int((t.per_before * 100).rounded()),
                                 String(format: "%.0f", t.cnr_after), Int((t.per_after * 100).rounded())))
                } else if r == 0 {
                    self.say(tr("No better receiver settings were found. The signal is limited by the antenna."))
                } else if self.be.boostCancel.pointee == 0 {
                    self.say(tr("Signal boost is not possible: no signal on this frequency."))
                }
                // resume what was playing (unless the user switched meanwhile)
                if self.currentID == wasPlaying.id { self.play(wasPlaying) }
            }
        }
    }

    func cancelBoost() { be.boostCancel.pointee = 1 }

    // MARK: - Frequency (crystal) calibration

    /// Set the ppm correction manually and remember it.
    func setPPM(_ value: Int) {
        let v = max(-200, min(200, value))
        ppm = v
        defaults.set(v, forKey: "ppm")
        be.q.async { if let c = self.be.ctx { dvb_set_ppm(c, Int32(v)) } }
    }

    /// Measure the dongle's crystal error on the current (strong) multiplex and apply it (~30 s).
    func calibratePPM() {
        guard deviceState == .ready, !calibrating, !boosting, !scanning, let cur = current else { return }
        let freq = cur.freq, bw = cur.bw
        calibrating = true
        calibrateProgress = 0
        say(tr("Measuring the frequency error, this takes about half a minute…"))
        be.boostCancel.pointee = 0
        let wasPlaying = cur
        be.q.async {
            guard let c = self.be.ctx else { return }
            dvb_select_service(c, -1, nil, nil)
            if let p = self.be.player { self.be.tee.pointee.player = nil; player_destroy(p); self.be.player = nil }
            self.be.tunedFreq = 0
            var out: Int32 = 0
            let me = Unmanaged.passUnretained(self).toOpaque()
            let r = dvb_calibrate_ppm(c, freq, bw, &out, self.be.boostCancel, { user, pct in
                guard let user else { return }
                let e = Unmanaged<TVEngine>.fromOpaque(user).takeUnretainedValue()
                DispatchQueue.main.async { e.calibrateProgress = Int(pct) }
            }, me)
            let got = Int(out)
            DispatchQueue.main.async {
                self.calibrating = false
                if r == 1 {
                    self.ppm = got
                    self.defaults.set(got, forKey: "ppm")
                    self.say(trf("Frequency calibrated: %d ppm.", got))
                } else if self.be.boostCancel.pointee == 0 {
                    self.say(tr("Could not calibrate: no clear signal on this channel."))
                }
                if self.currentID == wasPlaying.id { self.play(wasPlaying) }
            }
        }
    }

    func cancelCalibrate() { be.boostCancel.pointee = 1 }

    // MARK: - iPhone sharing

    var shareEnabled: Bool { defaults.bool(forKey: "shareEnabled") }

    func setSharing(_ on: Bool) {
        defaults.set(on, forKey: "shareEnabled")
        if on {
            if share == nil { share = ShareServer(engine: self) }
            share?.start()
        } else {
            share?.stop()
        }
        sharing = on
    }

    /// connect (fd >= 0) or disconnect (-1) the iPhone streamer pipe to the transport stream tee
    func attachStreamer(fd: Int32) { be.tee.pointee.fd = fd }
    var teeStats: (calls: UInt, written: UInt, dropped: UInt, fd: Int32) { (be.tee.pointee.calls, be.tee.pointee.written, be.tee.pointee.dropped, be.tee.pointee.fd) }

    func resetBoost() {
        guard let cur = current else { return }
        be.q.async {
            self.be.profiles[cur.freq] = nil
            let p = self.be.profiles
            DispatchQueue.main.async {
                self.boostedFreqs = Set(p.keys)
                self.saveProfiles(p)
                self.autoBoostTried.remove(cur.freq)
                self.say(tr("Signal boost removed for this multiplex."))
                self.be.q.async { self.be.tunedFreq = 0 }
                self.play(cur)
            }
        }
    }

    /// automatic boost: weak (errors or no lock) for 10 s while watching, no profile yet, not tried this session
    private func checkAutoBoost(_ s: SignalInfo) {
        guard autoBoost, !boosting, !scanning, deviceState == .ready, let cur = current, !cur.isWeakMux,
              playState == .playing || playState == .tuning || playState == .noSignal,
              !boostedFreqs.contains(cur.freq), !autoBoostTried.contains(cur.freq), s.freq == cur.freq else { weakSince = nil; return }
        let weak = s.hasSignal && (!s.locked || s.errorPercent > 3)
        if !weak { weakSince = nil; return }
        if weakSince == nil { weakSince = Date() }
        if Date().timeIntervalSince(weakSince!) > 10 { weakSince = nil; boostSignal(automatic: true) }
    }

    private func startChannel(_ ch: Channel) {
        dlog("startChannel \(ch.name) tuned=\(be.tunedFreq)")
        guard let c = be.ctx else { return }
        dvb_select_service(c, -1, nil, nil)
        if let p = be.player { be.tee.pointee.player = nil; player_destroy(p); be.player = nil }
        sink.clear()

        if ch.isWeakMux {
            _ = self.tuneP(c, ch.freq, ch.bw, 4000)
            be.tunedFreq = ch.freq
            be.tunedBW = ch.bw
            var services: [Channel] = []
            for _ in 0..<6 {   // about 30 s
                guard currentID(onBackendIs: ch.id) else { return }
                _ = dvb_wait_services(c, 5000)
                services = self.services(c, freq: ch.freq, bw: ch.bw)
                if !services.isEmpty { break }
            }
            var s = dvb_signal()
            dvb_get_signal(c, &s)
            let list = services, cnr = s.cnr, has = s.has_signal != 0
            DispatchQueue.main.async {
                guard self.currentID == ch.id else { return }
                if list.isEmpty {
                    self.playState = .noSignal
                    self.say(has ? trf("Multiplex found, but the signal is too weak: %@ dB. About 20 dB is needed.", String(format: "%.0f", cnr))
                                 : tr("No signal"))
                    if let i = self.channels.firstIndex(where: { $0.id == ch.id }) {
                        self.channels[i] = TVEngine.weakMux(freq: ch.freq, bw: ch.bw, cnr: cnr)
                        self.saveChannels()
                    }
                    // try to boost a weak multiplex once, then read its channels again
                    if has && self.autoBoost && !self.boostedFreqs.contains(ch.freq) && !self.autoBoostTried.contains(ch.freq) {
                        self.currentID = TVEngine.weakMux(freq: ch.freq, bw: ch.bw, cnr: cnr).id
                        self.boostSignal(automatic: true)
                    } else {
                        // DX watch: keep listening while the user stays here; plays by itself when the signal allows
                        self.say(tr("Watching this multiplex. It will start playing by itself when the signal improves."))
                        self.be.q.asyncAfter(deadline: .now() + 2) { self.dxWatch(ch, lastCnr: cnr, n: 0) }
                    }
                } else if let i = self.channels.firstIndex(where: { $0.id == ch.id }) {
                    // the signal improved: replace the placeholder with the real channels
                    self.channels.remove(at: i)
                    self.channels.insert(contentsOf: list.filter { n in !self.channels.contains { $0.id == n.id } }, at: i)
                    self.saveChannels()
                    self.say(trf("%d services found.", list.count))
                    if let first = list.first(where: { !$0.scrambled }) { self.play(first) }
                }
            }
            return
        }

        if ch.scrambled {
            DispatchQueue.main.async { if self.currentID == ch.id { self.playState = .scrambled } }
            if be.tunedFreq != ch.freq { _ = self.tuneP(c, ch.freq, ch.bw, 3000); be.tunedFreq = ch.freq; be.tunedBW = ch.bw }
            return
        }
        var locked = true
        if be.tunedFreq != ch.freq || be.tunedBW != ch.bw {
            locked = self.tuneP(c, ch.freq, ch.bw, 3000) == 1
            be.tunedFreq = ch.freq
            be.tunedBW = ch.bw
        }
        guard currentID(onBackendIs: ch.id) else { return }

        let userPtr = Unmanaged.passUnretained(bridge).toOpaque()
        let p = player_create({ pb, user in
            guard let pb, let user else { return }
            let b = Unmanaged<PlayerBridge>.fromOpaque(user).takeUnretainedValue()
            let buf = Unmanaged<CVPixelBuffer>.fromOpaque(pb).takeUnretainedValue()
            b.sink.enqueue(buf)
        }, { ev, user in
            guard let user else { return }
            let b = Unmanaged<PlayerBridge>.fromOpaque(user).takeUnretainedValue()
            b.engine?.playerEvent(ev)
        }, userPtr)
        guard let p else { return }
        player_set_audio_language(p, audioLanguage)
        player_set_deinterlace(p, deinterlace ? 1 : 0)
        player_set_volume(p, Float(muted ? 0 : volume))
        player_set_subtitles(p, subtitlesDefault ? 1 : 0)
        be.player = p
        be.tee.pointee.player = UnsafeMutableRawPointer(p)
        dvb_select_service(c, Int32(ch.sid), ts_tee_cb, UnsafeMutableRawPointer(be.tee))
        DispatchQueue.main.async { self.share?.channelChanged() }
        DispatchQueue.main.async {
            guard self.currentID == ch.id else { return }
            self.playState = locked ? .tuning : .noSignal
        }
    }

    /// One DX-watch step on the backend queue (non-blocking: re-schedules itself while the multiplex stays selected).
    private func dxWatch(_ ch: Channel, lastCnr: Double, n: Int) {
        guard let c = be.ctx, currentID(onBackendIs: ch.id), !boostingNow() else { return }
        _ = dvb_wait_services(c, 1500)
        let list = services(c, freq: ch.freq, bw: ch.bw)
        var s = dvb_signal()
        dvb_get_signal(c, &s)
        if s.locked == 0 && n % 8 == 7 { dvb_restart_acquisition(c) }
        let cnr = s.cnr, has = s.has_signal != 0, locked = s.locked != 0
        let info = SignalInfo(locked: locked, hasSignal: has, strength: Int(s.strength), cnr: cnr, per: s.per,
                              modulation: cString(s.modulation), codeRate: cString(s.code_rate), guard_: cString(s.guard), fft: cString(s.fft),
                              freq: s.freq, bw: s.bw)
        var spoken = lastCnr
        DispatchQueue.main.async {
            guard self.currentID == ch.id else { return }
            self.signal = info
            if !list.isEmpty, let i = self.channels.firstIndex(where: { $0.id == ch.id }) {
                self.channels.remove(at: i)
                self.channels.insert(contentsOf: list.filter { x in !self.channels.contains { $0.id == x.id } }, at: i)
                self.saveChannels()
                self.say(trf("%d services found.", list.count))
                if let first = list.first(where: { !$0.scrambled }) { self.play(first) }
            }
        }
        if !list.isEmpty { return }
        // speak the quality every ~10 s when it changed by 1 dB or more
        if n % 5 == 4, has, abs(cnr - lastCnr) >= 1 {
            spoken = cnr
            let t = trf("Quality %@ dB.", String(format: "%.0f", cnr))
            DispatchQueue.main.async { if self.currentID == ch.id { self.say(t) } }
        }
        be.q.asyncAfter(deadline: .now() + 0.5) { self.dxWatch(ch, lastCnr: spoken, n: n + 1) }
    }

    private func boostingNow() -> Bool {
        var b = false
        DispatchQueue.main.sync { b = self.boosting }
        return b
    }

    /// Reads currentID from main synchronously (cheap) to avoid starting stale channels.
    private func currentID(onBackendIs id: String) -> Bool {
        var cur: String?
        DispatchQueue.main.sync { cur = self.currentID }
        return cur == id
    }

    func playerEvent(_ ev: Int32) {
        dlog("player event \(ev)")
        switch ev {
        case Int32(PLAYER_EV_STREAMS):
            be.q.async {
                guard let p = self.be.player else { return }
                var arr = [player_track](repeating: player_track(), count: 32)
                let n = Int(player_get_tracks(p, &arr, 32))
                let a = Int(player_current_audio(p))
                let s = Int(player_current_subtitle(p))
                let list = arr.prefix(n).map {
                    TrackInfo(index: Int($0.index), kind: Int($0.kind), codec: cString($0.codec), lang: cString($0.lang),
                              channels: Int($0.channels), audioDescription: $0.audio_description != 0)
                }
                DispatchQueue.main.async {
                    self.tracks = list
                    self.audioIndex = a
                    self.subtitleIndex = s
                }
            }
        case Int32(PLAYER_EV_FIRST_VIDEO), Int32(PLAYER_EV_FIRST_AUDIO), Int32(PLAYER_EV_DATA_BACK):
            be.q.async {
                var w: Int32 = 0, h: Int32 = 0, il: Int32 = 0
                if let p = self.be.player { player_video_info(p, &w, &h, nil, &il) }
                DispatchQueue.main.async {
                    if self.playState != .scrambled { self.playState = .playing }
                    self.videoSize = CGSize(width: Int(w), height: Int(h))
                    self.interlaced = il != 0
                }
            }
        case Int32(PLAYER_EV_NO_DATA):
            DispatchQueue.main.async { if self.playState == .playing || self.playState == .tuning { self.playState = .noSignal } }
        default:
            break
        }
    }

    func stopPlayback() {
        currentID = nil
        playState = .idle
        stopRecording()
        be.q.async {
            if let c = self.be.ctx { dvb_select_service(c, -1, nil, nil) }
            if let p = self.be.player { self.be.tee.pointee.player = nil; player_destroy(p); self.be.player = nil }
        }
        sink.clear()
    }

    func next() { step(1) }
    func previous() { step(-1) }

    private func step(_ d: Int) {
        guard !channels.isEmpty else { return }
        let i = channels.firstIndex { $0.id == currentID } ?? -1
        var j = i + d
        if j >= channels.count { j = 0 }
        if j < 0 { j = channels.count - 1 }
        play(channels[j])
    }

    func playNumber(_ n: Int) {
        guard n >= 1, n <= channels.count else { return }
        play(channels[n - 1])
    }

    private func applyVolume() {
        let v = Float(muted ? 0 : volume)
        be.q.async { if let p = self.be.player { player_set_volume(p, v) } }
    }

    func volumeStep(_ d: Double) { volume = min(1, max(0, volume + d)); muted = false }

    func selectAudio(_ idx: Int) {
        audioIndex = idx
        be.q.async { if let p = self.be.player { player_select_audio(p, Int32(idx)) } }
    }

    func selectSubtitle(_ idx: Int) {
        subtitleIndex = idx
        be.q.async { if let p = self.be.player { player_select_subtitle(p, Int32(idx)) } }
    }

    func setDeinterlace(_ on: Bool) {
        be.q.async { if let p = self.be.player { player_set_deinterlace(p, on ? 1 : 0) } }
    }

    private var osdWork: DispatchWorkItem?
    func showOSD() {
        osdVisible = true
        osdWork?.cancel()
        let w = DispatchWorkItem { [weak self] in self?.osdVisible = false }
        osdWork = w
        DispatchQueue.main.asyncAfter(deadline: .now() + 4, execute: w)
    }

    // MARK: - Signal

    private var pollPending = false

    private func pollSignal() {
        guard !pollPending else { return }
        pollPending = true
        be.q.async {
            defer { DispatchQueue.main.async { self.pollPending = false } }
            guard let c = self.be.ctx else { return }
            if dvb_is_alive(c) == 0 {
                DispatchQueue.main.async { self.deviceState = .lost; self.playState = .idle }
                return
            }
            var s = dvb_signal()
            dvb_get_signal(c, &s)
            var info = SignalInfo(locked: s.locked != 0, hasSignal: s.has_signal != 0, strength: Int(s.strength), cnr: s.cnr,
                                  per: s.per, modulation: cString(s.modulation), codeRate: cString(s.code_rate),
                                  guard_: cString(s.guard), fft: cString(s.fft), freq: s.freq, bw: s.bw)
            // No DVB-T signal: measure the channel energy above the receiver noise (SDR mode, ~1 s) every 8 s,
            // so a weak multiplex still shows how far it is from lock.
            if s.has_signal != 0 || s.freq != self.be.energyFreq { self.be.energy = -1; self.be.energyFreq = s.freq }
            if s.has_signal == 0, s.freq > 0, Date().timeIntervalSince(self.be.energyAt) > 8,
               !self.scanningFlag, !self.boostingFlag {
                self.be.energyAt = Date()
                var e = 0.0
                if dvb_channel_energy(c, s.freq, s.bw, &e) == 0 { self.be.energy = e }
            }
            info.energy = self.be.energy
            if s.locked == 0 && self.be.player != nil {
                // keep trying to reacquire after a dropout
                self.be.unlockedPolls += 1
                if self.be.unlockedPolls % 10 == 9 { dvb_restart_acquisition(c) }
            } else {
                self.be.unlockedPolls = 0
            }
            dlog("signal locked=\(info.locked) cnr=\(String(format: "%.1f", info.cnr)) per=\(info.errorPercent)")
            DispatchQueue.main.async { self.signal = info; self.aimTone.update(info); self.checkAutoBoost(info) }
        }
    }

    private func startSpeaking() {
        speakTimer = Timer.scheduledTimer(withTimeInterval: 2.5, repeats: true) { [weak self] _ in
            guard let self else { return }
            let s = self.signal
            let text = s.hasSignal
                ? trf("Signal quality %@ dB, errors %d percent. %@", String(format: "%.0f", s.cnr), s.errorPercent, s.verdict)
                : s.noSignalText
            self.say(text)
        }
    }

    func say(_ text: String) {
        if NSWorkspace.shared.isVoiceOverEnabled {
            NSAccessibility.post(element: NSApp as Any, notification: .announcementRequested,
                                 userInfo: [.announcement: text, .priority: NSAccessibilityPriorityLevel.high.rawValue])
        } else {
            speech.stopSpeaking(at: .immediate)
            let u = AVSpeechUtterance(string: text)
            if L10n.isLithuanian, let v = AVSpeechSynthesisVoice(language: "lt-LT") { u.voice = v }
            speech.speak(u)
        }
    }

    private func announceChannel(_ ch: Channel) {
        guard NSWorkspace.shared.isVoiceOverEnabled else { return }
        var text = "\(number(of: ch)). \(ch.name)"
        if let now = nowNext(ch).now { text += ". \(tr("Now")): \(now.title)" }
        NSAccessibility.post(element: NSApp as Any, notification: .announcementRequested,
                             userInfo: [.announcement: text, .priority: NSAccessibilityPriorityLevel.high.rawValue])
    }

    // MARK: - Recording

    func toggleRecording() {
        if recordingURL != nil { stopRecording(); return }
        guard let ch = current, playState == .playing || playState == .tuning else { return }
        var title = ch.name
        if let now = nowNext(ch).now { title += " - " + now.title }
        beginRecording(title: title)
    }

    /// Start writing the current service to a timestamped .ts file.
    private func beginRecording(title: String) {
        let folder = recordingsFolder
        try? FileManager.default.createDirectory(at: folder, withIntermediateDirectories: true)
        let df = DateFormatter()
        df.dateFormat = "yyyy-MM-dd HH.mm"
        let clean = title.replacingOccurrences(of: "/", with: "-").replacingOccurrences(of: ":", with: ".")
        let url = folder.appendingPathComponent("\(clean) \(df.string(from: Date())).ts")
        be.q.async {
            guard let c = self.be.ctx else { return }
            let ok = dvb_record_start(c, url.path) == 0
            DispatchQueue.main.async {
                if ok { self.recordingURL = url; self.recordingStart = Date() }
            }
        }
    }

    func stopRecording() {
        guard recordingURL != nil else { return }
        recordingURL = nil
        recordingStart = nil
        activeScheduledID = nil
        be.q.async { if let c = self.be.ctx { dvb_record_stop(c) } }
    }

    // MARK: - Scheduled recordings (EPG timer)

    private var activeScheduledID: String?
    private var scheduledURL: URL { supportDir.appendingPathComponent("scheduled.json") }

    func isScheduled(_ event: EPGEvent, _ ch: Channel) -> Bool {
        scheduled.contains { $0.channelID == ch.id && $0.eventId == event.eventId && $0.start == event.start }
    }

    func scheduleRecording(_ event: EPGEvent, _ ch: Channel) {
        let rec = ScheduledRecording(channelID: ch.id, epgKey: ch.epgKey, eventId: event.eventId,
                                     title: "\(ch.name) - \(event.title)", start: event.start, end: event.end)
        if !scheduled.contains(where: { $0.id == rec.id }) {
            scheduled.append(rec)
            saveScheduled()
            say(trf("Scheduled: %@", event.title))
        }
    }

    func cancelScheduled(_ id: String) {
        scheduled.removeAll { $0.id == id }
        saveScheduled()
    }

    private func loadScheduled() {
        if let d = try? Data(contentsOf: scheduledURL),
           let arr = try? JSONDecoder().decode([ScheduledRecording].self, from: d) {
            scheduled = arr.filter { !$0.isPast }
        }
    }
    private func saveScheduled() {
        try? JSONEncoder().encode(scheduled).write(to: scheduledURL)
    }

    /// Called from the signal poll: start/stop scheduled recordings on time.
    private func checkScheduled() {
        let now = Date()
        // drop finished entries
        let expired = scheduled.filter { $0.isPast && $0.id != activeScheduledID }
        if !expired.isEmpty { scheduled.removeAll { e in expired.contains { $0.id == e.id } }; saveScheduled() }

        // stop an active scheduled recording once its window is over
        if let aid = activeScheduledID, let rec = scheduled.first(where: { $0.id == aid }), !rec.isDue(at: now) {
            stopRecording()
            say(tr("Scheduled recording finished."))
            scheduled.removeAll { $0.id == aid }
            saveScheduled()
            return
        }
        guard activeScheduledID == nil, recordingURL == nil, deviceState == .ready, !scanning, !boosting, !calibrating else { return }
        guard let due = scheduled.first(where: { $0.isDue(at: now) }),
              let ch = channels.first(where: { $0.id == due.channelID }) else { return }
        activeScheduledID = due.id
        if currentID != ch.id { play(ch) }
        // give the tuner a moment to lock + select the service, then record
        DispatchQueue.main.asyncAfter(deadline: .now() + 3) { [weak self] in
            guard let self, self.activeScheduledID == due.id, self.recordingURL == nil else { return }
            self.beginRecording(title: due.title)
        }
    }

    // MARK: - EPG

    func nowNext(_ ch: Channel, at date: Date = Date()) -> (now: EPGEvent?, next: EPGEvent?) {
        guard let list = epg[ch.epgKey] else { return (nil, nil) }
        if let i = list.firstIndex(where: { $0.isOn(at: date) }) {
            return (list[i], i + 1 < list.count ? list[i + 1] : nil)
        }
        return (nil, list.first(where: { $0.start > date }))
    }

    func events(for ch: Channel, on day: Date) -> [EPGEvent] {
        let cal = Calendar.current
        let start = cal.startOfDay(for: day)
        let end = cal.date(byAdding: .day, value: 1, to: start)!
        return (epg[ch.epgKey] ?? []).filter { $0.end > start && $0.start < end }
    }

    private func pollEPG() {
        be.q.async {
            guard let c = self.be.ctx else { return }
            let v = dvb_epg_version(c)
            guard v != self.epgVersionBackend else { return }
            self.epgVersionBackend = v
            var evp: UnsafeMutablePointer<dvb_event>?
            let n = Int(dvb_epg_snapshot(c, &evp))
            var fresh: [String: [EPGEvent]] = [:]
            if let evp {
                for i in 0..<n {
                    let e = evp[i]
                    let key = "\(e.onid)-\(e.tsid)-\(e.sid)"
                    let ev = EPGEvent(key: key, eventId: e.event_id, start: Date(timeIntervalSince1970: TimeInterval(e.start)),
                                      duration: Int(e.duration), title: e.title.map { String(cString: $0) } ?? "",
                                      text: e.text.map { String(cString: $0) } ?? "", content: Int(e.content), rating: Int(e.rating))
                    fresh[key, default: []].append(ev)
                }
                dvb_epg_free(evp, Int32(n))
            }
            DispatchQueue.main.async { self.mergeEPG(fresh) }
        }
    }
    private var epgVersionBackend: UInt32 = .max

    private func mergeEPG(_ fresh: [String: [EPGEvent]]) {
        var all = epg
        let cutoff = Date().addingTimeInterval(-6 * 3600)
        for (key, list) in fresh {
            var byStart: [Int: EPGEvent] = [:]
            for e in all[key] ?? [] where e.end > cutoff { byStart[Int(e.start.timeIntervalSince1970)] = e }
            // replace overlapping old entries with the fresh ones
            let freshSorted = list.sorted { $0.start < $1.start }
            if let first = freshSorted.first, let last = freshSorted.last {
                byStart = byStart.filter { $0.value.end <= first.start || $0.value.start >= last.end }
            }
            for e in freshSorted { byStart[Int(e.start.timeIntervalSince1970)] = e }
            all[key] = byStart.values.sorted { $0.start < $1.start }
        }
        epg = all
        scheduleEPGSave()
    }

    private func loadEPG() {
        let url = supportDir.appendingPathComponent("epg.json")
        guard let d = try? Data(contentsOf: url),
              let dict = try? JSONDecoder().decode([String: [EPGEvent]].self, from: d) else { return }
        let cutoff = Date().addingTimeInterval(-6 * 3600)
        epg = dict.mapValues { $0.filter { $0.end > cutoff } }
    }

    private func scheduleEPGSave() {
        saveEPGWork?.cancel()
        let w = DispatchWorkItem { [weak self] in self?.saveEPGNow() }
        saveEPGWork = w
        DispatchQueue.main.asyncAfter(deadline: .now() + 10, execute: w)
    }

    private func saveEPGNow() {
        let url = supportDir.appendingPathComponent("epg.json")
        let snapshot = epg
        DispatchQueue.global(qos: .utility).async {
            if let d = try? JSONEncoder().encode(snapshot) { try? d.write(to: url, options: .atomic) }
        }
    }

    /// Visit every multiplex to collect the full schedule, then return to the current channel.
    func grabEPG() {
        guard deviceState == .ready, !epgGrabbing, !scanning else { return }
        var seen = Set<UInt32>()
        let muxes = channels.filter { seen.insert($0.freq).inserted }.map { ($0.freq, $0.bw) }
        guard !muxes.isEmpty else { return }
        let resume = current
        epgGrabbing = true
        epgGrabProgress = (0, muxes.count)
        stopRecording()
        be.cancelScan = false
        be.q.async {
            guard let c = self.be.ctx else { return }
            dvb_select_service(c, -1, nil, nil)
            if let p = self.be.player { self.be.tee.pointee.player = nil; player_destroy(p); self.be.player = nil }
            for (i, m) in muxes.enumerated() {
                if self.be.cancelScan { break }
                DispatchQueue.main.async { self.epgGrabProgress = (i + 1, muxes.count) }
                if self.tuneP(c, m.0, m.1, 3000) == 1 {
                    var last = dvb_epg_sections(c), stable = 0.0, total = 0.0
                    while total < 40, stable < 5, !self.be.cancelScan {
                        usleep(500_000)
                        total += 0.5
                        let now = dvb_epg_sections(c)
                        // sections keep repeating; settle when the event count stops growing
                        if now == last { stable += 0.5 } else { stable = 0 }
                        last = now
                        let v = dvb_epg_version(c)
                        if v == self.lastGrabVersion { stable += 0.5 } else { stable = 0; self.lastGrabVersion = v }
                    }
                }
            }
            self.be.tunedFreq = 0
            DispatchQueue.main.async {
                self.epgGrabbing = false
                self.pollEPG()
                if let r = resume { self.play(r) }
            }
        }
    }
    private var lastGrabVersion: UInt32 = 0

    func cancelLongTask() { be.cancelScan = true }

    // MARK: - Scanning

    func autoScan(plan: [ScanStep], keepOthers: Bool) {
        guard deviceState == .ready, !scanning else { return }
        scanning = true
        scanProgress = 0
        scanLog = []
        stopRecording()
        let previous = currentID
        currentID = nil
        playState = .idle
        be.cancelScan = false
        be.q.async {
            guard let c = self.be.ctx else { return }
            dvb_select_service(c, -1, nil, nil)
            if let p = self.be.player { self.be.tee.pointee.player = nil; player_destroy(p); self.be.player = nil }
            self.sink.clear()
            var found: [Channel] = []
            var scannedFreqs = Set<UInt32>()
            for (i, st) in plan.enumerated() {
                if self.be.cancelScan { break }
                let mhz = String(format: "%.1f", Double(st.freq) / 1e6)
                DispatchQueue.main.async { self.scanProgress = Double(i) / Double(max(plan.count, 1)) }
                scannedFreqs.insert(st.freq)
                let locked = self.tuneP(c, st.freq, st.bw, 2000) == 1
                if !locked {
                    var s = dvb_signal()
                    dvb_get_signal(c, &s)
                    if s.has_signal != 0 {
                        let line = trf("%@ MHz: transmission found, but the signal is too weak (quality %@ dB).", mhz, String(format: "%.0f", s.cnr))
                        DispatchQueue.main.async { self.scanLog.append(line) }
                        found.append(TVEngine.weakMux(freq: st.freq, bw: st.bw, cnr: s.cnr))
                    }
                    continue
                }
                _ = dvb_wait_services(c, 20000)   // weak multiplexes need longer to deliver PAT/SDT
                let svcs = self.services(c, freq: st.freq, bw: st.bw)
                if svcs.isEmpty {
                    var s = dvb_signal()
                    dvb_get_signal(c, &s)
                    let line = trf("%@ MHz: transmission found, but the signal is too weak (quality %@ dB).", mhz, String(format: "%.0f", s.cnr))
                    DispatchQueue.main.async { self.scanLog.append(line) }
                    found.append(TVEngine.weakMux(freq: st.freq, bw: st.bw, cnr: s.cnr))
                    continue
                }
                found.append(contentsOf: svcs)
                let names = svcs.map(\.name).joined(separator: ", ")
                let line = "\(self.region(label: st.label, mhz: mhz)): \(names)"
                DispatchQueue.main.async { self.scanLog.append(line) }
            }
            let cancelled = self.be.cancelScan
            self.be.tunedFreq = 0
            let (netCh, netLines) = self.networkChannels(c, found: found)
            if !netCh.isEmpty {
                let weakFreqs = Set(netCh.map(\.freq))
                found.removeAll { $0.isWeakMux && weakFreqs.contains($0.freq) }
                found.append(contentsOf: netCh)
            }
            DispatchQueue.main.async {
                self.scanLog.append(contentsOf: netLines)
                for l in netLines { self.say(l) }
                self.scanProgress = 1
                self.scanning = false
                self.finishScan(found: found, scanned: scannedFreqs, keepOthers: keepOthers || cancelled, previous: previous)
                dlog("scan done: \(found.count) channels")
                self.scanLog.append(cancelled ? tr("Scan stopped.") :
                    (found.isEmpty ? tr("Nothing found. Check the antenna.") : trf("Scan finished: %d channels found.", found.count)))
            }
        }
    }

    private func region(label: String, mhz: String) -> String {
        label.contains(".") ? "\(mhz) MHz" : trf("Channel %@", label) + ", \(mhz) MHz"
    }

    private func services(_ c: OpaquePointer, freq: UInt32, bw: UInt32) -> [Channel] {
        var arr = [dvb_service](repeating: dvb_service(), count: 128)
        let n = Int(dvb_get_services(c, &arr, 128))
        var out: [Channel] = []
        for s in arr.prefix(n) {
            let type = Int(s.type)
            let tvTypes: Set<Int> = [0x01, 0x11, 0x16, 0x19, 0x1f, 0x02, 0x0a]
            if type != 0 && !tvTypes.contains(type) { continue }
            if type == 0 && s.has_video == 0 && s.has_audio == 0 { continue }
            var name = cString(s.name)
            if name.isEmpty { name = "\(tr("Program")) \(s.sid)" }
            out.append(Channel(freq: freq, bw: bw, sid: s.sid, onid: s.onid, tsid: s.tsid, name: name,
                               provider: cString(s.provider), type: type, lcn: Int(s.lcn), scrambled: s.scrambled != 0,
                               hasVideo: s.has_video != 0, hasAudio: s.has_audio != 0))
        }
        return out
    }

    private func finishScan(found: [Channel], scanned: Set<UInt32>, keepOthers: Bool, previous: String?) {
        var result: [Channel] = []
        let favs = Set(channels.filter(\.favorite).map(\.id))
        if keepOthers {
            result = channels.filter { !scanned.contains($0.freq) }
        }
        // order: LCN first (if broadcast), then TV before radio, keeping scan order
        let sorted = found.enumerated().sorted { a, b in
            let la = a.element.lcn > 0 ? a.element.lcn : Int.max, lb = b.element.lcn > 0 ? b.element.lcn : Int.max
            if a.element.isWeakMux != b.element.isWeakMux { return !a.element.isWeakMux }
            if la != lb { return la < lb }
            if a.element.isRadio != b.element.isRadio { return !a.element.isRadio }
            return a.offset < b.offset
        }.map(\.element)
        for var ch in sorted where !result.contains(where: { $0.id == ch.id }) {
            if favs.contains(ch.id) { ch.favorite = true }
            result.append(ch)
        }
        if !keepOthers || !found.isEmpty || channels.isEmpty {
            channels = result
            saveChannels()
        }
        if let prev = previous, let ch = channels.first(where: { $0.id == prev }) { play(ch) }
        else if let first = channels.first { play(first) }
    }

    func cancelScan() { be.cancelScan = true }

    /// Channels of multiplexes that were too weak (or not found) but are announced by the strong ones
    /// (NIT frequency + SDT "other" names). They are added to the list and play as soon as the signal allows.
    private func networkChannels(_ c: OpaquePointer, found: [Channel]) -> ([Channel], [String]) {
        var arr = [dvb_netsvc](repeating: dvb_netsvc(), count: 512)
        let n = Int(dvb_get_network(c, &arr, 512))
        var out: [Channel] = [], lines: [String] = []
        let received = found.filter { !$0.isWeakMux }
        var byFreq: [UInt32: [dvb_netsvc]] = [:]
        for s in arr.prefix(n) where s.freq > 0 { byFreq[s.freq, default: []].append(s) }
        for (nf, list) in byFreq.sorted(by: { $0.key < $1.key }) {
            func near(_ f: UInt32) -> Bool { abs(Int64(f) - Int64(nf)) <= 250_000 }
            if received.contains(where: { near($0.freq) }) { continue }        // already received normally
            let freq = found.first(where: { $0.isWeakMux && near($0.freq) })?.freq ?? nf
            var names: [String] = []
            for s in list {
                let type = Int(s.type)
                let ch = Channel(freq: freq, bw: s.bw > 0 ? s.bw : 8_000_000, sid: s.sid, onid: s.onid, tsid: s.tsid,
                                 name: cString(s.name), provider: cString(s.provider), type: type, lcn: Int(s.lcn),
                                 scrambled: s.scrambled != 0, hasVideo: type != 0x02 && type != 0x0a, hasAudio: true)
                if ch.sid == 0 || out.contains(where: { $0.id == ch.id }) { continue }
                out.append(ch)
                names.append(ch.name)
            }
            if !names.isEmpty {
                lines.append(trf("%@ MHz (weak signal, from the network tables): %@", String(format: "%.1f", Double(freq) / 1e6), names.joined(separator: ", ")))
            }
        }
        return (out, lines)
    }

    /// A multiplex that was found but whose channels could not be read (signal too weak).
    static func weakMux(freq: UInt32, bw: UInt32, cnr: Double) -> Channel {
        let mhz = String(format: "%.1f", Double(freq) / 1e6)
        return Channel(freq: freq, bw: bw, sid: 0, onid: 0, tsid: 0,
                       name: trf("%@ MHz – multiplex (signal too weak, %@ dB)", mhz, String(format: "%.0f", cnr)),
                       provider: "", type: -1, lcn: -1, scrambled: false, hasVideo: false, hasAudio: false)
    }

    // MARK: - Device report

    @Published var deviceReport = ""
    @Published var showReport = false

    /// Builds a full device report (closes the receiver while probing), copies it to the clipboard.
    func makeDeviceReport() {
        let wasOpen = deviceState == .ready
        stopRecording()
        currentID = nil
        playState = .idle
        deviceReport = tr("Creating report…")
        showReport = true
        let ver = (Bundle.main.infoDictionary?["CFBundleShortVersionString"] as? String) ?? "?"
        let os = ProcessInfo.processInfo.operatingSystemVersionString
        be.q.async {
            if let c = self.be.ctx { dvb_select_service(c, -1, nil, nil) }
            if let p = self.be.player { self.be.tee.pointee.player = nil; player_destroy(p); self.be.player = nil }
            if let c = self.be.ctx { dvb_close(c); self.be.ctx = nil }
            self.be.tunedFreq = 0
            var buf = [CChar](repeating: 0, count: 256 * 1024)
            _ = dvb_device_report(&buf, buf.count)
            var text = "RTL TV \(ver), macOS \(os), \(ProcessInfo.processInfo.machineHardwareName)\n"
            text += String(cString: buf)
            DispatchQueue.main.async {
                self.deviceReport = text
                dlog(text)
                NSPasteboard.general.clearContents()
                NSPasteboard.general.setString(text, forType: .string)
                self.say(tr("Device report copied to the clipboard."))
                if wasOpen || self.deviceState != .ready { self.openDevice() }
            }
        }
    }

    // MARK: - Radio-style manual tuner

    /// Step to the previous/next channel of the plan and see what is there.
    func tunerStep(_ dir: Int) {
        guard !tunerPlan.isEmpty else { return }
        let i = ((tunerIndex + dir) % tunerPlan.count + tunerPlan.count) % tunerPlan.count
        tunerGo(i)
    }

    func tunerGo(_ index: Int) {
        guard deviceState == .ready, !tunerPlan.isEmpty, !scanning else { return }
        tunerIndex = max(0, min(index, tunerPlan.count - 1))
        let st = tunerPlan[tunerIndex]
        let gen = be.bump()
        tunerSeeking = false
        tunerBegin()
        be.q.async {
            guard gen == self.be.gen, let c = self.be.ctx else { return }
            let locked = self.tuneP(c, st.freq, st.bw, 2500) == 1
            self.be.tunedFreq = st.freq
            self.be.tunedBW = st.bw
            self.tunerProbe(c, st: st, locked: locked, gen: gen)
        }
    }

    /// Seek like a radio: move until a frequency with a broadcast is found.
    func tunerSeek(_ dir: Int) {
        guard deviceState == .ready, !tunerPlan.isEmpty, !scanning else { return }
        let gen = be.bump()
        let plan = tunerPlan
        let start = tunerIndex
        tunerSeeking = true
        tunerBegin()
        manualMessage = tr("Searching") + "…"
        be.q.async {
            guard let c = self.be.ctx else { return }
            var i = start
            for _ in 0..<plan.count {
                guard gen == self.be.gen else { return }
                i = ((i + dir) % plan.count + plan.count) % plan.count
                let idx = i
                DispatchQueue.main.async { if gen == self.be.gen { self.tunerIndex = idx } }
                let st = plan[i]
                let locked = self.tuneP(c, st.freq, st.bw, 1500) == 1
                self.be.tunedFreq = st.freq
                self.be.tunedBW = st.bw
                var s = dvb_signal()
                dvb_get_signal(c, &s)
                if locked || s.has_signal != 0 {
                    self.tunerProbe(c, st: st, locked: locked, gen: gen)
                    return
                }
            }
            DispatchQueue.main.async {
                guard gen == self.be.gen else { return }
                self.tunerSeeking = false
                self.manualMessage = tr("Nothing found. Check the antenna.")
                self.tunerAnnounce(self.manualMessage)
            }
        }
    }

    func tunerExact(freqMHz: Double, bwMHz: Int) {
        guard deviceState == .ready, !scanning else { return }
        let st = ScanStep(label: String(format: "%.3f", freqMHz), freq: UInt32((freqMHz * 1e6).rounded()), bw: UInt32(bwMHz * 1_000_000))
        let gen = be.bump()
        tunerSeeking = false
        tunerBegin()
        be.q.async {
            guard gen == self.be.gen, let c = self.be.ctx else { return }
            let locked = self.tuneP(c, st.freq, st.bw, 3000) == 1
            self.be.tunedFreq = st.freq
            self.be.tunedBW = st.bw
            self.tunerProbe(c, st: st, locked: locked, gen: gen)
        }
    }

    func tunerStop() { _ = be.bump(); tunerSeeking = false }

    private func tunerBegin() {
        stopRecording()
        manualServices = []
        manualMessage = tr("Tuning…")
        if currentID != nil { stopPlayback() }
        previewChannel = nil
    }

    /// Runs on the backend queue after tuning: list services, announce, start the first one.
    private func tunerProbe(_ c: OpaquePointer, st: ScanStep, locked: Bool, gen: Int) {
        var list: [Channel] = []
        if locked {
            _ = dvb_wait_services(c, 15000)
            list = services(c, freq: st.freq, bw: st.bw)
        }
        var s = dvb_signal()
        dvb_get_signal(c, &s)
        let mhz = String(format: "%.1f", Double(st.freq) / 1e6)
        let place = st.label.contains(".") ? "\(mhz) MHz" : trf("Channel %@", st.label) + ", \(mhz) MHz"
        DispatchQueue.main.async {
            guard gen == self.be.gen else { return }
            self.tunerSeeking = false
            self.manualServices = list
            let msg: String
            if !list.isEmpty {
                msg = "\(place): " + list.map(\.name).joined(separator: ", ") + ". " + trf("%d services found.", list.count)
            } else if s.has_signal != 0 {
                msg = "\(place): " + trf("%@ MHz: transmission found, but the signal is too weak (quality %@ dB).", mhz, String(format: "%.0f", s.cnr))
            } else {
                msg = "\(place): " + tr("No signal")
            }
            self.manualMessage = msg
            dlog("tuner: \(msg)")
            self.tunerAnnounce(msg)
            if let first = list.first(where: { !$0.scrambled && !$0.isRadio }) ?? list.first(where: { !$0.scrambled }) {
                self.preview(first)
            }
        }
    }

    func preview(_ ch: Channel) {
        previewChannel = ch
        play(ch, preview: true)
    }

    private func tunerAnnounce(_ text: String) {
        if NSWorkspace.shared.isVoiceOverEnabled || tunerSpeak { say(text) }
    }

    func isSaved(_ ch: Channel) -> Bool { channels.contains { $0.id == ch.id } }

    func save(_ ch: Channel) {
        addChannels([ch])
        if previewChannel?.id == ch.id { previewChannel = nil; defaults.set(ch.id, forKey: "lastChannel") }
    }

    func setTunerPlan(_ plan: [ScanStep]) {
        let curFreq = tunerPlan.indices.contains(tunerIndex) ? tunerPlan[tunerIndex].freq : 0
        tunerPlan = plan
        tunerIndex = plan.firstIndex { $0.freq == curFreq } ?? 0
    }

    // Manual tuning
    func manualTune(freqMHz: Double, bwMHz: Int) {
        guard deviceState == .ready else { return }
        stopRecording()
        currentID = nil
        playState = .idle
        manualServices = []
        manualMessage = tr("Tuning…")
        let f = UInt32((freqMHz * 1e6).rounded()), bw = UInt32(bwMHz * 1_000_000)
        be.q.async {
            guard let c = self.be.ctx else { return }
            dvb_select_service(c, -1, nil, nil)
            if let p = self.be.player { self.be.tee.pointee.player = nil; player_destroy(p); self.be.player = nil }
            self.sink.clear()
            let locked = self.tuneP(c, f, bw, 3000) == 1
            self.be.tunedFreq = f
            self.be.tunedBW = bw
            DispatchQueue.main.async {
                self.manualMessage = locked ? tr("Tuned. Use Find channels to list the programmes.") : tr("No signal on this frequency.")
            }
        }
    }

    func manualFind() {
        manualMessage = tr("Searching") + "…"
        be.q.async {
            guard let c = self.be.ctx, self.be.tunedFreq != 0 else { return }
            _ = dvb_wait_services(c, 20000)
            let list = self.services(c, freq: self.be.tunedFreq, bw: self.be.tunedBW)
            DispatchQueue.main.async {
                self.manualServices = list
                self.manualMessage = trf("%d services found.", list.count)
            }
        }
    }

    func addChannels(_ list: [Channel]) {
        for ch in list where !channels.contains(where: { $0.id == ch.id }) { channels.append(ch) }
        saveChannels()
    }
}

func dlog(_ s: String) {
    guard ProcessInfo.processInfo.environment["RTLTV_DEBUG"] != nil else { return }
    FileHandle.standardError.write(("[rtltv] " + String(format: "%.2f ", Date().timeIntervalSince1970.truncatingRemainder(dividingBy: 1000)) + s + "\n").data(using: .utf8)!)
}

extension ProcessInfo {
    var machineHardwareName: String {
        var size = 0
        sysctlbyname("hw.model", nil, &size, nil, 0)
        var buf = [CChar](repeating: 0, count: max(size, 1))
        sysctlbyname("hw.model", &buf, &size, nil, 0)
        return String(cString: buf)
    }
}
