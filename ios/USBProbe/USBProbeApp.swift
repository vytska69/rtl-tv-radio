import SwiftUI
import UIKit

/// Test tool: does this iPhone let an app see / open an RTL-SDR dongle plugged into its USB-C port?
@main
struct USBProbeApp: App {
    var body: some Scene { WindowGroup { ProbeView() } }
}

struct ProbeView: View {
    @State private var report = ""
    @State private var verdict = ""
    @Environment(\.scenePhase) private var phase

    var body: some View {
        NavigationStack {
            ScrollView {
                VStack(alignment: .leading, spacing: 16) {
                    Text("Prijunkite RTL-SDR prie iPhone USB-C lizdo ir paspauskite „Tikrinti“.")
                    Button("Tikrinti") { run() }
                        .buttonStyle(.borderedProminent)
                    if !verdict.isEmpty {
                        Text(verdict).font(.headline)
                    }
                    if !report.isEmpty {
                        Text(report).font(.system(.footnote, design: .monospaced)).textSelection(.enabled)
                            .accessibilityLabel("Išsami ataskaita: " + report)
                        Button("Kopijuoti ataskaitą") { UIPasteboard.general.string = verdict + "\n\n" + report }
                    }
                }
                .padding()
                .frame(maxWidth: .infinity, alignment: .leading)
            }
            .navigationTitle("USB testas")
        }
        .onChange(of: phase) { _, p in if p == .active { run() } }
    }

    private func run() {
        var buf = [CChar](repeating: 0, count: 8192)
        let r = usb_probe(&buf, Int32(buf.count))
        report = String(cString: buf)
        switch r {
        case 2: verdict = "USB įrenginys ATIDAROMAS. Tiesioginė tvarkyklė iPhone'e gali būti įmanoma!"
        case 1: verdict = "Dongle matomas, bet iOS neleidžia programai jo atidaryti."
        default:
            if report.contains("Registry readable: no") { verdict = "iOS neleidžia programai matyti USB įrenginių." }
            else if report.contains("IOUSBHostDevice: 0 found") { verdict = "USB įrenginių nerasta. Ar dongle prijungtas?" }
            else { verdict = "iPhone mato USB įrenginį, bet neleidžia programai jo atidaryti." }
        }
        UIAccessibility.post(notification: .announcement, argument: verdict)
    }
}
