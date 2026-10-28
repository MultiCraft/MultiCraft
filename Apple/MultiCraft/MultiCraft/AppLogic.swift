import AppKit
import Foundation
import SwiftUI

final class AppLogic: NSObject {
	static let shared = AppLogic()

	func initialize() {
		Self.log(message: "[INIT] initialized")
	}

	static func log(message: String, object: Any? = nil, function: String = #function) {
#if DEBUG
		print("\(Date()) [\(function)] - \(message) \(object ?? "")")
#endif
	}
}

public func initApple() {
	AppLogic.shared.initialize()
}

public func getScreenScale() -> Float {
	let screen = NSApp.mainWindow?.screen ?? NSScreen.main
	return Float(screen?.backingScaleFactor ?? 1.0)
}

public func getUpgrade(key: UnsafePointer<CChar>, extra: UnsafePointer<CChar>) -> Bool {
	AppLogic.log(message: "[EVENT] got upgrade event: \(key)")
	return false
}

public func getSecretKey(key: UnsafePointer<CChar>) -> UnsafePointer<CChar> {
	return ("dummy" as NSString).utf8String!
}

public func showCharacterPalette() {
	NSApp.orderFrontCharacterPalette(nil)
}

public func finishGame(msg: UnsafePointer<CChar>) -> Never {
	AppLogic.log(message: String(cString: msg))

	DispatchQueue.main.asyncAfter(deadline: .now() + 0.5) {
		NSApplication.shared.terminate(nil)
	}

	// run the run loop to ensure the app doesn't exit prematurely
	while true {
		RunLoop.current.run(until: Date.distantFuture)
	}
}

// For what only SwiftUI may ask the player; the result removes the view, nil without a window
@MainActor
func addHiddenView(_ view: some View) -> (() -> Void)? {
	guard let content = (NSApp.keyWindow ?? NSApp.mainWindow)?.contentView else {
		return nil
	}
	let host = NSHostingView(rootView: view)
	host.frame = NSRect(x: 0, y: 0, width: 1, height: 1)
	content.addSubview(host)
	return { host.removeFromSuperview() }
}
