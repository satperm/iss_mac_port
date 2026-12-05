// SPDX-License-Identifier: GPL-2.0-or-later
// State of the experimental native Apple Silicon build (port/native, run_macos.sh): the newest folder in
// ~/Library/Caches/ISS-Native holds liblifted.dylib when it is ready, else build.log with "progress N/M" lines.
import Foundation

enum NativeStatus: Equatable {
    case ready
    case building(percent: Int?, minutesLeft: Int? = nil)
    case failed

    var text: String {
        switch self {
        case .ready: return "Native Apple Silicon build ready"
        case .building(let p, let left):
            guard let p else { return "Building the native game for this Mac…" }
            return "Building the native game: \(p)%" + (left.map { $0 <= 1 ? ", about a minute left" : ", about \($0) min left" } ?? "")
        case .failed: return "Native build failed: playing under Rosetta"
        }
    }

    static func current(cache: URL = FileManager.default.homeDirectoryForCurrentUser
                            .appendingPathComponent("Library/Caches/ISS-Native")) -> NativeStatus? {
        let fm = FileManager.default
        guard let dirs = try? fm.contentsOfDirectory(at: cache, includingPropertiesForKeys: [.contentModificationDateKey]),
              let dir = dirs.max(by: {
                  ((try? $0.resourceValues(forKeys: [.contentModificationDateKey]).contentModificationDate) ?? .distantPast) <
                  ((try? $1.resourceValues(forKeys: [.contentModificationDateKey]).contentModificationDate) ?? .distantPast)
              }) else { return nil }
        if fm.fileExists(atPath: dir.appendingPathComponent("liblifted.dylib").path) { return .ready }
        let logURL = dir.appendingPathComponent("build.log")
        guard let log = try? String(contentsOf: logURL, encoding: .utf8) else { return nil }
        let status = parse(log)
        // Time left from the rate so far (the log is created when the build starts).
        if case .building(let p?, _) = status, p >= 5,
           let started = try? logURL.resourceValues(forKeys: [.creationDateKey]).creationDate {
            let elapsed = Date().timeIntervalSince(started)
            return .building(percent: p, minutesLeft: Int((elapsed * Double(100 - p) / Double(p) / 60).rounded(.up)))
        }
        return status
    }

    static func parse(_ log: String) -> NativeStatus {
        if log.contains("FAILED") { return .failed }
        for line in log.split(separator: "\n").reversed() where line.hasPrefix("progress ") {
            let parts = line.dropFirst("progress ".count).split(separator: "/")
            if parts.count == 2, let done = Int(parts[0]), let total = Int(parts[1]), total > 0 {
                return .building(percent: min(99, done * 100 / total))
            }
        }
        return .building(percent: nil)
    }
}

extension NativeStatus {
    /// The settings summary with the process line naming the native build when it will run (a ready build on Apple
    /// Silicon, ISS_NATIVE not 0): "GPU process" is the Rosetta path's label.
    static func summary(_ items: [String], native: Bool = NativeStatus.willRunNative()) -> [String] {
        native ? items.map { $0 == "GPU process" || $0 == "single process" ? "native build" : $0 } : items
    }

    static func willRunNative(env: [String: String] = ProcessInfo.processInfo.environment) -> Bool {
        #if arch(arm64)
        return env["ISS_NATIVE"] != "0" && current() == .ready
        #else
        return false
        #endif
    }
}
