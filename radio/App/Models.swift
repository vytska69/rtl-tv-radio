import Foundation

enum Mode: Int, CaseIterable, Identifiable, Codable {
    case wfm = 0, nfm = 1, am = 2, usb = 3, lsb = 4, cw = 5
    case adsb = 6   // digital decoder: aircraft (1090 MHz)
    case ais = 7    // digital decoder: ships (162 MHz)
    case pocsag = 8 // digital decoder: pagers
    case acars = 9  // digital decoder: aircraft datalink (VHF AM)
    case aprs = 10  // digital decoder: APRS packet (144.8 MHz)
    case ism = 11   // digital decoder: 433/868 MHz sensors and remotes
    case tetra = 12 // digital decoder: TETRA base station identity (no speech)
    case lrpt = 13  // digital decoder: Meteor-M weather satellite pictures (137 MHz)
    var id: Int { rawValue }
    var label: String { ["WFM", "NFM", "AM", "USB", "LSB", "CW", "ADS-B", "AIS", "POCSAG", "ACARS", "APRS", "ISM", "TETRA", "LRPT"][rawValue] }
    var bandwidths: [Int] {
        switch self {
        // TEF6686-style steps (the widest = automatic when adaptive FM is on)
        case .wfm: return [236_000, 217_000, 200_000, 184_000, 168_000, 151_000, 133_000, 114_000, 97_000, 84_000, 72_000, 64_000, 56_000]
        case .nfm: return [6_250, 12_500, 25_000]
        case .am: return [3_000, 6_000, 9_000, 10_000]
        case .usb, .lsb: return [1_800, 2_400, 2_700, 3_000]
        case .cw: return [250, 500, 1_000]
        case .adsb, .ais, .pocsag, .acars, .aprs, .ism, .tetra, .lrpt: return []
        }
    }
    var defaultBandwidth: Int { [200_000, 12_500, 9_000, 2_700, 2_700, 500, 0, 0, 0, 0, 0, 0, 0, 0][rawValue] }
    /// Digital decoders produce decoded items (aircraft, ships, pages) instead of tunable audio.
    var isDecoder: Bool { rawValue >= Mode.adsb.rawValue }
    /// Band to sweep when scanning for this digital signal: (low Hz, high Hz, channel spacing Hz).
    /// nil for modes that live on a single fixed frequency (ADS-B, APRS) or have no useful sweep.
    var scanBand: (lo: Double, hi: Double, step: Double)? {
        switch self {
        case .tetra:  return (390_000_000, 400_000_000, 25_000)
        case .pocsag: return (160_000_000, 174_000_000, 12_500)
        case .acars:  return (131_000_000, 132_100_000, 25_000)
        case .ism:    return (433_050_000, 434_800_000, 25_000)
        default:      return nil
        }
    }
    /// Fixed home frequency for a decoder (Hz), 0 if the user must tune it (e.g. POCSAG).
    var homeFreq: UInt32 {
        switch self {
        case .adsb: return 1_090_000_000
        case .ais: return 162_000_000
        case .acars: return 131_525_000
        case .aprs: return 144_800_000
        case .ism: return 433_920_000
        case .lrpt: return 137_900_000
        case .tetra: return 394_537_500   // verified MNC4 control channel (Lithuania)
        default: return 0
        }
    }
}

func formatFreq(_ hz: UInt32) -> String {
    if hz < 30_000_000 {
        let k = Double(hz) / 1000
        return k == k.rounded() ? String(format: "%.0f kHz", k) : String(format: "%.1f kHz", k)
    }
    let m = Double(hz) / 1e6
    let s = String(format: "%.4f", m)
    var t = s
    while t.hasSuffix("0") && t.split(separator: ".").last!.count > 1 { t.removeLast() }
    return t + " MHz"
}

func formatBW(_ hz: Int) -> String { hz >= 1000 ? (hz % 1000 == 0 ? "\(hz / 1000) kHz" : String(format: "%.1f kHz", Double(hz) / 1000)) : "\(hz) Hz" }

/// Parse user input: "96.2" -> MHz, "1413" / "1413k" -> kHz, "145.5m", "1090 MHz".
/// Parse with an explicit unit ("Hz", "kHz", "MHz"); a unit typed into the text wins.
func parseFreq(_ s: String, unit: String) -> UInt32? {
    let t = s.lowercased().replacingOccurrences(of: " ", with: "")
    if unit == "auto" || t.hasSuffix("hz") || t.hasSuffix("k") || t.hasSuffix("m") { return parseFreq(s) }
    guard let v = Double(t.replacingOccurrences(of: ",", with: ".")), v > 0 else { return nil }
    let hz = v * (unit == "MHz" ? 1e6 : unit == "kHz" ? 1e3 : 1)
    guard hz >= 100_000, hz <= 1_800_000_000 else { return nil }
    return UInt32(hz.rounded())
}

func parseFreq(_ s: String) -> UInt32? {
    var t = s.lowercased().replacingOccurrences(of: ",", with: ".").replacingOccurrences(of: " ", with: "")
    var mult = 0.0
    for (suf, m) in [("mhz", 1e6), ("khz", 1e3), ("hz", 1.0), ("m", 1e6), ("k", 1e3)] where t.hasSuffix(suf) {
        t.removeLast(suf.count); mult = m; break
    }
    guard let v = Double(t), v > 0 else { return nil }
    if mult == 0 {
        if t.contains(".") { mult = 1e6 }
        else if v >= 100_000 { mult = 1 }
        else if v >= 2000 { mult = 1e3 }                          // 7100 -> kHz
        else if (150..<300).contains(v) || (500..<1800).contains(v) { mult = 1e3 } // LW / MW
        else { mult = 1e6 }                                       // 96, 145, 433 -> MHz
    }
    let hz = v * mult
    guard hz >= 100_000, hz <= 1_800_000_000 else { return nil }
    return UInt32(hz.rounded())
}

struct RDSInfo: Equatable {
    var synced = false
    var pi: UInt16 = 0
    var hasPI = false
    var pty = -1
    var ps = ""
    var psPartial = ""
    var rt = ""
    var tp = false, ta = false
    var clock = ""
    var af: [Int] = []
    var groups: UInt32 = 0
}

struct RadioStatus: Equatable {
    var level = -120.0
    var snr = 0.0
    var stereo = false
    var squelchOpen = true
    var overload = false
    var multipath = 0.0
    var usn = 0.0
    var offsetKHz = 0.0
}

/// A live aircraft decoded from ADS-B, merged across messages and keyed by ICAO address.
struct Aircraft: Identifiable, Hashable {
    var icao: UInt32
    var flight = ""
    var altitude = 0      // feet
    var speed = 0         // knots ground speed
    var track = 0         // degrees
    var lat = 0.0
    var lon = 0.0
    var hasPos = false
    var updated = Date()
    var id: UInt32 { icao }
    var hex: String { String(format: "%06X", icao) }
}

/// A live ship decoded from AIS, merged across messages and keyed by MMSI.
struct Ship: Identifiable, Hashable {
    var mmsi: UInt32
    var name = ""
    var speed = -1.0     // knots
    var course = -1.0    // degrees
    var heading = -1.0   // degrees
    var lat = 0.0
    var lon = 0.0
    var hasPos = false
    var updated = Date()
    var id: UInt32 { mmsi }
}

/// Latest reading of an ISM sensor (thermometer etc.), keyed by device + id.
struct Sensor: Identifiable, Hashable {
    var key: String
    var name: String
    var reading: String
    var temp: Double?
    var humidity: Int?
    var updated = Date()
    var id: String { key }
}

/// A one-shot decoded text message (POCSAG page, …) for a scrolling log.
struct DecodedMessage: Identifiable, Hashable {
    let id = UUID()
    var time: Date
    var tag: String      // capcode/address
    var text: String
}

struct FMStation: Identifiable, Hashable, Codable {
    var freq: UInt32
    var level: Double
    var ps: String
    var rt: String
    var pty: Int
    var pi: UInt16
    var stereo: Bool
    var id: UInt32 { freq }
    var title: String { ps.isEmpty ? formatFreq(freq) : "\(formatFreq(freq)) – \(ps)" }
}

struct AMStation: Identifiable, Hashable {
    var freq: UInt32
    var snr: Double
    var id: UInt32 { freq }
}

struct Memory: Identifiable, Hashable, Codable {
    var id = UUID()
    var name: String
    var freq: UInt32
    var mode: Mode
    var bandwidth: Int
}

struct Signal: Identifiable, Hashable {
    var freq: UInt32
    var level: Double
    var width: Double
    var band: String
    var mode: Mode
    var spur: Bool
    var id: UInt32 { freq }
}

/// A digital signal found by scanDigital: a carrier that produced a decoded identity.
struct DigitalStation: Identifiable, Hashable {
    var freq: UInt32
    var title: String
    var detail: String
    var clear: Bool      // true = decoded and not encrypted (e.g. TETRA enc=00)
    var id: UInt32 { freq }
}

let ptyNamesLT = ["Nėra", "Žinios", "Aktualijos", "Informacija", "Sportas", "Švietimas", "Drama", "Kultūra", "Mokslas",
                  "Įvairi", "Pop muzika", "Roko muzika", "Lengva muzika", "Lengvoji klasika", "Klasikinė muzika", "Kita muzika",
                  "Orai", "Finansai", "Vaikams", "Socialiniai reikalai", "Religija", "Telefoninė laida", "Kelionės",
                  "Laisvalaikis", "Džiazas", "Kantri", "Nacionalinė muzika", "Senoji muzika", "Liaudies muzika",
                  "Dokumentika", "Signalizacijos testas", "Pavojaus signalas"]
let ptyNamesEN = ["None", "News", "Current affairs", "Information", "Sport", "Education", "Drama", "Culture", "Science",
                  "Varied", "Pop music", "Rock music", "Easy listening", "Light classical", "Serious classical", "Other music",
                  "Weather", "Finance", "Children's programmes", "Social affairs", "Religion", "Phone-in", "Travel",
                  "Leisure", "Jazz music", "Country music", "National music", "Oldies music", "Folk music",
                  "Documentary", "Alarm test", "Alarm"]
func ptyName(_ p: Int) -> String {
    guard p >= 0 && p < 32 else { return "" }
    return L10n.isLithuanian ? ptyNamesLT[p] : ptyNamesEN[p]
}

/// European band plan: label and suggested mode for a frequency.
struct BandPlan {
    struct Entry { let lo: Double; let hi: Double; let name: String; let mode: Mode }
    static let entries: [Entry] = [
        Entry(lo: 0.148, hi: 0.284, name: "Long wave broadcast", mode: .am),
        Entry(lo: 0.526, hi: 1.607, name: "Medium wave broadcast", mode: .am),
        Entry(lo: 1.81, hi: 2.0, name: "Amateur", mode: .lsb),
        Entry(lo: 3.5, hi: 3.8, name: "Amateur", mode: .lsb),
        Entry(lo: 7.0, hi: 7.2, name: "Amateur", mode: .lsb),
        Entry(lo: 10.1, hi: 10.15, name: "Amateur", mode: .cw),
        Entry(lo: 14.0, hi: 14.35, name: "Amateur", mode: .usb),
        Entry(lo: 18.068, hi: 18.168, name: "Amateur", mode: .usb),
        Entry(lo: 21.0, hi: 21.45, name: "Amateur", mode: .usb),
        Entry(lo: 24.89, hi: 24.99, name: "Amateur", mode: .usb),
        Entry(lo: 28.0, hi: 29.7, name: "Amateur", mode: .usb),
        Entry(lo: 2.3, hi: 26.1, name: "Shortwave broadcast", mode: .am),
        Entry(lo: 26.965, hi: 27.405, name: "Citizens band (CB)", mode: .am),
        Entry(lo: 50, hi: 52, name: "Amateur", mode: .usb),
        Entry(lo: 87.5, hi: 108, name: "FM broadcast", mode: .wfm),
        Entry(lo: 108, hi: 117.975, name: "Aviation navigation (VOR/ILS)", mode: .am),
        Entry(lo: 117.975, hi: 137, name: "Airband", mode: .am),
        Entry(lo: 137, hi: 138, name: "Weather satellites", mode: .nfm),
        Entry(lo: 144, hi: 146, name: "Amateur 2 m", mode: .nfm),
        Entry(lo: 156, hi: 162.05, name: "Marine", mode: .nfm),
        Entry(lo: 174, hi: 240, name: "Digital radio DAB / TV band III", mode: .wfm),
        Entry(lo: 380, hi: 400, name: "TETRA (digital, encrypted)", mode: .nfm),
        Entry(lo: 430, hi: 433.05, name: "Amateur 70 cm", mode: .nfm),
        Entry(lo: 433.05, hi: 434.79, name: "ISM devices (sensors, remotes)", mode: .nfm),
        Entry(lo: 434.79, hi: 440, name: "Amateur 70 cm", mode: .nfm),
        Entry(lo: 446.0, hi: 446.2, name: "PMR446 walkie-talkies", mode: .nfm),
        Entry(lo: 470, hi: 790, name: "TV / DVB-T", mode: .wfm),
        Entry(lo: 790, hi: 862, name: "Mobile phones", mode: .nfm),
        Entry(lo: 863, hi: 870, name: "ISM devices (sensors, remotes)", mode: .nfm),
        Entry(lo: 880, hi: 960, name: "Mobile phones", mode: .nfm),
        Entry(lo: 1089, hi: 1091, name: "Aircraft transponders (ADS-B)", mode: .am),
        Entry(lo: 1164, hi: 1300, name: "Satellite navigation", mode: .nfm),
        Entry(lo: 1525, hi: 1559, name: "Satellite communication", mode: .usb),
        Entry(lo: 1559, hi: 1610, name: "Satellite navigation", mode: .nfm),
        Entry(lo: 1690, hi: 1710, name: "Weather satellites", mode: .nfm),
    ]

    static func lookup(_ hz: Double) -> (String, Mode) {
        let mhz = hz / 1e6
        for e in entries where mhz >= e.lo && mhz < e.hi { return (tr(e.name), e.mode) }
        return (tr("Unknown"), mhz < 30 ? .am : .nfm)
    }

    /// The RTL-SDR Blog V4 crystal is 28.8 MHz; its harmonics show up as narrow carriers.
    static func isSpur(_ hz: Double, width: Double) -> Bool {
        let k = (hz / 28_800_000).rounded()
        return k >= 1 && abs(hz - k * 28_800_000) < 15_000 && width < 20_000
    }
}

struct AMBand: Identifiable, Hashable {
    let id: String
    let name: String
    let ranges: [(Double, Double)]
    let spacing: Int
    static func == (a: AMBand, b: AMBand) -> Bool { a.id == b.id }
    func hash(into h: inout Hasher) { h.combine(id) }

    static var all: [AMBand] {
        [
            AMBand(id: "lw", name: tr("Long wave"), ranges: [(153e3, 279e3)], spacing: 9000),
            AMBand(id: "mw", name: tr("Medium wave"), ranges: [(531e3, 1602e3)], spacing: 9000),
            AMBand(id: "mw10", name: tr("Medium wave") + " (10 kHz)", ranges: [(530e3, 1700e3)], spacing: 10000),
            AMBand(id: "sw", name: tr("Short wave (broadcast bands)"),
                   ranges: [(2300e3, 2495e3), (3200e3, 3400e3), (3900e3, 4000e3), (4750e3, 5060e3), (5900e3, 6200e3), (7200e3, 7450e3),
                            (9400e3, 9900e3), (11600e3, 12100e3), (13570e3, 13870e3), (15100e3, 15800e3), (17480e3, 17900e3),
                            (18900e3, 19020e3), (21450e3, 21850e3), (25670e3, 26100e3)], spacing: 5000),
        ]
    }
}


struct Station: Identifiable, Hashable {
    var freq: UInt32
    var mode: Mode
    var band: String
    var level: Double
    var name: String
    var listenable: Bool
    var id: UInt32 { freq }
    var title: String { name.isEmpty ? formatFreq(freq) : name }
}

extension BandPlan {
    /// Digital services that cannot be demodulated as audio.
    static func isDigital(_ hz: Double) -> Bool {
        let mhz = hz / 1e6
        let ranges: [(Double, Double)] = [(174, 240), (380, 400), (470, 790), (790, 862), (880, 960), (1089, 1091), (1164, 1300), (1525, 1610), (1690, 1710)]
        return ranges.contains { mhz >= $0.0 && mhz < $0.1 }
    }

    /// Channel raster used to snap detected signals.
    static func raster(_ hz: Double) -> Double {
        let mhz = hz / 1e6
        if mhz >= 0.526 && mhz < 1.607 { return 9_000 }
        if mhz >= 2.3 && mhz < 26.1 { return 5_000 }
        if mhz >= 26.965 && mhz < 27.405 { return 10_000 }
        if mhz >= 87.5 && mhz < 108 { return 100_000 }
        if mhz >= 118 && mhz < 137 { return 25_000 / 3 }
        if mhz >= 156 && mhz < 162.05 { return 25_000 }
        if mhz >= 446 && mhz < 446.2 { return 12_500 }
        if mhz >= 30 { return 12_500 }
        return 1_000
    }
}
