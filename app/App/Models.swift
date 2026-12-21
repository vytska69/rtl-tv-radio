import Foundation

struct Channel: Codable, Identifiable, Hashable {
    var freq: UInt32
    var bw: UInt32
    var sid: UInt16
    var onid: UInt16
    var tsid: UInt16
    var name: String
    var provider: String
    var type: Int
    var lcn: Int
    var scrambled: Bool
    var hasVideo: Bool
    var hasAudio: Bool
    var favorite: Bool = false

    var id: String { "\(freq)-\(sid)" }
    var epgKey: String { "\(onid)-\(tsid)-\(sid)" }
    var isRadio: Bool { type == 0x02 || type == 0x0a || (!hasVideo && hasAudio && type == 0) }
    /// placeholder for a multiplex whose channels could not be read yet
    var isWeakMux: Bool { sid == 0 }
    var mhz: String { String(format: "%.1f", Double(freq) / 1e6) }
}

struct EPGEvent: Codable, Identifiable, Hashable {
    var key: String
    var eventId: UInt16
    var start: Date
    var duration: Int
    var title: String
    var text: String
    var content: Int
    var rating: Int

    var id: String { "\(key)-\(eventId)-\(Int(start.timeIntervalSince1970))" }
    var end: Date { start.addingTimeInterval(TimeInterval(duration)) }
    func isOn(at d: Date) -> Bool { start <= d && d < end }
}

struct ScheduledRecording: Codable, Identifiable, Hashable {
    var channelID: String
    var epgKey: String
    var eventId: UInt16
    var title: String
    var start: Date
    var end: Date
    var id: String { "\(channelID)-\(eventId)-\(Int(start.timeIntervalSince1970))" }
    func isDue(at d: Date) -> Bool { start <= d && d < end }
    var isPast: Bool { end < Date() }
}

struct SignalInfo: Equatable {
    var locked = false
    var hasSignal = false
    var strength = 0
    var cnr = 0.0
    var per = 1.0
    var modulation = ""
    var codeRate = ""
    var guard_ = ""
    var fft = ""
    var freq: UInt32 = 0
    var bw: UInt32 = 0
    /// energy above the receiver noise in dB, measured in SDR mode when there is no DVB-T signal (-1 = not measured)
    var energy: Double = -1

    var errorPercent: Int { Int((per * 100).rounded()) }
    var verdict: String {
        if !hasSignal { return noSignalText }
        if errorPercent == 0 && locked { return tr("Good") }
        if errorPercent < 20 && locked { return tr("Almost") }
        return tr("Too weak")
    }
    var noSignalText: String {
        energy >= 0 ? trf("No signal, %@ dB above noise", String(format: "%.1f", energy)) : tr("No signal")
    }
    /// 0...4 bars, based on quality and errors
    var bars: Int {
        if !hasSignal { return 0 }
        if !locked || errorPercent > 20 { return 1 }
        if errorPercent > 0 { return 2 }
        return cnr >= 26 ? 4 : 3
    }
}

struct TrackInfo: Identifiable, Hashable {
    var index: Int
    var kind: Int
    var codec: String
    var lang: String
    var channels: Int
    var audioDescription: Bool
    var id: Int { index }

    var label: String {
        var s = lang.isEmpty ? "\(tr("Track")) \(index)" : languageName(lang)
        if audioDescription { s += " – \(tr("Audio description"))" }
        if kind == 2 { s += " (\(codec.uppercased())\(channels > 2 ? " \(channels)ch" : ""))" }
        return s
    }
}

func languageName(_ code: String) -> String {
    let c = code.lowercased()
    let map: [String: String] = ["lit": "lt", "eng": "en", "rus": "ru", "pol": "pl", "lav": "lv", "est": "et",
                                 "ger": "de", "deu": "de", "fre": "fr", "fra": "fr", "ukr": "uk", "bel": "be",
                                 "spa": "es", "ita": "it", "swe": "sv", "fin": "fi", "nor": "no", "dan": "da",
                                 "dut": "nl", "nld": "nl", "qaa": "", "mis": "", "und": ""]
    if let two = map[c] {
        if two.isEmpty { return code }
        let loc = Locale(identifier: L10n.isLithuanian ? "lt" : "en")
        return loc.localizedString(forLanguageCode: two)?.capitalized ?? code
    }
    return code
}

enum ScanRegion: String, CaseIterable, Identifiable {
    case europe, australia, custom
    var id: String { rawValue }
    var label: String {
        switch self {
        case .europe: return tr("Europe")
        case .australia: return tr("Australia")
        case .custom: return tr("Custom range")
        }
    }
}

struct ScanStep {
    var label: String
    var freq: UInt32
    var bw: UInt32
}

func scanPlan(region: ScanRegion, vhf: Bool, uhf: Bool, from: Double, to: Double, step: Double, bwMHz: Int) -> [ScanStep] {
    var out: [ScanStep] = []
    switch region {
    case .europe:
        if vhf { for ch in 5...12 { out.append(ScanStep(label: "\(ch)", freq: UInt32(177_500_000 + (ch - 5) * 7_000_000), bw: 7_000_000)) } }
        if uhf { for ch in 21...69 { out.append(ScanStep(label: "\(ch)", freq: UInt32(474_000_000 + (ch - 21) * 8_000_000), bw: 8_000_000)) } }
    case .australia:
        if vhf { for ch in 6...12 { out.append(ScanStep(label: "\(ch)", freq: UInt32(177_500_000 + (ch - 6) * 7_000_000), bw: 7_000_000)) } }
        if uhf { for ch in 28...51 { out.append(ScanStep(label: "\(ch)", freq: UInt32(529_500_000 + (ch - 28) * 7_000_000), bw: 7_000_000)) } }
    case .custom:
        guard step > 0, to >= from else { break }
        var f = from
        while f <= to + 0.0001 {
            out.append(ScanStep(label: String(format: "%.1f", f), freq: UInt32((f * 1e6).rounded()), bw: UInt32(bwMHz * 1_000_000)))
            f += step
        }
    }
    return out
}

func cString<T>(_ tuple: T) -> String {
    var t = tuple
    return withUnsafeBytes(of: &t) { raw in
        String(decoding: raw.prefix(while: { $0 != 0 }), as: UTF8.self)
    }
}
