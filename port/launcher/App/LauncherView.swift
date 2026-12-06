// SPDX-License-Identifier: GPL-2.0-or-later
// The launcher window (layout as bloodborne_mac_port's: two pages of two columns, Play at the bottom).
import AppKit
import SwiftUI

struct LauncherView: View {
    static let size = CGSize(width: 880, height: 690)

    @ObservedObject var model: LauncherModel

    private enum Page: Hashable { case general, advanced }
    @State private var page = Page.general

    var body: some View {
        VStack(spacing: 0) {
            header
            Divider()
            // Not a TabView: see bloodborne_mac_port #47 (SwiftUI loop when switching tabs back).
            Picker("", selection: $page) {
                Text("General").tag(Page.general)
                Text("Graphics and performance").tag(Page.advanced)
            }
            .pickerStyle(.segmented)
            .labelsHidden()
            .fixedSize()
            .padding(.top, 10)
            Group {
                switch page {
                case .general: general
                case .advanced: advanced
                }
            }
            .frame(maxWidth: .infinity, maxHeight: .infinity)
            .disabled(model.running)
            .onChange(of: model.settings) { model.save() }
            Divider()
            footer
        }
        .frame(width: LauncherView.size.width, height: LauncherView.size.height)
        .alert("Benchmark", isPresented: Binding(get: { model.benchmarkReport != nil },
                                                set: { if !$0 { model.benchmarkReport = nil } })) {
            Button("Copy") {
                NSPasteboard.general.clearContents()
                NSPasteboard.general.setString(model.benchmarkReport ?? "", forType: .string)
                model.benchmarkReport = nil
            }
            Button("Share on GitHub") { model.shareBenchmark() }
            Button("OK", role: .cancel) { model.benchmarkReport = nil }
        } message: {
            Text(model.benchmarkReport ?? "")
        }
        .sheet(isPresented: $model.showingCrashReport) {
            if let report = model.crashReport {
                CrashReportView(report: report, model: model)
            }
        }
        // (A second .sheet on the same view would never show: SwiftUI presents one per view.)
        .background {
            Color.clear.sheet(isPresented: $model.showingSaves) { SavesView(model: model) }
        }
        .background {
            Color.clear.sheet(isPresented: $model.showingControls) { ControlsView(model: model) }
        }
    }

    // MARK: Header: title, version, the native build's state

    private var header: some View {
        HStack(spacing: 12) {
            Image(nsImage: NSApp.applicationIconImage)
                .resizable()
                .frame(width: 44, height: 44)
            VStack(alignment: .leading, spacing: 2) {
                Text("inFAMOUS Second Son").font(.title2.weight(.semibold))
                Text("ISS for Mac \(model.appVersion)").font(.callout).foregroundStyle(.secondary)
            }
            Spacer()
            nativeBadge
        }
        .padding(.horizontal, 20)
        .padding(.vertical, 12)
    }

    @ViewBuilder private var nativeBadge: some View {
        let help = "The game's code is compiled for Apple Silicon from your own game files, once, at the first start (a failed build falls back to Rosetta). Set ISS_NATIVE=0 in launch.conf to always use Rosetta."
        Group {
            if !model.nativeWanted {
                badge("Rosetta", systemImage: "cpu", tint: .secondary)
            } else {
                switch model.native {
                case .ready?:
                    badge("Native Apple Silicon", systemImage: "checkmark.seal.fill", tint: .green)
                case .failed?:
                    badge("Native build failed: Rosetta", systemImage: "exclamationmark.triangle.fill", tint: .orange)
                case .building(let percent, let left)?:
                    HStack(spacing: 8) {
                        if let percent {
                            ProgressView(value: Double(percent), total: 100).frame(width: 110)
                        } else {
                            ProgressView().controlSize(.small)
                        }
                        VStack(alignment: .leading, spacing: 0) {
                            Text("Building the native game").font(.callout.weight(.medium))
                            Text([percent.map { "\($0)%" }, left.map { $0 <= 1 ? "about a minute left" : "about \($0) min left" }]
                                    .compactMap { $0 }.joined(separator: ", "))
                                .font(.caption).foregroundStyle(.secondary).monospacedDigit()
                        }
                    }
                    .padding(.horizontal, 10).padding(.vertical, 6)
                    .glassCapsule(tint: .accentColor)
                case nil:
                    badge("Native build at the first start", systemImage: "hammer", tint: .secondary)
                }
            }
        }
        .help(help)
    }

    private func badge(_ text: String, systemImage: String, tint: Color) -> some View {
        Label(text, systemImage: systemImage)
            .font(.callout.weight(.medium))
            .foregroundStyle(tint)
            .padding(.horizontal, 10).padding(.vertical, 6)
            .glassCapsule(tint: tint)
    }

    // MARK: Footer: tools, status, Play

    @ViewBuilder private var status: some View {
        if let message = model.exitMessage {
            HStack(spacing: 8) {
                Image(systemName: "exclamationmark.octagon.fill").foregroundStyle(.red)
                Text(message).foregroundStyle(.red).lineLimit(2)
                if model.crashReport != nil {
                    Button("Crash Report…") { model.showingCrashReport = true }.controlSize(.small)
                } else {
                    Button("Show Log", action: model.showLog).controlSize(.small)
                }
            }
        } else if model.running {
            VStack(alignment: .leading, spacing: 2) {
                HStack(spacing: 6) {
                    ProgressView().controlSize(.small)
                    Text(model.detailedPhase.map { "Detailed benchmark, run \($0) of 2: don't touch the controls…" }
                         ?? (model.benchmarking ? "Benchmark running (90 s): don't touch the controls…"
                             : model.stopping ? "Stopping…" : "Game running"))
                }
                if model.preparingShaders && !model.stopping {
                    Text("First start: preparing shaders from your game files, once. The game window opens in about a minute, then compiles for up to a few minutes.")
                        .font(.caption).foregroundStyle(.secondary).fixedSize(horizontal: false, vertical: true)
                }
            }
        } else if let hint = model.powerHint {
            HStack(spacing: 8) {
                Image(systemName: "bolt.badge.clock").foregroundStyle(.orange)
                Text(hint).font(.caption).foregroundStyle(.secondary).fixedSize(horizontal: false, vertical: true)
                Button("Battery Settings…") { model.openBatterySettings() }.controlSize(.small)
            }
        } else if model.benchmarkWaitsForNative && model.canPlay {
            HStack(spacing: 6) {
                Image(systemName: "info.circle").foregroundStyle(.secondary)
                Text(NativeStatus.benchmarkBlockedReason(model.native)).font(.caption).foregroundStyle(.secondary)
            }
        }
    }

    private var footer: some View {
        HStack(spacing: 10) {
            Button { model.showingSaves = true } label: { Label("Saves", systemImage: "tray.full") }
                .toolButton()
            Button { model.showingControls = true } label: { Label("Controls", systemImage: "gamecontroller") }
                .toolButton()
            Button { model.openLogsFolder() } label: { Label("Logs", systemImage: "doc.text.magnifyingglass") }
                .toolButton()
            Menu {
                Button("Benchmark (90 s)") { model.runBenchmark() }
                    .help("90 s at the truck crash (fire, smoke, sparks), standing still, with these settings; your saves are not touched. Results also go to Logs/Benchmarks.")
                Button("Detailed benchmark (about 3 min)") { model.runDetailedBenchmark() }
                    .help("The benchmark scene twice: with these settings, then at half the render scale. Tells whether the graphics chip, the processor or the frame rate cap limits your Mac. Your saved settings are not changed.")
            } label: {
                Label("Benchmark", systemImage: "speedometer")
            }
            .fixedSize()
            .disabled(!model.canBenchmark)
            .help(model.benchmarkWaitsForNative ? NativeStatus.benchmarkBlockedReason(model.native)
                  : "Measure this Mac with these settings. Your saves and settings are not changed.")
            status
                .frame(maxWidth: .infinity, alignment: .leading)
                .padding(.leading, 6)
            if model.running {
                Button(action: { model.stop() }) {
                    Label("Stop", systemImage: "stop.fill").frame(minWidth: 90)
                }
                .controlSize(.large)
                .disabled(model.stopping)
                .help("Close the running game. Save in the game first.")
            } else {
                Button(action: model.play) {
                    Label("Play", systemImage: "play.fill").frame(minWidth: 90)
                }
                .keyboardShortcut(.defaultAction)
                .prominentButton()
                .controlSize(.large)
                .disabled(!model.canPlay)
            }
        }
        .padding(.horizontal, 16)
        .padding(.vertical, 12)
    }

    // MARK: Pages

    private func caption(_ text: String) -> some View {
        Text(text).font(.caption).foregroundStyle(.secondary).fixedSize(horizontal: false, vertical: true)
    }

    private var general: some View {
        HStack(alignment: .top, spacing: 0) {
            Form {
                Section("Display") {
                    Picker("Window", selection: $model.settings.fullscreen) {
                        Text("Windowed").tag(false)
                        Text("Full screen").tag(true)
                    }
                    .pickerStyle(.segmented)
                    Toggle("Stretch to the display", isOn: $model.settings.stretch)
                    caption("Fills 16:10 screens without black bars. Off: the original 16:9 picture.")
                    Picker("Frame pacing", selection: $model.settings.pacing) {
                        ForEach(FramePacing.allCases) { Text($0.label).tag($0) }
                    }
                    .pickerStyle(.segmented)
                    caption("Smooth: even frame times. 60 Hz steps: frames snap to 16.7 / 33.3 ms; can judder below 60 FPS.")
                }
                Section("Language") {
                    Picker("Text", selection: $model.settings.textLanguage) {
                        ForEach(GameLanguage.text, id: \.code) { Text($0.label).tag($0.code) }
                    }
                    Picker("Voices", selection: $model.settings.voiceLanguage) {
                        ForEach(GameLanguage.voices, id: \.name) { Text($0.label).tag($0.name) }
                    }
                    caption("This copy officially has English, Russian, French (Canada), Spanish (Latin America), Portuguese (Brazil) and Turkish; other text languages may show English.")
                }
                Section("Overlays") {
                    Picker("FPS counter", selection: $model.settings.counter) {
                        ForEach(FrameCounter.allCases) { Text($0.label).tag($0) }
                    }
                    .pickerStyle(.segmented)
                    .help("Game: the port's FPS counter. Metal HUD: Apple's Metal Performance HUD (FPS, GPU time, frame pacing, memory). One at a time.")
                }
            }
            .formStyle(.grouped)
            Form {
                Section("Game") {
                    VStack(alignment: .leading, spacing: 4) {
                        HStack {
                            Text("Game folder")
                            Spacer()
                            Button("Choose…", action: model.chooseGameFolder)
                        }
                        let path = model.settings.gameDir?.path ?? "Not chosen"
                        Text(path).font(.caption).foregroundStyle(.secondary).textSelection(.enabled)
                            .lineLimit(1).truncationMode(.middle).help(path)
                        if let problem = model.gameProblem {
                            Label(problem, systemImage: "exclamationmark.triangle.fill")
                                .font(.caption).foregroundStyle(.red)
                        }
                    }
                }
                Section("Launcher") {
                    Toggle("Show this window every time", isOn: $model.settings.showLauncher)
                    caption("Off: the app starts the game at once. Hold \u{2325} (Option) while opening it to see this window.")
                }
                Section("Found a visual bug?") {
                    caption("Note the place, the settings and the time: each session's log is in Logs (~/Library/Logs/ISS), named by its start time.")
                }
            }
            .formStyle(.grouped)
        }
    }

    private var advanced: some View {
        HStack(alignment: .top, spacing: 0) {
            Form {
                Section("Quality") {
                    Picker("Preset", selection: $model.settings.preset) {
                        ForEach(PerformancePreset.allCases) { Text($0.label).tag(PerformancePreset?.some($0)) }
                        if model.settings.preset == nil { Text("Custom").tag(PerformancePreset?.none) }
                    }
                    .pickerStyle(.segmented)
                    caption("Sets detail, frame rate cap, render scale and particles together. Slower (M1/M2 with 16 GB): lower detail, 30 FPS, 67%. Slowest: lowest detail, 30 FPS, 50%, no smoke and sparks.")
                    Picker("Detail", selection: $model.settings.quality) {
                        ForEach(QualityPreset.allCases) { Text($0.label).tag($0) }
                    }
                    .help("Lower and Lowest use the game's own lower settings (particles, high-resolution textures, pedestrians) for slower Macs. Original: as on the PS4.")
                    Picker("Shadow detail", selection: $model.settings.shadowDetail) {
                        ForEach(ShadowDetail.allCases) { Text($0.label).tag($0) }
                    }
                    .pickerStyle(.segmented)
                    caption("Fewer sun-shadow cascades: distant shadows coarser, far fewer draws. Lowest roughly halves the draws in open scenes.")
                }
                Section("Resolution and upscaling") {
                    Picker("Resolution", selection: $model.settings.outputResolution) {
                        ForEach(OutputResolution.allCases) { Text($0.label).tag($0) }
                    }
                    .pickerStyle(.segmented)
                    .help("The game drawn natively at 1440p or 4K instead of 1080p: sharper, and the GPU does more (M3 Max: 1440p about 69 FPS in the city, 4K about 43).")
                    Toggle("Retina", isOn: Binding(
                        get: { model.settings.retina || model.settings.outputResolution != .original },
                        set: { model.settings.retina = $0 }))
                        .disabled(model.settings.outputResolution != .original)
                        .help("The display's full pixels instead of half of them. Always on with 1440p and 4K; at 1080p optional, a few % slower.")
                    Picker("Render scale", selection: $model.settings.renderScale) {
                        ForEach(RenderScale.allCases) { Text($0.label).tag($0) }
                    }
                    .pickerStyle(.segmented)
                    caption("Draws the game at a part of the resolution and scales it up: more FPS where the GPU is the limit, softer picture.")
                    Picker("Upscaler", selection: $model.settings.upscaler) {
                        ForEach(Upscaler.allCases) { Text($0.label).tag($0) }
                    }
                    .pickerStyle(.segmented)
                    caption("FSR 3 / MetalFX rebuild a sharp picture from a smaller one, with the HUD at full size. They only add FPS with render scale below 100%.")
                    if model.settings.upscalerOnlySmooths {
                        HStack(alignment: .top, spacing: 8) {
                            Image(systemName: "exclamationmark.triangle.fill").foregroundStyle(.orange)
                            VStack(alignment: .leading, spacing: 6) {
                                Text("At 100% render scale \(model.settings.upscaler.label) has nothing to upscale: it only smooths edges and costs about 1.5 ms a frame (fewer FPS).")
                                    .font(.callout).fixedSize(horizontal: false, vertical: true)
                                HStack {
                                    Button("Use 75%") { model.settings.renderScale = .p75 }
                                    Button("Turn the upscaler off") { model.settings.upscaler = .off }
                                }
                                .controlSize(.small)
                            }
                        }
                        .padding(8)
                        .glassPanel(tint: .orange)
                    }
                }
            }
            .formStyle(.grouped)
            Form {
                Section("Frame rate") {
                    Picker("Frame rate cap", selection: $model.settings.fpsCap) {
                        ForEach(FrameRateCap.allCases) { Text($0.label).tag($0) }
                    }
                    .pickerStyle(.segmented)
                    caption("30 FPS is steadier on slower Macs than an uneven 35-50.")
                    Picker("Hold frame rate", selection: $model.settings.holdFrameRate) {
                        ForEach(HoldFrameRate.allCases) { Text($0.label).tag($0) }
                    }
                    .pickerStyle(.segmented)
                    .help("When the frame rate stays below this target, the game lowers its own draw distance, detail and number of objects and lights in steps, and restores them after a few seconds of spare time.")
                    caption("Below this target the game lowers its own detail in heavy scenes, and restores it later.")
                    Toggle("Fast shader math", isOn: $model.settings.fastShaderMath)
                    caption("Up to 9% more FPS in heavy scenes (fire, smoke). A change recompiles the shaders at the next start.")
                }
                Section("GPU particles") {
                    Picker("Smoke and sparks", selection: $model.settings.particles) {
                        ForEach(ParticleMode.allCases) { Text($0.label).tag($0) }
                    }
                    .help("Smoke, sparks, neon and rain are simulated on the GPU. Auto: shared memory (the default, fastest). Off: no GPU particles, but slower on most Macs and it crashed on macOS 26. All particles: exactly as on the PS4, much slower.")
                    caption("Auto is the fastest. Off is slower on most Macs; All particles is exact but much slower.")
                    Toggle("Fire and smoke at half resolution", isOn: $model.settings.particlesHalf)
                    caption("Up to 13% more FPS in fire scenes when the GPU is the limit; slightly softer flames.")
                }
                Section("Renderer") {
                    Toggle("Native GPU process", isOn: $model.settings.gpuProcess)
                    caption("The renderer runs natively next to the game. Turn off only to test a problem under Rosetta.")
                }
            }
            .formStyle(.grouped)
        }
    }
}

/// The game stopped with an error: what happened, and a report to keep with the artifact notes.
private struct CrashReportView: View {
    let report: CrashReport
    @ObservedObject var model: LauncherModel
    @Environment(\.dismiss) private var dismiss
    @State private var copied = false

    var body: some View {
        VStack(alignment: .leading, spacing: 12) {
            Text("The game stopped").font(.title2.bold())
            Text(report.summary)
            ScrollView {
                Text(report.report)
                    .font(.system(.caption, design: .monospaced))
                    .textSelection(.enabled)
                    .frame(maxWidth: .infinity, alignment: .leading)
                    .padding(8)
            }
            .background(Color(nsColor: .textBackgroundColor))
            .clipShape(RoundedRectangle(cornerRadius: 6))
            HStack(spacing: 8) {
                if model.preparingCrashBundle {
                    ProgressView().controlSize(.small)
                    Text("Collecting macOS's crash reports and the log…").font(.caption).foregroundStyle(.secondary)
                } else if let bundle = model.crashBundle {
                    Image(systemName: "doc.zipper").foregroundStyle(.secondary)
                    Text("Diagnostics: \(bundle.lastPathComponent)").font(.caption).foregroundStyle(.secondary)
                        .textSelection(.enabled)
                    Button("Show in Finder") { model.showCrashBundle(bundle) }.controlSize(.small)
                }
            }
            HStack {
                Button("Show Log in Finder", action: model.showLog)
                Spacer()
                if copied { Text("Copied").foregroundStyle(.secondary) }
                Button("Copy Report") {
                    model.copyCrashReport()
                    copied = true
                }
                Button("Close") { dismiss() }
                    .keyboardShortcut(.defaultAction)
            }
        }
        .padding(20)
        .frame(width: 760, height: 560)
    }
}

// MARK: Liquid Glass on macOS 26 and later (the app runs on macOS 15 too: plain styles there).

private extension View {
    @ViewBuilder func glassCapsule(tint: Color) -> some View {
        if #available(macOS 26.0, *) {
            self.glassEffect(.regular.tint(tint.opacity(0.18)), in: .capsule)
        } else {
            self.background(tint.opacity(0.12), in: Capsule())
        }
    }

    @ViewBuilder func glassPanel(tint: Color) -> some View {
        if #available(macOS 26.0, *) {
            self.glassEffect(.regular.tint(tint.opacity(0.15)), in: .rect(cornerRadius: 12))
        } else {
            self.background(tint.opacity(0.12), in: RoundedRectangle(cornerRadius: 8))
        }
    }

    @ViewBuilder func toolButton() -> some View {
        if #available(macOS 26.0, *) { self.buttonStyle(.glass) } else { self.buttonStyle(.bordered) }
    }

    @ViewBuilder func prominentButton() -> some View {
        if #available(macOS 26.0, *) { self.buttonStyle(.glassProminent) } else { self.buttonStyle(.borderedProminent) }
    }
}
