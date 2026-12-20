import Foundation
import CoreVideo
import Vision

/// Reads text shown in the picture (adverts, captions, burnt-in subtitles, news tickers) with Apple's
/// on-device text recognition. Vision has no Lithuanian model; the Latin models read Lithuanian well
/// except some letters, which are put back afterwards (é→ė, ü→ū, …).
final class ScreenTextReader: @unchecked Sendable {
    private let q = DispatchQueue(label: "rtltv.screentext", qos: .utility)
    private let lock = NSLock()
    private var latest: CVPixelBuffer?
    private var timer: DispatchSourceTimer?
    private var scanning = false
    private var previous: [String] = []          // lines of the last automatic scan
    private var spoken: [(key: String, at: Date)] = []
    /// called with text to speak (on any thread)
    var speak: ((String) -> Void)?
    /// localized messages
    var noTextMessage = "No text on screen"
    var noPictureMessage = "No picture"

    /// every displayed frame comes through here (cheap: keeps a reference to the newest one)
    func offer(_ pb: CVPixelBuffer) {
        lock.lock(); latest = pb; lock.unlock()
    }

    /// channel changed / playback stopped
    func reset() {
        lock.lock(); latest = nil; lock.unlock()
        q.async { self.previous = []; self.spoken = [] }
    }

    private func frame() -> CVPixelBuffer? {
        lock.lock(); defer { lock.unlock() }
        return latest
    }

    /// The first recognition after installing the app loads the model (can take ~20 s): do it early, in the background.
    func warmUp() {
        q.async {
            var pb: CVPixelBuffer?
            CVPixelBufferCreate(nil, 320, 180, kCVPixelFormatType_32BGRA, nil, &pb)
            if let pb { _ = Self.recognize(pb) }
        }
    }

    // MARK: on demand

    func readNow() {
        q.async {
            guard let pb = self.frame() else { self.speak?(self.noPictureMessage); return }
            let lines = Self.recognize(pb)
            if lines.isEmpty { self.speak?(self.noTextMessage); return }
            let now = Date()
            for l in lines { self.markSpoken(Self.key(l), now) }
            self.previous = lines
            self.speak?(lines.joined(separator: ". "))
        }
    }

    // MARK: automatic

    func setAuto(_ on: Bool) {
        q.async {
            self.timer?.cancel(); self.timer = nil
            self.previous = []
            guard on else { return }
            let t = DispatchSource.makeTimerSource(queue: self.q)
            t.schedule(deadline: .now() + 1, repeating: 1.2, leeway: .milliseconds(200))
            t.setEventHandler { self.autoScan() }   // the reader lives as long as the app
            t.resume()
            self.timer = t
        }
    }

    private func autoScan() {
        guard !scanning, let pb = frame() else { return }
        scanning = true; defer { scanning = false }
        let lines = Self.recognize(pb)
        let now = Date()
        spoken.removeAll { now.timeIntervalSince($0.at) > 45 }
        var fresh: [String] = []
        for l in lines {
            let k = Self.key(l)
            if k.count < 4 { continue }                       // logos, single letters, noise
            // text that stays on screen keeps its "spoken" mark fresh, so it is read only once
            if let i = spoken.firstIndex(where: { Self.similar($0.key, k) }) { spoken[i].at = now; continue }
            // read only what was seen in two scans in a row (skips half-faded or moving text)
            if previous.contains(where: { Self.similar(Self.key($0), k) }) {
                fresh.append(l)
                spoken.append((k, now))
            }
        }
        previous = lines
        if !fresh.isEmpty { speak?(fresh.joined(separator: ". ")) }
    }

    private func markSpoken(_ k: String, _ now: Date) {
        if let i = spoken.firstIndex(where: { Self.similar($0.key, k) }) { spoken[i].at = now } else { spoken.append((k, now)) }
    }

    // MARK: recognition

    static func recognize(_ pb: CVPixelBuffer) -> [String] {
        let r = VNRecognizeTextRequest()
        r.recognitionLevel = .accurate
        r.usesLanguageCorrection = false            // would "correct" Lithuanian into other languages
        r.recognitionLanguages = ["pl-PL", "cs-CZ", "en-US"]
        r.minimumTextHeight = 0.022                 // ignore tiny noise; TV captions are larger
        do { try VNImageRequestHandler(cvPixelBuffer: pb, options: [:]).perform([r]) } catch { return [] }
        let obs = (r.results ?? []).filter { ($0.topCandidates(1).first?.confidence ?? 0) >= 0.4 }
        // reading order: top to bottom, then left to right (Vision's origin is bottom-left)
        let sorted = obs.sorted { a, b in
            let ay = a.boundingBox.midY, by = b.boundingBox.midY
            if abs(ay - by) > 0.02 { return ay > by }
            return a.boundingBox.minX < b.boundingBox.minX
        }
        return sorted.compactMap { $0.topCandidates(1).first?.string }
            .map(fixLithuanian)
            .filter { !$0.trimmingCharacters(in: .whitespaces).isEmpty }
    }

    /// Letters the Latin models confuse with Lithuanian ones.
    static func fixLithuanian(_ s: String) -> String {
        var t = s
        for (a, b) in [("é", "ė"), ("è", "ė"), ("ê", "ė"), ("É", "Ė"), ("È", "Ė"),
                       ("ü", "ū"), ("û", "ū"), ("Ü", "Ū"), ("Û", "Ū"), ("¡", "Į")] {
            t = t.replacingOccurrences(of: a, with: b)
        }
        // "į" at the end of a word is read as "j" (Lithuanian words do not end in j)
        t = t.replacingOccurrences(of: "(?<=\\p{L})j\\b", with: "į", options: .regularExpression)
        return t
    }

    static func key(_ s: String) -> String {
        String(s.lowercased().unicodeScalars.filter { CharacterSet.alphanumerics.contains($0) }.map(Character.init))
    }

    /// OCR output jitters a little between frames: compare with an edit-distance ratio.
    static func similar(_ a: String, _ b: String) -> Bool {
        if a == b { return true }
        let x = Array(a), y = Array(b)
        if x.isEmpty || y.isEmpty { return false }
        if abs(x.count - y.count) > max(x.count, y.count) / 5 { return false }
        var d = Array(0...y.count)
        for i in 1...x.count {
            var p = d[0]; d[0] = i
            for j in 1...y.count {
                let t = d[j]
                d[j] = min(d[j] + 1, d[j - 1] + 1, p + (x[i - 1] == y[j - 1] ? 0 : 1))
                p = t
            }
        }
        return Double(d[y.count]) <= Double(max(x.count, y.count)) * 0.15
    }
}
