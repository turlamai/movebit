import Foundation
import CoreGraphics

// Pure placement geometry: candidates are scored by the distance from
// the button to the nearest point on the menu, not its center.
func companionMenuPosition(anchor: NSRect, occupied: NSRect,
                                   available: NSRect, size: NSSize) -> NSPoint {
    let gap: CGFloat = 6
    let maxX = max(available.minX, available.maxX - size.width)
    let minTop = min(available.maxY, available.minY + size.height)
    func clampX(_ x: CGFloat) -> CGFloat {
        max(available.minX, min(x, maxX))
    }
    func clampTop(_ y: CGFloat) -> CGFloat {
        max(minTop, min(y, available.maxY))
    }
    func frame(_ p: NSPoint) -> NSRect {
        NSRect(x: p.x, y: p.y - size.height, width: size.width, height: size.height)
    }
    func distance(_ p: NSPoint) -> CGFloat {
        let f = frame(p)
        let dx = max(0, max(f.minX - anchor.maxX, anchor.minX - f.maxX))
        let dy = max(0, max(f.minY - anchor.maxY, anchor.minY - f.maxY))
        return dx * dx + dy * dy
    }
    let x = clampX(anchor.midX - size.width / 2)
    let top = clampTop(anchor.maxY)
    let below = NSPoint(x: x, y: occupied.minY - gap)
    let above = NSPoint(x: x, y: occupied.maxY + gap + size.height)
    let left = NSPoint(x: occupied.minX - gap - size.width, y: top)
    let right = NSPoint(x: occupied.maxX + gap, y: top)
    // At the bottom edge the sides are normally closest. Above and
    // below also work for freely dragged companions in the workspace.
    let candidates = [below, left, right, above]
    let fitting = candidates.filter {
        available.contains(frame($0)) && !frame($0).intersects(occupied)
    }
    if let best = fitting.min(by: { distance($0) < distance($1) }) {
        return best
    }
    // Extremely small work areas cannot guarantee non-overlap. Choose
    // the least overlapping clamped placement instead of jumping away.
    let clamped = candidates.map { NSPoint(x: clampX($0.x), y: clampTop($0.y)) }
    return clamped.min {
        let a = frame($0).intersection(occupied)
        let b = frame($1).intersection(occupied)
        let areaA = a.isNull ? 0 : a.width * a.height
        let areaB = b.isNull ? 0 : b.width * b.height
        return areaA == areaB ? distance($0) < distance($1) : areaA < areaB
    } ?? NSPoint(x: x, y: top)
}

