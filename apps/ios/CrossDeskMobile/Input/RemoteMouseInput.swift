import Foundation
#if canImport(CoreGraphics)
import CoreGraphics
#endif
#if canImport(Combine)
import Combine
extension RemoteMouseInput: ObservableObject {}
#endif

enum RemoteMouseMode: CaseIterable {
    case local, remote, smart, game

    var title: String {
        switch self {
        case .local: return NSLocalizedString("主控鼠标", comment: "")
        case .remote: return NSLocalizedString("被控鼠标", comment: "")
        case .smart: return NSLocalizedString("智能鼠标", comment: "")
        case .game: return NSLocalizedString("游戏鼠标", comment: "")
        }
    }

    func resolved(supportsRelativeMouse: Bool) -> Self {
        self == .game && !supportsRelativeMouse ? .local : self
    }
}

struct RemoteCursorBitmap: Equatable {
    // The wire ID covers the pixels, dimensions, source resolution and hotspot.
    static func == (lhs: Self, rhs: Self) -> Bool { lhs.id == rhs.id }

    let id: UInt32
    let size: CGSize
    let hotspot: CGPoint
    let sourceSize: CGSize
    #if canImport(CoreGraphics)
    let image: CGImage
    #endif

    init?(id: UInt32, width: Int, height: Int, hotspotX: Int, hotspotY: Int,
          sourceWidth: Int, sourceHeight: Int, rgba: Data?) {
        guard id != 0, (1...256).contains(width), (1...256).contains(height),
              (0..<width).contains(hotspotX), (0..<height).contains(hotspotY),
              (0...32768).contains(sourceWidth), (0...32768).contains(sourceHeight),
              (sourceWidth == 0) == (sourceHeight == 0),
              let rgba, rgba.count == width * height * 4 else { return nil }
        self.id = id
        size = CGSize(width: width, height: height)
        hotspot = CGPoint(x: hotspotX, y: hotspotY)
        sourceSize = CGSize(width: sourceWidth, height: sourceHeight)
        #if canImport(CoreGraphics)
        guard let provider = CGDataProvider(data: rgba as CFData),
              let image = CGImage(width: width, height: height, bitsPerComponent: 8,
                                  bitsPerPixel: 32, bytesPerRow: width * 4,
                                  space: CGColorSpaceCreateDeviceRGB(),
                                  bitmapInfo: CGBitmapInfo(rawValue: CGImageAlphaInfo.last.rawValue).union(.byteOrder32Big),
                                  provider: provider, decode: nil, shouldInterpolate: true,
                                  intent: .defaultIntent) else { return nil }
        self.image = image
        #endif
    }
}

struct RemoteCursorPresentation: Equatable {
    let position: CGPoint
    let visualOffset: CGPoint
    let shape: Int
    let bitmap: RemoteCursorBitmap?

    // The fallback glyphs have a 15-point canvas and represent a 32-pixel cursor.
    private var glyphHotspot: CGPoint {
        switch shape {
        case 0: return CGPoint(x: (1.5 + 12 * 0.08) * 32 / 15, y: 0.04 * 32)
        case 3: return CGPoint(x: 6.4, y: 6.4)
        default: return CGPoint(x: 16, y: 16)
        }
    }

    // Work in the video's coordinate space. Its view applies pan and zoom once.
    func frame(in video: CGSize, source: CGSize) -> CGRect {
        let pixels = bitmap?.size ?? CGSize(width: 32, height: 32)
        let hotspot = bitmap?.hotspot ?? glyphHotspot
        let bitmapSource = bitmap?.sourceSize ?? .zero
        let resolution = bitmapSource == .zero ? source : bitmapSource
        let sx = video.width / max(resolution.width, 1)
        let sy = video.height / max(resolution.height, 1)
        return CGRect(x: (position.x + visualOffset.x) * video.width - hotspot.x * sx,
                      y: (position.y + visualOffset.y) * video.height - hotspot.y * sy,
                      width: pixels.width * sx, height: pixels.height * sy)
    }
}

struct RemoteCursorFeedback {
    enum RenderMode: Int { case legacy, separate, embedded, hidden, unknown }
    enum HiddenReason: Int {
        case unspecified, systemHidden, systemSuppressed, noPointingDevice, samplingFailed, secureDesktopPending
    }
    static let timeout: TimeInterval = 1.5
    static let settleTime: TimeInterval = 0.064
    private(set) var sequence: UInt32?
    private(set) var renderMode = RenderMode.legacy
    private(set) var hiddenReason = HiddenReason.unspecified
    private(set) var bitmap: RemoteCursorBitmap?
    private var shape = 0
    private var visible = true
    private var visualOffset = CGPoint.zero
    private var appearanceUntil: TimeInterval = 0
    private var position: CGPoint?
    private var positionTime: TimeInterval = 0
    private var otherDisplay = false

    mutating func receive(sequence: UInt32, display: Int, selectedDisplay: Int,
                          positionUpdate: Bool, position: CGPoint?, visible: Bool, shape: Int,
                          renderMode: Int, hiddenReason: Int, visualOffset: CGPoint,
                          bitmapID: UInt32, bitmap: @autoclosure () -> RemoteCursorBitmap?,
                          at time: TimeInterval) -> Bool {
        // Zero is a normal successor of UInt32.max. Reject duplicates and the older half of the ring.
        if let previous = self.sequence, Int32(bitPattern: sequence &- previous) <= 0 { return false }
        guard display >= -1, (0...28).contains(shape), time.isFinite,
              visualOffset.x.isFinite, visualOffset.y.isFinite,
              position?.x.isFinite != false, position?.y.isFinite != false else { return false }
        self.sequence = sequence
        let mode = RenderMode(rawValue: renderMode) ?? .legacy
        let reason = HiddenReason(rawValue: hiddenReason) ?? .unspecified
        // Failed samples count for ordering only. Keep the last good appearance
        // and position until their original deadlines, even on repeated failures.
        if mode == .unknown || (mode == .legacy && reason == .samplingFailed) {
            self.renderMode = mode
            self.hiddenReason = reason
            return false
        }
        if display != -1 && display != selectedDisplay {
            guard positionUpdate else { return false }
            otherDisplay = true
            self.position = nil
            positionTime = time
            return true
        }
        self.renderMode = mode
        self.hiddenReason = reason
        self.visible = visible && (mode == .separate || mode == .legacy)
        self.shape = shape
        self.visualOffset = CGPoint(x: min(max(visualOffset.x, -1), 1), y: min(max(visualOffset.y, -1), 1))
        appearanceUntil = time + Self.timeout
        if self.bitmap?.id != bitmapID {
            let image = bitmapID == 0 ? nil : bitmap()
            self.bitmap = image?.id == bitmapID ? image : nil
        }
        if positionUpdate {
            otherDisplay = false
            self.position = position.map { CGPoint(x: min(max($0.x, 0), 1), y: min(max($0.y, 0), 1)) }
            positionTime = time
        }
        return true
    }

    func hostPosition(at now: TimeInterval) -> CGPoint? {
        now < positionTime + Self.timeout ? position : nil
    }

    func presentation(mode: RemoteMouseMode, local: CGPoint?, lastInput: TimeInterval?,
                      dragging: Bool, at now: TimeInterval) -> RemoteCursorPresentation? {
        let fresh = now < appearanceUntil
        if fresh && (!visible || shape == 1) { return nil }
        let follow = mode == .remote || mode == .game || (mode == .smart && !dragging &&
            (lastInput.map { positionTime >= $0 && now >= $0 + Self.settleTime } ?? true))
        if mode == .remote && otherDisplay && now < positionTime + Self.timeout { return nil }
        guard let point = (follow ? hostPosition(at: now) : nil) ?? (mode == .game ? nil : local) else { return nil }
        return RemoteCursorPresentation(position: point, visualOffset: fresh ? visualOffset : .zero,
                                        shape: fresh ? shape : 0, bitmap: fresh ? bitmap : nil)
    }

    func nextDeadline(mode: RemoteMouseMode, lastInput: TimeInterval?, dragging: Bool,
                      at now: TimeInterval) -> TimeInterval? {
        var deadline = appearanceUntil > now ? appearanceUntil : nil
        if mode != .local && (position != nil || otherDisplay) && positionTime + Self.timeout > now {
            deadline = min(deadline ?? .infinity, positionTime + Self.timeout)
            if mode == .smart, !dragging, let lastInput, positionTime >= lastInput,
               lastInput + Self.settleTime > now {
                deadline = min(deadline ?? .infinity, lastInput + Self.settleTime)
            }
        }
        return deadline
    }
}

/// Shared by the video surface and the virtual buttons. Coordinates always
/// use normalized desktop coordinates.
final class RemoteMouseInput {
    #if canImport(Combine)
    let objectWillChange = ObservableObjectPublisher()
    #endif

    private func invalidate() {
        #if canImport(Combine)
        objectWillChange.send()
        #endif
    }

    var virtualPointer: CGPoint? {
        willSet { if newValue != virtualPointer { invalidate() } }
    }
    var showsHardwareCursor = false {
        willSet { if newValue != showsHardwareCursor { invalidate() } }
    }
    private(set) var cursor: RemoteCursorPresentation? {
        willSet { if newValue != cursor { invalidate() } }
    }
    var mode = RemoteMouseMode.smart {
        willSet { if newValue != mode { invalidate() } }
        didSet { refreshCursor() }
    }
    private var feedback = RemoteCursorFeedback()
    private var lastInput: TimeInterval?
    private var wakeup: TimeInterval?
    private(set) var localPosition: CGPoint?
    var surfaceDragging = false {
        didSet { if oldValue != surfaceDragging { refreshCursor() } }
    }
    var barDragging = false {
        didSet { if oldValue != barDragging { refreshCursor() } }
    }
    var send: ((Float, Float, Int, Int) -> Void)?
    var cancelSurfaceInput: (() -> Void)?
    var didCancel: (() -> Void)?
    var viewportSize = CGSize(width: 0, height: 0)
    private(set) var x: Float = 0.5
    private(set) var y: Float = 0.5
    private(set) var revision: UInt64 = 0
    private var gestureLeft = false
    private var virtualLeft = false
    private var virtualRight = false
    private(set) var hardwareButtons: Int = 0
    private var hardwareLocation: CGPoint?
    private var buttons: Int {
        hardwareButtons | (gestureLeft || virtualLeft ? 1 : 0) | (virtualRight ? 2 : 0)
    }

    func updateFeedback(_ update: (inout RemoteCursorFeedback) -> Bool) {
        if update(&feedback) { refreshCursor() }
    }

    func resetCursor(newSession: Bool = false) {
        releaseAll()
        wakeup = nil
        feedback = RemoteCursorFeedback()
        lastInput = nil
        localPosition = nil
        x = 0.5
        y = 0.5
        virtualPointer = nil
        showsHardwareCursor = false
        cursor = nil
        if newSession { mode = .smart }
    }

    private func refreshCursor() {
        let now = ProcessInfo.processInfo.systemUptime
        let dragging = buttons != 0 || surfaceDragging || barDragging
        let operationPoint = localPosition ?? (mode == .smart ? nil : CGPoint(x: CGFloat(x), y: CGFloat(y)))
        let next = feedback.presentation(mode: mode, local: operationPoint, lastInput: lastInput,
                                         dragging: dragging, at: now)
        // A remote-mode echo can move the overlay during a drag. Only an idle
        // smart correction may change the input origin in the receive path.
        if mode == .smart, let point = next?.position, point != localPosition {
            localPosition = point
            x = Float(point.x)
            y = Float(point.y)
            if !showsHardwareCursor && virtualPointer != nil { virtualPointer = point }
        }
        cursor = next
        // Keep one early wake-up even under continuous motion. It re-evaluates
        // the latest state, so a quiet stream needs no further packet or frame.
        guard let deadline = feedback.nextDeadline(mode: mode, lastInput: lastInput,
                                                    dragging: dragging, at: now),
              deadline < (wakeup ?? .infinity) else { return }
        wakeup = deadline
        DispatchQueue.main.asyncAfter(deadline: .now() + (deadline - now)) { [weak self] in
            guard let self, self.wakeup == deadline else { return }
            self.wakeup = nil
            self.refreshCursor()
        }
    }

    private func sendChanges(from previous: Int) {
        let changed = previous ^ buttons
        for index in 0..<3 {
            let bit = 1 << index
            if changed & bit != 0 { emit(index * 2 + (buttons & bit != 0 ? 1 : 2)) }
        }
    }

    func setHardwareButtons(_ mask: Int) {
        let previous = buttons
        hardwareButtons = mask & 7
        sendChanges(from: previous)
    }

    var hasVirtualButton: Bool { virtualLeft || virtualRight }

    func position(x: Float, y: Float) {
        guard x.isFinite, y.isFinite else { return }
        self.x = min(max(x, 0), 1)
        self.y = min(max(y, 0), 1)
        noteInput()
    }

    private func noteInput() {
        localPosition = CGPoint(x: CGFloat(x), y: CGFloat(y))
        lastInput = ProcessInfo.processInfo.systemUptime
        refreshCursor()
    }

    func showVirtualPointer(at target: CGPoint) {
        guard virtualPointer == nil else { return }
        virtualPointer = target
        if localPosition == nil {
            x = Float(target.x)
            y = Float(target.y)
            localPosition = target
            refreshCursor()
        }
    }

    // Anchor a new gesture to the displayed position, excluding the visual
    // offset. Preserve that origin until the user finishes dragging.
    @discardableResult
    func aimAtHost(virtual: Bool = true) -> Bool {
        guard buttons == 0, !surfaceDragging, !barDragging else { return false }
        let host = feedback.hostPosition(at: ProcessInfo.processInfo.systemUptime)
        let followsHost = (mode == .remote || mode == .smart) && host != nil && cursor?.position == host
        if followsHost, let point = host {
            x = Float(point.x)
            y = Float(point.y)
            localPosition = point
        }
        if virtual && (followsHost || showsHardwareCursor), let point = localPosition {
            if virtualPointer != nil { virtualPointer = point }
            showsHardwareCursor = false
        }
        return followsHost
    }

    // UIKit may repeat the same screen point for press, drag, wheel and release.
    // Only actual movement should replace an already corrected input point.
    func shouldMoveHardware(to location: CGPoint, stationary: Bool) -> Bool {
        let changed = !showsHardwareCursor || hardwareLocation != location
        hardwareLocation = location
        showsHardwareCursor = true
        if stationary && (buttons != 0 || aimAtHost(virtual: false)) { return false }
        return changed
    }

    func resetHardwarePointer() {
        hardwareLocation = nil
        setHardwareButtons(0)
    }

    func aimVirtualPointer() {
        guard let point = virtualPointer else { return }
        if showsHardwareCursor { showsHardwareCursor = false }
        position(x: Float(point.x), y: Float(point.y))
    }

    func moveVirtualPointer(by delta: CGSize, sendMove: Bool = true) {
        guard let point = virtualPointer, viewportSize.width > 0, viewportSize.height > 0,
              delta.width.isFinite, delta.height.isFinite else { return }
        virtualPointer = CGPoint(x: min(max(point.x + delta.width / viewportSize.width, 0), 1),
                                 y: min(max(point.y + delta.height / viewportSize.height, 0), 1))
        aimVirtualPointer()
        if sendMove { emit(0) }
    }

    func setGestureLeft(_ down: Bool) {
        guard !(down && hasVirtualButton), gestureLeft != down else { return }
        let previous = buttons
        gestureLeft = down
        sendChanges(from: previous)
    }

    func setVirtualButton(left: Bool, down: Bool) {
        guard (left ? virtualLeft : virtualRight) != down else { return }
        if down {
            setGestureLeft(false)
            aimAtHost()
            if buttons == 0 { aimVirtualPointer() }
            revision &+= 1
        }
        let previous = buttons
        if left { virtualLeft = down } else { virtualRight = down }
        sendChanges(from: previous)
    }

    func clickRight() {
        guard buttons & 2 == 0 else { return }
        emit(3)
        emit(4)
    }

    func scroll(_ direction: Int) {
        guard direction != 0 else { return }
        aimAtHost()
        aimVirtualPointer()
        emit(0)
        emit(7, wheel: direction > 0 ? 1 : -1)
    }

    func releaseAll() {
        resetHardwarePointer()
        setGestureLeft(false)
        setVirtualButton(left: true, down: false)
        setVirtualButton(left: false, down: false)
        revision &+= 1
        surfaceDragging = false
        barDragging = false
        cancelSurfaceInput?()
        didCancel?()
    }

    private func emit(_ flag: Int, wheel: Int = 0) {
        noteInput()
        send?(x, y, flag, wheel)
    }
}
