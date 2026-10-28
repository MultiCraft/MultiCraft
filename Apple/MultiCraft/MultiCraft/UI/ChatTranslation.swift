import NaturalLanguage
import SwiftUI
import Translation

private struct PendingLine {
	let index: Int32
	let text: String
	// A click: translated at once if the languages are there
	let asked: Bool
	// The download of the languages may be offered
	let offer: Bool
}

// Others' foreign lines get a globe, a click translates one into the system's language; the
// console takes the answers each frame
@available(iOS 26.0, macOS 26.0, *)
@MainActor
private final class ChatTranslator {
	static let shared = ChatTranslator()

	private var waiting: [PendingLine] = []
	private var worker: Task<Void, Never>?
	private var sessions: [Locale.Language: TranslationSession] = [:]
	// The lines clicked for each language whose download is offered
	private var downloading: [Locale.Language: [PendingLine]] = [:]
	// The download's task runs again if its view shows again, so only its first end counts
	private var downloadEnds: [Locale.Language: CheckedContinuation<Void, Never>] = [:]
	private var translations: [(index: Int32, text: String)] = []
	private var translatable: [Int32] = []

	// A click goes before the lines waiting for their language
	func add(_ line: PendingLine) {
		if line.asked {
			waiting.insert(line, at: 0)
		} else {
			waiting.append(line)
		}
		start()
	}

	func takeTranslation() -> (index: Int32, text: String)? {
		translations.isEmpty ? nil : translations.removeFirst()
	}

	func takeTranslatable() -> Int32? {
		translatable.isEmpty ? nil : translatable.removeFirst()
	}

	private func start() {
		guard worker == nil else {
			return
		}
		worker = Task {
			while !waiting.isEmpty {
				await handle(waiting.removeFirst())
			}
			worker = nil
		}
	}

	private func handle(_ line: PendingLine) async {
		let parts = colorParts(line.text)
		let recognizer = NLLanguageRecognizer()
		recognizer.processString(stride(from: 0, to: parts.count, by: 2).map { parts[$0] }.joined())
		// Short lines like "ok" are guessed poorly
		guard let (found, chance) = recognizer.languageHypotheses(withMaximum: 1).first,
				chance > 0.5 else {
			return
		}
		let source = Locale.Language(identifier: found.rawValue)
		let target = Locale.current.language
		if source.languageCode == target.languageCode {
			return
		}
		let status = await LanguageAvailability().status(from: source, to: target)
		switch status {
		case .installed where line.asked:
			break
		case .supported where line.offer:
			// One offer per language; the queue goes on while the player decides, then the lines
			// come back
			if downloading[source] != nil {
				downloading[source]?.append(line)
				return
			}
			downloading[source] = [line]
			Task {
				await download(source, target)
				sessions[source] = nil
				for line in (downloading.removeValue(forKey: source) ?? []).reversed() {
					waiting.insert(PendingLine(index: line.index, text: line.text, asked: true,
							offer: false), at: 0)
				}
				start()
			}
			return
		case .installed, .supported:
			translatable.append(line.index)
			return
		default:
			return
		}
		let session = sessions[source] ??
				TranslationSession(installedSource: source, target: target)
		sessions[source] = session
		do {
			translations.append((line.index, try await translate(parts, session)))
		} catch {
			sessions[source] = nil
			translatable.append(line.index)
			print("Chat translation \(found.rawValue), \(status): \(error)")
		}
	}

	// A line split at its color escapes: text at even places, escapes at odd ones; by scalars,
	// as a ")" may join the next character
	private func colorParts(_ text: String) -> [String] {
		var parts = [String.UnicodeScalarView()]
		var escape = false
		for scalar in text.unicodeScalars {
			if scalar == "\u{1b}" && !escape {
				escape = true
				parts.append(String.UnicodeScalarView())
			}
			parts[parts.count - 1].append(scalar)
			if escape && scalar == ")" {
				escape = false
				parts.append(String.UnicodeScalarView())
			}
		}
		return parts.map { String($0) }
	}

	// Each colored part alone keeps its color, the spaces around it stay; a part after "(n)" is a
	// player's name, the one before the first color is empty
	private func translate(_ parts: [String], _ session: TranslationSession) async throws
			-> String {
		var parts = parts
		let requests = stride(from: 2, to: parts.count, by: 2)
				.filter { parts[$0].contains(where: \.isLetter) && parts[$0 - 1] != "\u{1b}(n)" }
				.map { TranslationSession.Request(sourceText: parts[$0],
						clientIdentifier: "\($0)") }
		for response in try await session.translations(from: requests) {
			guard let id = response.clientIdentifier, let i = Int(id) else {
				continue
			}
			let lead = parts[i].prefix(while: \.isWhitespace)
			let trail = String(parts[i].reversed().prefix(while: \.isWhitespace))
			parts[i] = lead + response.targetText.trimmingCharacters(in: .whitespaces) + trail
		}
		return parts.joined()
	}

	// The system asks the player to download the languages, only a session from SwiftUI may
	private func download(_ source: Locale.Language, _ target: Locale.Language) async {
		var remove: (() -> Void)?
		await withCheckedContinuation { (done: CheckedContinuation<Void, Never>) in
			downloadEnds[source] = done
			remove = addHiddenView(Color.clear.translationTask(source: source,
					target: target) { session in
				do {
					try await session.prepareTranslation()
				} catch {
					print("Chat translation download: \(error)")
				}
				ChatTranslator.shared.downloadEnds.removeValue(forKey: source)?.resume()
			})
			if remove == nil {
				downloadEnds.removeValue(forKey: source)?.resume()
			}
		}
		remove?()
	}
}

// The system translates from iOS 26 and macOS 26
public func hasChatTranslation() -> Bool {
	if #available(iOS 26.0, macOS 26.0, *) {
		return true
	}
	return false
}

public func translateChatLine(_ index: Int32, _ text: String, _ asked: Bool) {
	guard #available(iOS 26.0, macOS 26.0, *) else {
		return
	}
	MainActor.assumeIsolated {
		ChatTranslator.shared.add(PendingLine(index: index, text: text, asked: asked,
				offer: asked))
	}
}

// The text of the next translation, its line into index; nil without one, else the caller frees it
public func takeChatTranslation(_ index: UnsafeMutablePointer<Int32>)
		-> UnsafeMutablePointer<CChar>? {
	guard #available(iOS 26.0, macOS 26.0, *) else {
		return nil
	}
	guard let line = MainActor.assumeIsolated({ ChatTranslator.shared.takeTranslation() }) else {
		return nil
	}
	index.pointee = line.index
	return strdup(line.text)
}

// -1 without one
public func takeChatTranslatable() -> Int32 {
	guard #available(iOS 26.0, macOS 26.0, *) else {
		return -1
	}
	return MainActor.assumeIsolated {
		ChatTranslator.shared.takeTranslatable() ?? -1
	}
}
