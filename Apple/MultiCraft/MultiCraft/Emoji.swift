import CoreText
import Foundation

// Fonts Core Text uses for the character, one "path#PostScript name" per line: its first choice,
// or its fallback list if fallbacks is set. The caller frees the result
public func getSystemFonts(_ char: UInt32, _ size: Float, _ language: UnsafePointer<CChar>,
		_ fallbacks: Bool) -> UnsafeMutablePointer<CChar> {
	autoreleasepool {
		let lang = String(cString: language)
		let langs = lang.isEmpty ? nil : lang as CFString
		let text = UnicodeScalar(char).map { String($0) } ?? ""
		let units = Array(text.utf16)
		var fonts: [CTFont] = []
		if let base = CTFontCreateUIFontForLanguage(.system, CGFloat(size), langs), !units.isEmpty {
			let pick = { (lang: CFString?) in CTFontCreateForStringWithLanguage(base,
					text as CFString, CFRange(location: 0, length: units.count), lang) }
			if fallbacks {
				// The cascade's CJK, Thai and Indic fonts are virtual, without a file: the picks
				// for Japanese and Korean stand in for them
				let cascade = CTFontCopyDefaultCascadeListForLanguages(base,
						langs.map { [$0] as CFArray }) as? [CTFontDescriptor] ?? []
				fonts = cascade.map { CTFontCreateWithFontDescriptor($0, CGFloat(size), nil) } +
						["ja", "ko"].map { pick($0 as CFString) }
			} else {
				fonts = [pick(langs)]
			}
		}
		var glyphs = [CGGlyph](repeating: 0, count: units.count)
		let found = fonts.compactMap { font -> String? in
			let name = CTFontCopyPostScriptName(font) as String
			// LastResort only draws placeholder boxes
			guard name != "LastResort",
					CTFontGetGlyphsForCharacters(font, units, &glyphs, units.count),
					let url = CTFontCopyAttribute(font, kCTFontURLAttribute) as? URL else {
				return nil
			}
			return url.path + "#" + name
		}
		return strdup(found.joined(separator: "\n"))!
	}
}

// Path of the system emoji font. The caller frees the result
public func getSystemEmojiFont() -> UnsafeMutablePointer<CChar> {
	autoreleasepool {
		let font = CTFontCreateWithName("AppleColorEmoji" as CFString, 0, nil)
		let url = CTFontCopyAttribute(font, kCTFontURLAttribute) as? URL
		return strdup(url?.path ?? "")!
	}
}

// Draws an Apple emoji glyph as BGRA, like FreeType color bitmaps. Returns nil for an empty glyph,
// otherwise the caller frees the pixels
public func drawEmoji(_ glyph: UInt16, _ size: Float, _ width: UnsafeMutablePointer<UInt32>,
		_ height: UnsafeMutablePointer<UInt32>) -> UnsafeMutablePointer<UInt8>? {
	autoreleasepool {
		let font = CTFontCreateWithName("AppleColorEmoji" as CFString, CGFloat(size), nil)
		var g = CGGlyph(glyph)
		// Core Text pads the bounds by a hair, which would add an empty row and column
		let bounds = CTFontGetBoundingRectsForGlyphs(font, .horizontal, &g, nil, 1)
				.insetBy(dx: 0.001, dy: 0.001).integral
		guard bounds.width >= 1, bounds.height >= 1 else {
			return nil
		}
		let w = Int(bounds.width), h = Int(bounds.height)
		let pixels = calloc(w * h, 4)!.assumingMemoryBound(to: UInt8.self)
		let info = CGImageAlphaInfo.premultipliedFirst.rawValue |
				CGBitmapInfo.byteOrder32Little.rawValue
		if let context = CGContext(data: pixels, width: w, height: h, bitsPerComponent: 8,
				bytesPerRow: w * 4, space: CGColorSpaceCreateDeviceRGB(), bitmapInfo: info) {
			var position = CGPoint(x: -bounds.origin.x, y: -bounds.origin.y)
			CTFontDrawGlyphs(font, &g, &position, 1, context)
		}
		guard stride(from: 3, to: w * h * 4, by: 4).contains(where: { pixels[$0] != 0 }) else {
			free(pixels)
			return nil
		}
		width.pointee = UInt32(w)
		height.pointee = UInt32(h)
		return pixels
	}
}
