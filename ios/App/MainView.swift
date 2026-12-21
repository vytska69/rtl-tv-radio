import SwiftUI
import AVKit
import AVFoundation

/// The main screen, laid out like the Mac app: picture on top, "now playing" with the control bar under it,
/// the channel list (filter, search, programme on air) below; guide, scan and receiver open from the toolbar.
/// Turned sideways the picture fills the screen.
enum RemoteFilter: String, CaseIterable, Identifiable {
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

enum RemoteSheet: String, Identifiable {
    case guide, scan, receiver, info
    var id: String { rawValue }
}

struct MainView: View {
    @EnvironmentObject var c: Client
    @Environment(\.verticalSizeClass) private var vSize
    @State private var player = AVPlayer()
    @State private var sheet: RemoteSheet?

    var body: some View {
        Group {
            if vSize == .compact {
                // landscape: picture only
                PlayerArea(player: player).ignoresSafeArea().background(.black)
            } else {
                VStack(spacing: 0) {
                    PlayerArea(player: player).aspectRatio(16 / 9, contentMode: .fit).background(.black)
                    NowBar(sheet: $sheet)
                    Divider()
                    RemoteChannelList()
                }
                .navigationTitle(c.current?.name ?? (c.serverName.isEmpty ? "RTL TV" : c.serverName))
                .navigationBarTitleDisplayMode(.inline)
                .toolbar {
                    ToolbarItem(placement: .topBarLeading) {
                        Menu {
                            Button(tr("Refresh")) { Task { await c.loadChannels() } }
                            Button(tr("Disconnect"), role: .destructive) { player.pause(); c.disconnect() }
                        } label: { Label(tr("More"), systemImage: "ellipsis.circle") }
                    }
                    ToolbarItemGroup(placement: .topBarTrailing) {
                        Button { sheet = .guide } label: { Label(tr("TV guide"), systemImage: "list.bullet.rectangle") }
                        Button { sheet = .scan } label: { Label(tr("Scan"), systemImage: "antenna.radiowaves.left.and.right") }
                        Button { sheet = .receiver } label: { Label(tr("Receiver"), systemImage: "slider.horizontal.3") }
                    }
                }
            }
        }
        .sheet(item: $sheet) { s in
            NavigationStack {
                Group {
                    switch s {
                    case .guide: GuideView()
                    case .scan: ScanRemoteView()
                    case .receiver: ReceiverView()
                    case .info: ChannelInfoView()
                    }
                }
                .toolbar { ToolbarItem(placement: .topBarTrailing) { Button(tr("Close")) { sheet = nil } } }
            }
            .environmentObject(c)
        }
        .onChange(of: c.playURL) { _, u in load(u) }
        .onAppear { load(c.playURL) }
    }

    private func load(_ u: URL?) {
        guard let u else { player.replaceCurrentItem(with: nil); return }
        let item = AVPlayerItem(url: u)
        item.preferredForwardBufferDuration = 4
        player.replaceCurrentItem(with: item)
        player.automaticallyWaitsToMinimizeStalling = true
        player.play()
    }
}

/// video with the state messages of the Mac app on top of it
struct PlayerArea: View {
    @EnvironmentObject var c: Client
    let player: AVPlayer

    var body: some View {
        ZStack {
            PlayerView(player: player)
            if c.playURL == nil {
                VStack(spacing: 10) {
                    if c.busy { ProgressView().tint(.white).controlSize(.large) }
                    else if c.currentID == nil {
                        Image(systemName: "tv").font(.system(size: 40)).foregroundStyle(.white.opacity(0.7))
                    }
                    if !c.message.isEmpty {
                        Text(c.message).foregroundStyle(.white).multilineTextAlignment(.center).padding(.horizontal)
                    }
                }
                .accessibilityElement(children: .combine)
            } else if c.current?.radio == true {
                VStack(spacing: 8) {
                    Image(systemName: "radio").font(.system(size: 44)).foregroundStyle(.white.opacity(0.8))
                    Text(c.current?.name ?? "").font(.title2).foregroundStyle(.white)
                    if let now = c.status.now { Text(now).foregroundStyle(.white.opacity(0.8)) }
                }
                .allowsHitTesting(false)
                .accessibilityElement(children: .combine)
            }
        }
    }
}

/// "now playing" + control bar (Mac: ControlBar)
struct NowBar: View {
    @EnvironmentObject var c: Client
    @Binding var sheet: RemoteSheet?

    var body: some View {
        VStack(alignment: .leading, spacing: 8) {
            nowInfo
            HStack(spacing: 0) {
                barButton(tr("Previous channel"), "chevron.up") { c.step(-1) }
                barButton(tr("Next channel"), "chevron.down") { c.step(1) }
                Spacer(minLength: 4)
                let rec = c.state.recording == true
                barButton(rec ? tr("Stop recording") : tr("Record"), rec ? "stop.circle.fill" : "record.circle", tint: rec ? .red : nil) {
                    c.call("/api/record/toggle")
                }
                .disabled(c.currentID == nil)
                let muted = c.state.settings?.muted ?? false
                barButton(muted ? tr("Unmute on the Mac") : tr("Mute on the Mac"), muted ? "speaker.slash.fill" : "speaker.wave.2.fill") {
                    c.call("/api/set", ["muted": muted ? "0" : "1"])
                }
                Button { sheet = .info } label: { RemoteSignalBadge() }
                    .frame(minWidth: 44, minHeight: 44)
                    .disabled(c.currentID == nil)
            }
            .buttonStyle(.borderless)
        }
        .padding(.horizontal, 14)
        .padding(.vertical, 8)
        .background(.bar)
    }

    func barButton(_ label: String, _ icon: String, tint: Color? = nil, _ action: @escaping () -> Void) -> some View {
        Button(action: action) {
            Image(systemName: icon).font(.title3).foregroundStyle(tint ?? .accentColor)
                .frame(minWidth: 44, minHeight: 44)
        }
        .accessibilityLabel(label)
    }

    @ViewBuilder var nowInfo: some View {
        if let ch = c.current {
            let s = c.status
            VStack(alignment: .leading, spacing: 3) {
                Text(ch.number > 0 ? "\(ch.number). \(ch.name)" : ch.name).font(.headline).lineLimit(1)
                if let now = s.now {
                    TimelineView(.periodic(from: .now, by: 30)) { ctx in
                        HStack(spacing: 6) {
                            Text(now).lineLimit(1)
                            if let a = s.nowStart, let b = s.nowEnd, b > a {
                                let t = ctx.date.timeIntervalSince1970
                                ProgressView(value: min(max((t - a) / (b - a), 0), 1)).frame(width: 50)
                                Text(trf("%d min left", max(0, Int((b - t) / 60)))).foregroundStyle(.secondary).fixedSize()
                            }
                        }
                        .font(.callout)
                    }
                }
                if let next = s.next {
                    Text("\(tr("Next")): \(timeOf(s.nextStart)) \(next)").font(.caption).foregroundStyle(.secondary).lineLimit(1)
                }
            }
            .accessibilityElement(children: .combine)
        } else {
            Text(c.channels.isEmpty ? tr("No channels yet") : tr("Channels")).font(.headline)
        }
    }

    func timeOf(_ t: Double?) -> String {
        guard let t else { return "" }
        let f = DateFormatter(); f.dateFormat = "HH:mm"
        return f.string(from: Date(timeIntervalSince1970: t))
    }
}

/// Mac: SignalBadge
struct RemoteSignalBadge: View {
    @EnvironmentObject var c: Client
    var body: some View {
        let s = c.status
        let active = c.currentID != nil && s.hasSignal == true
        let cnr = s.cnr ?? 0
        let bars = !active ? 0 : cnr >= 24 ? 4 : cnr >= 20 ? 3 : cnr >= 16 ? 2 : 1
        HStack(spacing: 4) {
            Image(systemName: "cellularbars", variableValue: Double(bars) / 4)
                .foregroundStyle(bars >= 3 ? .green : bars == 2 ? .yellow : bars == 1 ? .orange : .secondary)
            if active { Text(String(format: "%.0f dB", cnr)).font(.caption).monospacedDigit().foregroundStyle(.secondary) }
        }
        .accessibilityElement(children: .ignore)
        .accessibilityLabel(tr("Signal"))
        .accessibilityValue(active ? trf("Signal %@ dB, errors %d %%", String(format: "%.0f", cnr), s.errors ?? 0)
                            : c.currentID == nil ? tr("Off") : (c.state.signal?.verdict ?? tr("No signal")))
        .accessibilityHint(tr("Channel info"))
    }
}

/// Mac: ChannelListView
struct RemoteChannelList: View {
    @EnvironmentObject var c: Client
    @AppStorage("channelFilter") private var filter: RemoteFilter = .all
    @State private var search = ""
    @State private var rename: RemoteChannel?
    @State private var newName = ""

    var visible: [RemoteChannel] {
        c.channels.filter { ch in
            switch filter {
            case .all: break
            case .tv: if ch.radio { return false }
            case .radio: if !ch.radio { return false }
            case .favorites: if !ch.isFavorite { return false }
            }
            return search.isEmpty || ch.name.localizedCaseInsensitiveContains(search)
        }
    }

    var body: some View {
        List {
            Section {
                Picker(tr("Channels"), selection: $filter) {
                    ForEach(RemoteFilter.allCases) { Text($0.label).tag($0) }
                }
                .pickerStyle(.segmented)
                .listRowSeparator(.hidden)
                TextField(tr("Search channels"), text: $search)
                    .textInputAutocapitalization(.never).autocorrectionDisabled()
                    .submitLabel(.search)
            }
            Section {
                if c.channels.isEmpty && !c.message.isEmpty { Text(c.message) }
                ForEach(visible) { ch in
                    Button { c.play(ch) } label: { RemoteChannelRow(channel: ch, playing: ch.id == c.currentID) }
                        .accessibilityLabel(ch.rowLabel)
                        .accessibilityAddTraits(ch.id == c.currentID ? .isSelected : [])
                        .contextMenu { menu(for: ch) }
                        .swipeActions(edge: .trailing) {
                            Button(role: .destructive) { act("/api/channel/delete", ch) } label: { Label(tr("Delete"), systemImage: "trash") }
                            Button { rename = ch; newName = ch.name } label: { Label(tr("Rename"), systemImage: "pencil") }
                        }
                        .swipeActions(edge: .leading) {
                            Button { act("/api/channel/favorite", ch) } label: {
                                Label(ch.isFavorite ? tr("Remove from favorites") : tr("Add to favorites"), systemImage: ch.isFavorite ? "star.slash" : "star")
                            }.tint(.yellow)
                        }
                        .accessibilityAction(named: ch.isFavorite ? tr("Remove from favorites") : tr("Add to favorites")) { act("/api/channel/favorite", ch) }
                        .accessibilityAction(named: tr("Rename")) { rename = ch; newName = ch.name }
                        .accessibilityAction(named: tr("Move up")) { move(ch, -1) }
                        .accessibilityAction(named: tr("Move down")) { move(ch, 1) }
                        .accessibilityAction(named: tr("Delete")) { act("/api/channel/delete", ch) }
                }
            }
        }
        .listStyle(.plain)
        .refreshable { await c.loadChannels() }
        .alert(tr("Rename"), isPresented: Binding(get: { rename != nil }, set: { if !$0 { rename = nil } })) {
            TextField(tr("Name"), text: $newName)
            Button(tr("Save")) {
                if let r = rename { c.call("/api/channel/rename", ["id": r.id, "name": newName]); reload() }
                rename = nil
            }
            Button(tr("Cancel"), role: .cancel) { rename = nil }
        }
    }

    @ViewBuilder func menu(for ch: RemoteChannel) -> some View {
        Button { c.play(ch) } label: { Label(tr("Watch"), systemImage: "play") }
        Button { act("/api/channel/favorite", ch) } label: {
            Label(ch.isFavorite ? tr("Remove from favorites") : tr("Add to favorites"), systemImage: ch.isFavorite ? "star.slash" : "star")
        }
        Button { rename = ch; newName = ch.name } label: { Label(tr("Rename"), systemImage: "pencil") }
        Divider()
        Button { move(ch, -1) } label: { Label(tr("Move up"), systemImage: "arrow.up") }
        Button { move(ch, 1) } label: { Label(tr("Move down"), systemImage: "arrow.down") }
        Divider()
        Button(role: .destructive) { act("/api/channel/delete", ch) } label: { Label(tr("Delete"), systemImage: "trash") }
    }

    func act(_ path: String, _ ch: RemoteChannel) { c.call(path, ["id": ch.id]); reload() }
    func move(_ ch: RemoteChannel, _ d: Int) { c.call("/api/channel/move", ["id": ch.id, "delta": "\(d)"]); reload() }
    func reload() { Task { try? await Task.sleep(nanoseconds: 500_000_000); await c.loadChannels() } }
}

/// Mac: ChannelRow
struct RemoteChannelRow: View {
    let channel: RemoteChannel
    let playing: Bool

    var body: some View {
        HStack(spacing: 10) {
            Text("\(channel.number)")
                .font(.system(.body, design: .rounded).monospacedDigit())
                .foregroundStyle(.secondary)
                .frame(minWidth: 28, alignment: .trailing)
            VStack(alignment: .leading, spacing: 2) {
                HStack(spacing: 4) {
                    Text(channel.name).lineLimit(1).foregroundStyle(channel.weak ? .secondary : .primary)
                    if channel.isFavorite { Image(systemName: "star.fill").foregroundStyle(.yellow).imageScale(.small) }
                    if channel.radio { Image(systemName: "radio").imageScale(.small).foregroundStyle(.secondary) }
                    if channel.scrambled { Image(systemName: "lock.fill").imageScale(.small).foregroundStyle(.secondary) }
                }
                if let now = channel.now, !now.isEmpty {
                    Text(now).font(.caption).foregroundStyle(.secondary).lineLimit(1)
                }
            }
            Spacer()
            if playing { Image(systemName: "play.fill").foregroundStyle(Color.accentColor) }
        }
        .contentShape(Rectangle())
        .padding(.vertical, 2)
    }
}

/// signal details (Mac: Info window, signal part)
struct ChannelInfoView: View {
    @EnvironmentObject var c: Client
    var body: some View {
        let s = c.status
        let sig = c.state.signal
        List {
            if let ch = c.current {
                Section(tr("Channel")) {
                    Text(ch.number > 0 ? "\(ch.number). \(ch.name)" : ch.name)
                    if let now = s.now { LabeledContent(tr("Now"), value: now) }
                    if let t = s.nowText, !t.isEmpty { Text(t).font(.callout).foregroundStyle(.secondary) }
                    if let next = s.next { LabeledContent(tr("Next"), value: next) }
                }
                let tracks = c.state.audioTracks ?? []
                if tracks.count > 1 {
                    Section(tr("Audio track")) {
                        Picker(tr("Audio track"), selection: Binding(get: { c.state.audio ?? 0 }, set: { c.selectAudio($0) })) {
                            ForEach(tracks.indices, id: \.self) { i in Text(tracks[i]).tag(i) }
                        }
                        .pickerStyle(.inline)
                        .labelsHidden()
                    }
                }
            }
            Section(tr("Signal")) {
                if s.hasSignal == true {
                    LabeledContent(tr("Quality"), value: String(format: "%.1f dB", s.cnr ?? 0))
                    LabeledContent(tr("Errors"), value: "\(s.errors ?? 0) %")
                    if let v = sig?.verdict { LabeledContent(tr("State"), value: v) }
                    if let m = sig?.modulation, !m.isEmpty {
                        LabeledContent(tr("Modulation"), value: "\(m) \(sig?.codeRate ?? "") \(sig?.fft ?? "") GI \(sig?.guard_ ?? "")")
                    }
                    if let mhz = sig?.mhz, mhz > 0 { LabeledContent(tr("Frequency"), value: String(format: "%.1f MHz", mhz)) }
                } else {
                    Text(sig?.verdict ?? tr("No signal"))
                }
            }
        }
        .navigationTitle(tr("Channel info"))
    }
}
