import Foundation
import CoreGraphics

@main
struct MenuPlacementTests {
    static func main() {
        let screen = NSRect(x: -1440, y: 40, width: 1440, height: 850)
        let size = NSSize(width: 220, height: 260)
        for x in [screen.minX, screen.midX - 40, screen.maxX - 80] {
            for y in [screen.minY, screen.midY - 60, screen.maxY - 120] {
                let occupied = NSRect(x: x, y: y, width: 80, height: 120)
                let anchor = NSRect(x: x + 22, y: y, width: 36, height: 28)
                let p = companionMenuPosition(anchor: anchor, occupied: occupied, available: screen, size: size)
                let frame = NSRect(x: p.x, y: p.y - size.height, width: size.width, height: size.height)
                precondition(screen.contains(frame), "menu leaves working area: \(frame)")
                precondition(!frame.intersects(occupied), "menu covers companion: \(frame)")
                let dx = max(0, max(frame.minX - anchor.maxX, anchor.minX - frame.maxX))
                let dy = max(0, max(frame.minY - anchor.maxY, anchor.minY - frame.maxY))
                precondition(hypot(dx, dy) <= 40, "menu unnecessarily distant")
            }
        }
        let tiny = NSRect(x: 0, y: 0, width: 180, height: 180)
        let occupied = NSRect(x: 40, y: 40, width: 100, height: 100)
        let p = companionMenuPosition(anchor: occupied, occupied: occupied, available: tiny, size: NSSize(width: 150, height: 150))
        precondition(tiny.contains(NSRect(x: p.x, y: p.y - 150, width: 150, height: 150)))
        print("Menu placement geometry passed")
    }
}
