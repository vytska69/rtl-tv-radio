import SwiftUI
import AppKit

// =====================================================================
//  RTL Radio 2 — Explore (activities), Library, Events feed,
//  spectrum analyser sheet, band data and settings.
// =====================================================================

// MARK: - Band / service presets

struct BandPreset: Identifiable {
    let id: String
    let name: String
    let lo: Double, hi: Double     // Hz
    let start: UInt32
    let mode: Mode
    let step: Int
    var range: String {
        func f(_ v: Double) -> String { v < 30e6 ? String(format: "%.0f kHz", v / 1e3) : String(format: "%.3g MHz", v / 1e6) }
        return f(lo) + " – " + f(hi)
    }
}

enum BandList {
    static let groups: [(String, [BandPreset])] = [
        (tr("Broadcast"), [
            BandPreset(id: "lw", name: tr("Long wave"), lo: 148.5e3, hi: 283.5e3, start: 153_000, mode: .am, step: 9_000),
            BandPreset(id: "mw", name: tr("Medium wave"), lo: 531e3, hi: 1602e3, start: 531_000, mode: .am, step: 9_000),
            BandPreset(id: "sw49", name: tr("Short wave") + " 49 m", lo: 5.9e6, hi: 6.2e6, start: 5_900_000, mode: .am, step: 5_000),
            BandPreset(id: "sw41", name: tr("Short wave") + " 41 m", lo: 7.2e6, hi: 7.45e6, start: 7_200_000, mode: .am, step: 5_000),
            BandPreset(id: "sw31", name: tr("Short wave") + " 31 m", lo: 9.4e6, hi: 9.9e6, start: 9_400_000, mode: .am, step: 5_000),
            BandPreset(id: "sw25", name: tr("Short wave") + " 25 m", lo: 11.6e6, hi: 12.1e6, start: 11_600_000, mode: .am, step: 5_000),
            BandPreset(id: "sw19", name: tr("Short wave") + " 19 m", lo: 15.1e6, hi: 15.8e6, start: 15_100_000, mode: .am, step: 5_000),
            BandPreset(id: "sw16", name: tr("Short wave") + " 16 m", lo: 17.48e6, hi: 17.9e6, start: 17_480_000, mode: .am, step: 5_000),
            BandPreset(id: "sw13", name: tr("Short wave") + " 13 m", lo: 21.45e6, hi: 21.85e6, start: 21_450_000, mode: .am, step: 5_000),
            BandPreset(id: "fm", name: tr("FM broadcast"), lo: 87.5e6, hi: 108e6, start: 87_500_000, mode: .wfm, step: 100_000),
        ]),
        (tr("Aviation and marine"), [
            BandPreset(id: "air", name: tr("Air band (voice)"), lo: 118e6, hi: 137e6, start: 118_000_000, mode: .am, step: 25_000),
            BandPreset(id: "marine", name: tr("Marine VHF"), lo: 156e6, hi: 162.025e6, start: 156_800_000, mode: .nfm, step: 25_000),
        ]),
        (tr("Amateur and personal radio"), [
            BandPreset(id: "ham80", name: tr("Amateur") + " 80 m", lo: 3.5e6, hi: 3.8e6, start: 3_700_000, mode: .lsb, step: 1_000),
            BandPreset(id: "ham40", name: tr("Amateur") + " 40 m", lo: 7.0e6, hi: 7.2e6, start: 7_100_000, mode: .lsb, step: 1_000),
            BandPreset(id: "ham20", name: tr("Amateur") + " 20 m", lo: 14.0e6, hi: 14.35e6, start: 14_200_000, mode: .usb, step: 1_000),
            BandPreset(id: "cb", name: tr("CB radio"), lo: 26.965e6, hi: 27.405e6, start: 27_065_000, mode: .nfm, step: 10_000),
            BandPreset(id: "ham2", name: tr("Amateur") + " 2 m", lo: 144e6, hi: 146e6, start: 145_500_000, mode: .nfm, step: 12_500),
            BandPreset(id: "ham70", name: tr("Amateur") + " 70 cm", lo: 430e6, hi: 440e6, start: 433_500_000, mode: .nfm, step: 12_500),
            BandPreset(id: "lpd", name: "LPD433", lo: 433.075e6, hi: 434.775e6, start: 433_075_000, mode: .nfm, step: 25_000),
            BandPreset(id: "pmr", name: "PMR446", lo: 446.00625e6, hi: 446.19375e6, start: 446_006_250, mode: .nfm, step: 12_500),
        ]),
    ]
}

// MARK: - Activities

/// Everything the app can do, as one flat set of activities. Listening, decoding and
/// discovering are all started the same way: pick the activity.
enum Activity: String, CaseIterable, Identifiable {
    case fmRadio, amRadio, dab, shortwave, airband, marine, amateur, pmr, cb
    case aircraft, ships, pagers, acars, aprs, sensors, tetra, dmr, sondes, gsm, cells, satellite
    case findFM, findAM, findAll, mobile, spectrum
    var id: String { rawValue }

    enum Kind { case listen, decode, discover }
    var kind: Kind {
        switch self {
        case .fmRadio, .amRadio, .dab, .shortwave, .airband, .marine, .amateur, .pmr, .cb: return .listen
        case .aircraft, .ships, .pagers, .acars, .aprs, .sensors, .tetra, .dmr, .sondes, .gsm, .cells, .satellite: return .decode
        default: return .discover
        }
    }
    static func of(_ k: Kind) -> [Activity] { allCases.filter { $0.kind == k } }

    var title: String {
        switch self {
        case .fmRadio: return tr("FM radio")
        case .amRadio: return tr("AM radio")
        case .dab: return tr("DAB+ digital radio")
        case .shortwave: return tr("Short wave")
        case .airband: return tr("Air traffic control")
        case .marine: return tr("Marine radio")
        case .amateur: return tr("Amateur radio")
        case .pmr: return tr("PMR446 walkie-talkies")
        case .cb: return tr("CB radio")
        case .aircraft: return tr("Aircraft tracking")
        case .ships: return tr("Ships")
        case .pagers: return tr("Pagers")
        case .acars: return tr("Aircraft messages")
        case .aprs: return tr("APRS")
        case .sensors: return tr("Sensors and remotes")
        case .tetra: return tr("TETRA networks")
        case .dmr: return tr("DMR radio")
        case .sondes: return tr("Weather balloons (radiosondes)")
        case .gsm: return tr("GSM base stations")
        case .cells: return tr("Mobile network cells (LTE)")
        case .satellite: return tr("Weather satellite")
        case .findFM: return tr("Find FM stations")
        case .findAM: return tr("Find AM stations")
        case .findAll: return tr("Find everything")
        case .mobile: return tr("Mobile networks")
        case .spectrum: return tr("Spectrum analyser")
        }
    }
    var subtitle: String {
        switch self {
        case .fmRadio: return tr("Music, news and talk on 87.5–108 MHz")
        case .amRadio: return tr("Long and medium wave broadcasts")
        case .dab: return tr("Digital radio programmes on 174–240 MHz, with now-playing text")
        case .shortwave: return tr("International broadcasts from far away")
        case .airband: return tr("Pilots and controllers, 118–137 MHz")
        case .marine: return tr("Ships and harbours, VHF channel 16")
        case .amateur: return tr("Radio amateurs on 2 m")
        case .pmr: return tr("Licence-free handheld radios")
        case .cb: return tr("27 MHz citizens band")
        case .aircraft: return tr("Flights, heights and positions (ADS-B, 1090 MHz)")
        case .ships: return tr("Ship names and positions (AIS)")
        case .pagers: return tr("POCSAG and FLEX messages")
        case .acars: return tr("ACARS text messages from aircraft")
        case .aprs: return tr("Amateur positions and messages")
        case .sensors: return tr("Weather stations and remotes, 433/868 MHz")
        case .tetra: return tr("Base stations, networks and call encryption")
        case .dmr: return tr("Digital two-way radio: voice, talkgroups, IDs and encryption")
        case .sondes: return tr("Vaisala RS41 radiosondes: position, altitude, climb rate")
        case .gsm: return tr("Network, area and cell ID of 900 MHz phone masts")
        case .cells: return tr("LTE base stations: cell number, bandwidth and signal quality")
        case .satellite: return tr("Meteor-M pictures on 137 MHz")
        case .findFM: return tr("Scan the FM band and read station names")
        case .findAM: return tr("Scan medium wave for stations")
        case .findAll: return tr("Sweep the whole range for stations")
        case .mobile: return tr("Which phone networks are on the air")
        case .spectrum: return tr("See every signal in a range")
        }
    }
    var icon: String {
        switch self {
        case .fmRadio: return "radio"
        case .amRadio: return "antenna.radiowaves.left.and.right"
        case .dab: return "dot.radiowaves.left.and.right"
        case .shortwave: return "globe"
        case .airband: return "headphones"
        case .marine: return "sailboat"
        case .amateur: return "person.wave.2"
        case .pmr: return "flipphone"
        case .cb: return "car"
        case .aircraft: return "airplane"
        case .ships: return "ferry"
        case .pagers: return "message"
        case .acars: return "text.bubble"
        case .aprs: return "location"
        case .sensors: return "thermometer.medium"
        case .tetra: return "antenna.radiowaves.left.and.right.circle"
        case .satellite: return "globe.europe.africa"
        case .gsm: return "cellularbars"
        case .cells: return "antenna.radiowaves.left.and.right"
        case .dmr: return "person.2.wave.2"
        case .sondes: return "balloon"
        case .findFM: return "magnifyingglass"
        case .findAM: return "magnifyingglass.circle"
        case .findAll: return "scope"
        case .mobile: return "cellularbars"
        case .spectrum: return "waveform.path.ecg"
        }
    }
    var tint: Color {
        switch kind {
        case .listen: return UI.accent
        case .decode: return Color(red: 0.55, green: 0.85, blue: 0.45)
        case .discover: return UI.warm
        }
    }
    var decoder: Mode? {
        switch self {
        case .aircraft: return .adsb
        case .ships: return .ais
        case .pagers: return .pocsag
        case .acars: return .acars
        case .aprs: return .aprs
        case .sensors: return .ism
        case .tetra: return .tetra
        case .dmr: return .dmr
        case .sondes: return .sonde
        case .gsm: return .gsm
        case .cells: return .lte
        case .satellite: return .lrpt
        case .dab: return .dab
        default: return nil
        }
    }
    static func forDecoder(_ m: Mode) -> Activity? { allCases.first { $0.decoder == m } }

    func start(_ r: RadioEngine, _ nav: Nav) {
        if let m = decoder { r.enterDecoder(m); nav.tab = .events; return }
        switch self {
        case .fmRadio: r.listen(r.fmStations.first?.freq ?? 96_200_000, mode: .wfm, step: 100_000); nav.tab = .nowPlaying
        case .amRadio: r.listen(r.amStations.first?.freq ?? 531_000, mode: .am, step: 9_000); nav.tab = .nowPlaying
        case .shortwave: r.listen(5_900_000, mode: .am, step: 5_000); nav.tab = .nowPlaying
        case .airband: r.listen(118_000_000, mode: .am, step: 25_000); nav.tab = .nowPlaying
        case .marine: r.listen(156_800_000, mode: .nfm, step: 25_000); nav.tab = .nowPlaying
        case .amateur: r.listen(145_500_000, mode: .nfm, step: 12_500); nav.tab = .nowPlaying
        case .pmr: r.listen(446_006_250, mode: .nfm, step: 12_500); nav.tab = .nowPlaying
        case .cb: r.listen(27_065_000, mode: .nfm, step: 10_000); nav.tab = .nowPlaying
        case .findFM:
            if r.mode.isDecoder { r.leaveDecoder() }
            r.scanFM(); nav.filter = .fm; nav.tab = .library
        case .findAM:
            if r.mode.isDecoder { r.leaveDecoder() }
            r.scanAM(AMBand.all[1]); nav.filter = .am; nav.tab = .library
        case .findAll:
            if r.mode.isDecoder { r.leaveDecoder() }
            r.scanAllBands(hf: true, vhfuhf: true, readRDS: true, threshold: 12); nav.filter = .found; nav.tab = .library
        case .mobile:
            if r.mode.isDecoder { r.leaveDecoder() }
            r.scanMobile(); nav.filter = .mobile; nav.tab = .library
        case .spectrum: nav.spectrum = true
        default: break
        }
    }
}

// MARK: - Explore

struct ExploreView: View {
    @EnvironmentObject var r: RadioEngine
    @EnvironmentObject var nav: Nav
    private let cols = [GridItem(.adaptive(minimum: 210), spacing: 14)]

    var body: some View {
        ScrollView {
            VStack(alignment: .leading, spacing: 26) {
                Text(tr("Explore")).font(.largeTitle.bold()).accessibilityAddTraits(.isHeader)
                section(tr("Listen"), .listen)
                section(tr("Decode"), .decode)
                section(tr("Discover"), .discover)
            }
            .padding(28)
        }
    }

    private func section(_ title: String, _ k: Activity.Kind) -> some View {
        VStack(alignment: .leading, spacing: 12) {
            Text(title).font(.title2.bold()).accessibilityAddTraits(.isHeader)
            LazyVGrid(columns: cols, spacing: 14) {
                ForEach(Activity.of(k)) { ActivityTile(activity: $0) }
            }
        }
    }
}

struct ActivityTile: View {
    @EnvironmentObject var r: RadioEngine
    @EnvironmentObject var nav: Nav
    let activity: Activity

    private var active: Bool { activity.decoder != nil && r.mode == activity.decoder }

    var body: some View {
        Button { activity.start(r, nav) } label: {
            VStack(alignment: .leading, spacing: 10) {
                HStack {
                    Image(systemName: activity.icon).font(.title2).foregroundStyle(activity.tint)
                        .frame(width: 44, height: 44)
                        .background(activity.tint.opacity(0.15), in: RoundedRectangle(cornerRadius: 12))
                    Spacer()
                    if active { Pill(tr("Running"), tint: activity.tint) }
                }
                Text(activity.title).font(.headline).foregroundStyle(.primary)
                Text(activity.subtitle).font(.callout).foregroundStyle(.secondary).lineLimit(2).multilineTextAlignment(.leading)
            }
            .frame(maxWidth: .infinity, minHeight: 130, alignment: .topLeading)
            .padding(16)
            .background(RoundedRectangle(cornerRadius: 18).fill(Color.primary.opacity(0.05)))
            .overlay(RoundedRectangle(cornerRadius: 18).strokeBorder(active ? activity.tint : Color.primary.opacity(0.08), lineWidth: active ? 2 : 1))
            .contentShape(Rectangle())
        }
        .buttonStyle(.plain)
        .accessibilityElement(children: .ignore)
        .accessibilityLabel(activity.title)
        .accessibilityValue(active ? tr("Running") : "")
        .accessibilityHint(activity.subtitle)
        .accessibilityAddTraits(.isButton)
    }
}

// MARK: - Library

enum LibraryFilter: String, CaseIterable, Identifiable {
    case all, favourites, fm, am, found, mobile, dab
    var id: String { rawValue }
    var label: String {
        switch self {
        case .all: return tr("All")
        case .favourites: return tr("Favourites")
        case .fm: return "FM"
        case .am: return "AM"
        case .found: return tr("Found")
        case .mobile: return tr("Mobile")
        case .dab: return "DAB+"
        }
    }
}

struct LibraryItem: Identifiable {
    let id: String
    let title: String
    let subtitle: String
    let freq: UInt32
    let mode: Mode
    let level: Double?
    let icon: String
    let listenable: Bool
    var memory: Memory? = nil
    var dab: DABService? = nil
}

struct LibraryView: View {
    @EnvironmentObject var r: RadioEngine
    @EnvironmentObject var nav: Nav
    @State private var search = ""
    @State private var renaming: Memory?
    @State private var newName = ""

    var body: some View {
        let items = build()
        VStack(alignment: .leading, spacing: 14) {
            HStack(alignment: .firstTextBaseline) {
                Text(tr("Library")).font(.largeTitle.bold()).accessibilityAddTraits(.isHeader)
                Spacer()
                if let a = scanActivity { Button { a.start(r, nav) } label: { Label(a.title, systemImage: "arrow.clockwise") }.disabled(r.busy) }
            }
            Picker(tr("Show"), selection: $nav.filter) {
                ForEach(LibraryFilter.allCases) { Text($0.label).tag($0) }
            }
            .pickerStyle(.segmented)
            HStack(spacing: 8) {
                Image(systemName: "magnifyingglass").foregroundStyle(.secondary)
                TextField(tr("Search the library"), text: $search).textFieldStyle(.plain)
                    .accessibilityLabel(tr("Search the library"))
                Text(trf("%d items", items.count)).foregroundStyle(.secondary).font(.callout)
            }
            .padding(10)
            .background(RoundedRectangle(cornerRadius: 10).fill(Color.primary.opacity(0.05)))

            if items.isEmpty {
                empty
            } else {
                ScrollView {
                    LazyVStack(spacing: 8) { ForEach(items) { row($0) } }.padding(.bottom, 10)
                }
            }
        }
        .padding(28)
        .alert(tr("Rename…"), isPresented: Binding(get: { renaming != nil }, set: { if !$0 { renaming = nil } })) {
            TextField(tr("Name"), text: $newName)
            Button(tr("Save")) {
                if let m = renaming, let i = r.memories.firstIndex(of: m) { r.memories[i].name = newName; r.persistMemories() }
                renaming = nil
            }
            Button(tr("Cancel"), role: .cancel) { renaming = nil }
        }
    }

    private var scanActivity: Activity? {
        switch nav.filter {
        case .fm: return .findFM
        case .am: return .findAM
        case .found: return .findAll
        case .mobile: return .mobile
        case .dab: return .dab
        default: return nil
        }
    }

    private var empty: some View {
        VStack(spacing: 12) {
            Spacer()
            Image(systemName: nav.filter == .favourites ? "star" : "tray").font(.system(size: 40)).foregroundStyle(.secondary)
            Text(nav.filter == .favourites ? tr("No favourites yet. Press the star on Now playing to add one.") : tr("Nothing here yet."))
                .foregroundStyle(.secondary).multilineTextAlignment(.center)
            if let a = scanActivity {
                Button(a.title) { a.start(r, nav) }.buttonStyle(.borderedProminent).controlSize(.large).disabled(r.busy)
            }
            Spacer()
        }
        .frame(maxWidth: .infinity)
    }

    private func isMobile(_ s: Station) -> Bool { !s.listenable && (758_000_000...960_000_000).contains(s.freq) }

    private func build() -> [LibraryItem] {
        var out: [LibraryItem] = []
        let f = nav.filter
        if f == .all || f == .favourites {
            for m in r.memories {
                out.append(LibraryItem(id: "mem-" + m.id.uuidString, title: m.name, subtitle: formatFreq(m.freq) + " · " + m.mode.label,
                                       freq: m.freq, mode: m.mode, level: nil, icon: "star.fill", listenable: true, memory: m))
            }
        }
        if f == .all || f == .fm {
            for s in r.fmStations {
                var sub = formatFreq(s.freq)
                if s.pty > 0 { sub += " · " + ptyName(s.pty) }
                if !s.rt.isEmpty { sub += " · " + s.rt }
                out.append(LibraryItem(id: "fm-\(s.freq)", title: s.ps.isEmpty ? formatFreq(s.freq) : s.ps, subtitle: sub,
                                       freq: s.freq, mode: .wfm, level: s.level, icon: "radio", listenable: true))
            }
        }
        if f == .all || f == .am {
            for s in r.amStations {
                out.append(LibraryItem(id: "am-\(s.freq)", title: formatFreq(s.freq), subtitle: BandPlan.lookup(Double(s.freq)).0 + " · AM",
                                       freq: s.freq, mode: .am, level: s.snr, icon: "antenna.radiowaves.left.and.right", listenable: true))
            }
        }
        if f == .all || f == .found || f == .mobile {
            for s in r.stations {
                let mob = isMobile(s)
                if f == .found && mob { continue }
                if f == .mobile && !mob { continue }
                let sub = s.listenable ? s.band + " · " + s.mode.label : s.band
                out.append(LibraryItem(id: "st-\(s.freq)", title: mob ? formatFreq(s.freq) : s.title, subtitle: sub,
                                       freq: s.freq, mode: s.mode, level: s.level, icon: mob ? "cellularbars" : "scope", listenable: s.listenable))
            }
        }
        if f == .all || f == .dab {
            for s in r.dabEnsembles.flatMap({ $0.services }) {
                out.append(LibraryItem(id: "dab-\(s.id)", title: s.label, subtitle: (s.dabPlus ? "DAB+" : "DAB") + " · \(s.bitrate) kbit/s · " + s.block,
                                       freq: s.freq, mode: .dab, level: nil, icon: "dot.radiowaves.left.and.right", listenable: true, dab: s))
            }
        }
        let q = search.trimmingCharacters(in: .whitespaces).lowercased()
        if !q.isEmpty { out = out.filter { $0.title.lowercased().contains(q) || $0.subtitle.lowercased().contains(q) } }
        return out
    }

    private func play(_ it: LibraryItem) {
        if let s = it.dab {
            r.playDAB(s); nav.tab = .events; return
        }
        guard it.listenable else { r.say(tr("digital, cannot be listened to")); return }
        let step: Int? = it.mode == .wfm ? 100_000 : (it.freq < 1_800_000 ? 9_000 : nil)
        r.listen(it.freq, mode: it.mode, bandwidth: it.memory?.bandwidth, step: step)
        nav.tab = .nowPlaying
    }

    private func spoken(_ it: LibraryItem) -> String {
        var p = [it.title, it.subtitle]
        if let l = it.level { p.append(String(format: "%.0f dB", l)) }
        if it.listenable && r.isFavourite(it.freq) && it.memory == nil { p.append(tr("favourite")) }
        if !it.listenable { p.append(tr("digital, cannot be listened to")) }
        return p.joined(separator: ", ")
    }

    private func row(_ it: LibraryItem) -> some View {
        Button { play(it) } label: {
            HStack(spacing: 14) {
                Image(systemName: it.icon).font(.title3).foregroundStyle(it.listenable ? UI.accent : .secondary)
                    .frame(width: 40, height: 40)
                    .background(RoundedRectangle(cornerRadius: 10).fill((it.listenable ? UI.accent : Color.secondary).opacity(0.14)))
                VStack(alignment: .leading, spacing: 2) {
                    Text(it.title).font(.headline).lineLimit(1)
                    Text(it.subtitle).font(.callout).foregroundStyle(.secondary).lineLimit(1)
                }
                Spacer()
                if let l = it.level { Text(String(format: "%.0f dB", l)).font(.callout.monospacedDigit()).foregroundStyle(.secondary) }
                if it.listenable {
                    Image(systemName: r.isFavourite(it.freq) ? "star.fill" : "star").foregroundStyle(r.isFavourite(it.freq) ? UI.warm : .secondary)
                        .onTapGesture { r.toggleFavourite(it.freq, name: it.title, mode: it.mode) }
                }
            }
            .padding(12)
            .background(RoundedRectangle(cornerRadius: 14).fill(Color.primary.opacity(r.freq == it.freq ? 0.10 : 0.04)))
            .contentShape(Rectangle())
        }
        .buttonStyle(.plain)
        .accessibilityElement(children: .ignore)
        .accessibilityLabel(spoken(it))
        .accessibilityAddTraits(.isButton)
        .accessibilityHint(it.listenable ? tr("Listen") : "")
        .accessibilityActions {
            if it.listenable {
                Button(r.isFavourite(it.freq) ? tr("Remove from favourites") : tr("Add to favourites")) { r.toggleFavourite(it.freq, name: it.title, mode: it.mode) }
            }
            if let m = it.memory {
                Button(tr("Rename…")) { newName = m.name; renaming = m }
                Button(tr("Delete")) { r.memories.removeAll { $0.id == m.id }; r.persistMemories() }
            }
        }
        .contextMenu {
            if it.listenable {
                Button(tr("Listen")) { play(it) }
                Button(r.isFavourite(it.freq) ? tr("Remove from favourites") : tr("Add to favourites")) { r.toggleFavourite(it.freq, name: it.title, mode: it.mode) }
            }
            if let m = it.memory {
                Button(tr("Rename…")) { newName = m.name; renaming = m }
                Button(tr("Delete"), role: .destructive) { r.memories.removeAll { $0.id == m.id }; r.persistMemories() }
            }
        }
    }
}

// MARK: - Events (live decoder feed)

struct FeedEntry: Identifiable {
    let id: String
    let icon: String
    let title: String
    let detail: String
    let time: Date?
}

struct EventsView: View {
    @EnvironmentObject var r: RadioEngine
    @EnvironmentObject var nav: Nav
    private let cols = [GridItem(.adaptive(minimum: 210), spacing: 14)]

    var body: some View {
        if r.mode.isDecoder, let a = Activity.forDecoder(r.mode) { running(a) } else { idle }
    }

    private var idle: some View {
        ScrollView {
            VStack(alignment: .leading, spacing: 18) {
                Text(tr("Events")).font(.largeTitle.bold()).accessibilityAddTraits(.isHeader)
                Text(tr("No decoder is running. Pick one and its messages, aircraft, ships or sensors appear here live."))
                    .foregroundStyle(.secondary)
                LazyVGrid(columns: cols, spacing: 14) { ForEach(Activity.of(.decode)) { ActivityTile(activity: $0) } }
            }
            .padding(28)
        }
    }

    private func running(_ a: Activity) -> some View {
        let feed = buildFeed()
        return ZStack {
            LinearGradient(colors: [UI.bgTop, UI.bgBot], startPoint: .top, endPoint: .bottom).ignoresSafeArea()
            ScrollView {
                VStack(spacing: 22) {
                    Spacer(minLength: 14)
                    HStack(spacing: 8) {
                        Pill(a.title, tint: a.tint)
                        Pill(tr("Live") + " · " + trf("%d items", feed.count), tint: .green)
                    }
                    .accessibilityElement(children: .combine)
                    hero(a, count: feed.count)
                    if r.mode == .dab { dabPanel }
                    if !presets(r.mode).isEmpty { channels }
                    LiveSignalBar(live: r.live).frame(maxWidth: 480)
                    sessionActions(a)
                    if !r.digitalStations.isEmpty { foundSignals }
                    if r.mode == .lrpt && !r.satImages.isEmpty { pictures }
                    VStack(spacing: 10) {
                        if feed.isEmpty {
                            HStack(spacing: 12) {
                                ProgressView().controlSize(.small)
                                Text(listeningHint(r.mode)).foregroundStyle(.white.opacity(0.75))
                            }
                            .padding(18).frame(maxWidth: 720)
                            .background(RoundedRectangle(cornerRadius: 18).fill(Color.white.opacity(0.06)))
                            .accessibilityElement(children: .combine)
                        } else {
                            LazyVStack(spacing: 8) { ForEach(feed) { FeedCard(entry: $0, tint: a.tint) } }.frame(maxWidth: 820)
                        }
                    }
                    Spacer(minLength: 14)
                }
                .padding(.horizontal, 30)
                .frame(maxWidth: .infinity)
            }
        }
        .environment(\.colorScheme, .dark)
    }

    /// Big centre piece: the tuned frequency (adjustable like Now playing), or the live count for the
    /// fixed-frequency decoders.
    @ViewBuilder private func hero(_ a: Activity, count: Int) -> some View {
        if r.mode == .dab {
            let s = r.dab.services.first { $0.sid == r.dab.selected }
                ?? r.dabEnsembles.flatMap { $0.services }.first { $0.sid == r.dab.selected && $0.freq == r.freq }
            VStack(spacing: 6) {
                Text(s?.label ?? (r.dab.sync == 0 ? tr("Searching for a DAB signal…") : tr("Choose a programme")))
                    .font(.system(size: 40, weight: .heavy, design: .rounded)).foregroundStyle(.white)
                    .multilineTextAlignment(.center)
                Text([r.dab.ensemble, dabBlockName(r.freq), r.dab.audio].filter { !$0.isEmpty }.joined(separator: " · "))
                    .font(.title3).foregroundStyle(.white.opacity(0.7))
            }
            .accessibilityElement(children: .combine)
            .accessibilityHint(about(.dab))
        } else if r.mode == .adsb || r.mode == .ais {
            VStack(spacing: 4) {
                Text("\(count)").font(.system(size: 92, weight: .heavy, design: .rounded).monospacedDigit()).foregroundStyle(.white)
                    .contentTransition(.numericText())
                Text(r.mode == .adsb ? tr("aircraft in range") : tr("ships in range")).font(.title3).foregroundStyle(.white.opacity(0.7))
            }
            .accessibilityElement(children: .combine)
            .accessibilityHint(about(r.mode))
        } else {
            FrequencyDial().accessibilityHint(about(r.mode))
        }
    }

    // MARK: DAB

    private func dabBlockName(_ f: UInt32) -> String {
        for i in 0..<Int(dab_channel_count()) where dab_channel_freq(Int32(i)) == f { return String(cString: dab_channel_name(Int32(i))) }
        return ""
    }

    /// the tuned ensemble (live) first, then the other ensembles found by the last scan
    private var dabLists: [DABEnsemble] {
        var out: [DABEnsemble] = []
        if !r.dab.services.isEmpty {
            out.append(DABEnsemble(block: dabBlockName(r.freq), freq: r.freq, label: r.dab.ensemble, eid: 0, services: r.dab.services))
        }
        out += r.dabEnsembles.filter { $0.freq != r.freq || r.dab.services.isEmpty }
        return out
    }

    private var dabPanel: some View {
        VStack(spacing: 14) {
            if !r.dab.dls.isEmpty {
                Text(r.dab.dls).font(.title3).foregroundStyle(.white).multilineTextAlignment(.center)
                    .padding(14).frame(maxWidth: 720)
                    .background(RoundedRectangle(cornerRadius: 16).fill(Color.white.opacity(0.07)))
                    .accessibilityLabel(tr("Now playing") + ": " + r.dab.dls)
                    .accessibilityAddTraits(.updatesFrequently)
            }
            if r.dab.selected != 0 && r.dab.quality > 0 && r.dab.quality < 95 {
                Text(trf("Reception %d percent", r.dab.quality)).font(.callout).foregroundStyle(.orange)
            }
            if dabLists.isEmpty && !r.busy {
                Text(tr("No DAB programmes known yet. Use Scan DAB blocks to search Band III.")).foregroundStyle(.white.opacity(0.75))
            }
            ForEach(dabLists) { e in
                VStack(alignment: .leading, spacing: 8) {
                    Text([e.label.isEmpty ? tr("Ensemble") : e.label, e.block].filter { !$0.isEmpty }.joined(separator: " · "))
                        .font(.headline).foregroundStyle(.white.opacity(0.85))
                        .accessibilityAddTraits(.isHeader)
                    LazyVGrid(columns: [GridItem(.adaptive(minimum: 190), spacing: 10)], spacing: 10) {
                        ForEach(e.services) { s in
                            let on = s.sid == r.dab.selected && s.freq == r.freq
                            Button { r.playDAB(s) } label: {
                                VStack(alignment: .leading, spacing: 4) {
                                    Text(s.label).font(.callout.weight(.semibold)).lineLimit(1)
                                    Text((s.dabPlus ? "DAB+" : "DAB") + " · \(s.bitrate) kbit/s").font(.caption).foregroundStyle(.white.opacity(0.6))
                                }
                                .padding(12).frame(maxWidth: .infinity, alignment: .leading)
                                .background(RoundedRectangle(cornerRadius: 14).fill(Color.white.opacity(on ? 0.18 : 0.07)))
                                .overlay(RoundedRectangle(cornerRadius: 14).strokeBorder(on ? UI.accent : .clear, lineWidth: 2))
                                .contentShape(Rectangle())
                            }
                            .buttonStyle(.plain)
                            .accessibilityElement(children: .ignore)
                            .accessibilityLabel(dabSpoken(s, playing: on))
                            .accessibilityHint(tr("Play this programme"))
                            .accessibilityAddTraits(on ? [.isButton, .isSelected] : .isButton)
                        }
                    }
                }
                .frame(maxWidth: 820)
            }
        }
    }

    private func dabSpoken(_ s: DABService, playing: Bool) -> String {
        var p = [s.label, (s.dabPlus ? "DAB+" : "DAB") + ", " + trf("%d kilobits per second", s.bitrate)]
        if playing { p.append(tr("playing")) }
        return p.joined(separator: ", ")
    }

    private var channels: some View {
        HStack(spacing: 8) {
            ForEach(presets(r.mode), id: \.0) { p in
                let on = r.freq == p.0
                Button { r.tune(p.0) } label: {
                    Text(p.1).font(.callout.weight(.semibold).monospacedDigit())
                        .padding(.horizontal, 14).padding(.vertical, 8)
                        .background(Capsule().fill(on ? UI.accent : Color.white.opacity(0.10)))
                        .foregroundStyle(on ? Color.black : Color.white)
                }
                .buttonStyle(.plain)
                .accessibilityLabel(p.1 + " MHz")
                .accessibilityAddTraits(on ? .isSelected : [])
            }
        }
    }

    private func sessionActions(_ a: Activity) -> some View {
        HStack(spacing: 12) {
            if r.mode.canScan {
                RoundAction(icon: "scope", label: tr("Scan for signals")) { r.scanDigital(r.mode) }.disabled(r.busy)
            }
            if r.mode == .dab {
                RoundAction(icon: "backward.fill", label: tr("Previous programme")) { r.stepDAB(-1) }
                    .keyboardShortcut(.leftArrow, modifiers: [.command, .option])
                RoundAction(icon: "scope", label: tr("Scan DAB blocks")) { r.scanDAB() }.disabled(r.busy)
                RoundAction(icon: "forward.fill", label: tr("Next programme")) { r.stepDAB(1) }
                    .keyboardShortcut(.rightArrow, modifiers: [.command, .option])
            }
            RoundAction(icon: "info.circle", label: tr("About this decoder")) { r.say(about(r.mode)) }
            if r.mode == .lrpt && !r.satImages.isEmpty {
                RoundAction(icon: "square.and.arrow.down", label: tr("Save pictures now")) { r.saveSatelliteNow() }
            }
            Circ(icon: "stop.fill", size: 46, label: tr("Stop decoding"), prominent: true) { r.leaveDecoder(); nav.tab = .nowPlaying }
        }
    }

    private var foundSignals: some View {
        VStack(spacing: 10) {
            Text(trf("Found %d signals", r.digitalStations.count)).font(.headline).foregroundStyle(.white.opacity(0.8))
                .accessibilityAddTraits(.isHeader)
            LazyVGrid(columns: [GridItem(.adaptive(minimum: 200), spacing: 10)], spacing: 10) {
                ForEach(r.digitalStations) { s in
                    let on = r.freq == s.freq
                    Button { r.tune(s.freq) } label: {
                        VStack(alignment: .leading, spacing: 6) {
                            HStack {
                                Text(formatFreq(s.freq)).font(.title3.weight(.bold).monospacedDigit())
                                Spacer()
                                if s.decoded && r.mode == .tetra {
                                    Image(systemName: s.clear ? "lock.open.fill" : "lock.fill").foregroundStyle(s.clear ? Color.green : Color.white.opacity(0.5))
                                } else if !s.decoded {
                                    Image(systemName: "questionmark.circle").foregroundStyle(Color.white.opacity(0.4))
                                } else {
                                    Image(systemName: "checkmark.circle.fill").foregroundStyle(Color.green)
                                }
                            }
                            if !s.title.isEmpty { Text(s.title).font(.callout).lineLimit(2) }
                            if !s.detail.isEmpty { Text(s.detail).font(.caption).foregroundStyle(.white.opacity(0.6)).lineLimit(2) }
                        }
                        .padding(14).frame(maxWidth: .infinity, minHeight: 90, alignment: .topLeading)
                        .background(RoundedRectangle(cornerRadius: 16).fill(Color.white.opacity(on ? 0.16 : 0.07)))
                        .overlay(RoundedRectangle(cornerRadius: 16).strokeBorder(on ? UI.accent : .clear, lineWidth: 2))
                        .contentShape(Rectangle())
                    }
                    .buttonStyle(.plain)
                    .accessibilityElement(children: .ignore)
                    .accessibilityLabel(stationSpoken(s))
                    .accessibilityHint(tr("Tune this signal"))
                    .accessibilityAddTraits(on ? [.isButton, .isSelected] : .isButton)
                }
            }
            .frame(maxWidth: 820)
        }
    }

    private func stationSpoken(_ s: DigitalStation) -> String {
        var p = [formatFreq(s.freq), s.title]
        if s.decoded && r.mode == .tetra { p.append(s.clear ? tr("clear, not encrypted") : tr("encrypted")) }
        if !s.detail.isEmpty { p.append(s.detail) }
        return p.joined(separator: ". ")
    }

    private var pictures: some View {
        LazyVGrid(columns: [GridItem(.adaptive(minimum: 220), spacing: 10)], spacing: 10) {
            ForEach(r.satImages) { im in
                Button { if let u = im.url { NSWorkspace.shared.open(u) } } label: {
                    HStack(spacing: 10) {
                        Image(systemName: "photo").font(.title2).foregroundStyle(UI.accent)
                        VStack(alignment: .leading) {
                            Text(im.name).font(.headline)
                            Text(String(format: tr("%d lines"), im.rows / 8)).font(.caption).foregroundStyle(.white.opacity(0.6))
                        }
                        Spacer()
                    }
                    .padding(14).background(RoundedRectangle(cornerRadius: 16).fill(Color.white.opacity(0.07)))
                }
                .buttonStyle(.plain)
                .disabled(im.url == nil)
                .accessibilityElement(children: .combine)
                .accessibilityHint(tr("Open"))
            }
        }
        .frame(maxWidth: 820)
    }

    private func buildFeed() -> [FeedEntry] {
        var out: [FeedEntry] = []
        switch r.mode {
        case .adsb:
            for a in r.aircraft.sorted(by: { $0.updated > $1.updated }) {
                var d: [String] = []
                if a.altitude > 0 { d.append("\(a.altitude) ft") }
                if a.speed > 0 { d.append("\(a.speed) kt, \(a.track)°") }
                if a.hasPos { d.append(String(format: "%.3f, %.3f", a.lat, a.lon)) }
                out.append(FeedEntry(id: "ac-\(a.icao)", icon: "airplane", title: a.flight.isEmpty ? a.hex : a.flight + " · " + a.hex,
                                     detail: d.joined(separator: " · "), time: a.updated))
            }
        case .ais:
            for s in r.ships.sorted(by: { $0.updated > $1.updated }) {
                var d = ["MMSI \(s.mmsi)"]
                if s.speed >= 0 { d.append(String(format: "%.1f kn", s.speed)) }
                if s.course >= 0 { d.append(String(format: "%.0f°", s.course)) }
                if s.hasPos { d.append(String(format: "%.4f, %.4f", s.lat, s.lon)) }
                out.append(FeedEntry(id: "sh-\(s.mmsi)", icon: "ferry", title: s.name.isEmpty ? "—" : s.name, detail: d.joined(separator: " · "), time: s.updated))
            }
        case .lte:
            for l in r.lteCells {
                let t = RadioEngine.lteCellText(l)
                out.append(FeedEntry(id: "lte-" + l.id, icon: "antenna.radiowaves.left.and.right", title: t.title, detail: t.detail, time: nil))
            }
        default:
            if r.mode == .ism {
                for s in r.sensors.sorted(by: { $0.updated > $1.updated }) {
                    var d: [String] = []
                    if let t = s.temp { d.append(String(format: "%.1f °C", t)) }
                    if let h = s.humidity { d.append("\(h) %") }
                    if d.isEmpty { d.append(s.reading) }
                    out.append(FeedEntry(id: "se-" + s.key, icon: "thermometer.medium", title: s.name, detail: d.joined(separator: " · "), time: s.updated))
                }
            }
            for m in r.messages {
                out.append(FeedEntry(id: "msg-" + m.id.uuidString, icon: "text.bubble", title: m.tag, detail: m.text, time: m.time))
            }
        }
        return out
    }

    private func about(_ m: Mode) -> String {
        switch m {
        case .adsb: return tr("Aircraft positions, heights and flight numbers on 1090 MHz. Best with a short vertical antenna (about 6.9 cm) high up with a clear view of the sky.")
        case .ais: return tr("Ship names, positions and speeds on the two AIS channels around 162 MHz. Works near the sea, large lakes or rivers.")
        case .pocsag: return tr("Pager messages: POCSAG (512, 1200, 2400 baud) and FLEX (1600, 3200, 6400 bps), detected automatically. Enter the pager frequency used in your area.")
        case .acars: return tr("Short text messages between aircraft and the ground on VHF (AM). 131.525 MHz is the main European channel.")
        case .aprs: return tr("Amateur radio packets with positions and messages. 144.800 MHz in Europe, 144.390 MHz in North America.")
        case .ism: return tr("Weather station sensors, remote controls and door bells on 433.92 MHz (or 868 MHz). Unknown devices are shown when their code repeats.")
        case .lrpt: return tr("Pictures from the Russian Meteor-M weather satellites on 137.9 MHz (sometimes 137.1 MHz). Each instrument channel is saved as a picture in Pictures, RTL Radio, and you hear when a pass starts and ends.")
        case .sonde: return tr("Weather balloons launched by meteorological services carry a Vaisala RS41 radiosonde on 400 to 406 MHz. Shows its serial number, GPS position, altitude, climb or descent rate, speed and battery. Launches are usually around 00 and 12 UTC; a sonde is in the air for about two hours and can be received for hundreds of kilometres while it is high.")
        case .lte: return tr("Lists LTE base stations (cells) on the tuned carrier from their broadcast signals only: cell number (PCI), frequency and EARFCN, bandwidth, number of transmit antennas and signal quality (RSRP, RSRQ, SINR). This receiver reaches band 28 (758–788 MHz), band 20 (791–821 MHz) and band 8 (925–960 MHz); band 3 (1800 MHz) and higher are out of its range. Operator and area codes (MCC, MNC, TAC) are sent in a block spread over the whole 5–20 MHz carrier and cannot be received in the 2 MHz an RTL-SDR sees. Nothing addressed to phones is decoded.")
        case .gsm: return tr("Identifies GSM base stations in the 900 MHz band (925 to 960 MHz) from their public broadcast channel: country and network, location area, cell ID, base station colour code (BSIC), neighbour channels and the options the cell announces. Only this broadcast information is read: paging, calls, text messages and data are never decoded. Whether calls are encrypted is not announced on the broadcast channel, so it is not shown. GSM 1800 and 3G, 4G and 5G networks are out of this receiver's reach.")
        case .dmr: return tr("Digital mobile radio (DMR) used by companies, transport, security and radio amateurs. Shows the colour code, time slot, group or individual calls with talkgroup and radio IDs, and whether each call is encrypted. Unencrypted speech is played (AMBE+2 voice decoded with mbelib); encrypted calls cannot be and are not decoded. When both time slots talk at once, the call that started first is played.")
        case .tetra: return tr("Identifies TETRA base stations: country and network code, colour code, location area, main carrier, services and whether encryption is offered. Also notices direct mode (DMO), radios talking to each other without the network: call type, radio numbers when sent in clear, and encryption. Unencrypted (clear) network calls are played as speech; encrypted traffic cannot be and is not decoded.")
        case .dab: return tr("DAB and DAB+ digital radio on Band III (blocks 5A to 13F, 174 to 240 MHz). Scan DAB blocks finds the ensembles in reach and lists their programmes; the now-playing text is read aloud when it changes. A vertical antenna about 40 cm long works well.")
        default: return ""
        }
    }

    private func listeningHint(_ m: Mode) -> String {
        switch m {
        case .adsb: return tr("Listening… aircraft appear as they transmit. A 1090 MHz antenna with a clear view of the sky helps a lot.")
        case .ais: return tr("Listening… ships appear as they transmit. Needs a VHF marine antenna and line of sight to the water.")
        case .ism: return tr("No thermometers heard yet. Most send every 30–60 seconds.")
        case .lrpt: return tr("No picture yet. Meteor-M passes over a few times a day; a pass lasts about 12 minutes. An antenna for 137 MHz (V-dipole or QFH) outdoors works best.")
        case .sonde: return tr("Listening for radiosondes. Use Scan for signals to find a sonde between 400 and 406 MHz; its position and altitude appear here once a frame is decoded.")
        case .lte: return tr("Use Scan for signals to find LTE carriers in bands 28, 20 and 8, or pick a carrier below. Cells appear within a second.")
        case .gsm: return tr("Use Scan for signals to find the GSM base stations around you (about 10 seconds), or tune a carrier between 925 and 960 MHz. Each cell appears here once its identity has been read, usually within two seconds.")
        case .dmr: return tr("Listening for DMR. Use Scan for signals to find carriers between 430 and 470 MHz (430 to 440 MHz: radio amateurs); calls appear here when someone talks.")
        case .tetra: return tr("Tune to a TETRA carrier (380 to 400 MHz in Europe; commercial networks also 410 to 430 and 450 to 470 MHz). Network codes, location area and services are shown when a base station is heard.")
        case .acars: return tr("Europe: 131.525 and 131.725 MHz. Messages appear newest first.")
        case .aprs: return tr("Europe: 144.800 MHz. Stations, positions and messages appear newest first.")
        case .dab: return tr("Now-playing texts of the DAB programme appear here.")
        default: return tr("Tune to a known pager channel (varies by country). Messages appear newest first.")
        }
    }

    private func presets(_ m: Mode) -> [(UInt32, String)] {
        switch m {
        case .acars: return [(131_525_000, "131.525"), (131_725_000, "131.725"), (131_825_000, "131.825"), (131_550_000, "131.550")]
        case .aprs: return [(144_800_000, "144.800 EU"), (144_390_000, "144.390 US"), (144_640_000, "144.640 CN")]
        case .ism: return [(433_920_000, "433.92"), (868_300_000, "868.30"), (868_950_000, "868.95"), (315_000_000, "315.00 US")]
        case .pocsag: return [(466_075_000, "466.075"), (169_650_000, "169.650"), (148_500_000, "148.500")]
        case .lrpt: return [(137_900_000, "137.900 Meteor-M N2-4"), (137_100_000, "137.100")]
        case .tetra: return [(394_537_500, "394.5375 LA8210"), (391_262_500, "391.2625 LA8305")]
        case .sonde: return [(403_000_000, "403.000"), (402_500_000, "402.500"), (404_000_000, "404.000"), (405_100_000, "405.100")]
        case .lte: return [(783_000_000, "783.0"), (796_000_000, "796.0"), (806_000_000, "806.0"), (816_000_000, "816.0"), (927_600_000, "927.6"), (941_700_000, "941.7"), (957_400_000, "957.4")]
        case .dmr: return [(438_250_000, "438.250 LY1XD Vilnius"), (438_225_000, "438.225 LY0RSM Šiauliai"), (438_625_000, "438.625 LY0RAM Alytus"), (439_350_000, "439.350 LY0RUT Utena"), (439_400_000, "439.400 LY0RBA Palanga"), (460_425_000, "460.425"), (460_150_000, "460.150")]
        default: return []
        }
    }
}

struct FeedCard: View {
    let entry: FeedEntry
    let tint: Color
    var body: some View {
        HStack(alignment: .top, spacing: 12) {
            Image(systemName: entry.icon).foregroundStyle(tint).frame(width: 28, height: 28)
                .background(tint.opacity(0.14), in: RoundedRectangle(cornerRadius: 8))
            VStack(alignment: .leading, spacing: 3) {
                Text(entry.title).font(.headline.monospaced())
                if !entry.detail.isEmpty { Text(entry.detail).font(.callout).textSelection(.enabled).fixedSize(horizontal: false, vertical: true) }
            }
            Spacer()
            if let t = entry.time { Text(t, style: .time).font(.caption.monospacedDigit()).foregroundStyle(.secondary) }
        }
        .padding(14)
        .background(RoundedRectangle(cornerRadius: 16).fill(Color.primary.opacity(0.07)))
        .accessibilityElement(children: .combine)
    }
}

// MARK: - Spectrum analyser (sheet)

struct SpectrumSheet: View {
    @EnvironmentObject var r: RadioEngine
    @EnvironmentObject var nav: Nav
    @Environment(\.dismiss) private var dismiss
    @AppStorage("scanFrom") private var from = 24.0
    @AppStorage("scanTo") private var to = 1766.0
    @AppStorage("scanThreshold") private var threshold = 12.0
    @AppStorage("hideSpurs") private var hideSpurs = true
    @AppStorage("sortStrongest") private var strongest = false

    static let presets: [(String, Double, Double)] = [
        ("Full range", 0.5, 1766), ("All HF 0.5–28.8 MHz", 0.5, 28.8), ("FM broadcast", 87.5, 108), ("Airband", 118, 137),
        ("Amateur 2 m", 144, 146), ("Marine", 156, 162.05), ("Digital radio DAB / TV band III", 174, 240),
        ("Amateur 70 cm", 430, 440), ("PMR446 walkie-talkies", 446, 446.2), ("TV / DVB-T", 470, 790),
        ("Mobile phones", 790, 960), ("Aircraft transponders (ADS-B)", 1085, 1095),
    ]

    var shown: [Signal] {
        var s = r.signals.filter { !hideSpurs || !$0.spur }
        if strongest { s.sort { $0.level > $1.level } }
        return s
    }

    var body: some View {
        VStack(alignment: .leading, spacing: 14) {
            HStack {
                Text(tr("Spectrum analyser")).font(.title.bold()).accessibilityAddTraits(.isHeader)
                Spacer()
                Button(tr("Done")) { dismiss() }.keyboardShortcut(.cancelAction)
            }
            HStack {
                Menu(tr("Presets")) { ForEach(Self.presets, id: \.0) { p in Button(tr(p.0)) { from = p.1; to = p.2 } } }.fixedSize()
                TextField(tr("From (MHz)"), value: $from, format: .number).frame(width: 80).accessibilityLabel(tr("From (MHz)"))
                Text("–")
                TextField(tr("To (MHz)"), value: $to, format: .number).frame(width: 80).accessibilityLabel(tr("To (MHz)"))
                Text("MHz")
                Stepper("\(tr("Threshold (dB)")) \(Int(threshold))", value: $threshold, in: 5...40)
                Spacer()
                Button(tr("Scan")) {
                    if r.mode.isDecoder { r.leaveDecoder() }
                    r.spectrumScan(from: max(0.1, from) * 1e6, to: min(1766, to) * 1e6, threshold: threshold)
                }
                .buttonStyle(.borderedProminent).disabled(r.busy || to <= from).keyboardShortcut(.defaultAction)
            }
            SweepPlot { f in let (_, m) = BandPlan.lookup(f); go(UInt32(max(100_000, min(f, 1_766_000_000))), m) }
                .frame(height: 170)
            HStack {
                Toggle(tr("Receiver interference"), isOn: Binding(get: { !hideSpurs }, set: { hideSpurs = !$0 }))
                Picker(tr("Sort"), selection: $strongest) { Text(tr("By frequency")).tag(false); Text(tr("Strongest first")).tag(true) }
                    .pickerStyle(.menu).fixedSize()
                Spacer()
                if r.busy { ProgressView(value: r.progress).frame(width: 120) }
                Text(trf("Found %d signals", shown.count)).foregroundStyle(.secondary)
            }
            ScrollView {
                LazyVStack(spacing: 6) {
                    ForEach(shown) { s in
                        Button { listen(s) } label: {
                            HStack(spacing: 12) {
                                Text(formatFreq(s.freq)).font(.body.monospacedDigit().weight(.semibold)).frame(width: 130, alignment: .leading)
                                Text(s.spur ? tr("Receiver interference") : s.band).foregroundStyle(.secondary)
                                Spacer()
                                Text(formatBW(Int(s.width))).foregroundStyle(.secondary)
                                Text(String(format: "%.0f dB", s.level)).monospacedDigit().frame(width: 60, alignment: .trailing)
                            }
                            .padding(10)
                            .background(RoundedRectangle(cornerRadius: 10).fill(Color.primary.opacity(0.04)))
                            .contentShape(Rectangle())
                        }
                        .buttonStyle(.plain)
                        .accessibilityElement(children: .ignore)
                        .accessibilityLabel(formatFreq(s.freq) + ", " + (s.spur ? tr("Receiver interference") : s.band) + ", " + String(format: "%.0f dB", s.level))
                        .accessibilityHint(tr("Listen"))
                    }
                }
            }
        }
        .padding(24)
        .frame(width: 860, height: 640)
    }

    private func listen(_ s: Signal) {
        var f = s.freq
        if s.mode == .wfm { f = UInt32((Double(f) / 100_000).rounded() * 100_000) }
        else if f < 1_800_000 { f = UInt32((Double(f) / 9_000).rounded() * 9_000) }
        go(f, s.mode)
    }

    private func go(_ f: UInt32, _ m: Mode) {
        r.listen(f, mode: m)
        nav.tab = .nowPlaying
        dismiss()
    }
}

struct SweepPlot: View {
    @EnvironmentObject var r: RadioEngine
    var onTune: (Double) -> Void

    var body: some View {
        GeometryReader { geo in
            Canvas { ctx, size in
                let b = r.sweepBins
                guard b.count > 1 else { return }
                let cols = max(1, Int(size.width))
                var mx = [Float](repeating: -150, count: cols)
                for (i, v) in b.enumerated() { let c = min(cols - 1, i * cols / b.count); if v > mx[c] { mx[c] = v } }
                let sorted = b.sorted()
                let lo = sorted[sorted.count / 10] - 5, hi = (sorted.last ?? 0) + 3
                var path = Path()
                for (i, v) in mx.enumerated() {
                    let y = size.height * CGFloat(1 - (v - lo) / max(hi - lo, 1))
                    if i == 0 { path.move(to: CGPoint(x: 0, y: y)) } else { path.addLine(to: CGPoint(x: CGFloat(i), y: y)) }
                }
                ctx.stroke(path, with: .color(UI.accent), lineWidth: 1)
                let start = r.sweepStart, span = Double(b.count) * r.sweepBin
                for k in 0...4 {
                    let f = start + span * Double(k) / 4
                    ctx.draw(Text(formatFreq(UInt32(max(0, min(f, 4e9))))).font(.system(size: 9)).foregroundStyle(.secondary),
                             at: CGPoint(x: min(max(CGFloat(k) / 4 * size.width, 30), size.width - 30), y: size.height - 6))
                }
            }
            .background(Color.black.opacity(0.88), in: RoundedRectangle(cornerRadius: 12))
            .contentShape(Rectangle())
            .onTapGesture(coordinateSpace: .local) { p in
                guard !r.sweepBins.isEmpty else { return }
                onTune(r.sweepStart + Double(p.x) / Double(geo.size.width) * Double(r.sweepBins.count) * r.sweepBin)
            }
        }
        .accessibilityHidden(true)
    }
}

// MARK: - Settings

struct SettingsView: View {
    @EnvironmentObject var r: RadioEngine
    @AppStorage("language") private var language = "system"
    @AppStorage("announce") private var announce = true
    @AppStorage("announceRT") private var announceRT = false
    @AppStorage("announceDLS") private var announceDLS = true
    @AppStorage("gainAuto") private var gainAuto = true
    @AppStorage("gainDB") private var gainDB = 30.0
    @AppStorage("ppm") private var ppm = 0
    @AppStorage("biasTee") private var bias = false
    @AppStorage("deemph") private var deemph = 50
    @AppStorage("recordingsPath") private var recPath = ""
    @AppStorage("shareEnabled") private var shareEnabled = false

    var body: some View {
        Form {
            Section(tr("Speech")) {
                Picker(tr("Language"), selection: $language) {
                    Text(tr("System")).tag("system"); Text("English").tag("en"); Text("Lietuvių").tag("lt")
                }
                Toggle(tr("Announce with VoiceOver"), isOn: $announce)
                Toggle(tr("Announce radio text changes"), isOn: $announceRT)
                Toggle(tr("Read DAB now-playing text aloud"), isOn: $announceDLS)
            }
            Section(tr("Receiver")) {
                Toggle(tr("Automatic gain"), isOn: $gainAuto).onChange(of: gainAuto) { _, _ in r.applyGain() }
                LabeledContent(tr("Gain")) {
                    HStack {
                        Slider(value: $gainDB, in: 0...73.5, step: 0.5).onChange(of: gainDB) { _, _ in r.applyGain() }
                            .accessibilityLabel(tr("Gain")).accessibilityValue(String(format: "%.1f dB", gainDB))
                        Text(String(format: "%.1f dB", gainDB)).monospacedDigit().frame(width: 60)
                    }
                }.disabled(gainAuto)
                HStack {
                    Button(tr("Maximum gain (49.6 dB)")) { gainAuto = false; gainDB = 49.6; r.applyGain() }
                    Button(tr("Extra maximum (73.5 dB)")) { gainAuto = false; gainDB = 73.5; r.applyGain() }
                }
                Stepper("\(tr("Frequency correction (ppm)")): \(ppm)", value: $ppm, in: -100...100).onChange(of: ppm) { _, _ in r.applyPPM() }
                Toggle(tr("Antenna power (bias-tee, 4.5 V)"), isOn: $bias).onChange(of: bias) { _, _ in r.applyBias() }
                Picker(tr("FM de-emphasis"), selection: $deemph) {
                    Text(tr("50 µs (Europe)")).tag(50); Text(tr("75 µs (Americas)")).tag(75); Text(tr("Off")).tag(0)
                }.onChange(of: deemph) { _, _ in r.applyDeemph() }
                LiveSignalMeter(live: r.live)
            }
            Section(tr("Sharing and recordings")) {
                Toggle(tr("Allow listening on iPhone (home network)"), isOn: $shareEnabled)
                    .onChange(of: shareEnabled) { _, v in r.setSharing(v) }
                Text(RadioServer.ffmpegPath == nil ? tr("Needs ffmpeg (brew install ffmpeg).") : tr("Open the RTL Radio app on the iPhone; it finds this Mac by itself."))
                    .font(.caption).foregroundStyle(.secondary)
                LabeledContent(tr("Recordings folder")) {
                    HStack {
                        Text(r.recordingsFolder.path).lineLimit(1).truncationMode(.middle).foregroundStyle(.secondary)
                        Button(tr("Choose…")) {
                            let p = NSOpenPanel(); p.canChooseDirectories = true; p.canChooseFiles = false; p.canCreateDirectories = true
                            if p.runModal() == .OK, let u = p.url { recPath = u.path }
                        }
                    }
                }
            }
        }
        .formStyle(.grouped)
        .frame(width: 600, height: 560)
    }
}
