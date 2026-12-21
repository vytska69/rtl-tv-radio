import SwiftUI
import AppKit

final class AppDelegate: NSObject, NSApplicationDelegate {
    func applicationShouldTerminateAfterLastWindowClosed(_ sender: NSApplication) -> Bool { true }
}

@main
struct RadioApp: App {
    @NSApplicationDelegateAdaptor(AppDelegate.self) var delegate
    @StateObject private var radio = RadioEngine()
    @StateObject private var nav = Nav()

    var body: some Scene {
        Window(tr("RTL Radio"), id: "main") {
            ContentView()
                .environmentObject(radio)
                .environmentObject(nav)
                .frame(minWidth: 900, minHeight: 600)
                .onAppear { radio.start() }
        }
        .commands { RadioCommands(r: radio, nav: nav) }
        Settings { SettingsView().environmentObject(radio).environmentObject(nav) }
    }
}

struct RadioCommands: Commands {
    @ObservedObject var r: RadioEngine
    @ObservedObject var nav: Nav
    var body: some Commands {
        CommandMenu(tr("Go")) {
            ForEach(Array(Tab.allCases.enumerated()), id: \.1) { i, t in
                Button(t.label) { nav.tab = t }.keyboardShortcut(KeyEquivalent(Character("\(i + 1)")), modifiers: [.command, .option])
            }
            Divider()
            Button(tr("Find anything")) { nav.palette = true }.keyboardShortcut("k", modifiers: .command)
            Button(tr("Spectrum analyser")) { nav.spectrum = true }.keyboardShortcut("y", modifiers: [.command, .option])
            Divider()
            ForEach(Activity.of(.decode)) { a in Button(a.title) { a.start(r, nav) } }
            Button(tr("Stop decoding")) { r.leaveDecoder() }.disabled(!r.mode.isDecoder)
        }
        CommandMenu(tr("Tuning")) {
            Button(tr("Step up")) { r.stepBy(1) }.keyboardShortcut(.rightArrow, modifiers: .command)
            Button(tr("Step down")) { r.stepBy(-1) }.keyboardShortcut(.leftArrow, modifiers: .command)
            Button(tr("Seek up")) { r.seek(1) }.keyboardShortcut(.rightArrow, modifiers: [.command, .option])
            Button(tr("Seek down")) { r.seek(-1) }.keyboardShortcut(.leftArrow, modifiers: [.command, .option])
            Divider()
            ForEach(Mode.allCases.filter { !$0.isDecoder }) { m in
                Button(m.label) { if r.mode.isDecoder { r.leaveDecoder() }; r.setMode(m); nav.tab = .nowPlaying }
                    .keyboardShortcut(KeyEquivalent(Character("\(m.rawValue + 1)")), modifiers: .command)
            }
            Divider()
            Button(tr("Announce status")) { r.say(r.statusText()) }.keyboardShortcut("i", modifiers: .command)
            Button(tr("Save to memories")) { r.saveMemory() }.keyboardShortcut("d", modifiers: .command)
            Button(r.recordingURL == nil ? tr("Record") : tr("Stop recording")) { r.toggleRecording() }.keyboardShortcut("r", modifiers: .command)
            Divider()
            Button(tr("Optimize gain")) { r.optimizeGain() }.keyboardShortcut("o", modifiers: [.command, .option])
            Button(tr("Maximum gain (49.6 dB)")) { r.setMaxGain() }.keyboardShortcut("g", modifiers: [.command, .option])
            Button(tr("Extra maximum (73.5 dB)")) { r.setExtraGain() }.keyboardShortcut("h", modifiers: [.command, .option])
            Button(tr("Gain") + " +") { r.gainStep(3.5) }.keyboardShortcut("=", modifiers: [.command, .option])
            Button(tr("Gain") + " −") { r.gainStep(-3.5) }.keyboardShortcut("-", modifiers: [.command, .option])
            Button(tr("Automatic gain")) { r.setAutoGain() }.keyboardShortcut("g", modifiers: [.command, .option, .shift])
            Divider()
            Button(r.muted ? tr("Unmute") : tr("Mute")) { r.muted.toggle() }.keyboardShortcut("m", modifiers: [.command, .option])
            Button(tr("Volume") + " +") { r.volume = min(1, r.volume + 0.1) }.keyboardShortcut(.upArrow, modifiers: [.command, .option])
            Button(tr("Volume") + " −") { r.volume = max(0, r.volume - 0.1) }.keyboardShortcut(.downArrow, modifiers: [.command, .option])
        }
    }
}
