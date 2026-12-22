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
    /// SAM sideband: 0 both, 1 upper, 2 lower (pick the side away from interference)
    @Published var amSideband: Int = UserDefaults.standard.integer(forKey: "amSideband") { didSet { UserDefaults.standard.set(amSideband, forKey: "amSideband"); applyDSP() } }
    /// Automatic notch for heterodyne whistles (AM/SSB/CW)
    @Published var autoNotch: Bool = UserDefaults.standard.bool(forKey: "anfOn") { didSet { UserDefaults.standard.set(autoNotch, forKey: "anfOn"); applyDSP() } }
    @Published var fmEQ: Bool = UserDefaults.standard.object(forKey: "fmEQ") as? Bool ?? true { didSet { UserDefaults.standard.set(fmEQ, forKey: "fmEQ"); applyDSP() } }
    @Published var fmIMS: Bool = UserDefaults.standard.object(forKey: "fmIMS") as? Bool ?? true { didSet { UserDefaults.standard.set(fmIMS, forKey: "fmIMS"); applyDSP() } }
    /// FM hiss reduction: 0 off, 1 normal, 2 strong (quality-driven stereo blend, high blend, high-cut)
    @Published var fmHiss: Int = UserDefaults.standard.object(forKey: "fmHiss") as? Int ?? 1 { didSet { UserDefaults.standard.set(fmHiss, forKey: "fmHiss"); applyDSP() } }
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
    @Published var digitalStations: [DigitalStation] = []
    @Published var lteCells: [LteCellInfo] = []      // LTE cell scanner table (mode .lte)
    @Published var memories: [Memory] = []
    @Published var stations: [Station] = []
    @Published var aircraft: [Aircraft] = []
    @Published var ships: [Ship] = []
    @Published var messages: [DecodedMessage] = []   // POCSAG pages etc. (newest first)
    @Published var sensors: [Sensor] = []
    @Published var satImages: [SatImage] = []
    @Published var dab = DABLive()                  // DAB: live state of the tuned block
    @Published var dabEnsembles: [DABEnsemble] = [] // DAB: blocks found by the Band III scan
    private var dabDLSSpoken = ""
    var satState = SatelliteState()
    private var satTick = 0
    private var sensorTable: [String: Sensor] = [:]
    private var acTable: [UInt32: Aircraft] = [:]
    private var shipTable: [UInt32: Ship] = [:]

    private struct ACUpdate { var icao: UInt32; var flight: String; var alt: Int; var speed: Int; var track: Int; var lat: Double; var lon: Double; var hasPos: Bool }
    private struct ShipUpdate { var mmsi: UInt32; var name: String; var speed: Double; var course: Double; var heading: Double; var lat: Double; var lon: Double; var hasPos: Bool }
    private struct MsgUpdate { var tag: String; var text: String }
    private struct SensorUpdate { var key: String; var name: String; var reading: String; var temp: Double; var hum: Double }

    let be = Backend()
    private var timer: Timer?
    private var announceWork: DispatchWorkItem?
    private var lastPS = "", lastRT = ""
    private let speech = AVSpeechSynthesizer()

    var announce: Bool { UserDefaults.standard.object(forKey: "announce") as? Bool ?? true }
    var announceRT: Bool { UserDefaults.standard.bool(forKey: "announceRT") }
    /// Read the DAB "now playing" text (dynamic label) aloud when it changes. On by default.
    var announceDLS: Bool { UserDefaults.standard.object(forKey: "announceDLS") as? Bool ?? true }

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
        if let d = try? Data(contentsOf: supportDir.appendingPathComponent("dab.json")),
           let m = try? JSONDecoder().decode([DABEnsemble].self, from: d) { dabEnsembles = m }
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
        let nr = nrLevel, nb = noiseBlanker, sam = syncAM, sb = amSideband, anf = autoNotch, afm = adaptiveFM, eq = fmEQ, ims = fmIMS, sm = softMute, hiss = fmHiss
        be.q.async {
            guard let c = self.be.ctx else { return }
            sdr_set_fm_eq(c, eq ? 1 : 0)
            sdr_set_fm_ims(c, ims ? 1 : 0)
            sdr_set_softmute(c, sm ? 1 : 0)
            sdr_set_fm_hiss(c, Int32(hiss))
            sdr_set_noise_reduction(c, Int32(nr))
            sdr_set_noise_blanker(c, nb ? 1 : 0)
            sdr_set_sync_am(c, sam ? 1 : 0)
            sdr_set_am_sideband(c, Int32(sb))
            sdr_set_auto_notch(c, anf ? 1 : 0)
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
        if recordingURL != nil && f != freq { toggleRecording() }   // a recording belongs to one broadcast station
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
        // a decoder lives on its own fixed band
        if m.isDecoder {
            // digital decoders need full sensitivity; a manual gain tuned for a strong FM
            // station is far too low (e.g. TETRA won't decode at 20 dB), so always run them
            // on automatic gain
            if UserDefaults.standard.object(forKey: "gainAuto") as? Bool != true {
                UserDefaults.standard.set(true, forKey: "gainManualBeforeDecoder")   // restored when leaving the decoder
                UserDefaults.standard.set(true, forKey: "gainAuto")
                applyGain()
            }
            acTable.removeAll(); aircraft = []
            shipTable.removeAll(); ships = []
            sensorTable.removeAll(); sensors = []
            messages = []
            if m == .lrpt { resetSatellite() }
            if m.homeFreq > 0 && freq != m.homeFreq {
                tune(m.homeFreq, announce: false)
            } else if m.homeFreq == 0, let sb = m.scanBand, Double(freq) < sb.lo || Double(freq) > sb.hi {
                // no fixed home frequency, but the current tuning is outside this decoder's
                // band — drop into the band so the right demodulation has something to chew on
                tune(UInt32(sb.lo), announce: false)
            }
        } else if UserDefaults.standard.bool(forKey: "gainManualBeforeDecoder") {
            UserDefaults.standard.removeObject(forKey: "gainManualBeforeDecoder")
            UserDefaults.standard.set(false, forKey: "gainAuto")
            applyGain()
        }
    }

    /// Open a decoder page: remember the listening frequency/mode so we can come back to it.
    func enterDecoder(_ m: Mode) {
        guard m.isDecoder else { return }
        if !mode.isDecoder {
            let d = UserDefaults.standard
            d.set(Int(freq), forKey: "analogFreq"); d.set(mode.rawValue, forKey: "analogMode")
            d.set(bandwidth, forKey: "analogBW"); d.set(step, forKey: "analogStep")
        }
        if mode != m { setMode(m) }
        if m == .dab { startDAB() }
    }

    /// Leave a decoder page: back to the station that was playing before.
    func leaveDecoder() {
        guard mode.isDecoder else { return }
        let d = UserDefaults.standard
        let f = d.integer(forKey: "analogFreq")
        let m = Mode(rawValue: d.integer(forKey: "analogMode")).flatMap { $0.isDecoder ? nil : $0 } ?? .wfm
        let bw = d.integer(forKey: "analogBW")
        let st = d.integer(forKey: "analogStep")
        setMode(m, bandwidth: bw > 0 ? bw : nil)
        if st > 0 { setStep(st) }
        tune(f > 0 ? UInt32(f) : 96_200_000, announce: false)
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

    // MARK: DAB / DAB+

    /// Entering DAB: go back to the last service, else the first one found by a scan, else scan.
    private func startDAB() {
        let d = UserDefaults.standard
        let f = UInt32(d.integer(forKey: "dabFreq")), sid = UInt32(d.integer(forKey: "dabSid"))
        if f > 0 {
            dab = DABLive(); dab.selected = sid
            tune(f, announce: false)
            be.q.async { if let c = self.be.ctx { sdr_dab_select(c, sid) } }
        } else if let s = dabEnsembles.first?.services.first {
            playDAB(s)
        } else {
            scanDAB()
        }
    }

    /// Play one DAB service: tune its block (if needed) and pick it in the multiplex.
    func playDAB(_ s: DABService) {
        if mode != .dab {
            // remember the analog station like enterDecoder does, without its auto-start
            if !mode.isDecoder {
                let d = UserDefaults.standard
                d.set(Int(freq), forKey: "analogFreq"); d.set(mode.rawValue, forKey: "analogMode")
                d.set(bandwidth, forKey: "analogBW"); d.set(step, forKey: "analogStep")
            }
            setMode(.dab)
        }
        UserDefaults.standard.set(Int(s.freq), forKey: "dabFreq")
        UserDefaults.standard.set(Int(s.sid), forKey: "dabSid")
        dab.selected = s.sid
        dab.dls = ""
        dabDLSSpoken = ""
        if freq != s.freq { dab.services = []; dab.ensemble = ""; tune(s.freq, announce: false) }
        let sid = s.sid
        be.q.async { if let c = self.be.ctx { sdr_dab_select(c, sid) } }
        if announce { say(s.label) }
    }

    /// Next / previous service in the current list (keyboard and VoiceOver actions).
    func stepDAB(_ dir: Int) {
        let all = dab.services.isEmpty ? dabEnsembles.flatMap { $0.services } : dab.services
        guard !all.isEmpty else { return }
        let i = all.firstIndex { $0.sid == dab.selected } ?? -1
        playDAB(all[(i + dir + all.count) % all.count])
    }

    private func readDABServices(_ c: OpaquePointer, freq: UInt32, block: String) -> [DABService] {
        var arr = [dab_service](repeating: dab_service(), count: Int(DAB_MAX_SERVICES))
        let n = arr.withUnsafeMutableBufferPointer { Int(sdr_dab_services(c, $0.baseAddress, Int32(DAB_MAX_SERVICES))) }
        return (0..<n).map { i in
            let a = arr[i]
            return DABService(sid: a.sid, label: cString(a.label), shortLabel: cString(a.short_label), bitrate: Int(a.bitrate),
                              dabPlus: a.dabplus == 1, freq: freq, block: block)
        }
    }

    private static func dabBlock(_ f: UInt32) -> String {
        for i in 0..<Int(dab_channel_count()) where dab_channel_freq(Int32(i)) == f { return String(cString: dab_channel_name(Int32(i))) }
        return formatFreq(f)
    }

    /// backend queue: live DAB state; speaks a new dynamic label
    /// LTE cell table from the core (broadcast information only).
    static func readLteCells(_ c: OpaquePointer) -> [LteCellInfo] {
        var raw = [lte_cell](repeating: lte_cell(), count: 16)
        let n = raw.withUnsafeMutableBufferPointer { Int(sdr_lte_cells(c, $0.baseAddress, 16)) }
        return raw.prefix(n).map {
            LteCellInfo(pci: Int($0.pci), earfcn: Int($0.earfcn), band: Int($0.band), freq: $0.freq_hz,
                        bwMHz: $0.bw_mhz, ports: Int($0.ports), sfn: Int($0.sfn), mib: $0.mib_ok != 0,
                        rsrp: $0.rsrp_dbfs, rsrq: $0.rsrq_db, sinr: $0.sinr_db)
        }
    }

    /// Short description of an LTE cell, also what VoiceOver reads.
    static func lteCellText(_ l: LteCellInfo) -> (title: String, detail: String) {
        let title = trf("Cell %d", l.pci) + ", " + trf("band %d", l.band) + ", " + String(format: "%.1f MHz", l.freq / 1e6)
        var d: [String] = []
        if l.mib {
            d.append(trf("%.0f MHz wide", l.bwMHz))
            d.append(trf("%d transmit antennas", l.ports))
        } else {
            d.append(tr("cell number only, details not decoded yet"))
        }
        d.append(trf("signal quality RSRQ %.0f dB", l.rsrq))
        d.append(trf("SINR %.0f dB", l.sinr))
        d.append(trf("level %.0f dB below full scale", -l.rsrp))
        d.append("EARFCN \(l.earfcn)")
        return (title, d.joined(separator: ", "))
    }

    private func pollDAB(_ c: OpaquePointer) {
        var st = dab_status()
        guard sdr_dab_status(c, &st) != 0 else { return }
        let f = sdr_freq(c)
        var live = DABLive()
        live.sync = Int(st.sync)
        live.ensemble = cString(st.ensemble)
        live.services = readDABServices(c, freq: f, block: Self.dabBlock(f))
        live.selected = st.sel_sid
        live.dls = cString(st.dls)
        live.audio = cString(st.audio_desc)
        live.quality = st.au_total > 0 ? Int((100.0 * Double(st.au_ok) / Double(st.au_total)).rounded()) : 0
        live.snr = st.snr_db.rounded()
        DispatchQueue.main.async {
            if live.selected == 0 { live.selected = self.dab.selected }   // chosen, not yet found in the multiplex
            if live != self.dab { self.dab = live }
            if !live.dls.isEmpty && live.dls != self.dabDLSSpoken {
                self.dabDLSSpoken = live.dls
                if self.announceDLS { self.say(live.dls) }
            }
        }
    }

    /// Band III scan: tune every block 5A-13F, keep the ones carrying an ensemble, list their services.
    func scanDAB() {
        guard !busy else { return }
        if mode != .dab { setMode(.dab) }
        busy = true; progress = 0; busyText = tr("Scanning DAB blocks…")
        be.cancel = 0
        let prevMute = muted
        muted = true
        let total = Int(dab_channel_count())
        be.q.async {
            guard let c = self.be.ctx else { DispatchQueue.main.async { self.busy = false; self.muted = prevMute }; return }
            sdr_dab_select(c, 0)
            var found: [DABEnsemble] = []
            for i in 0..<total {
                if self.be.cancel != 0 { break }
                let f = dab_channel_freq(Int32(i)), name = String(cString: dab_channel_name(Int32(i)))
                sdr_tune(c, f)
                var st = dab_status()
                var t = 0
                // up to 1.2 s for OFDM sync (the first 250 ms are old-block IQ being dropped)
                while t < 12 && self.be.cancel == 0 { usleep(100_000); t += 1; sdr_dab_status(c, &st); if st.sync >= 1 { break } }
                if st.sync >= 1 {
                    // the ensemble data: wait until every service has its label and the list is stable for 1 s (max 6 s)
                    var lastCount = -1, stable = 0
                    var svcs: [DABService] = []
                    while t < 72 && self.be.cancel == 0 {
                        usleep(100_000); t += 1
                        sdr_dab_status(c, &st)
                        svcs = self.readDABServices(c, freq: f, block: name)
                        let labelled = svcs.allSatisfy { $0.label != String(format: "%04X", $0.sid) }
                        if svcs.count == lastCount && !svcs.isEmpty && labelled && st.ensemble.0 != 0 { stable += 1; if stable >= 10 { break } }
                        else { stable = 0; lastCount = svcs.count }
                    }
                    if !svcs.isEmpty {
                        let e = DABEnsemble(block: name, freq: f, label: cString(st.ensemble), eid: st.eid, services: svcs)
                        found.append(e)
                        let snapshot = found
                        DispatchQueue.main.async {
                            self.dabEnsembles = snapshot
                            self.say(trf("%@: %@, %d programmes", name, e.label, svcs.count))
                        }
                    }
                }
                DispatchQueue.main.async { self.progress = Double(i + 1) / Double(total) }
            }
            DispatchQueue.main.async {
                self.busy = false
                self.muted = prevMute
                if !found.isEmpty || self.dabEnsembles.isEmpty {
                    self.dabEnsembles = found
                    if let d = try? JSONEncoder().encode(found) { try? d.write(to: self.supportDir.appendingPathComponent("dab.json")) }
                }
                self.say(found.isEmpty ? tr("No DAB ensembles found") : trf("Found %d DAB ensembles", found.count))
                if let s = found.first?.services.first { self.playDAB(s) }
            }
        }
    }

    // MARK: polling

    private func poll() {
        let decoding = mode.isDecoder
        let dabOn = mode == .dab
        let lrptOn = mode == .lrpt
        satTick += 1
        let satDue = lrptOn && satTick % 4 == 0
        be.q.async {
            guard let c = self.be.ctx else { return }
            if sdr_alive(c) == 0 { DispatchQueue.main.async { self.deviceState = .lost }; return }
            if decoding {
                var items = [sdr_item](repeating: sdr_item(), count: 128)
                let n = items.withUnsafeMutableBufferPointer { Int(sdr_poll_items(c, $0.baseAddress, 128)) }
                var ups: [ACUpdate] = []
                var ships: [ShipUpdate] = []
                var msgs: [MsgUpdate] = []
                var sens: [SensorUpdate] = []
                for i in 0..<n {
                    let it = items[i]
                    switch Int(it.kind) {
                    case Int(SDR_IT_AIRCRAFT):
                        ups.append(ACUpdate(icao: it.id, flight: cString(it.title),
                                            alt: Int(it.v1), speed: Int(it.v2), track: Int(it.v3),
                                            lat: it.lat, lon: it.lon, hasPos: (it.flags & 1) != 0))
                    case Int(SDR_IT_SHIP):
                        ships.append(ShipUpdate(mmsi: it.id, name: cString(it.title),
                                                speed: it.v1, course: it.v2, heading: it.v3,
                                                lat: it.lat, lon: it.lon, hasPos: (it.flags & 1) != 0))
                    case Int(SDR_IT_SENSOR):
                        let name = cString(it.title)
                        sens.append(SensorUpdate(key: "\(name)#\(it.id)", name: name, reading: cString(it.text), temp: it.v1, hum: it.v2))
                        msgs.append(MsgUpdate(tag: name, text: cString(it.text)))
                    case Int(SDR_IT_CELL) where (it.flags >> 8) & 15 == 4:
                        break   // LTE: the page reads the whole cell table with sdr_lte_cells below
                    case Int(SDR_IT_CELL):
                        msgs.append(MsgUpdate(tag: cString(it.title), text: GSMCell.describe(cString(it.text))))
                    default:   // SDR_IT_PAGER / SDR_IT_LOG
                        msgs.append(MsgUpdate(tag: cString(it.title), text: cString(it.text)))
                    }
                }
                if satDue { self.pollSatellite(c) }
                if dabOn { self.pollDAB(c) }
                if self.mode == .lte {
                    let cells = Self.readLteCells(c)
                    DispatchQueue.main.async { if cells != self.lteCells { self.lteCells = cells } }
                }
                if !ups.isEmpty || !self.acTable.isEmpty || !ships.isEmpty || !self.shipTable.isEmpty || !msgs.isEmpty {
                    DispatchQueue.main.async { self.mergeDecoded(ups, ships, msgs, sens) }
                }
                // refresh the signal meter for digital modes too, or it keeps showing the
                // last analog reading (e.g. a stale "28 dB, stereo" from FM)
                var ds = sdr_status()
                sdr_get_status(c, &ds)
                let dst = RadioStatus(level: ds.level_db, snr: ds.snr_db, stereo: false,
                                      squelchOpen: true, overload: ds.overload != 0,
                                      multipath: 0, usn: 0, offsetKHz: 0)
                DispatchQueue.main.async {
                    var rounded = dst
                    rounded.snr = dst.snr.rounded()
                    rounded.level = dst.level.rounded()
                    if rounded != self.status { self.status = rounded }
                }
                return
            }
            var s = sdr_status()
            sdr_get_status(c, &s)
            var r = sdr_rds()
            sdr_get_rds(c, &r)
            var sp = [Float](repeating: -120, count: 512)
            let n = sdr_get_spectrum(c, &sp, 512, nil)
            let fmbw = Int(sdr_fm_bandwidth(c))
            let st = RadioStatus(level: s.level_db, snr: s.snr_db, stereo: s.stereo != 0, squelchOpen: s.squelch_open != 0, overload: s.overload != 0,
                                 multipath: s.multipath, usn: s.usn, offsetKHz: s.offset_khz,
                                 audioQ: s.audio_q.rounded(), stereoPct: (s.stereo_pct / 5).rounded() * 5)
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

    /// Merge decoded items into the live tables / message log (main actor), prune the stale.
    private func mergeDecoded(_ ups: [ACUpdate], _ shipUps: [ShipUpdate], _ msgs: [MsgUpdate], _ sens: [SensorUpdate] = []) {
        let now = Date()
        for u in sens {
            sensorTable[u.key] = Sensor(key: u.key, name: u.name, reading: u.reading,
                                        temp: u.temp, humidity: u.hum >= 0 ? Int(u.hum) : nil, updated: now)
        }
        if !sens.isEmpty { sensors = sensorTable.values.sorted { $0.name < $1.name } }
        for u in ups {
            var a = acTable[u.icao] ?? Aircraft(icao: u.icao)
            if !u.flight.isEmpty { a.flight = u.flight }
            if u.alt != 0 { a.altitude = u.alt }
            if u.speed != 0 { a.speed = u.speed; a.track = u.track }
            if u.hasPos { a.lat = u.lat; a.lon = u.lon; a.hasPos = true }
            a.updated = now
            acTable[u.icao] = a
        }
        if !ups.isEmpty || !acTable.isEmpty {
            acTable = acTable.filter { now.timeIntervalSince($0.value.updated) < 60 }
            aircraft = acTable.values.sorted { $0.updated > $1.updated }
        }
        for u in shipUps {
            var s = shipTable[u.mmsi] ?? Ship(mmsi: u.mmsi)
            if !u.name.isEmpty { s.name = u.name }
            if u.speed >= 0 { s.speed = u.speed }
            if u.course >= 0 { s.course = u.course }
            if u.heading >= 0 && u.heading < 360 { s.heading = u.heading }
            if u.hasPos { s.lat = u.lat; s.lon = u.lon; s.hasPos = true }
            s.updated = now
            shipTable[u.mmsi] = s
        }
        if !shipUps.isEmpty || !shipTable.isEmpty {
            shipTable = shipTable.filter { now.timeIntervalSince($0.value.updated) < 600 }
            ships = shipTable.values.sorted { $0.updated > $1.updated }
        }
        if !msgs.isEmpty {
            for m in msgs { messages.insert(DecodedMessage(time: now, tag: m.tag, text: m.text), at: 0) }
            if messages.count > 500 { messages.removeLast(messages.count - 500) }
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
        if mode == .dab {
            var p = ["DAB+ " + Self.dabBlock(freq)]
            if !dab.ensemble.isEmpty { p.append(dab.ensemble) }
            if let s = dab.services.first(where: { $0.sid == dab.selected }) { p.append(s.label) }
            p.append(dab.sync == 0 ? tr("no signal") : trf("signal %@ dB", String(format: "%.0f", dab.snr)))
            if !dab.dls.isEmpty { p.append(dab.dls) }
            return p.joined(separator: ", ")
        }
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

    /// WAV recording is offered for broadcast stations only: FM, LW/MW/SW broadcast bands, DAB+.
    var canRecord: Bool {
        if mode == .dab { return true }
        if mode.isDecoder { return false }
        let mhz = Double(freq) / 1e6
        switch mode {
        case .wfm: return (87.5...108).contains(mhz)
        case .am:
            let sw: [ClosedRange<Double>] = [2.3...2.495, 3.2...3.4, 3.9...4.0, 4.75...5.06, 5.9...6.2, 7.2...7.45, 9.4...9.9, 11.6...12.1,
                                            13.57...13.87, 15.1...15.8, 17.48...17.9, 18.9...19.02, 21.45...21.85, 25.67...26.1]
            return (0.148...0.284).contains(mhz) || (0.526...1.607).contains(mhz) || sw.contains { $0.contains(mhz) }
        default: return false
        }
    }

    func toggleRecording() {
        if recordingURL != nil {
            recordingURL = nil
            be.q.async { if let c = self.be.ctx { sdr_record_stop(c) } }
            return
        }
        guard canRecord else { say(tr("Recording is available for broadcast stations only (FM, AM broadcast bands, DAB+).")); return }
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

    /// Mobile-network presence scan (no call content): sweeps the cellular downlink bands the
    /// RTL-SDR V4 can reach and labels each carrier by its measured width — GSM (200 kHz),
    /// UMTS (5 MHz) or LTE (1.4-20 MHz OFDM). Only operator/technology presence, never traffic.
    func scanMobile() {
        guard !busy else { return }
        let prevFreq = freq, prevMode = mode, prevMute = muted
        muted = true
        sweep(758e6, 960e6, res: 15_000, label: tr("Scanning mobile networks…")) { bins, first, bin in
            self.muted = prevMute
            self.busy = false
            self.sweepBins = bins
            self.sweepStart = first
            self.sweepBin = bin
            self.stations = Self.detectMobile(bins, first: first, bin: bin)
            self.tune(prevFreq, mode: prevMode, announce: false)
            self.say(trf("Found %d mobile carriers", self.stations.count))
        }
    }

    /// Cellular downlink sub-bands in reach of the RTL-SDR V4 (<=1766 MHz).
    private static func mobileBand(_ mhz: Double) -> String? {
        switch mhz {
        case 758...788:  return tr("700 MHz (LTE band 28 / 5G n28)")
        case 791...821:  return tr("LTE 800 (band 20)")
        case 925...960:  return tr("900 MHz (GSM 900 / LTE band 8)")
        default:         return nil
        }
    }

    /// Describe an occupied block by its width alone (no demodulation). Honest about the limit:
    /// a narrow 200 kHz hump is a GSM carrier; a wide flat block is LTE/UMTS; in between the
    /// power sweep cannot tell GSM-packed from a data carrier without IQ analysis.
    private static func mobileTech(_ widthHz: Double) -> String {
        let mhz = widthHz / 1e6
        if widthHz < 300_000 { return tr("GSM carrier (~200 kHz)") }
        if mhz < 2.5 { return trf("%.0f kHz block (GSM carriers or UMTS)", widthHz / 1e3) }
        return trf("%.1f MHz block (LTE / UMTS data)", mhz)
    }

    /// Occupied blocks at least 1.4 MHz wide over a 758-960 MHz sweep, against one floor for the whole sweep.
    static func wideBlocks(_ bins: [Float], first: Double, bin: Double) -> [(lo: Double, hi: Double, level: Double)] {
        guard bins.count > 8 else { return [] }
        let srt = bins.sorted()
        let floor = srt[srt.count / 4], thr: Float = 8
        let bridge = max(1, Int(250_000 / bin))
        var out: [(lo: Double, hi: Double, level: Double)] = []
        var i = 0
        while i < bins.count {
            if bins[i] - floor <= thr { i += 1; continue }
            var j = i, k = i, gap = 0
            var sum: Float = 0, n: Float = 0
            while k < bins.count {
                if bins[k] - floor > thr { j = k; gap = 0; sum += bins[k] - floor; n += 1 } else { gap += 1; if gap > bridge { break } }
                k += 1
            }
            let lo = first + Double(i) * bin, hi = first + Double(j + 1) * bin
            if hi - lo >= 1_400_000 && mobileBand((lo + hi) / 2e6) != nil { out.append((lo, hi, Double(sum / max(1, n)))) }
            i = k + 1
        }
        return out
    }

    static func detectMobile(_ bins: [Float], first: Double, bin: Double, floorWindowHz: Double = 2_000_000, minWidthHz: Double = 0) -> [Station] {
        guard bins.count > 8 else { return [] }
        let floor = floorLevels(bins, window: Int(floorWindowHz / bin))
        let thr: Float = 8
        // Bridge gaps up to ~250 kHz: a flat LTE/UMTS block stays whole, while separate GSM
        // carriers (200 kHz with nulls between them) stay apart.
        let bridge = max(1, Int(250_000 / bin))
        var out: [Station] = []
        var i = 0
        while i < bins.count {
            if bins[i] - floor[i] <= thr { i += 1; continue }
            var j = i, pk = i, gap = 0, k = i
            while k < bins.count {
                if bins[k] - floor[k] > thr { if bins[k] > bins[pk] { pk = k }; j = k; gap = 0 }
                else { gap += 1; if gap > bridge { break } }
                k += 1
            }
            let width = Double(j - i + 1) * bin
            // wide blocks: centre of the block; narrow carriers: the peak bin
            let fc = width > 1_000_000 ? first + (Double(i + j) / 2 + 0.5) * bin : first + (Double(pk) + 0.5) * bin
            if let band = mobileBand(fc / 1e6), width >= minWidthHz {
                let tech = mobileTech(width)
                out.append(Station(freq: UInt32(max(0, fc.rounded())), mode: .nfm, band: band + " · " + tech,
                                   level: Double(bins[pk] - floor[pk]), name: tech, listenable: false))
            }
            i = k + 1
        }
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

    /// Sweep a digital mode's band, briefly decode each carrier, and list the signals found
    /// (with, for TETRA, whether the traffic is clear/unencrypted). Reuses the power sweep.
    /// Scan for this decoder's signals: sweep its band for carriers (and/or take its known fixed channels),
    /// then tune each one, let the decoder listen, and list everything found. Carriers that gave no data
    /// are listed too (marked), so any of them can still be picked.
    func scanDigital(_ m: Mode) {
        guard !busy, m.canScan else { return }
        let prevFreq = freq, prevMode = mode, prevMute = muted
        muted = true
        digitalStations = []
        guard let band = m.scanBand else {
            busy = true; progress = 0; busyText = tr("Scanning…")
            checkCarriers(m.scanChannels.map { ($0, 0.0) }, m, prevFreq: prevFreq, prevMode: prevMode, prevMute: prevMute)
            return
        }
        if m == .lte {
            // LTE carriers are 5-20 MHz blocks: find them with the mobile-band power sweep, then let
            // the cell scanner check each block centre (snapped to the 100 kHz raster; the decoder
            // itself also tries +-100 kHz).
            sweep(758e6, 960e6, res: 15_000, label: tr("Scanning LTE carriers…")) { bins, first, bin in
                guard !bins.isEmpty else { self.busy = false; self.muted = prevMute; return }
                // one floor for the whole 758-960 MHz sweep: band 20 is wall-to-wall LTE, so any local
                // window would take the blocks themselves as the noise floor
                var cands: [(UInt32, Double)] = []
                for b in Self.wideBlocks(bins, first: first, bin: bin) {
                    // carriers of one operator sit edge to edge (band 20 is 3 x 10 MHz wall to wall):
                    // split a wide block into ~10 MHz pieces and try each piece's centre
                    let w = b.hi - b.lo
                    let pieces = w > 12_000_000 ? max(1, Int((w / 10_000_000).rounded())) : 1
                    for k in 0..<pieces {
                        let c = b.lo + w * (Double(k) + 0.5) / Double(pieces)
                        let f = UInt32((c / 100_000).rounded() * 100_000)
                        if !cands.contains(where: { $0.0 == f }) { cands.append((f, b.level)) }
                    }
                }
                self.checkCarriers(cands, m, prevFreq: prevFreq, prevMode: prevMode, prevMute: prevMute)
            }
            return
        }
        if m == .gsm {
            // GSM: step the LO over 925-960 MHz and keep only carriers that send FCCH bursts (BCCH
            // carriers, one per cell); traffic carriers would only waste the identity dwell
            busy = true; progress = 0; busyText = tr("Looking for GSM base stations…")
            be.cancel = 0
            let unmanaged = Unmanaged.passUnretained(self).toOpaque()
            be.q.async {
                guard let c = self.be.ctx else { DispatchQueue.main.async { self.busy = false; self.muted = prevMute }; return }
                var hits = [sdr_gsm_hit](repeating: sdr_gsm_hit(), count: 64)
                let n = hits.withUnsafeMutableBufferPointer { buf in
                    Int(sdr_scan_gsm(c, buf.baseAddress, 64, self.be.cancelPtr, { frac, user in
                        guard let user else { return }
                        let e = Unmanaged<RadioEngine>.fromOpaque(user).takeUnretainedValue()
                        DispatchQueue.main.async { e.progress = frac }
                    }, unmanaged))
                }
                // level as dB over -60 dBFS so it stays positive (checkCarriers treats <= 0 as "fixed channel")
                let cands = hits.prefix(n).map { ($0.freq, max(1.0, Double($0.level_db) + 60)) }
                DispatchQueue.main.async {
                    if cands.isEmpty || self.be.cancel != 0 {
                        self.busy = false; self.muted = prevMute
                        self.say(trf("Found %d signals", 0))
                        return
                    }
                    self.checkCarriers(cands.sorted { $0.0 < $1.0 }, m, prevFreq: prevFreq, prevMode: prevMode, prevMute: prevMute)   // tune each, read SI3/SI4
                }
            }
            return
        }
        // most modes sweep one band; TETRA also has commercial networks at 410-430 and 450-470 MHz
        let bands = [(band.lo, band.hi)] + m.extraScanBands
        sweepBands(bands, step: band.step, m, acc: []) { cands in
            guard let cands else { self.busy = false; self.muted = prevMute; return }
            var all = cands
            for ch in m.scanChannels where !all.contains(where: { abs(Int($0.0) - Int(ch)) < Int(band.step) }) { all.append((ch, 0)) }
            all.sort { $0.0 < $1.0 }
            self.checkCarriers(all, m, prevFreq: prevFreq, prevMode: prevMode, prevMute: prevMute)
        }
    }

    /// Sweeps the bands one after another and returns the carrier peaks of all of them (nil if the first
    /// sweep gave nothing, e.g. no dongle or cancelled).
    private func sweepBands(_ bands: [(Double, Double)], step: Double, _ m: Mode, acc: [(UInt32, Double)], done: @escaping ([(UInt32, Double)]?) -> Void) {
        guard let (blo, bhi) = bands.first else { done(acc); return }
        let label = bands.count > 1 || !acc.isEmpty
            ? trf("Scanning %d to %d MHz…", Int(blo / 1e6), Int(bhi / 1e6)) : tr("Scanning…")
        let res = 2_000.0
        sweep(blo, bhi, res: res, label: label) { bins, first, bin in
            guard !bins.isEmpty else { done(acc.isEmpty ? nil : acc); return }
            let floor = Self.floorLevels(bins, window: Int(1_000_000 / bin))
            // candidate carriers: actual measured peak frequencies (NOT grid-snapped —
            // real channels seldom sit on a band-anchored raster, e.g. TETRA 391.085 MHz).
            var peaks: [(f: Double, lvl: Double)] = []
            for k in bins.indices where bins[k] - floor[k] > 12 {
                let up = k == bins.endIndex - 1 || bins[k] >= bins[k + 1]
                let dn = k == bins.startIndex || bins[k] >= bins[k - 1]
                guard up && dn else { continue }   // local maximum
                let pf: Double = first + (Double(k) + 0.5) * bin
                let pl: Double = Double(bins[k] - floor[k])
                peaks.append((f: pf, lvl: pl))
            }
            // merge peaks closer than ~0.6 channel, keeping the stronger; then round to 1 kHz
            peaks.sort { $0.f < $1.f }
            let minSpacing = step * 0.6
            var merged: [(f: Double, lvl: Double)] = []
            for p in peaks {
                if let last = merged.last, p.f - last.f < minSpacing {
                    if p.lvl > last.lvl { merged[merged.count - 1] = p }
                } else {
                    merged.append(p)
                }
            }
            let lo = UInt32(blo), hi = UInt32(bhi)
            var cands = acc
            let cap = bands.count > 1 || !acc.isEmpty ? 40 : 60   // per band, strongest first
            var n = 0
            for p in merged.sorted(by: { $0.lvl > $1.lvl }) {
                let hz = UInt32((p.f / 1_000).rounded() * 1_000)
                if hz >= lo && hz <= hi { cands.append((hz, p.lvl)); n += 1 }
                if n >= cap { break }
            }
            if self.be.cancel != 0 { done(cands); return }
            self.sweepBands(Array(bands.dropFirst()), step: step, m, acc: cands, done: done)
        }
    }

    private func checkCarriers(_ cands: [(UInt32, Double)], _ m: Mode, prevFreq: UInt32, prevMode: Mode, prevMute: Bool) {
        setMode(m)
        busyText = trf("Checking %d carriers…", cands.count)
        let dwell = m == .adsb || m == .ais || m == .aprs || m == .acars ? 80 : 40   // 0.1 s units
        be.q.async {
            guard let c = self.be.ctx else { DispatchQueue.main.async { self.busy = false; self.muted = prevMute }; return }
            var found: [DigitalStation] = []
            for (i, cand) in cands.enumerated() {
                if self.be.cancel != 0 { break }
                let f = cand.0
                sdr_tune(c, f)
                // drop what the previous carrier left in the queue, so it is not credited to this one
                var junk = [sdr_item](repeating: sdr_item(), count: 64)
                while junk.withUnsafeMutableBufferPointer({ Int(sdr_poll_items(c, $0.baseAddress, 64)) }) > 0 {}
                var title = "", detail = "", clear = false, any = false, count = 0
                var t = 0
                // trunked DMR repeaters (Capacity Plus) only key up when they have something to send: a strong
                // carrier seen in the sweep that is quiet now gets a longer listen before it is called undecoded
                let maxDwell = m == .dmr && cand.1 >= 15 ? 150 : dwell
                while t < maxDwell && self.be.cancel == 0 {
                    if t >= dwell && any { break }
                    usleep(100_000); t += 1
                    var items = [sdr_item](repeating: sdr_item(), count: 64)
                    let n = items.withUnsafeMutableBufferPointer { Int(sdr_poll_items(c, $0.baseAddress, 64)) }
                    for j in 0..<n {
                        let tt = cString(items[j].title), tx = cString(items[j].text)
                        if tt.isEmpty && tx.isEmpty { continue }
                        any = true; count += 1
                        if !tt.isEmpty { title = tt }
                        if !tx.isEmpty { detail = items[j].kind == SDR_IT_CELL ? GSMCell.describe(tx) : tx }
                        let low = tx.lowercased()
                        if low.contains("not encrypted") || low.contains("clear,") { clear = true }
                    }
                    if m == .lte {   // describe the carrier from the cell table, in the user's language
                        let cells = Self.readLteCells(c)
                        if let best = cells.first {
                            any = true; count = cells.count
                            let lt = Self.lteCellText(best)
                            title = cells.count > 1 ? lt.title + ", " + trf("%d cells", cells.count) : lt.title
                            detail = lt.detail
                        } else { any = false }
                    }
                    if any && t > 18 && dwell == 40 { break }   // got an identity; move to the next carrier
                }
                var st = DigitalStation(freq: f, title: title, detail: detail, clear: clear)
                st.level = cand.1
                if any {
                    if count > 1 && (m == .adsb || m == .ais || m == .aprs || m == .acars || m == .pocsag || m == .ism) {
                        st.title = trf("%d messages", count) + (title.isEmpty ? "" : " · " + title)
                    }
                } else {
                    // a carrier with nothing decoded: keep it so it can still be chosen (fixed channels only if heard)
                    if cand.1 <= 0 { DispatchQueue.main.async { self.progress = Double(i + 1) / Double(max(cands.count, 1)) }; continue }
                    st.decoded = false
                    st.title = tr("Signal, nothing decoded")
                    st.detail = String(format: "%.0f dB", cand.1)
                }
                found.append(st)
                let snapshot = found
                DispatchQueue.main.async {
                    self.digitalStations = snapshot
                    if st.decoded { self.say(formatFreq(f) + (clear ? " — " + tr("clear, not encrypted") : (st.title.isEmpty ? "" : " " + st.title))) }
                }
                DispatchQueue.main.async { self.progress = Double(i + 1) / Double(max(cands.count, 1)) }
            }
            DispatchQueue.main.async {
                self.busy = false
                self.muted = prevMute
                // decoded first, then by frequency
                self.digitalStations = found.sorted { ($0.decoded ? 0 : 1, $0.freq) < ($1.decoded ? 0 : 1, $1.freq) }
                self.tune(prevFreq, mode: prevMode, announce: false)
                let dec = found.filter { $0.decoded }.count, clears = found.filter { $0.clear }.count
                self.say(trf("Found %d signals", found.count) + ", " + trf("%d decoded", dec) + (clears > 0 ? ", " + trf("%d clear", clears) : ""))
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
                if f < 148_500 || BandPlan.isSpur(f, width: width) { continue }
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


    /// Seek: find the next station in the given direction across the whole tuning range (0.15–1766 MHz).
    func seek(_ dir: Int) {
        guard !busy else { return }
        let origin = Double(freq)
        let prevMute = muted
        muted = true
        be.cancel = 0
        seekWindow(from: origin, dir: dir, origin: origin, prevMute: prevMute)
    }

    private func seekWindow(from: Double, dir: Int, origin: Double, prevMute: Bool) {
        let hfEdge = 30e6, minF = 148.5e3, maxF = 1_766e6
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
