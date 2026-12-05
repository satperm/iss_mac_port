// SPDX-License-Identifier: GPL-2.0-or-later
// State of the experimental native Apple Silicon build (port/native, run_macos.sh): the newest folder in
// ~/Library/Caches/ISS-Native holds liblifted.dylib when it is ready, else build.log with "progress N/M" lines.
import Foundation

enum NativeStatus: Equatable {
    case ready
    case building(percent: Int?)
    case failed

    var text: String {
        switch self {
        case .ready: return "Native Apple Silicon build ready"
        case .building(let p): return p.map { "Building the native game: \($0)%" } ?? "Building the native game…"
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
        guard let log = try? String(contentsOf: dir.appendingPathComponent("build.log"), encoding: .utf8) else { return nil }
        return parse(log)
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
