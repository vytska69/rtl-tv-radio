import SwiftUI

struct EPGView: View {
    @EnvironmentObject var engine: TVEngine
    @State private var mode = 0
    @State private var channelID: String?
    @State private var dayOffset = 0
    @State private var selected: EPGEvent?

    var day: Date { Calendar.current.date(byAdding: .day, value: dayOffset, to: Date())! }

    var body: some View {
        NavigationSplitView {
            List(selection: $channelID) {
                ForEach(engine.channels) { ch in
                    Text("\(engine.number(of: ch)). \(ch.name)").tag(ch.id)
                }
            }
            .navigationSplitViewColumnWidth(min: 200, ideal: 240)
        } detail: {
            VStack(spacing: 0) {
                HStack {
                    Picker(tr("TV Guide"), selection: $mode) {
                        Text(tr("By channel")).tag(0)
                        Text(tr("Now on all channels")).tag(1)
                    }
                    .pickerStyle(.menu)
                    .labelsHidden()
                    .fixedSize()
                    if mode == 0 {
                        Picker(tr("Today"), selection: $dayOffset) {
                            ForEach(0..<8) { i in Text(dayLabel(i)).tag(i) }
                        }
                        .fixedSize()
                    }
                    Spacer()
                    if engine.epgGrabbing {
                        ProgressView(value: Double(engine.epgGrabProgress.0), total: Double(max(engine.epgGrabProgress.1, 1)))
                            .frame(width: 120)
                        Text(trf("Updating guide… %d of %d", engine.epgGrabProgress.0, engine.epgGrabProgress.1))
                            .foregroundStyle(.secondary)
                        Button(tr("Stop")) { engine.cancelLongTask() }
                    } else {
                        Button(tr("Update guide for all channels")) { engine.grabEPG() }
                            .disabled(engine.deviceState != .ready || engine.channels.isEmpty)
                    }
                }
                .padding(10)
                Divider()
                if mode == 0 { byChannel } else { nowAll }
            }
        }
        .navigationTitle(tr("TV Guide"))
        .frame(minWidth: 820, minHeight: 520)
        .onAppear { if channelID == nil { channelID = engine.currentID ?? engine.channels.first?.id } }
    }

    func dayLabel(_ i: Int) -> String {
        if i == 0 { return tr("Today") }
        if i == 1 { return tr("Tomorrow") }
        let d = Calendar.current.date(byAdding: .day, value: i, to: Date())!
        let f = DateFormatter()
        f.locale = Locale(identifier: L10n.isLithuanian ? "lt_LT" : "en_GB")
        f.dateFormat = "EEEE, MMM d"
        return f.string(from: d).capitalized
    }

    @ViewBuilder var byChannel: some View {
        if let ch = engine.channels.first(where: { $0.id == channelID }) {
            let list = engine.events(for: ch, on: day)
            if list.isEmpty {
                ContentUnavailableView(tr("No programme information"), systemImage: "calendar.badge.exclamationmark")
            } else {
                HSplitView {
                    List(list, selection: Binding(get: { selected?.id }, set: { id in selected = list.first { $0.id == id } })) { e in
                        EventRow(event: e).tag(e.id)
                    }
                    .frame(minWidth: 320)
                    EventDetail(event: selected ?? list.first(where: { $0.isOn(at: Date()) }) ?? list[0], channel: ch)
                        .frame(minWidth: 280)
                }
            }
        } else {
            ContentUnavailableView(tr("No programme information"), systemImage: "calendar")
        }
    }

    var nowAll: some View {
        List(engine.channels) { ch in
            let nn = engine.nowNext(ch)
            HStack(alignment: .top) {
                Text("\(engine.number(of: ch)). \(ch.name)").bold().frame(width: 170, alignment: .leading)
                VStack(alignment: .leading, spacing: 2) {
                    if let n = nn.now { Text("\(timeRange(n))  \(n.title)") } else { Text("–").foregroundStyle(.secondary) }
                    if let x = nn.next {
                        Text("\(x.start.formatted(date: .omitted, time: .shortened))  \(x.title)").foregroundStyle(.secondary)
                    }
                }
                Spacer()
                Button(tr("Watch")) { engine.play(ch) }
            }
            .accessibilityElement(children: .combine)
        }
    }
}

struct EventRow: View {
    let event: EPGEvent

    var body: some View {
        let live = event.isOn(at: Date())
        HStack(alignment: .firstTextBaseline, spacing: 10) {
            Text(timeRange(event)).monospacedDigit().foregroundStyle(live ? Color.accentColor : .secondary)
                .frame(width: 110, alignment: .leading)
            VStack(alignment: .leading, spacing: 2) {
                Text(event.title).fontWeight(live ? .semibold : .regular)
                if let g = genreName(event.content) { Text(g).font(.caption).foregroundStyle(.secondary) }
            }
        }
        .accessibilityElement(children: .ignore)
        .accessibilityLabel("\(timeRange(event)), \(event.title)\(live ? ", " + tr("Now") : "")\(genreName(event.content).map { ", " + $0 } ?? "")")
    }
}

struct EventDetail: View {
    @EnvironmentObject var engine: TVEngine
    let event: EPGEvent
    let channel: Channel

    var body: some View {
        ScrollView {
            VStack(alignment: .leading, spacing: 10) {
                Text(event.title).font(.title2.bold()).textSelection(.enabled)
                Text("\(event.start.formatted(date: .complete, time: .shortened)) – \(event.end.formatted(date: .omitted, time: .shortened)) (\(event.duration / 60) \(tr("minutes")))")
                    .foregroundStyle(.secondary)
                HStack {
                    if let g = genreName(event.content) { Text(g).padding(.horizontal, 6).background(.quaternary, in: Capsule()) }
                    if event.rating > 0 { Text(trf("Age %d+", event.rating)).padding(.horizontal, 6).background(.quaternary, in: Capsule()) }
                }
                if !event.text.isEmpty {
                    Text(event.text).textSelection(.enabled)
                }
                HStack {
                    if event.isOn(at: Date()) {
                        Button(tr("Watch")) { engine.play(channel) }.controlSize(.large)
                    }
                    if event.end > Date() {
                        if engine.isScheduled(event, channel) {
                            Button(tr("Cancel recording")) {
                                engine.cancelScheduled(ScheduledRecording(channelID: channel.id, epgKey: channel.epgKey,
                                    eventId: event.eventId, title: "", start: event.start, end: event.end).id)
                            }.controlSize(.large)
                        } else {
                            Button(tr("Record this programme")) { engine.scheduleRecording(event, channel) }
                                .controlSize(.large)
                        }
                    }
                }
            }
            .padding()
            .frame(maxWidth: .infinity, alignment: .leading)
        }
    }
}

struct InfoView: View {
    @EnvironmentObject var engine: TVEngine
    @Environment(\.dismiss) private var dismiss

    var body: some View {
        VStack(alignment: .leading, spacing: 14) {
            if let ch = engine.current {
                Text("\(engine.number(of: ch)). \(ch.name)").font(.title2.bold())
                let s = engine.signal
                Grid(alignment: .leading, horizontalSpacing: 16, verticalSpacing: 6) {
                    row(tr("Frequency"), "\(ch.mhz) MHz, \(ch.bw / 1_000_000) MHz")
                    row(tr("Signal boost"), engine.boostedFreqs.contains(ch.freq) ? tr("On") : tr("Off"))
                    row(tr("Quality"), s.hasSignal ? String(format: "%.1f dB", s.cnr) : "–")
                    row(tr("Errors"), "\(s.errorPercent) %")
                    row(tr("Strength"), "\(s.strength) %")
                    row(tr("Modulation"), s.modulation)
                    row(tr("Code rate"), s.codeRate)
                    row(tr("Guard interval"), s.guard_)
                    row(tr("Mode"), s.fft)
                    row(tr("Service ID"), "\(ch.sid)")
                    row(tr("Network"), "ONID \(ch.onid), TSID \(ch.tsid)")
                    row(tr("Provider"), ch.provider)
                    if engine.videoSize != .zero {
                        row(tr("Video"), "\(Int(engine.videoSize.width))×\(Int(engine.videoSize.height))\(engine.interlaced ? " (" + tr("interlaced") + ")" : "")")
                    }
                    if let a = engine.tracks.first(where: { $0.index == engine.audioIndex }) {
                        row(tr("Audio"), a.label)
                    }
                }
                let nn = engine.nowNext(ch)
                ForEach([nn.now, nn.next].compactMap { $0 }, id: \.id) { e in
                    VStack(alignment: .leading, spacing: 4) {
                        Text("\(e.isOn(at: Date()) ? tr("Now") : tr("Next")): \(timeRange(e)) \(e.title)").bold()
                        if !e.text.isEmpty { Text(e.text).foregroundStyle(.secondary).lineLimit(6) }
                    }
                }
            }
            HStack { Spacer(); Button(tr("Close")) { dismiss() }.keyboardShortcut(.cancelAction) }
        }
        .padding(20)
        .frame(width: 520)
    }

    func row(_ k: String, _ v: String) -> some View {
        GridRow {
            Text(k).foregroundStyle(.secondary)
            Text(v).textSelection(.enabled)
        }
        .accessibilityElement(children: .combine)
    }
}
