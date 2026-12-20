import SwiftUI
import AppKit

final class AppDelegate: NSObject, NSApplicationDelegate {
    func applicationShouldTerminateAfterLastWindowClosed(_ sender: NSApplication) -> Bool { true }
}

@main
struct RTLTVApp: App {
    @NSApplicationDelegateAdaptor(AppDelegate.self) var appDelegate
    @StateObject private var engine = TVEngine()

    var body: some Scene {
        Window(tr("RTL TV"), id: "main") {
            ContentView()
                .environmentObject(engine)
                .frame(minWidth: 900, minHeight: 560)
                .onAppear { engine.start() }
        }
        .commands { TVCommands(engine: engine) }

        Window(tr("TV Guide"), id: "epg") {
            EPGView().environmentObject(engine)
        }
        .defaultSize(width: 1050, height: 700)

        Settings {
            SettingsView().environmentObject(engine)
        }
    }
}

struct TVCommands: Commands {
    @ObservedObject var engine: TVEngine
    @Environment(\.openWindow) private var openWindow

    var body: some Commands {
        CommandMenu(tr("Channel")) {
            Button(tr("Next channel")) { engine.next() }
                .keyboardShortcut(.downArrow, modifiers: .command)
            Button(tr("Previous channel")) { engine.previous() }
                .keyboardShortcut(.upArrow, modifiers: .command)
            Divider()
            Button(tr("TV guide")) { openWindow(id: "epg") }
                .keyboardShortcut("g", modifiers: .command)
            Button(tr("Channel info")) { engine.showInfo = true }
                .keyboardShortcut("i", modifiers: .command)
                .disabled(engine.currentID == nil)
            Button(engine.aiming ? tr("Stop aiming tone") : tr("Aiming tone")) { engine.aiming.toggle() }
                .keyboardShortcut("t", modifiers: .command)
            Divider()
            Button(engine.boosting ? tr("Stop signal boost") : tr("Boost signal")) {
                if engine.boosting { engine.cancelBoost() } else { engine.boostSignal() }
            }
                .keyboardShortcut("b", modifiers: .command)
                .disabled(engine.currentID == nil)
            Button(tr("Remove signal boost")) { engine.resetBoost() }
                .disabled(engine.current.map { !engine.boostedFreqs.contains($0.freq) } ?? true)
            Divider()
            Button(tr("Scan for channels")) { engine.showScan = true }
                .keyboardShortcut("k", modifiers: .command)
            Divider()
            Button(tr("Read text on screen")) { engine.readScreenText() }
                .keyboardShortcut("e", modifiers: .command)
            Toggle(tr("Read screen text automatically"), isOn: $engine.autoReadText)
                .keyboardShortcut("e", modifiers: [.command, .option])
        }
        CommandMenu(tr("Playback")) {
            Button(engine.recordingURL == nil ? tr("Record") : tr("Stop recording")) { engine.toggleRecording() }
                .keyboardShortcut("r", modifiers: .command)
                .disabled(engine.currentID == nil)
            Divider()
            Button(engine.muted ? tr("Unmute") : tr("Mute")) { engine.muted.toggle() }
                .keyboardShortcut("m", modifiers: [.command, .option])
            Button(tr("Volume up")) { engine.volumeStep(0.1) }
                .keyboardShortcut(.upArrow, modifiers: [.command, .option])
            Button(tr("Volume down")) { engine.volumeStep(-0.1) }
                .keyboardShortcut(.downArrow, modifiers: [.command, .option])
            Divider()
            Menu(tr("Audio track")) {
                ForEach(engine.tracks.filter { $0.kind == 2 }) { t in
                    Button((t.index == engine.audioIndex ? "✓ " : "") + t.label) { engine.selectAudio(t.index) }
                }
            }
            Menu(tr("Subtitles")) {
                Button((engine.subtitleIndex < 0 ? "✓ " : "") + tr("Off")) { engine.selectSubtitle(-1) }
                ForEach(engine.tracks.filter { $0.kind == 3 }) { t in
                    Button((t.index == engine.subtitleIndex ? "✓ " : "") + t.label) { engine.selectSubtitle(t.index) }
                }
            }
        }
    }
}
