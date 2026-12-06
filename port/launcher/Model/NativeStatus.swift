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
                            .appendingPathComponent("Library/Caches/ISS-Native"), now: Date = Date()) -> NativeStatus? {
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
        // A build that was stopped (the game quit while building) leaves its log behind: not building any more.
        if case .building = status, stale(logURL, now: now) { return nil }
        // Time left from the rate so far (the log is created when the build starts).
        if case .building(let p?, _) = status, p >= 5,
           let started = try? logURL.resourceValues(forKeys: [.creationDateKey]).creationDate {
            let elapsed = now.timeIntervalSince(started)
            return .building(percent: p, minutesLeft: Int((elapsed * Double(100 - p) / Double(p) / 60).rounded(.up)))
        }
        return status
    }

    /// The build writes a line at least every 5 s while compiling; its silent steps (images, lift) take under a
    /// minute even on an M1 Air.
    static let staleAfter: TimeInterval = 90

    static func stale(_ log: URL, now: Date = Date()) -> Bool {
        guard let modified = try? log.resourceValues(forKeys: [.contentModificationDateKey]).contentModificationDate
        else { return true }
        return now.timeIntervalSince(modified) > staleAfter
    }

    /// A native build is running now (the launcher's benchmark waits for it).
    static func buildingNow(cache: URL = FileManager.default.homeDirectoryForCurrentUser
                                .appendingPathComponent("Library/Caches/ISS-Native")) -> Bool {
        if case .building = current(cache: cache) { return true }
        return false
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
    /// 0...1 while building with a known percentage (the launcher's progress bar).
    var fraction: Double? {
        if case .building(let p?, _) = self { return Double(p) / 100 }
        return nil
    }

    /// The benchmarks wait until the native game is built: a run started during the build measures the build, and
    /// a first start builds before the game runs. `nativeWanted`: Apple Silicon and ISS_NATIVE not 0. No build
    /// yet (nil) blocks too: the next start builds. A failed build plays under Rosetta, so it doesn't block.
    static func blocksBenchmark(_ status: NativeStatus?, nativeWanted: Bool) -> Bool {
        guard nativeWanted else { return false }
        switch status {
        case .ready?, .failed?: return false
        case .building?, nil: return true
        }
    }

    /// Why the benchmark buttons are off, for their tooltip; nil when they are on.
    static func benchmarkBlockedReason(_ status: NativeStatus?) -> String {
        if case .building = status { return "Available when the native build is finished (\(status!.text.lowercased()))." }
        return "Available after the native build: press Play once, the first start builds the game for this Mac (a few minutes)."
    }

    /// The settings summary with the process line naming the native build when it will run (a ready build on Apple
    /// Silicon, ISS_NATIVE not 0): "GPU process" is the Rosetta path's label.
    static func summary(_ items: [String], native: Bool = NativeStatus.willRunNative()) -> [String] {
        native ? items.map { $0 == "GPU process" || $0 == "single process" ? "native build" : $0 } : items
    }

    /// The native build is wanted on this Mac: Apple Silicon, ISS_NATIVE not 0 in the environment or launch.conf.
    static func wanted(env: [String: String] = ProcessInfo.processInfo.environment, launchConf: String = "") -> Bool {
        #if arch(arm64)
        if env["ISS_NATIVE"] == "0" { return false }
        for line in launchConf.split(separator: "\n") {
            let t = line.trimmingCharacters(in: .whitespaces).replacingOccurrences(of: "'", with: "")
                .replacingOccurrences(of: "\"", with: "")
            if t == "ISS_NATIVE=0" || t == "export ISS_NATIVE=0" { return false }
        }
        return true
        #else
        return false
        #endif
    }

    static func willRunNative(env: [String: String] = ProcessInfo.processInfo.environment) -> Bool {
        #if arch(arm64)
        return env["ISS_NATIVE"] != "0" && current() == .ready
        #else
        return false
        #endif
    }
}
