import Foundation
import AppKit
import ImageIO
import UniformTypeIdentifiers

/// One instrument channel of a Meteor-M LRPT picture.
struct SatImage: Identifiable, Equatable {
    var id: Int { apid }
    var apid: Int
    var rows: Int
    var url: URL?
    var name: String { SatImage.channelName(apid) }

    static func channelName(_ apid: Int) -> String {
        switch apid {
        case 64: return tr("Visible light (0.5–0.7 µm)")
        case 65: return tr("Near infrared (0.7–1.1 µm)")
        case 66: return tr("Short-wave infrared (1.6–1.8 µm)")
        case 67: return tr("Mid infrared (3.5–4.1 µm)")
        case 68: return tr("Thermal infrared (10.5–11.5 µm)")
        case 69: return tr("Thermal infrared (11.5–12.5 µm)")
        default: return "APID \(apid)"
        }
    }
}

/// Decoder-side state for the weather satellite page (polled on the radio queue).
final class SatelliteState {
    var session: Date?
    var lastRows = [0, 0, 0]
    var lastGrowth = Date.distantPast
    var lastSave = Date.distantPast
    var lastSpoken = Date.distantPast
    var started = false
    var endedSaid = false
}

extension RadioEngine {
    var satelliteFolder: URL {
        FileManager.default.urls(for: .picturesDirectory, in: .userDomainMask)[0].appendingPathComponent("RTL Radio")
    }

    /// Called about once a second on the radio queue while the LRPT decoder runs.
    func pollSatellite(_ c: OpaquePointer, force: Bool = false) {
        let st = satState
        var imgs: [SatImage] = []
        var grew = false
        for ch in 0..<3 {
            var apid: Int32 = -1, rows: Int32 = 0
            if sdr_image_info(c, Int32(ch), &apid, &rows) > 0 {
                imgs.append(SatImage(apid: Int(apid), rows: Int(rows), url: nil))
                if Int(rows) > st.lastRows[ch] { grew = true; st.lastRows[ch] = Int(rows) }
            }
        }
        let now = Date()
        if grew {
            st.lastGrowth = now
            st.endedSaid = false
            if st.session == nil { st.session = now }
        }
        let lines = (imgs.map { $0.rows }.max() ?? 0) / 8
        var urls: [Int: URL] = [:]
        let due = grew && now.timeIntervalSince(st.lastSave) > 20
        let ended = !imgs.isEmpty && !grew && now.timeIntervalSince(st.lastGrowth) > 45 && !st.endedSaid
        if force || due || ended {
            st.lastSave = now
            for (ch, im) in imgs.enumerated() { if let u = saveChannel(c, ch, im) { urls[im.apid] = u } }
        }
        DispatchQueue.main.async {
            var out = imgs
            for i in out.indices { out[i].url = urls[out[i].apid] ?? self.satImages.first(where: { $0.apid == out[i].apid })?.url }
            if out != self.satImages { self.satImages = out }
            if grew && !st.started {
                st.started = true; st.lastSpoken = now
                self.say(tr("Weather satellite picture started"))
            } else if grew && now.timeIntervalSince(st.lastSpoken) > 120 {
                st.lastSpoken = now
                self.say(String(format: tr("Satellite picture: %d lines"), lines))
            }
            if ended {
                st.endedSaid = true
                self.say(String(format: tr("Satellite pass over: %d lines, pictures saved in Pictures, RTL Radio"), lines))
            }
        }
    }

    func saveSatelliteNow() {
        be.q.async { if let c = self.be.ctx { self.pollSatellite(c, force: true) } }
    }

    func resetSatellite() {
        satState = SatelliteState()
        satImages = []
    }

    private func saveChannel(_ c: OpaquePointer, _ ch: Int, _ im: SatImage) -> URL? {
        let w = 1568   // LRPT_WIDTH in lrpt.h
        var buf = [UInt8](repeating: 0, count: w * im.rows)
        let rows = buf.withUnsafeMutableBufferPointer { Int(sdr_image_copy(c, Int32(ch), $0.baseAddress, Int32(im.rows))) }
        guard rows > 0 else { return nil }
        let data = Data(buf[0..<(w * rows)]) as CFData
        guard let prov = CGDataProvider(data: data),
              let img = CGImage(width: w, height: rows, bitsPerComponent: 8, bitsPerPixel: 8, bytesPerRow: w,
                                space: CGColorSpaceCreateDeviceGray(), bitmapInfo: CGBitmapInfo(rawValue: 0),
                                provider: prov, decode: nil, shouldInterpolate: false, intent: .defaultIntent) else { return nil }
        try? FileManager.default.createDirectory(at: satelliteFolder, withIntermediateDirectories: true)
        let f = DateFormatter(); f.dateFormat = "yyyy-MM-dd HH.mm"
        let name = "Meteor \(f.string(from: satState.session ?? Date())) APID \(im.apid).png"
        let url = satelliteFolder.appendingPathComponent(name)
        guard let dst = CGImageDestinationCreateWithURL(url as CFURL, UTType.png.identifier as CFString, 1, nil) else { return nil }
        CGImageDestinationAddImage(dst, img, nil)
        return CGImageDestinationFinalize(dst) ? url : nil
    }
}
