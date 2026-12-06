import SwiftUI
import AppKit

import AVFoundation

struct VideoView: NSViewRepresentable {
    let layer: AVSampleBufferDisplayLayer
    let label: String

    func makeNSView(context: Context) -> NSView {
        let v = VideoHostView()
        v.wantsLayer = true
        v.layer = CALayer()
        v.layer?.backgroundColor = NSColor.black.cgColor
        layer.frame = v.bounds
        layer.autoresizingMask = [.layerWidthSizable, .layerHeightSizable]
        v.layer?.addSublayer(layer)
        v.setAccessibilityRole(.image)
        v.setAccessibilityLabel(label)
        return v
    }

    func updateNSView(_ v: NSView, context: Context) {
        v.setAccessibilityLabel(label)
    }
}

final class VideoHostView: NSView {
    override func mouseDown(with event: NSEvent) {
        if event.clickCount == 2 { window?.toggleFullScreen(nil) }
        else { super.mouseDown(with: event) }
    }
}

enum ChannelFilter: String, CaseIterable, Identifiable {
    case all, tv, radio, favorites
    var id: String { rawValue }
    var label: String {
        switch self {
        case .all: return tr("All")
        case .tv: return tr("TV")
        case .radio: return tr("Radio")
        case .favorites: return tr("Favorites")
        }
    }
}

struct ContentView: View {
    @EnvironmentObject var engine: TVEngine
    @Environment(\.openWindow) private var openWindow
    @State private var typed = ""
    @State private var typedWork: DispatchWorkItem?

    var body: some View {
        NavigationSplitView {
            ChannelListView(onDigit: digit)
                .navigationSplitViewColumnWidth(min: 220, ideal: 270, max: 400)
        } detail: {
            PlayerPane(typed: typed)
                .onKeyPress(characters: .decimalDigits) { press in
                    digit(press.characters)
                    return .handled
                }
        }
        .navigationTitle(engine.current?.name ?? tr("RTL TV"))
        .toolbar {
            ToolbarItemGroup(placement: .primaryAction) {
                SignalBadge(signal: engine.signal, active: engine.currentID != nil)
                Button { openWindow(id: "epg") } label: { Label(tr("TV guide"), systemImage: "list.bullet.rectangle") }
                    .help(tr("TV guide"))
                Button { engine.showScan = true } label: { Label(tr("Scan…"), systemImage: "antenna.radiowaves.left.and.right") }
                    .help(tr("Scan for channels"))
            }
        }
        .sheet(isPresented: $engine.showScan) { ScanView().environmentObject(engine) }
        .sheet(isPresented: $engine.showInfo) { InfoView().environmentObject(engine) }
        .sheet(isPresented: $engine.showReport) { ReportView().environmentObject(engine) }
    }

    func digit(_ s: String) {
        typed += s
        typedWork?.cancel()
        let w = DispatchWorkItem {
            if let n = Int(typed) { engine.playNumber(n) }
            typed = ""
        }
        typedWork = w
        DispatchQueue.main.asyncAfter(deadline: .now() + 1.2, execute: w)
    }
}

// MARK: - Channel list

struct ChannelListView: View {
    @EnvironmentObject var engine: TVEngine
    @AppStorage("channelFilter") private var filter: ChannelFilter = .all
    @State private var search = ""
    @State private var renaming: Channel?
    @State private var newName = ""
    var onDigit: (String) -> Void

    var visible: [Channel] {
        engine.channels.filter { ch in
            switch filter {
            case .all: break
            case .tv: if ch.isRadio { return false }
            case .radio: if !ch.isRadio { return false }
            case .favorites: if !ch.favorite { return false }
            }
            return search.isEmpty || ch.name.localizedCaseInsensitiveContains(search)
        }
    }

    var body: some View {
        VStack(spacing: 0) {
            Picker(tr("Channels"), selection: $filter) {
                ForEach(ChannelFilter.allCases) { Text($0.label).tag($0) }
            }
            .pickerStyle(.menu)
            .labelsHidden()
            .padding(8)
            .accessibilityLabel(tr("Channels"))

            List(selection: Binding(get: { engine.currentID }, set: { id in
                if let id, id != engine.currentID, let ch = engine.channels.first(where: { $0.id == id }) { engine.play(ch) }
            })) {
                ForEach(visible) { ch in
                    ChannelRow(channel: ch, number: engine.number(of: ch), now: engine.nowNext(ch).now)
                        .tag(ch.id)
                        .contextMenu { menu(for: ch) }
                }
            }
            .onKeyPress(characters: .decimalDigits) { press in onDigit(press.characters); return .handled }
            .overlay {
                if engine.channels.isEmpty {
                    VStack(spacing: 8) {
                        Text(tr("No channels yet")).font(.headline)
                        Button(tr("Scan for channels")) { engine.showScan = true }
                    }
                }
            }
        }
        .searchable(text: $search, placement: .sidebar, prompt: tr("Search channels"))
        .alert(tr("Rename channel"), isPresented: Binding(get: { renaming != nil }, set: { if !$0 { renaming = nil } })) {
            TextField(tr("Channel"), text: $newName)
            Button(tr("Save")) { if let r = renaming { engine.rename(r, to: newName) }; renaming = nil }
            Button(tr("Cancel"), role: .cancel) { renaming = nil }
        }
    }

    @ViewBuilder func menu(for ch: Channel) -> some View {
        Button(tr("Watch")) { engine.play(ch) }
        Button(ch.favorite ? tr("Remove from favorites") : tr("Add to favorites")) { engine.toggleFavorite(ch) }
        Button(tr("Rename…")) { newName = ch.name; renaming = ch }
        Divider()
        Button(tr("Move up")) { engine.move(ch, by: -1) }
        Button(tr("Move down")) { engine.move(ch, by: 1) }
        Divider()
        Button(tr("Delete"), role: .destructive) { engine.delete(ch) }
    }
}

struct ChannelRow: View {
    let channel: Channel
    let number: Int
    let now: EPGEvent?

    var body: some View {
        HStack(spacing: 8) {
            Text("\(number)")
                .font(.system(.body, design: .rounded).monospacedDigit())
                .foregroundStyle(.secondary)
                .frame(minWidth: 26, alignment: .trailing)
            VStack(alignment: .leading, spacing: 1) {
                HStack(spacing: 4) {
                    Text(channel.name).lineLimit(1)
                    if channel.favorite { Image(systemName: "star.fill").foregroundStyle(.yellow).imageScale(.small) }
                    if channel.isRadio { Image(systemName: "radio").imageScale(.small).foregroundStyle(.secondary) }
                    if channel.scrambled { Image(systemName: "lock.fill").imageScale(.small).foregroundStyle(.secondary) }
                }
                if let now {
                    Text(now.title).font(.caption).foregroundStyle(.secondary).lineLimit(1)
                }
            }
        }
        .padding(.vertical, 2)
        .accessibilityElement(children: .ignore)
        .accessibilityLabel(accessibilityText)
    }

    var accessibilityText: String {
        var parts = ["\(number). \(channel.name)"]
        if channel.isRadio { parts.append(tr("radio")) }
        if channel.favorite { parts.append(tr("favorite")) }
        if channel.scrambled { parts.append(tr("scrambled")) }
        if let now { parts.append("\(tr("Now")): \(now.title)") }
        return parts.joined(separator: ", ")
    }
}

// MARK: - Player pane

struct PlayerPane: View {
    @EnvironmentObject var engine: TVEngine
    var typed: String

    var body: some View {
        VStack(spacing: 0) {
            ZStack {
                Color.black
                VideoView(layer: engine.sink.layer, label: videoLabel)
                statusOverlay
                if engine.osdVisible || !typed.isEmpty { osd }
            }
            .frame(minHeight: 240)
            ControlBar()
        }
    }

    var videoLabel: String {
        guard let ch = engine.current else { return tr("Video") }
        return "\(tr("Video")): \(ch.name)"
    }

    @ViewBuilder var statusOverlay: some View {
        switch engine.deviceState {
        case .ready:
            if engine.channels.isEmpty {
                message(icon: "antenna.radiowaves.left.and.right", title: tr("No channels yet"),
                        text: tr("Connect an antenna and scan for channels."), button: tr("Scan for channels")) { engine.showScan = true }
            } else {
                switch engine.playState {
                case .tuning:
                    ProgressView(tr("Tuning…")).controlSize(.large).tint(.white).foregroundStyle(.white)
                        .accessibilityHidden(true)
                case .noSignal:
                    message(icon: "exclamationmark.triangle", title: engine.signal.hasSignal ? tr("Signal too weak") : engine.signal.noSignalText,
                            text: tr("The picture may break up. Try moving the antenna."), button: nil, action: nil)
                        .accessibilityHidden(true)  // announced instead, so the VoiceOver cursor does not jump
                case .scrambled:
                    message(icon: "lock.fill", title: tr("Scrambled channel"),
                            text: tr("This channel is encrypted and cannot be played."), button: nil, action: nil)
                        .accessibilityHidden(true)
                case .playing:
                    if engine.current?.isRadio == true || (engine.videoSize == .zero && engine.current?.hasVideo == false) {
                        radioCard
                    }
                case .idle:
                    EmptyView()
                }
            }
        case .connecting:
            ProgressView().controlSize(.large)
        case .noDevice:
            message(icon: "cable.connector", title: tr("No RTL-SDR found"),
                    text: tr("Connect an RTL-SDR dongle (RTL2832U with R820T/R828D tuner, e.g. RTL-SDR Blog V3/V4) and press Retry."),
                    button: tr("Retry"), action: { engine.openDevice() }, report: true)
        case .busy:
            message(icon: "exclamationmark.octagon", title: tr("No RTL-SDR found"),
                    text: tr("The receiver is used by another program. Close it and press Retry."), button: tr("Retry")) { engine.openDevice() }
        case .unsupported:
            message(icon: "xmark.octagon", title: tr("Unsupported receiver"),
                    text: tr("This tuner is not supported. RTL2832U with R820T or R828D tuner is required."), button: tr("Retry"), action: { engine.openDevice() }, report: true)
        case .lost:
            message(icon: "cable.connector.slash", title: tr("The receiver was disconnected."),
                    text: "", button: tr("Retry")) { engine.openDevice() }
        }
    }

    var radioCard: some View {
        VStack(spacing: 10) {
            Image(systemName: "radio").font(.system(size: 54)).foregroundStyle(.white.opacity(0.8))
            Text(engine.current?.name ?? "").font(.title).foregroundStyle(.white)
            if let ch = engine.current, let now = engine.nowNext(ch).now {
                Text(now.title).foregroundStyle(.white.opacity(0.8))
            }
        }
        .accessibilityElement(children: .combine)
    }

    func message(icon: String, title: String, text: String, button: String?, action: (() -> Void)?, report: Bool = false) -> some View {
        VStack(spacing: 10) {
            Image(systemName: icon).font(.system(size: 40)).foregroundStyle(.white.opacity(0.85))
            Text(title).font(.title2.bold()).foregroundStyle(.white)
            if !text.isEmpty {
                Text(text).multilineTextAlignment(.center).foregroundStyle(.white.opacity(0.8)).frame(maxWidth: 420)
            }
            if let button, let action { Button(button, action: action).controlSize(.large) }
            if report {
                Button(tr("Copy device report")) { engine.makeDeviceReport() }
                Text(tr("Send this report so support for your receiver can be added.")).font(.caption).foregroundStyle(.white.opacity(0.7))
            }
        }
        .padding(24)
        .background(.black.opacity(0.55), in: RoundedRectangle(cornerRadius: 14))
        .accessibilityElement(children: .contain)
    }

    var osd: some View {
        VStack {
            HStack {
                VStack(alignment: .leading, spacing: 4) {
                    if !typed.isEmpty {
                        Text(typed).font(.system(size: 44, weight: .bold, design: .rounded)).foregroundStyle(.white)
                    } else if let ch = engine.current {
                        Text("\(engine.number(of: ch))  \(ch.name)").font(.title.bold()).foregroundStyle(.white)
                        let nn = engine.nowNext(ch)
                        if let now = nn.now {
                            Text("\(timeRange(now))  \(now.title)").foregroundStyle(.white.opacity(0.9))
                        }
                        if let next = nn.next {
                            Text("\(next.start.formatted(date: .omitted, time: .shortened))  \(next.title)")
                                .foregroundStyle(.white.opacity(0.7))
                        }
                    }
                }
                .padding(14)
                .background(.black.opacity(0.6), in: RoundedRectangle(cornerRadius: 10))
                Spacer()
            }
            Spacer()
        }
        .padding(16)
        .accessibilityHidden(true)
        .allowsHitTesting(false)
    }
}

func timeRange(_ e: EPGEvent) -> String {
    "\(e.start.formatted(date: .omitted, time: .shortened))–\(e.end.formatted(date: .omitted, time: .shortened))"
}

// MARK: - Control bar

struct ControlBar: View {
    @EnvironmentObject var engine: TVEngine
    @Environment(\.openWindow) private var openWindow

    var body: some View {
        HStack(spacing: 12) {
            Button { engine.previous() } label: { Image(systemName: "chevron.up") }
                .help(tr("Previous channel")).accessibilityLabel(tr("Previous channel"))
            Button { engine.next() } label: { Image(systemName: "chevron.down") }
                .help(tr("Next channel")).accessibilityLabel(tr("Next channel"))

            nowInfo
            Spacer(minLength: 8)

            TimelineView(.periodic(from: .now, by: 1)) { ctx in
                let s = engine.recordingStart.map { Int(ctx.date.timeIntervalSince($0)) } ?? 0
                Label(String(format: "%d:%02d:%02d", s / 3600, s / 60 % 60, s % 60), systemImage: "record.circle")
                    .foregroundStyle(.red).monospacedDigit()
            }
            .opacity(engine.recordingURL != nil ? 1 : 0)
            .accessibilityElement(children: .ignore)
            .accessibilityLabel(tr("Recording"))
            .accessibilityHidden(engine.recordingURL == nil)

            Menu {
                let audio = engine.tracks.filter { $0.kind == 2 }
                ForEach(audio) { t in
                    Button { engine.selectAudio(t.index) } label: {
                        if t.index == engine.audioIndex { Label(t.label, systemImage: "checkmark") } else { Text(t.label) }
                    }
                }
            } label: { Image(systemName: "waveform") }
            .menuIndicator(.hidden)
            .fixedSize()
            .disabled(engine.tracks.filter { $0.kind == 2 }.count < 2)
            .help(tr("Audio track")).accessibilityLabel(tr("Audio track"))

            Menu {
                Button { engine.selectSubtitle(-1) } label: {
                    if engine.subtitleIndex < 0 { Label(tr("Off"), systemImage: "checkmark") } else { Text(tr("Off")) }
                }
                ForEach(engine.tracks.filter { $0.kind == 3 }) { t in
                    Button { engine.selectSubtitle(t.index) } label: {
                        if t.index == engine.subtitleIndex { Label(t.label, systemImage: "checkmark") } else { Text(t.label) }
                    }
                }
            } label: { Image(systemName: "captions.bubble") }
            .menuIndicator(.hidden)
            .fixedSize()
            .disabled(!engine.tracks.contains { $0.kind == 3 })
            .help(tr("Subtitles")).accessibilityLabel(tr("Subtitles"))

            Button { engine.toggleRecording() } label: {
                Image(systemName: engine.recordingURL == nil ? "record.circle" : "stop.circle.fill")
                    .foregroundStyle(engine.recordingURL == nil ? Color.primary : Color.red)
            }
            .help(engine.recordingURL == nil ? tr("Record") : tr("Stop recording"))
            .accessibilityLabel(engine.recordingURL == nil ? tr("Record") : tr("Stop recording"))
            .disabled(engine.currentID == nil)

            Button { engine.muted.toggle() } label: {
                Image(systemName: engine.muted ? "speaker.slash.fill" : "speaker.wave.2.fill")
            }
            .help(engine.muted ? tr("Unmute") : tr("Mute"))
            .accessibilityLabel(engine.muted ? tr("Unmute") : tr("Mute"))

            Slider(value: $engine.volume, in: 0...1)
                .frame(width: 110)
                .accessibilityLabel(tr("Volume"))
                .accessibilityValue("\(Int(engine.volume * 100)) %")

            Button { engine.showInfo = true } label: { Image(systemName: "info.circle") }
                .help(tr("Channel info")).accessibilityLabel(tr("Channel info"))
                .disabled(engine.currentID == nil)
        }
        .buttonStyle(.borderless)
        .padding(.horizontal, 14)
        .padding(.vertical, 10)
        .background(.bar)
    }

    @ViewBuilder var nowInfo: some View {
        if let ch = engine.current {
            let nn = engine.nowNext(ch)
            VStack(alignment: .leading, spacing: 2) {
                Text("\(engine.number(of: ch)). \(ch.name)").font(.headline).lineLimit(1)
                if let now = nn.now {
                    TimelineView(.periodic(from: .now, by: 30)) { ctx in
                        let total = max(Double(now.duration), 1)
                        let done = min(max(ctx.date.timeIntervalSince(now.start) / total, 0), 1)
                        HStack(spacing: 6) {
                            Text(now.title).lineLimit(1)
                            ProgressView(value: done).frame(width: 60)
                            Text(trf("%d min left", max(0, Int(now.end.timeIntervalSince(ctx.date) / 60))))
                                .foregroundStyle(.secondary)
                        }
                        .font(.callout)
                    }
                }
            }
            .accessibilityElement(children: .combine)
        }
    }
}

struct SignalBadge: View {
    let signal: SignalInfo
    let active: Bool

    var body: some View {
        HStack(spacing: 4) {
            Image(systemName: "cellularbars", variableValue: Double(signal.bars) / 4.0)
                .foregroundStyle(color)
            if active && signal.hasSignal {
                Text(String(format: "%.0f dB", signal.cnr)).monospacedDigit().foregroundStyle(.secondary)
            }
        }
        .help("\(tr("Quality")): \(String(format: "%.1f", signal.cnr)) dB, \(tr("Errors")): \(signal.errorPercent) %")
        .accessibilityElement(children: .ignore)
        .accessibilityLabel(tr("Signal"))
        .accessibilityValue(active ? "\(String(format: "%.0f", signal.cnr)) dB, \(tr("Errors")) \(signal.errorPercent) %, \(signal.verdict)" : tr("Off"))
    }

    var color: Color {
        switch signal.bars {
        case 4, 3: return .green
        case 2: return .yellow
        case 1: return .orange
        default: return .secondary
        }
    }
}
