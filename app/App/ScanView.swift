import SwiftUI
import AppKit

struct ScanView: View {
    @EnvironmentObject var engine: TVEngine
    @Environment(\.dismiss) private var dismiss
    @State private var tab = 0

    var body: some View {
        VStack(spacing: 0) {
            Picker(tr("Channel scan"), selection: $tab) {
                Text(tr("Automatic")).tag(0)
                Text(tr("Manual")).tag(1)
            }
            .pickerStyle(.menu)
            .labelsHidden()
            .padding()
            .disabled(engine.scanning)

            if tab == 0 { AutoScanView() } else { ManualScanView() }

            HStack {
                Spacer()
                Button(tr("Close")) {
                    engine.speakSignal = false
                    if engine.scanning { engine.cancelScan() }
                    if engine.currentID == nil || !engine.channels.contains(where: { $0.id == engine.currentID }) {
                        if let first = engine.channels.first { engine.play(first) } else { engine.stopPlayback() }
                    }
                    dismiss()
                }
                .keyboardShortcut(.cancelAction)
            }
            .padding()
        }
        .frame(width: 720, height: 760)
    }
}

struct AutoScanView: View {
    @EnvironmentObject var engine: TVEngine
    @AppStorage("scanRegion") private var region: ScanRegion = .europe
    @AppStorage("scanVHF") private var vhf = false
    @AppStorage("scanUHF") private var uhf = true
    @AppStorage("scanKeep") private var keep = false
    @AppStorage("scanFrom") private var from = 474.0
    @AppStorage("scanTo") private var to = 858.0
    @AppStorage("scanStep") private var step = 8.0
    @AppStorage("scanBW") private var bw = 8

    var body: some View {
        VStack(alignment: .leading, spacing: 12) {
            Form {
                Picker(tr("Region"), selection: $region) {
                    ForEach(ScanRegion.allCases) { Text($0.label).tag($0) }
                }
                if region == .custom {
                    HStack {
                        TextField(tr("From (MHz)"), value: $from, format: .number)
                        TextField(tr("To (MHz)"), value: $to, format: .number)
                        TextField(tr("Step (MHz)"), value: $step, format: .number)
                    }
                    Picker(tr("Bandwidth"), selection: $bw) {
                        Text("6 MHz").tag(6); Text("7 MHz").tag(7); Text("8 MHz").tag(8)
                    }
                } else {
                    Toggle(region == .europe ? tr("UHF (channels 21–69)") : tr("UHF (channels 28–51)"), isOn: $uhf)
                    Toggle(region == .europe ? tr("VHF band III (channels 5–12)") : tr("VHF (channels 6–12)"), isOn: $vhf)
                }
                Toggle(tr("Keep channels on frequencies that are not found"), isOn: $keep)
            }
            .disabled(engine.scanning)

            HStack {
                if engine.scanning {
                    Button(tr("Stop")) { engine.cancelScan() }
                } else {
                    Button(tr("Start scan")) {
                        engine.autoScan(plan: scanPlan(region: region, vhf: vhf, uhf: uhf, from: from, to: to, step: step, bwMHz: bw),
                                        keepOthers: keep)
                    }
                    .keyboardShortcut(.defaultAction)
                    .disabled(engine.deviceState != .ready)
                }
                ProgressView(value: engine.scanProgress)
                    .accessibilityLabel(tr("Channel scan"))
                    .accessibilityValue("\(Int(engine.scanProgress * 100)) %")
            }

            List(engine.scanLog.indices, id: \.self) { i in
                Text(engine.scanLog[i]).textSelection(.enabled)
            }
            .frame(minHeight: 200)
            .accessibilityLabel(tr("Channel scan"))
        }
        .padding(.horizontal)
        .onChange(of: engine.scanLog.count) { _, _ in
            if let last = engine.scanLog.last { engine.say(last) }
        }
    }
}

struct ManualScanView: View {
    @EnvironmentObject var engine: TVEngine
    @AppStorage("scanRegion") private var region: ScanRegion = .europe
    @AppStorage("tunerBand") private var band = "uhf"
    @AppStorage("manualFreq") private var freq = 474.0
    @AppStorage("manualBW") private var bw = 8
    @State private var speak = false
    @State private var speakResults = false
    @FocusState private var tunerFocused: Bool

    var plan: [ScanStep] {
        let r: ScanRegion = region == .custom ? .europe : region
        return scanPlan(region: r, vhf: band == "vhf", uhf: band == "uhf", from: 0, to: 0, step: 0, bwMHz: 8)
    }

    var step: ScanStep? { engine.tunerPlan.indices.contains(engine.tunerIndex) ? engine.tunerPlan[engine.tunerIndex] : nil }

    var body: some View {
        VStack(alignment: .leading, spacing: 10) {
            HStack {
                Picker(tr("Band"), selection: $band) {
                    Text("UHF").tag("uhf")
                    Text("VHF").tag("vhf")
                }
                .pickerStyle(.menu)
                .fixedSize()
                Spacer()
                Toggle(tr("Speak results"), isOn: $speakResults)
                    .onChange(of: speakResults) { _, v in engine.tunerSpeak = v }
            }

            // Dial
            HStack(spacing: 14) {
                Button { engine.tunerSeek(-1) } label: { Image(systemName: "backward.end.alt.fill").font(.title2) }
                    .keyboardShortcut(.leftArrow, modifiers: [.command, .option])
                    .help(tr("Seek down")).accessibilityLabel(tr("Seek down"))
                Button { engine.tunerStep(-1) } label: { Image(systemName: "chevron.left").font(.title2) }
                    .keyboardShortcut(.leftArrow, modifiers: .command)
                    .help(tr("Previous frequency")).accessibilityLabel(tr("Previous frequency"))

                VStack(spacing: 2) {
                    if let st = step {
                        Text(st.label.contains(".") ? " " : trf("Channel %@", st.label)).font(.headline).foregroundStyle(.secondary)
                        Text(String(format: "%.1f MHz", Double(st.freq) / 1e6))
                            .font(.system(size: 40, weight: .semibold, design: .rounded).monospacedDigit())
                    }
                    if engine.tunerSeeking { ProgressView().controlSize(.small) }
                }
                .frame(maxWidth: .infinity)
                .padding(.vertical, 6)
                .background(.quaternary.opacity(0.4), in: RoundedRectangle(cornerRadius: 12))
                .focusable()
                .focused($tunerFocused)
                .onKeyPress { press in
                    switch press.key {
                    case .leftArrow: press.modifiers.contains(.option) ? engine.tunerSeek(-1) : engine.tunerStep(-1); return .handled
                    case .rightArrow: press.modifiers.contains(.option) ? engine.tunerSeek(1) : engine.tunerStep(1); return .handled
                    case .upArrow: engine.tunerSeek(1); return .handled
                    case .downArrow: engine.tunerSeek(-1); return .handled
                    default: return .ignored
                    }
                }
                .accessibilityElement(children: .ignore)
                .accessibilityLabel(tr("Tuner"))
                .accessibilityValue(step.map { (st: ScanStep) -> String in
                    (st.label.contains(".") ? "" : trf("Channel %@", st.label) + ", ") + String(format: "%.1f MHz", Double(st.freq) / 1e6)
                } ?? "")
                .accessibilityHint(tr("Left and right arrows change the frequency, with Option they seek."))
                .accessibilityAdjustableAction { dir in
                    switch dir {
                    case .increment: engine.tunerStep(1)
                    case .decrement: engine.tunerStep(-1)
                    @unknown default: break
                    }
                }

                Button { engine.tunerStep(1) } label: { Image(systemName: "chevron.right").font(.title2) }
                    .keyboardShortcut(.rightArrow, modifiers: .command)
                    .help(tr("Next frequency")).accessibilityLabel(tr("Next frequency"))
                Button { engine.tunerSeek(1) } label: { Image(systemName: "forward.end.alt.fill").font(.title2) }
                    .keyboardShortcut(.rightArrow, modifiers: [.command, .option])
                    .help(tr("Seek up")).accessibilityLabel(tr("Seek up"))
            }
            .buttonStyle(.borderless)
            .disabled(engine.deviceState != .ready)

            Text(tr("⌘← ⌘→ change the frequency, ⌥⌘← ⌥⌘→ seek the next broadcast."))
                .font(.caption).foregroundStyle(.secondary)

            SignalMeter(signal: engine.signal)

            HStack(alignment: .top, spacing: 12) {
                VideoView(layer: engine.sink.previewLayer, label: tr("Preview"))
                    .frame(width: 256, height: 144)
                    .clipShape(RoundedRectangle(cornerRadius: 8))
                VStack(alignment: .leading, spacing: 6) {
                    Text(engine.manualMessage).foregroundStyle(.secondary).fixedSize(horizontal: false, vertical: true)
                        .accessibilityAddTraits(.updatesFrequently)
                    List(engine.manualServices) { ch in
                        HStack {
                            Button {
                                engine.preview(ch)
                            } label: {
                                HStack {
                                    Image(systemName: engine.currentID == ch.id ? "speaker.wave.2.fill" : (ch.isRadio ? "radio" : "tv"))
                                        .frame(width: 18)
                                    Text(ch.name)
                                    if ch.scrambled { Image(systemName: "lock.fill").foregroundStyle(.secondary) }
                                }
                            }
                            .buttonStyle(.plain)
                            .accessibilityLabel("\(tr("Watch")) \(ch.name)")
                            Spacer()
                            Button(engine.isSaved(ch) ? tr("Saved") : tr("Save")) { engine.save(ch) }
                                .disabled(engine.isSaved(ch))
                                .accessibilityLabel(engine.isSaved(ch) ? "\(ch.name) \(tr("Saved"))" : "\(tr("Save")) \(ch.name)")
                        }
                    }
                    .frame(minHeight: 120)
                    HStack {
                        Spacer()
                        Button(tr("Save all")) { engine.manualServices.forEach { engine.save($0) } }
                            .disabled(engine.manualServices.isEmpty || engine.manualServices.allSatisfy { engine.isSaved($0) })
                    }
                }
            }

            Toggle(tr("Speak signal quality (for aiming the antenna)"), isOn: $speak)
                .onChange(of: speak) { _, v in engine.speakSignal = v }
            Toggle(tr("Aiming tone (higher pitch = better signal, double beep = picture works)"), isOn: $engine.aiming)

            DisclosureGroup(tr("Exact frequency")) {
                HStack {
                    TextField(tr("Frequency (MHz)"), value: $freq, format: .number.precision(.fractionLength(0...3)))
                        .frame(width: 120)
                    Picker(tr("Bandwidth"), selection: $bw) {
                        Text("6 MHz").tag(6); Text("7 MHz").tag(7); Text("8 MHz").tag(8)
                    }
                    .pickerStyle(.menu)
                    .fixedSize()
                    Button(tr("Tune")) { engine.tunerExact(freqMHz: freq, bwMHz: bw) }
                }
            }
        }
        .padding(.horizontal)
        .onAppear {
            engine.setTunerPlan(plan)
            speakResults = engine.tunerSpeak
            tunerFocused = true
        }
        .onChange(of: band) { _, _ in engine.setTunerPlan(plan); engine.tunerGo(engine.tunerIndex) }
        .onDisappear { engine.speakSignal = false; engine.aiming = false; engine.tunerStop() }
    }
}

struct ReportView: View {
    @EnvironmentObject var engine: TVEngine
    @Environment(\.dismiss) private var dismiss

    var body: some View {
        VStack(alignment: .leading, spacing: 10) {
            Text(tr("Device report")).font(.title2.bold())
            Text(tr("The report has been copied to the clipboard. Paste it into an e-mail or a GitHub issue so support for your receiver can be added."))
                .foregroundStyle(.secondary)
            ScrollView {
                Text(engine.deviceReport)
                    .font(.system(.caption, design: .monospaced))
                    .textSelection(.enabled)
                    .frame(maxWidth: .infinity, alignment: .leading)
            }
            .background(.quaternary.opacity(0.3))
            HStack {
                Button(tr("Copy again")) {
                    NSPasteboard.general.clearContents()
                    NSPasteboard.general.setString(engine.deviceReport, forType: .string)
                }
                Button(tr("Save…")) {
                    let p = NSSavePanel()
                    p.nameFieldStringValue = "rtltv-device-report.txt"
                    if p.runModal() == .OK, let u = p.url { try? engine.deviceReport.write(to: u, atomically: true, encoding: .utf8) }
                }
                Spacer()
                Button(tr("Close")) { dismiss() }.keyboardShortcut(.cancelAction)
            }
        }
        .padding(20)
        .frame(width: 720, height: 560)
    }
}

struct SignalMeter: View {
    let signal: SignalInfo

    var body: some View {
        HStack(spacing: 18) {
            metric(tr("Quality"), signal.hasSignal ? String(format: "%.1f dB", signal.cnr) : "–")
            metric(tr("Errors"), signal.hasSignal ? "\(signal.errorPercent) %" : "–")
            metric(tr("Strength"), signal.hasSignal ? "\(signal.strength) %" : "–")
            VStack(alignment: .leading) {
                Text(signal.verdict).font(.title3.bold()).foregroundStyle(color)
                if signal.hasSignal {
                    Text("\(signal.modulation) \(signal.codeRate) \(signal.fft) GI \(signal.guard_)")
                        .font(.caption).foregroundStyle(.secondary)
                }
            }
        }
        .padding(12)
        .frame(maxWidth: .infinity, alignment: .leading)
        .background(.quaternary.opacity(0.5), in: RoundedRectangle(cornerRadius: 10))
        .accessibilityElement(children: .combine)
    }

    var color: Color {
        switch signal.bars {
        case 3, 4: return .green
        case 2: return .yellow
        case 1: return .orange
        default: return .secondary
        }
    }

    func metric(_ title: String, _ value: String) -> some View {
        VStack(alignment: .leading) {
            Text(title).font(.caption).foregroundStyle(.secondary)
            Text(value).font(.title2.monospacedDigit())
        }
    }
}
