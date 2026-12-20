import SwiftUI

// MARK: - Decoder pages

/// One page per decoder: what it receives, where it listens, and the decoded results.
struct DecoderPage: View {
    @EnvironmentObject var r: RadioEngine
    let page: Page
    @State private var entry = ""

    private var mode: Mode { page.decoder ?? .adsb }

    var body: some View {
        ScrollView {
            VStack(alignment: .leading, spacing: 14) {
                Text(page.label).font(.title2.bold()).accessibilityAddTraits(.isHeader)
                Text(about).foregroundStyle(.secondary)
                frequencyRow
                if mode.scanBand != nil { digitalScanSection }
                if r.mode == mode {
                    DecodePanel()
                } else {
                    ProgressView()
                }
            }
            .padding()
            .frame(maxWidth: .infinity, alignment: .leading)
        }
    }

    private var about: String {
        switch mode {
        case .adsb: return tr("Aircraft positions, heights and flight numbers on 1090 MHz. Best with a short vertical antenna (about 6.9 cm) high up with a clear view of the sky.")
        case .ais: return tr("Ship names, positions and speeds on the two AIS channels around 162 MHz. Works near the sea, large lakes or rivers.")
        case .pocsag: return tr("Pager messages: POCSAG (512, 1200, 2400 baud) and FLEX (1600, 3200, 6400 bps), detected automatically. Enter the pager frequency used in your area.")
        case .acars: return tr("Short text messages between aircraft and the ground on VHF (AM). 131.525 MHz is the main European channel.")
        case .aprs: return tr("Amateur radio packets with positions and messages. 144.800 MHz in Europe, 144.390 MHz in North America.")
        case .ism: return tr("Weather station sensors, remote controls and door bells on 433.92 MHz (or 868 MHz). Unknown devices are shown when their code repeats.")
        case .lrpt: return tr("Pictures from the Russian Meteor-M weather satellites on 137.9 MHz (sometimes 137.1 MHz). Each instrument channel is saved as a picture in Pictures, RTL Radio, and you hear when a pass starts and ends.")
        case .tetra: return tr("Identifies TETRA base stations: country and network code, colour code, location area, main carrier, services and whether encryption is offered. Unencrypted (clear) calls are played as speech; encrypted traffic cannot be and is not decoded.")
        default: return ""
        }
    }

    /// Typical frequencies to pick from (Hz, label).
    private var presets: [(UInt32, String)] {
        switch mode {
        case .acars: return [(131_525_000, "131.525"), (131_725_000, "131.725"), (131_825_000, "131.825"), (131_550_000, "131.550")]
        case .aprs: return [(144_800_000, "144.800 EU"), (144_390_000, "144.390 US"), (144_640_000, "144.640 CN")]
        case .ism: return [(433_920_000, "433.92"), (868_300_000, "868.30"), (868_950_000, "868.95"), (315_000_000, "315.00 US")]
        case .pocsag: return [(466_075_000, "466.075"), (169_650_000, "169.650"), (148_500_000, "148.500")]
        case .lrpt: return [(137_900_000, "137.900 Meteor-M N2-4"), (137_100_000, "137.100")]
        // found by scanning the live network (Lithuania, MNC 4): carriers that actually decode
        case .tetra: return [(394_537_500, "394.5375 LA8210"), (391_262_500, "391.2625 LA8305")]
        default: return []
        }
    }

    private var fixedFrequency: Bool { mode == .adsb || mode == .ais }

    /// Scan this digital mode's band for active carriers and list what was decoded.
    @ViewBuilder private var digitalScanSection: some View {
        VStack(alignment: .leading, spacing: 8) {
            HStack(spacing: 12) {
                Button(r.busy ? tr("Scanning…") : tr("Scan for signals")) { r.scanDigital(mode) }
                    .disabled(r.busy)
                if r.busy {
                    Button(tr("Stop")) { r.cancelBusy() }
                    if r.progress > 0 { ProgressView(value: r.progress).frame(width: 120) }
                }
            }
            if !r.digitalStations.isEmpty {
                Text(trf("Found %d signals", r.digitalStations.count)).font(.headline)
                ForEach(r.digitalStations) { s in
                    digitalStationRow(s)
                }
            }
        }
    }

    private func digitalStationRow(_ s: DigitalStation) -> some View {
        let freqText = formatFreq(s.freq)
        var label = freqText + ". " + s.title
        if s.clear { label += ", " + tr("clear, not encrypted") }
        if !s.detail.isEmpty { label += ". " + s.detail }
        return Button { r.tune(s.freq) } label: {
            HStack(alignment: .firstTextBaseline, spacing: 10) {
                Text(freqText).font(.body.monospacedDigit())
                VStack(alignment: .leading, spacing: 1) {
                    if !s.title.isEmpty { Text(s.title) }
                    if !s.detail.isEmpty { Text(s.detail).font(.caption).foregroundStyle(.secondary) }
                }
                Spacer()
                if s.clear { Text(tr("clear")).font(.caption.bold()).foregroundStyle(.green) }
            }
        }
        .buttonStyle(.plain)
        .accessibilityElement(children: .ignore)
        .accessibilityLabel(label)
        .accessibilityHint(tr("Tune this signal"))
    }

    @ViewBuilder private var frequencyRow: some View {
        HStack(spacing: 12) {
            Text(tr("Frequency") + ": " + formatFreq(r.freq)).font(.headline.monospacedDigit())
                .accessibilityAddTraits(.updatesFrequently)
            if !fixedFrequency {
                TextField(tr("e.g. 96.2 or 1413k"), text: $entry)
                    .textFieldStyle(.roundedBorder)
                    .frame(width: 160)
                    .onSubmit { if let f = parseFreq(entry) { r.tune(f); entry = "" } }
                    .accessibilityLabel(tr("Enter frequency"))
                if !presets.isEmpty {
                    Menu(tr("Common frequencies")) {
                        ForEach(presets, id: \.0) { p in
                            Button(p.1 + " MHz") { r.tune(p.0) }
                        }
                    }
                    .fixedSize()
                }
            }
        }
    }
}

// MARK: - Bands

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

struct BandsView: View {
    @EnvironmentObject var r: RadioEngine
    @Binding var section: Page

    var body: some View {
        List {
            ForEach(BandList.groups, id: \.0) { group in
                Section(group.0) {
                    ForEach(group.1) { b in
                        Button {
                            r.tune(b.start, mode: b.mode)
                            r.setStep(b.step)
                            section = .listen
                        } label: {
                            HStack {
                                Text(b.name).bold()
                                Spacer()
                                Text(b.range + " · " + b.mode.label).foregroundStyle(.secondary).monospacedDigit()
                            }
                            .contentShape(Rectangle())
                        }
                        .buttonStyle(.plain)
                        .accessibilityLabel(b.name + ", " + b.range + ", " + b.mode.label)
                        .accessibilityHint(tr("Tunes to the start of the band and opens the receiver."))
                    }
                }
            }
        }
    }
}
