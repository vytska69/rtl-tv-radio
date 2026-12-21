import SwiftUI
import AppKit

// =====================================================================
//  RTL Radio 2 — shell, Now Playing, mini player and command palette.
//
//  The app is organised around four tabs instead of a page list:
//    Now Playing · Explore (activities) · Library (everything found/saved)
//    · Events (live decoder feed).  ⌘K opens a command palette that
//  reaches every frequency, band, activity, station and action.
// =====================================================================

// MARK: - Design tokens

enum UI {
    static let accent = Color(red: 0.32, green: 0.78, blue: 0.95)
    static let warm = Color(red: 1.00, green: 0.62, blue: 0.30)
    static let bgTop = Color(red: 0.07, green: 0.09, blue: 0.16)
    static let bgBot = Color(red: 0.02, green: 0.03, blue: 0.06)
}

// MARK: - Navigation state

enum Tab: String, CaseIterable, Identifiable {
    case nowPlaying, explore, library, events
    var id: String { rawValue }
    var label: String {
        switch self {
        case .nowPlaying: return tr("Now playing")
        case .explore: return tr("Explore")
        case .library: return tr("Library")
        case .events: return tr("Events")
        }
    }
}

final class Nav: ObservableObject {
    @Published var tab: Tab = Tab(rawValue: UserDefaults.standard.string(forKey: "tab") ?? "") ?? .nowPlaying {
        didSet { UserDefaults.standard.set(tab.rawValue, forKey: "tab") }
    }
    @Published var filter: LibraryFilter = .all
    @Published var palette = false
    @Published var spectrum = false
    @Published var sound = false
}

extension RadioEngine {
    /// Listen to a frequency: stops any decoder first, then tunes.
    func listen(_ f: UInt32, mode m: Mode? = nil, bandwidth bw: Int? = nil, step s: Int? = nil) {
        if mode.isDecoder { leaveDecoder() }
        tune(f, mode: m, bandwidth: bw)
        if let s { setStep(s) }
    }
    func isFavourite(_ f: UInt32) -> Bool { memories.contains { $0.freq == f } }
    func toggleFavourite(_ f: UInt32, name: String, mode m: Mode) {
        if isFavourite(f) { memories.removeAll { $0.freq == f }; say(tr("Removed from favourites")) }
        else { memories.append(Memory(name: name, freq: f, mode: m, bandwidth: m.defaultBandwidth)); say(tr("Added to favourites")) }
        persistMemories()
    }
}

// MARK: - Root

struct ContentView: View {
    @EnvironmentObject var r: RadioEngine
    @EnvironmentObject var nav: Nav

    var body: some View {
        ZStack(alignment: .bottom) {
            Group {
                if r.deviceState != .ready { DeviceMessage() }
                else {
                    switch nav.tab {
                    case .nowPlaying: NowPlayingView()
                    case .explore: ExploreView()
                    case .library: LibraryView()
                    case .events: EventsView()
                    }
                }
            }
            .frame(maxWidth: .infinity, maxHeight: .infinity)
            if r.busy { BusyPill().padding(.bottom, 14) }
        }
        .safeAreaInset(edge: .bottom, spacing: 0) {
            if r.deviceState == .ready && nav.tab != .nowPlaying { MiniPlayer() }
        }
        .toolbar {
            ToolbarItem(placement: .principal) {
                Picker(tr("Section"), selection: $nav.tab) {
                    ForEach(Tab.allCases) { Text($0.label).tag($0) }
                }
                .pickerStyle(.segmented)
                .frame(width: 440)
                .accessibilityLabel(tr("Section"))
            }
            ToolbarItem(placement: .primaryAction) {
                Button { nav.palette = true } label: { Image(systemName: "magnifyingglass") }
                    .help(tr("Find anything (⌘K)")).accessibilityLabel(tr("Find anything"))
            }
            ToolbarItem(placement: .primaryAction) {
                SettingsLink { Image(systemName: "gearshape") }.help(tr("Settings")).accessibilityLabel(tr("Settings"))
            }
        }
        .sheet(isPresented: $nav.palette) { CommandPalette() }
        .sheet(isPresented: $nav.spectrum) { SpectrumSheet() }
        .navigationTitle(tr("RTL Radio"))
    }
}

// MARK: - Now Playing

struct NowPlayingView: View {
    @EnvironmentObject var r: RadioEngine
    @EnvironmentObject var nav: Nav

    var body: some View {
        ZStack {
            LinearGradient(colors: [UI.bgTop, UI.bgBot], startPoint: .top, endPoint: .bottom).ignoresSafeArea()
            ScrollView {
                VStack(spacing: 22) {
                    Spacer(minLength: 18)
                    chips
                    FrequencyDial()
                    StationText(live: r.live, decoder: r.mode.isDecoder ? r.mode.label : nil)
                    LiveSignalBar(live: r.live).frame(maxWidth: 480)
                    Transport()
                    actions
                    LiveSpectrum(live: r.live)
                        .frame(maxWidth: 900).frame(height: 130)
                        .padding(.top, 6)
                    if r.freq < 500_000 {
                        Label(tr("Below 500 kHz the RTL-SDR Blog V4 is less sensitive (its HF input is specified from 500 kHz). Strong long-wave stations need a long wire antenna, 10 m or more, outdoors if possible."), systemImage: "exclamationmark.triangle")
                            .font(.callout).foregroundStyle(UI.warm).frame(maxWidth: 640)
                    }
                    Spacer(minLength: 18)
                }
                .padding(.horizontal, 30)
                .frame(maxWidth: .infinity)
            }
        }
        .environment(\.colorScheme, .dark)
    }

    private var chips: some View {
        HStack(spacing: 8) {
            Pill(BandPlan.lookup(Double(r.freq)).0, tint: UI.accent)
            Pill(r.mode.label)
            Pill(formatBW(r.bandwidth))
            if r.recordingURL != nil { Pill(tr("Recording"), tint: .red) }
        }
        .accessibilityElement(children: .combine)
    }

    private var actions: some View {
        HStack(spacing: 12) {
            RoundAction(icon: r.isFavourite(r.freq) ? "star.fill" : "star", label: r.isFavourite(r.freq) ? tr("Remove from favourites") : tr("Add to favourites")) {
                r.toggleFavourite(r.freq, name: currentName, mode: r.mode)
            }
            RoundAction(icon: r.recordingURL == nil ? "record.circle" : "stop.circle.fill", label: r.recordingURL == nil ? tr("Record") : tr("Stop recording"), tint: r.recordingURL == nil ? .white : .red) {
                r.toggleRecording()
            }
            ModeBandMenu()
            if r.mode.isDecoder && r.mode.canScan {
                RoundAction(icon: "scope", label: tr("Scan for signals")) { r.scanDigital(r.mode) }.disabled(r.busy)
            }
            RoundAction(icon: "slider.vertical.3", label: tr("Sound")) { nav.sound.toggle() }
                .popover(isPresented: $nav.sound, arrowEdge: .bottom) { SoundPanel().frame(width: 340) }
            RoundAction(icon: "waveform.path.ecg", label: tr("Spectrum analyser")) { nav.spectrum = true }
            RoundAction(icon: "wand.and.stars", label: tr("Optimize gain")) { r.optimizeGain() }.disabled(r.busy)
        }
    }

    private var currentName: String {
        let ps = r.live.rds.ps.trimmingCharacters(in: .whitespaces)
        return ps.isEmpty ? formatFreq(r.freq) : ps
    }
}

/// The big frequency read-out. Focusable: arrows tune; VoiceOver adjusts with swipe up/down.
struct FrequencyDial: View {
    @EnvironmentObject var r: RadioEngine
    @FocusState private var focused: Bool

    var body: some View {
        Text(formatFreq(r.freq))
            .font(.system(size: 92, weight: .heavy, design: .rounded).monospacedDigit())
            .foregroundStyle(.white)
            .contentTransition(.numericText())
            .minimumScaleFactor(0.5).lineLimit(1)
            .padding(.horizontal, 24).padding(.vertical, 6)
            .background(RoundedRectangle(cornerRadius: 20).fill(.white.opacity(focused ? 0.08 : 0)))
            .focusable().focused($focused)
            .onAppear { focused = true }
            .onKeyPress { press in
                switch press.key {
                case .leftArrow: press.modifiers.contains(.option) ? r.seek(-1) : r.stepBy(-1); return .handled
                case .rightArrow: press.modifiers.contains(.option) ? r.seek(1) : r.stepBy(1); return .handled
                case .upArrow: r.seek(1); return .handled
                case .downArrow: r.seek(-1); return .handled
                default: return .ignored
                }
            }
            .accessibilityElement(children: .ignore)
            .accessibilityLabel(tr("Frequency"))
            .accessibilityValue(spoken)
            .accessibilityHint(tr("Swipe up or down to change frequency."))
            .accessibilityAdjustableAction { d in if d == .increment { r.stepBy(1) } else if d == .decrement { r.stepBy(-1) } }
    }

    private var spoken: String {
        var p: [String] = [formatFreq(r.freq), r.mode.label, BandPlan.lookup(Double(r.freq)).0]
        p.append(String(format: "%.0f dB", r.live.status.snr))
        if r.live.status.stereo { p.append(tr("stereo")) }
        return p.joined(separator: ", ")
    }
}

struct Transport: View {
    @EnvironmentObject var r: RadioEngine
    var body: some View {
        VStack(spacing: 14) {
            HStack(spacing: 18) {
                Circ(icon: "backward.end.fill", size: 50, label: tr("Seek down")) { r.seek(-1) }
                Circ(icon: "chevron.left", size: 50, label: tr("Step down")) { r.stepBy(-1) }
                Circ(icon: r.muted ? "speaker.slash.fill" : "speaker.wave.2.fill", size: 74, label: r.muted ? tr("Unmute") : tr("Mute"), prominent: true) { r.muted.toggle() }
                Circ(icon: "chevron.right", size: 50, label: tr("Step up")) { r.stepBy(1) }
                Circ(icon: "forward.end.fill", size: 50, label: tr("Seek up")) { r.seek(1) }
            }
            .disabled(r.busy)
            HStack(spacing: 8) {
                Image(systemName: "speaker.fill").font(.caption).foregroundStyle(.secondary)
                Slider(value: $r.volume, in: 0...1).frame(width: 220)
                    .accessibilityLabel(tr("Volume")).accessibilityValue("\(Int(r.volume * 100)) %")
                Image(systemName: "speaker.wave.3.fill").font(.caption).foregroundStyle(.secondary)
            }
        }
    }
}

// MARK: - Mini player (bottom of the other tabs)

struct MiniPlayer: View {
    @EnvironmentObject var r: RadioEngine
    @EnvironmentObject var nav: Nav
    var body: some View {
        HStack(spacing: 14) {
            Button { nav.tab = .nowPlaying } label: {
                HStack(spacing: 10) {
                    Image(systemName: r.mode.isDecoder ? "dot.radiowaves.forward" : "radio.fill")
                        .font(.title3).foregroundStyle(UI.accent)
                    VStack(alignment: .leading, spacing: 1) {
                        Text(formatFreq(r.freq)).font(.headline.monospacedDigit())
                        HStack(spacing: 6) {
                            Text(r.mode.isDecoder ? tr("Decoding") + " · " + r.mode.label : r.mode.label)
                            LivePS(live: r.live, wfm: r.mode == .wfm)
                        }.font(.caption).foregroundStyle(.secondary)
                    }
                }
            }
            .buttonStyle(.plain)
            .accessibilityElement(children: .combine)
            .accessibilityHint(tr("Opens Now playing"))
            LiveSignalMeter(live: r.live)
            Spacer()
            Button { r.stepBy(-1) } label: { Image(systemName: "chevron.left") }.buttonStyle(.borderless).accessibilityLabel(tr("Step down"))
            Button { r.stepBy(1) } label: { Image(systemName: "chevron.right") }.buttonStyle(.borderless).accessibilityLabel(tr("Step up"))
            Button { r.muted.toggle() } label: { Image(systemName: r.muted ? "speaker.slash.fill" : "speaker.wave.2.fill") }
                .buttonStyle(.borderless).accessibilityLabel(r.muted ? tr("Unmute") : tr("Mute"))
            Slider(value: $r.volume, in: 0...1).frame(width: 100)
                .accessibilityLabel(tr("Volume")).accessibilityValue("\(Int(r.volume * 100)) %")
        }
        .padding(.horizontal, 16).padding(.vertical, 10)
        .background(.regularMaterial)
        .overlay(alignment: .top) { Divider() }
    }
}

// MARK: - Sound popover

let stepChoices = [100, 500, 1_000, 5_000, 9_000, 10_000, 12_500, 25_000, 50_000, 100_000, 200_000, 1_000_000]

struct SoundPanel: View {
    @EnvironmentObject var r: RadioEngine
    var body: some View {
        Form {
            Section(tr("Reception")) {
                Picker(tr("Bandwidth"), selection: Binding(get: { r.bandwidth }, set: { r.setBandwidth($0) })) {
                    ForEach(r.mode.bandwidths, id: \.self) { Text(formatBW($0)).tag($0) }
                }
                Picker(tr("Step"), selection: Binding(get: { r.step }, set: { r.setStep($0) })) {
                    ForEach(stepChoices, id: \.self) { Text(formatBW($0)).tag($0) }
                }
                if r.mode != .wfm {
                    LabeledContent(tr("Squelch")) {
                        Slider(value: $r.squelch, in: 0...40, step: 1)
                            .accessibilityLabel(tr("Squelch")).accessibilityValue(r.squelch == 0 ? tr("Off") : "\(Int(r.squelch)) dB")
                    }
                }
            }
            Section(tr("Sound")) {
                if r.mode == .wfm {
                    Picker(tr("Hiss reduction"), selection: $r.fmHiss) {
                        Text(tr("Off")).tag(0); Text(tr("Normal")).tag(1); Text(tr("Strong")).tag(2)
                    }
                    Text(tr("Measures the real noise in the audio and moves to mono, then cuts the treble, only as much as the signal needs.")).font(.caption).foregroundStyle(.secondary)
                    Toggle(tr("Stereo"), isOn: $r.stereoOn)
                    Toggle(tr("Adaptive FM (bandwidth, stereo blend, high-cut)"), isOn: $r.adaptiveFM)
                    Toggle(tr("EQ (multipath equalizer)"), isOn: $r.fmEQ)
                    Toggle(tr("iMS (multipath suppression)"), isOn: $r.fmIMS)
                    Toggle(tr("Soft mute"), isOn: $r.softMute)
                    LiveFMQuality(live: r.live).font(.caption).foregroundStyle(.secondary)
                } else {
                    Picker(tr("Noise reduction"), selection: $r.nrLevel) {
                        Text(tr("Off")).tag(0); Text(tr("Low")).tag(1); Text(tr("Medium")).tag(2); Text(tr("High")).tag(3)
                    }
                    Toggle(tr("Noise blanker"), isOn: $r.noiseBlanker)
                    if r.mode != .nfm { Toggle(tr("Whistle filter (auto notch)"), isOn: $r.autoNotch) }
                    if r.mode == .am {
                        Toggle(tr("Synchronous AM"), isOn: $r.syncAM)
                        if r.syncAM {
                            Picker(tr("Sideband"), selection: $r.amSideband) {
                                Text(tr("Both")).tag(0); Text(tr("Upper")).tag(1); Text(tr("Lower")).tag(2)
                            }
                        }
                    }
                }
            }
        }
        .formStyle(.grouped)
    }
}

// MARK: - Mode and band menu

struct ModeBandMenu: View {
    @EnvironmentObject var r: RadioEngine
    var body: some View {
        Menu {
            Section(tr("Demodulation")) {
                ForEach(Mode.allCases.filter { !$0.isDecoder }) { m in
                    Button {
                        if r.mode.isDecoder { r.leaveDecoder() }
                        r.setMode(m)
                    } label: { if r.mode == m { Label(m.label, systemImage: "checkmark") } else { Text(m.label) } }
                }
            }
            ForEach(BandList.groups, id: \.0) { group in
                Section(group.0) {
                    ForEach(group.1) { b in Button(b.name + " · " + b.mode.label) { r.listen(b.start, mode: b.mode, step: b.step) } }
                }
            }
        } label: {
            Image(systemName: "dial.medium").font(.title3)
                .frame(width: 46, height: 46)
                .background(Circle().fill(.white.opacity(0.10)))
        }
        .menuStyle(.borderlessButton).menuIndicator(.hidden).fixedSize()
        .accessibilityLabel(tr("Mode and band")).accessibilityValue(r.mode.label)
    }
}

// MARK: - Command palette (⌘K)

struct PaletteItem: Identifiable {
    let id: String
    let title: String
    let subtitle: String
    let icon: String
    let run: () -> Void
}

struct CommandPalette: View {
    @EnvironmentObject var r: RadioEngine
    @EnvironmentObject var nav: Nav
    @Environment(\.dismiss) private var dismiss
    @State private var q = ""
    @State private var sel = 0
    @FocusState private var focused: Bool

    var body: some View {
        let items = build()
        VStack(spacing: 0) {
            HStack(spacing: 10) {
                Image(systemName: "magnifyingglass").font(.title3).foregroundStyle(.secondary)
                TextField(tr("Frequency, band, activity, station or action"), text: $q)
                    .textFieldStyle(.plain).font(.title3)
                    .focused($focused)
                    .onSubmit { if items.indices.contains(sel) { pick(items[sel]) } }
                    .onKeyPress(.downArrow) { sel = min(sel + 1, max(items.count - 1, 0)); announce(items); return .handled }
                    .onKeyPress(.upArrow) { sel = max(sel - 1, 0); announce(items); return .handled }
                    .onKeyPress(.escape) { dismiss(); return .handled }
                    .accessibilityLabel(tr("Find anything"))
                    .accessibilityHint(tr("Type, use the arrow keys to choose, Return to run."))
            }
            .padding(16)
            Divider()
            ScrollViewReader { proxy in
                ScrollView {
                    LazyVStack(spacing: 2) {
                        ForEach(Array(items.enumerated()), id: \.1.id) { i, it in
                            row(it, selected: i == sel).id(it.id)
                        }
                    }
                    .padding(8)
                }
                .onChange(of: sel) { _, v in if items.indices.contains(v) { proxy.scrollTo(items[v].id) } }
            }
        }
        .frame(width: 600, height: 460)
        .onAppear { focused = true }
        .onChange(of: q) { _, _ in sel = 0 }
    }

    private func row(_ it: PaletteItem, selected: Bool) -> some View {
        Button { pick(it) } label: {
            HStack(spacing: 12) {
                Image(systemName: it.icon).frame(width: 26).foregroundStyle(selected ? .white : UI.accent)
                VStack(alignment: .leading, spacing: 1) {
                    Text(it.title).font(.body.weight(.medium))
                    if !it.subtitle.isEmpty { Text(it.subtitle).font(.caption).foregroundStyle(selected ? .white.opacity(0.8) : .secondary) }
                }
                Spacer()
            }
            .padding(.horizontal, 12).padding(.vertical, 7)
            .background(RoundedRectangle(cornerRadius: 8).fill(selected ? UI.accent.opacity(0.85) : .clear))
            .contentShape(Rectangle())
        }
        .buttonStyle(.plain)
        .accessibilityLabel(it.subtitle.isEmpty ? it.title : it.title + ", " + it.subtitle)
    }

    private func pick(_ it: PaletteItem) { dismiss(); it.run() }

    private func announce(_ items: [PaletteItem]) {
        guard items.indices.contains(sel) else { return }
        r.say(items[sel].title)
    }

    private func build() -> [PaletteItem] {
        var out: [PaletteItem] = []
        let query = q.trimmingCharacters(in: .whitespaces)
        let lo = query.lowercased()
        func match(_ s: String) -> Bool { lo.isEmpty || s.lowercased().contains(lo) }
        let radio = r, n = nav

        if let f = parseFreq(query) {
            out.append(PaletteItem(id: "tune", title: trf("Tune to %@", formatFreq(f)), subtitle: BandPlan.lookup(Double(f)).0, icon: "dial.medium") {
                if radio.mode.isDecoder { radio.leaveDecoder() }
                radio.tuneSmart(f); n.tab = .nowPlaying
            })
        }
        for a in Activity.allCases where match(a.title) || match(a.subtitle) {
            out.append(PaletteItem(id: "act-" + a.rawValue, title: a.title, subtitle: a.subtitle, icon: a.icon) { a.start(radio, n) })
        }
        for m in r.memories where match(m.name) {
            out.append(PaletteItem(id: "mem-" + m.id.uuidString, title: m.name, subtitle: formatFreq(m.freq) + " · " + m.mode.label, icon: "star.fill") {
                radio.listen(m.freq, mode: m.mode, bandwidth: m.bandwidth); n.tab = .nowPlaying
            })
        }
        for g in BandList.groups {
            for b in g.1 where match(b.name) {
                out.append(PaletteItem(id: "band-" + b.id, title: b.name, subtitle: b.range + " · " + b.mode.label, icon: "dial.low") {
                    radio.listen(b.start, mode: b.mode, step: b.step); n.tab = .nowPlaying
                })
            }
        }
        for m in Mode.allCases where !m.isDecoder && match(m.label) {
            out.append(PaletteItem(id: "mode-\(m.rawValue)", title: m.label, subtitle: tr("Demodulation"), icon: "waveform") {
                if radio.mode.isDecoder { radio.leaveDecoder() }
                radio.setMode(m)
            })
        }
        var actions: [(String, String, () -> Void)] = []
        actions.append((tr("Record"), "record.circle", { radio.toggleRecording() }))
        actions.append((radio.muted ? tr("Unmute") : tr("Mute"), "speaker.slash", { radio.muted.toggle() }))
        actions.append((tr("Optimize gain"), "wand.and.stars", { radio.optimizeGain() }))
        actions.append((tr("Automatic gain"), "a.circle", { radio.setAutoGain() }))
        actions.append((tr("Announce status"), "info.circle", { radio.say(radio.statusText()) }))
        actions.append((tr("Add to favourites"), "star", { radio.toggleFavourite(radio.freq, name: formatFreq(radio.freq), mode: radio.mode) }))
        actions.append((tr("Spectrum analyser"), "waveform.path.ecg", { n.spectrum = true }))
        for (i, a) in actions.enumerated() where match(a.0) {
            out.append(PaletteItem(id: "action-\(i)", title: a.0, subtitle: tr("Action"), icon: a.1, run: a.2))
        }
        return out
    }
}

// MARK: - Shared components

struct Pill: View {
    let text: String
    var tint: Color
    init(_ text: String, tint: Color = .white) { self.text = text; self.tint = tint }
    var body: some View {
        Text(text).font(.caption.weight(.semibold))
            .padding(.horizontal, 10).padding(.vertical, 5)
            .background(tint.opacity(0.16), in: Capsule())
            .foregroundStyle(tint)
    }
}

struct Circ: View {
    let icon: String
    let size: CGFloat
    let label: String
    var prominent = false
    let action: () -> Void
    var body: some View {
        Button(action: action) {
            Image(systemName: icon)
                .font(.system(size: size * 0.36, weight: .semibold))
                .foregroundStyle(prominent ? Color.black : Color.white)
                .frame(width: size, height: size)
                .background(Circle().fill(prominent ? UI.accent : Color.white.opacity(0.10)))
        }
        .buttonStyle(.plain)
        .help(label).accessibilityLabel(label)
    }
}

struct RoundAction: View {
    let icon: String
    let label: String
    var tint: Color = .white
    let action: () -> Void
    var body: some View {
        Button(action: action) {
            Image(systemName: icon).font(.title3).foregroundStyle(tint)
                .frame(width: 46, height: 46)
                .background(Circle().fill(Color.white.opacity(0.10)))
        }
        .buttonStyle(.plain)
        .help(label).accessibilityLabel(label)
    }
}

/// Station name + radio text (FM) or the running decoder.
struct StationText: View {
    @ObservedObject var live: LiveModel
    let decoder: String?
    var body: some View {
        let d = live.rds
        let name = d.ps.isEmpty ? d.psPartial : d.ps
        VStack(spacing: 6) {
            if let dec = decoder {
                Text(tr("Decoding") + " · " + dec).font(.title2.weight(.bold)).foregroundStyle(UI.accent)
            } else if !name.isEmpty {
                Text(name).font(.system(size: 30, weight: .bold, design: .rounded)).foregroundStyle(UI.accent)
                    .accessibilityLabel(tr("Station name") + ": " + name)
                if d.pty > 0 { Text(ptyName(d.pty)).font(.callout).foregroundStyle(.secondary) }
            }
            if !d.rt.isEmpty && decoder == nil {
                Text(d.rt).font(.title3).foregroundStyle(.white.opacity(0.85)).multilineTextAlignment(.center)
                    .frame(maxWidth: 640).textSelection(.enabled)
                    .accessibilityLabel(tr("Radio text") + ": " + d.rt)
            }
        }
    }
}

struct SignalBar: View {
    let status: RadioStatus
    var body: some View {
        let frac = CGFloat(min(max(status.snr / 45, 0), 1))
        VStack(spacing: 6) {
            GeometryReader { g in
                ZStack(alignment: .leading) {
                    Capsule().fill(Color.white.opacity(0.10))
                    Capsule().fill(LinearGradient(colors: [UI.accent.opacity(0.6), UI.accent], startPoint: .leading, endPoint: .trailing))
                        .frame(width: max(6, g.size.width * frac))
                }
            }
            .frame(height: 8)
            HStack(spacing: 8) {
                Text(String(format: "%.0f dB", status.snr)).font(.callout.monospacedDigit().weight(.semibold)).foregroundStyle(.white)
                if status.stereo { Pill(tr("Stereo"), tint: UI.accent) }
                if status.overload { Label(tr("Overload – lower the gain"), systemImage: "exclamationmark.triangle.fill").font(.caption).foregroundStyle(UI.warm) }
            }
        }
        .accessibilityElement(children: .ignore)
        .accessibilityLabel(tr("Signal"))
        .accessibilityValue(signalSpoken(status))
    }
}

func signalSpoken(_ s: RadioStatus) -> String {
    var p = [String(format: "%.0f dB", s.snr)]
    if s.stereo { p.append(tr("stereo")) }
    if s.overload { p.append(tr("Overload – lower the gain")) }
    return p.joined(separator: ", ")
}

struct SignalMeterView: View {
    let status: RadioStatus
    var body: some View {
        let bars = status.snr < 6 ? 0 : status.snr < 15 ? 1 : status.snr < 25 ? 2 : status.snr < 35 ? 3 : 4
        HStack(spacing: 4) {
            Image(systemName: "cellularbars", variableValue: Double(bars) / 4)
            Text(String(format: "%.0f dB", status.snr)).monospacedDigit()
        }
        .accessibilityElement(children: .ignore)
        .accessibilityLabel(tr("Signal"))
        .accessibilityValue(signalSpoken(status))
    }
}

struct DeviceMessage: View {
    @EnvironmentObject var r: RadioEngine
    var body: some View {
        VStack(spacing: 14) {
            Image(systemName: "antenna.radiowaves.left.and.right.slash").font(.system(size: 52)).foregroundStyle(.secondary)
            switch r.deviceState {
            case .connecting: ProgressView()
            case .noDevice:
                Text(tr("No device")).font(.title.bold())
                Text(tr("Connect the RTL-SDR and press Retry.")).foregroundStyle(.secondary)
                Button(tr("Retry")) { r.open() }.buttonStyle(.borderedProminent).controlSize(.large)
            case .busy:
                Text(tr("No device")).font(.title.bold())
                Text(tr("The receiver is used by another program (for example RTL TV). Close it and press Retry.")).foregroundStyle(.secondary).multilineTextAlignment(.center)
                Button(tr("Retry")) { r.open() }.buttonStyle(.borderedProminent).controlSize(.large)
            case .lost:
                Text(tr("The receiver was disconnected.")).font(.title.bold())
                Button(tr("Retry")) { r.open() }.buttonStyle(.borderedProminent).controlSize(.large)
            case .ready: EmptyView()
            }
        }
        .padding(40)
    }
}

/// Floating progress capsule for scans and seeks.
struct BusyPill: View {
    @EnvironmentObject var r: RadioEngine
    var body: some View {
        HStack(spacing: 12) {
            ProgressView(value: r.progress).frame(width: 160)
                .accessibilityLabel(r.busyText).accessibilityValue("\(Int(r.progress * 100)) %")
            Text(r.busyText).font(.callout).accessibilityHidden(true)
            Button(tr("Stop")) { r.cancelBusy() }.buttonStyle(.bordered)
        }
        .padding(.horizontal, 16).padding(.vertical, 10)
        .background(.thickMaterial, in: Capsule())
        .shadow(radius: 12, y: 4)
    }
}

// MARK: - Live spectrum

struct LiveSpectrum: View {
    @EnvironmentObject var r: RadioEngine
    @ObservedObject var live: LiveModel
    var body: some View {
        GeometryReader { geo in
            Canvas { ctx, size in
                let sp = live.spectrum
                guard sp.count > 1 else { return }
                let lo: Float = -110, hi: Float = -20
                var path = Path()
                for (i, v) in sp.enumerated() {
                    let x = CGFloat(i) / CGFloat(sp.count - 1) * size.width
                    let y = size.height * CGFloat(1 - (min(max(v, lo), hi) - lo) / (hi - lo))
                    if i == 0 { path.move(to: CGPoint(x: x, y: y)) } else { path.addLine(to: CGPoint(x: x, y: y)) }
                }
                var fill = path
                fill.addLine(to: CGPoint(x: size.width, y: size.height)); fill.addLine(to: CGPoint(x: 0, y: size.height))
                ctx.fill(fill, with: .color(UI.accent.opacity(0.16)))
                ctx.stroke(path, with: .color(UI.accent), lineWidth: 1.3)
                ctx.stroke(Path { p in p.move(to: CGPoint(x: size.width / 2, y: 0)); p.addLine(to: CGPoint(x: size.width / 2, y: size.height)) },
                           with: .color(UI.warm.opacity(0.8)), lineWidth: 1)
            }
            .contentShape(Rectangle())
            .onTapGesture(count: 1, coordinateSpace: .local) { p in
                let off = (Double(p.x) / Double(geo.size.width) - 0.5) * 1_920_000
                let s = Double(max(r.step, 1))
                r.tune(UInt32(max(100_000, ((Double(r.freq) + off) / s).rounded() * s)))
            }
            .onAppear { r.live.spectrumVisible = true }
            .onDisappear { r.live.spectrumVisible = false }
        }
        .accessibilityHidden(true)
    }
}

// MARK: - Live sub-views

struct LiveSignalBar: View {
    @ObservedObject var live: LiveModel
    var body: some View { SignalBar(status: live.status) }
}
struct LiveSignalMeter: View {
    @ObservedObject var live: LiveModel
    var body: some View { SignalMeterView(status: live.status) }
}
struct LivePS: View {
    @ObservedObject var live: LiveModel
    let wfm: Bool
    var body: some View { Text(wfm ? live.rds.ps : "").bold().accessibilityHidden(!wfm || live.rds.ps.isEmpty) }
}
struct LiveFMQuality: View {
    @ObservedObject var live: LiveModel
    var body: some View {
        let s = live.status
        VStack(alignment: .leading, spacing: 2) {
            Text(trf("Audio quality %d dB, stereo %d %%", Int(s.audioQ), Int(s.stereoPct)))
            Text(trf("Multipath %d %%, USN %d %%, offset %@ kHz", Int(s.multipath.rounded()), Int(s.usn.rounded()), String(format: "%+.1f", s.offsetKHz)))
        }
        .monospacedDigit()
        .accessibilityElement(children: .combine)
    }
}
