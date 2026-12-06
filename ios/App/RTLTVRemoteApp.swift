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
        NavigationStack {
            if c.base == nil { ServerView() } else { MainView() }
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
