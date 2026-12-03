import SwiftUI
import AVKit
import AVFoundation

@main
struct RTLTVRemoteApp: App {
    @StateObject private var client = Client()
    init() {
        try? AVAudioSession.sharedInstance().setCategory(.playback, mode: .moviePlayback)
    }
    var body: some Scene {
        WindowGroup {
            RootView().environmentObject(client)
                .onAppear { client.startBrowsing() }
        }
    }
}

struct RootView: View {
    @EnvironmentObject var c: Client
    var body: some View {
        if c.base == nil {
            NavigationStack { ServerView() }
        } else {
            TabView {
                NavigationStack { ChannelsView() }.tabItem { Label(tr("Channels"), systemImage: "tv") }
                NavigationStack { GuideView() }.tabItem { Label(tr("TV guide"), systemImage: "calendar") }
                NavigationStack { ScanRemoteView() }.tabItem { Label(tr("Scan"), systemImage: "magnifyingglass") }
                NavigationStack { ReceiverView() }.tabItem { Label(tr("Receiver"), systemImage: "antenna.radiowaves.left.and.right") }
            }
        }
    }
}

/// Finds the Mac by Bonjour; an address can also be typed (e.g. over a VPN).
struct ServerView: View {
    @EnvironmentObject var c: Client
    @State private var address = UserDefaults.standard.string(forKey: "lastAddress") ?? ""
    var body: some View {
        List {
            Section {
                if c.servers.isEmpty {
                    HStack { ProgressView(); Text(tr("Searching for the Mac with RTL TV…")) }
                        .accessibilityElement(children: .combine)
                }
                ForEach(c.servers) { s in
                    Button(s.name) { c.connect(s) }
                }
            } header: { Text(tr("Servers")) } footer: {
                Text(tr("On the Mac open RTL TV, Settings, Receiver, and turn on “Allow watching on iPhone”."))
            }
            Section(tr("Other server")) {
                TextField(tr("Address (e.g. 192.168.1.20)"), text: $address)
                    .keyboardType(.URL).textInputAutocapitalization(.never).autocorrectionDisabled()
                    .onSubmit { c.connect(address: address) }
                Button(tr("Connect")) { c.connect(address: address) }.disabled(address.isEmpty)
            }
            if !c.message.isEmpty { Section { Text(c.message) } }
        }
        .navigationTitle("RTL TV")
    }
}

struct ChannelsView: View {
    @EnvironmentObject var c: Client
    @State private var showPlayer = false
    @State private var rename: RemoteChannel?
    @State private var newName = ""

    private func move(_ ch: RemoteChannel, _ d: Int) {
        c.call("/api/channel/move", ["id": ch.id, "delta": "\(d)"])
        Task { try? await Task.sleep(nanoseconds: 500_000_000); await c.loadChannels() }
    }
    var body: some View {
        List {
            if !c.message.isEmpty && c.playURL == nil { Section { Text(c.message) } }
            ForEach(c.channels) { ch in
                Button {
                    c.play(ch)
                    showPlayer = true
                } label: {
                    HStack {
                        Text(ch.label).foregroundStyle(ch.weak ? .secondary : .primary)
                        Spacer()
                        if ch.id == c.currentID { Image(systemName: "play.fill").accessibilityHidden(true) }
                    }
                }
                .accessibilityAddTraits(ch.id == c.currentID ? .isSelected : [])
                .swipeActions(edge: .trailing) {
                    Button(role: .destructive) { c.call("/api/channel/delete", ["id": ch.id]); Task { try? await Task.sleep(nanoseconds: 500_000_000); await c.loadChannels() } } label: { Label(tr("Delete"), systemImage: "trash") }
                    Button { rename = ch; newName = ch.name } label: { Label(tr("Rename"), systemImage: "pencil") }
                }
                .accessibilityAction(named: tr("Rename")) { rename = ch; newName = ch.name }
                .accessibilityAction(named: tr("Move up")) { move(ch, -1) }
                .accessibilityAction(named: tr("Move down")) { move(ch, 1) }
                .accessibilityAction(named: tr("Delete")) { c.call("/api/channel/delete", ["id": ch.id]); Task { try? await Task.sleep(nanoseconds: 500_000_000); await c.loadChannels() } }
            }
        }
        .alert(tr("Rename"), isPresented: Binding(get: { rename != nil }, set: { if !$0 { rename = nil } })) {
            TextField(tr("Name"), text: $newName)
            Button(tr("Save")) {
                if let r = rename { c.call("/api/channel/rename", ["id": r.id, "name": newName]); Task { try? await Task.sleep(nanoseconds: 500_000_000); await c.loadChannels() } }
                rename = nil
            }
            Button(tr("Cancel"), role: .cancel) { rename = nil }
        }
        .navigationTitle(c.serverName.isEmpty ? tr("Channels") : c.serverName)
        .toolbar {
            ToolbarItem(placement: .topBarLeading) { Button(tr("Disconnect")) { c.disconnect() } }
            ToolbarItem(placement: .topBarTrailing) { Button(tr("Refresh")) { Task { await c.loadChannels() } } }
        }
        .refreshable { await c.loadChannels() }
        .navigationDestination(isPresented: $showPlayer) { PlayerScreen() }
    }
}

struct PlayerScreen: View {
    @EnvironmentObject var c: Client
    @State private var player = AVPlayer()
    var body: some View {
        VStack(spacing: 12) {
            ZStack {
                PlayerView(player: player).aspectRatio(16 / 9, contentMode: .fit).background(.black)
                if c.playURL == nil {
                    VStack(spacing: 8) {
                        if c.busy { ProgressView().tint(.white) }
                        Text(c.message).foregroundStyle(.white).multilineTextAlignment(.center).padding()
                    }
                    .accessibilityElement(children: .combine)
                }
            }
            info
            HStack(spacing: 30) {
                Button { c.step(-1) } label: { Label(tr("Previous channel"), systemImage: "chevron.up") }
                Button { c.step(1) } label: { Label(tr("Next channel"), systemImage: "chevron.down") }
            }
            .buttonStyle(.bordered)
            .labelStyle(.titleAndIcon)
            Spacer()
        }
        .padding(.horizontal)
        .navigationTitle(c.current?.name ?? "")
        .navigationBarTitleDisplayMode(.inline)
        .onChange(of: c.playURL) { _, u in load(u) }
        .onAppear { load(c.playURL) }
        .onDisappear { player.pause() }
    }

    private func load(_ u: URL?) {
        guard let u else { player.replaceCurrentItem(with: nil); return }
        let item = AVPlayerItem(url: u)
        item.preferredForwardBufferDuration = 4
        player.replaceCurrentItem(with: item)
        player.automaticallyWaitsToMinimizeStalling = true
        player.play()
    }

    private var info: some View {
        let s = c.status
        return VStack(alignment: .leading, spacing: 6) {
            if let n = s.now { Text("\(tr("Now")): \(n)").font(.headline) }
            if let x = s.next { Text("\(tr("Next")): \(x)").foregroundStyle(.secondary) }
            if s.hasSignal == true, let cnr = s.cnr {
                Text(trf("Signal %@ dB, errors %d %%", String(format: "%.0f", cnr), s.errors ?? 0))
                    .font(.caption).foregroundStyle(.secondary)
            }
        }
        .frame(maxWidth: .infinity, alignment: .leading)
        .accessibilityElement(children: .combine)
    }
}

/// AVPlayerViewController: system controls, VoiceOver, AirPlay, picture in picture.
struct PlayerView: UIViewControllerRepresentable {
    let player: AVPlayer
    func makeUIViewController(context: Context) -> AVPlayerViewController {
        let v = AVPlayerViewController()
        v.player = player
        v.allowsPictureInPicturePlayback = true
        v.canStartPictureInPictureAutomaticallyFromInline = true
        return v
    }
    func updateUIViewController(_ v: AVPlayerViewController, context: Context) { v.player = player }
}
