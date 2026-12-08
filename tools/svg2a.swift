// svg2a <size> <out.txt> <svg>... : rendert jedes SVG mit Kantenglaettung auf size x size
// und schreibt je Datei eine Zeile mit size*size Alpha-Werten (hex)
import AppKit
let args = CommandLine.arguments
let n = Int(args[1])!
var out = ""
for path in args[3...] {
    guard let img = NSImage(contentsOf: URL(fileURLWithPath: path)) else { out += "ERR \(path)\n"; continue }
    let rep = NSBitmapImageRep(bitmapDataPlanes: nil, pixelsWide: n, pixelsHigh: n, bitsPerSample: 8,
                               samplesPerPixel: 4, hasAlpha: true, isPlanar: false,
                               colorSpaceName: .deviceRGB, bytesPerRow: n * 4, bitsPerPixel: 32)!
    NSGraphicsContext.saveGraphicsState()
    let ctx = NSGraphicsContext(bitmapImageRep: rep)!
    ctx.imageInterpolation = .high
    NSGraphicsContext.current = ctx
    NSColor.clear.set()
    NSRect(x: 0, y: 0, width: n, height: n).fill()
    img.draw(in: NSRect(x: 0, y: 0, width: n, height: n), from: .zero, operation: .sourceOver, fraction: 1.0)
    NSGraphicsContext.restoreGraphicsState()
    let d = rep.bitmapData!
    var line = ""
    for i in 0..<(n * n) { line += String(format: "%02x", d[i * 4 + 3]) }
    out += line + "\n"
}
try! out.write(toFile: args[2], atomically: true, encoding: .utf8)
