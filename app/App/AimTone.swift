import AVFoundation

/// Antenna aiming tone: short beeps whose pitch follows the signal quality, so the dipole can be moved
/// and turned by ear (much faster than speech).
///   no signal: a low tick once a second; weak: 220 Hz at 8 dB rising to 880 Hz at 24 dB;
///   locked without errors: a double beep (the picture works).
final class AimTone {
    private let engine = AVAudioEngine()
    private var node: AVAudioSourceNode?
    private let lock = NSLock()
    private var cnr = 0.0, has = false, good = false, locked = false
    private var phase = 0.0, t = 0.0
    private let sr = 48000.0
    private(set) var running = false

    func update(_ s: SignalInfo) {
        lock.lock()
        cnr = s.cnr; has = s.hasSignal; locked = s.locked; good = s.locked && s.errorPercent == 0
        lock.unlock()
    }

    func start() {
        guard !running else { return }
        let fmt = AVAudioFormat(standardFormatWithSampleRate: sr, channels: 1)!
        let n = AVAudioSourceNode(format: fmt) { [weak self] _, _, frames, abl -> OSStatus in
            guard let self else { return noErr }
            let buf = UnsafeMutableAudioBufferListPointer(abl)[0]
            let out = buf.mData!.assumingMemoryBound(to: Float.self)
            self.lock.lock()
            let cnr = self.cnr, has = self.has, good = self.good, locked = self.locked
            self.lock.unlock()
            let f = 220 * pow(2, (max(4, min(28, cnr)) - 8) / 8)
            for i in 0..<Int(frames) {
                var v = 0.0
                let period: Double, on: Double, freq: Double
                if !has { period = 1.0; on = 0.04; freq = 110 }
                else { period = good ? 0.30 : 0.25; on = good ? 0.07 : 0.09; freq = f }
                let pos = self.t.truncatingRemainder(dividingBy: period)
                if pos < on {
                    let env = min(1, min(pos, on - pos) / 0.004)
                    v = sin(self.phase) * env * (has ? (locked ? 0.35 : 0.22) : 0.18)
                    self.phase += 2 * .pi * freq / self.sr
                } else if good && pos >= on + 0.04 && pos < 2 * on + 0.04 {
                    let p2 = pos - on - 0.04
                    let env = min(1, min(p2, on - p2) / 0.004)
                    v = sin(self.phase) * env * 0.35
                    self.phase += 2 * .pi * freq * 1.5 / self.sr
                }
                if self.phase > 2 * .pi { self.phase -= 2 * .pi }
                out[i] = Float(v)
                self.t += 1 / self.sr
            }
            return noErr
        }
        engine.attach(n)
        engine.connect(n, to: engine.mainMixerNode, format: fmt)
        do { try engine.start(); node = n; running = true } catch { engine.detach(n) }
    }

    func stop() {
        guard running else { return }
        engine.stop()
        if let n = node { engine.detach(n) }
        node = nil
        running = false
    }
}
