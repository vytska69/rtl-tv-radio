import AppKit

let size = 1024.0
let img = NSImage(size: NSSize(width: size, height: size))
img.lockFocus()
let rect = NSRect(x: 0, y: 0, width: size, height: size).insetBy(dx: 100, dy: 100)
let path = NSBezierPath(roundedRect: rect, xRadius: 180, yRadius: 180)
NSGradient(colors: [NSColor(calibratedRed: 0.10, green: 0.42, blue: 0.95, alpha: 1),
                    NSColor(calibratedRed: 0.03, green: 0.16, blue: 0.48, alpha: 1)])!.draw(in: path, angle: -90)
let cfg = NSImage.SymbolConfiguration(pointSize: 470, weight: .medium)
    .applying(NSImage.SymbolConfiguration(paletteColors: [.white]))
if let sym = NSImage(systemSymbolName: "tv", accessibilityDescription: nil)?.withSymbolConfiguration(cfg) {
    let s = sym.size
    sym.draw(in: NSRect(x: (size - s.width) / 2, y: (size - s.height) / 2 + 20, width: s.width, height: s.height))
}
if let ant = NSImage(systemSymbolName: "antenna.radiowaves.left.and.right", accessibilityDescription: nil)?
    .withSymbolConfiguration(NSImage.SymbolConfiguration(pointSize: 200, weight: .bold).applying(NSImage.SymbolConfiguration(paletteColors: [NSColor(calibratedRed: 0.06, green: 0.30, blue: 0.80, alpha: 1)]))) {
    let s = ant.size
    ant.draw(in: NSRect(x: (size - s.width) / 2, y: (size - s.height) / 2 + 50, width: s.width, height: s.height))
}
img.unlockFocus()
let rep = NSBitmapImageRep(data: img.tiffRepresentation!)!
try! rep.representation(using: .png, properties: [:])!.write(to: URL(fileURLWithPath: CommandLine.arguments[1]))
