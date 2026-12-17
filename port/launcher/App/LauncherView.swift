// SPDX-License-Identifier: GPL-2.0-or-later
// The launcher window (layout as bloodborne_mac_port's: two pages of two columns, Play at the bottom).
import AppKit
import SwiftUI

struct LauncherView: View {
    static let size = CGSize(width: 880, height: 690)

    @ObservedObject var model: LauncherModel

    enum Page: Hashable { case general, advanced }
    @State private var page: Page

    init(model: LauncherModel, page: Page = .general) {
        self.model = model
        _page = State(initialValue: page)
    }

    var body: some View {
        VStack(spacing: 0) {
            header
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
            statusRow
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
        VStack(spacing: 14) {
            HStack(spacing: 14) {
                Image(nsImage: model.gameIcon ?? NSApp.applicationIconImage)
                    .resizable()
                    .frame(width: 56, height: 56)
                    .shadow(color: .black.opacity(0.25), radius: 6, y: 3)
                VStack(alignment: .leading, spacing: 2) {
                    Text("inFAMOUS Second Son").font(.system(size: 22, weight: .bold))
                    Text("ISS for Mac \(model.appVersion)").font(.callout).foregroundStyle(.secondary)
                }
                Spacer()
                nativeBadge
            }
            // Not a TabView: see bloodborne_mac_port #47 (SwiftUI loop when switching tabs back).
            Picker("", selection: $page) {
                Label("General", systemImage: "gearshape").tag(Page.general)
                Label("Graphics and performance", systemImage: "sparkles.tv").tag(Page.advanced)
            }
            .pickerStyle(.segmented)
            .labelsHidden()
            .controlSize(.large)
            .fixedSize()
        }
        .padding(.horizontal, 24)
        .padding(.top, 34)   // under the traffic lights (full-size content view)
        .padding(.bottom, 12)
        .background {
            LinearGradient(colors: [Color(red: 0.75, green: 0.12, blue: 0.10).opacity(0.22),
                                    Color(red: 0.20, green: 0.35, blue: 0.85).opacity(0.10), .clear],
                           startPoint: .topLeading, endPoint: .bottomTrailing)
        }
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

    @ViewBuilder private var statusRow: some View {
        if hasStatus {
            status
                .frame(maxWidth: .infinity, alignment: .leading)
                .padding(.horizontal, 20)
                .padding(.top, 10)
        }
    }

    private var hasStatus: Bool {
        model.exitMessage != nil || model.running || model.powerHint != nil
            || (model.benchmarkWaitsForNative && model.canPlay)
    }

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
            Spacer()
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
        .padding(.horizontal, 20)
        .padding(.vertical, 14)
    }

    // MARK: Pages

    private func caption(_ text: String) -> some View {
        Text(text).font(.caption).foregroundStyle(.secondary).fixedSize(horizontal: false, vertical: true)
    }

    /// A section title with a symbol, as in System Settings.
    private func title(_ text: String, _ symbol: String) -> some View {
        Label(text, systemImage: symbol).font(.headline)
    }

    /// A row label with a one-line explanation under it (grouped forms show the second Text as a subtitle).
    private func label(_ text: String, _ subtitle: String) -> some View {
        VStack(alignment: .leading, spacing: 2) {
            Text(text)
            Text(subtitle).font(.caption).foregroundStyle(.secondary).fixedSize(horizontal: false, vertical: true)
        }
    }

    private var general: some View {
        HStack(alignment: .top, spacing: 0) {
            Form {
                Section { 
                    Picker(selection: $model.settings.fullscreen) {
                        Text("Windowed").tag(false)
                        Text("Full screen").tag(true)
                    } label: { Text("Window") }
                    .pickerStyle(.segmented)
                    Toggle(isOn: $model.settings.stretch) {
                        label("Stretch to the display", "Fills 16:10 screens without black bars. Off: the original 16:9.")
                    }
                    Picker(selection: $model.settings.pacing) {
                        ForEach(FramePacing.allCases) { Text($0.label).tag($0) }
                    } label: {
                        label("Frame pacing", "Smooth: even frame times. 60 Hz steps: 16.7 / 33.3 ms, can judder below 60.")
                    }
                } header: { title("Display", "display") }
                Section {
                    Picker("Text", selection: $model.settings.textLanguage) {
                        ForEach(GameLanguage.text, id: \.code) { Text($0.label).tag($0.code) }
                    }
                    Picker("Voices", selection: $model.settings.voiceLanguage) {
                        ForEach(GameLanguage.voices, id: \.name) { Text($0.label).tag($0.name) }
                    }
                } header: { title("Language", "globe") } footer: {
                    caption("This copy officially has English, Russian, French (Canada), Spanish (Latin America), Portuguese (Brazil) and Turkish; other text languages may show English.")
                }
            }
            .formStyle(.grouped)
            Form {
                Section {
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
                } header: { title("Game", "folder") }
                Section {
                    Picker(selection: $model.settings.counter) {
                        ForEach(FrameCounter.allCases) { Text($0.label).tag($0) }
                    } label: {
                        label("FPS counter", "Game: the port's counter. Metal HUD: Apple's (GPU time, memory).")
                    }
                    .pickerStyle(.segmented)
                    Toggle(isOn: $model.settings.showLauncher) {
                        label("Show this window every time", "Off: the game starts at once. Hold \u{2325} while opening to see it.")
                    }
                } header: { title("Overlays and launcher", "rectangle.on.rectangle") } footer: {
                    caption("Found a visual bug? Note the place, the settings and the time: each session's log is in Logs, named by its start time.")
                }
            }
            .formStyle(.grouped)
        }
    }

    private var advanced: some View {
        HStack(alignment: .top, spacing: 0) {
            Form {
                Section {
                    Picker(selection: $model.settings.outputResolution) {
                        ForEach(OutputResolution.allCases) { Text($0.label).tag($0) }
                    } label: {
                        label("Resolution", "Drawn natively: sharper, more GPU work.")
                    }
                    .pickerStyle(.segmented)
                    .help("The game drawn natively at 1440p or 4K instead of 1080p (M3 Max: 1440p about 69 FPS in the city, 4K about 43).")
                    Toggle(isOn: Binding(
                        get: { model.settings.retina || model.settings.outputResolution != .original },
                        set: { model.settings.retina = $0 })) {
                        label("Retina", "Full display pixels. Always on at 1440p and 4K.")
                    }
                    .disabled(model.settings.outputResolution != .original)
                    VStack(alignment: .leading, spacing: 8) {
                        label("Render scale", "A part of the resolution, scaled up: more FPS when the GPU is the limit.")
                        Picker("Render scale", selection: $model.settings.renderScale) {
                            ForEach(RenderScale.allCases) { Text($0.label).tag($0) }
                        }
                        .pickerStyle(.segmented)
                        .labelsHidden()
                    }
                    Picker(selection: $model.settings.upscaler) {
                        ForEach(Upscaler.allCases) { Text($0.label).tag($0) }
                    } label: {
                        label("Upscaler", "Adds FPS only below 100% render scale.")
                    }
                    .pickerStyle(.segmented)
                    .help("FSR 3 / MetalFX rebuild a sharp picture from a smaller one, with the HUD at full size, in place of the game's anti-aliasing.")
                    if model.settings.upscaler == .metalfx {
                        let weights = NeuralWeights.installed(data: model.layout.data)
                        Toggle(isOn: Binding(get: { model.settings.neural && weights },
                                             set: { model.settings.neural = $0 })) {
                            label("DLSS 5 neural rendering (experimental)",
                                  weights ? "Before MetalFX. Costs a lot of FPS: best at 50% render scale. Settings in the overlay (⌘,)."
                                          : "Needs your own network weights in \(NeuralWeights.folder(data: model.layout.data).path): see the README.")
                        }
                        .disabled(!weights)
                    }
                    if model.settings.upscalerOnlySmooths {
                        HStack(alignment: .top, spacing: 10) {
                            Image(systemName: "exclamationmark.triangle.fill").foregroundStyle(.orange).font(.title3)
                            VStack(alignment: .leading, spacing: 8) {
                                Text("\(model.settings.upscaler.label) at 100% has nothing to upscale")
                                    .font(.callout.weight(.semibold))
                                Text("It only smooths edges and costs about 1.5 ms a frame: fewer FPS. Lower the render scale to gain FPS.")
                                    .font(.callout).fixedSize(horizontal: false, vertical: true)
                                HStack {
                                    Button("Use 75%") { model.settings.renderScale = .p75 }
                                    Button("Turn the upscaler off") { model.settings.upscaler = .off }
                                }
                                .controlSize(.small)
                            }
                        }
                        .padding(10)
                        .frame(maxWidth: .infinity, alignment: .leading)
                        .glassPanel(tint: .orange)
                    }
                } header: { title("Resolution and upscaling", "arrow.up.left.and.arrow.down.right") }
                Section {
                    Picker(selection: $model.settings.preset) {
                        ForEach(PerformancePreset.allCases) { Text($0.label).tag(PerformancePreset?.some($0)) }
                        if model.settings.preset == nil { Text("Custom").tag(PerformancePreset?.none) }
                    } label: {
                        label("Preset", "Sets detail, cap, scale and particles together.")
                    }
                    .pickerStyle(.segmented)
                    .help("Slower Mac (for example M1 or M2 with 16 GB): lower detail, 30 FPS, 67% render scale. Slowest: lowest detail, 30 FPS, 50%, no smoke and sparks.")
                    Picker(selection: $model.settings.quality) {
                        ForEach(QualityPreset.allCases) { Text($0.label).tag($0) }
                    } label: {
                        label("Detail", "The game's own lower settings for slower Macs.")
                    }
                    .help("Lower and Lowest: fewer particles, high-resolution textures and pedestrians. Original: as on the PS4.")
                    Picker(selection: $model.settings.shadowDetail) {
                        ForEach(ShadowDetail.allCases) { Text($0.label).tag($0) }
                    } label: {
                        label("Shadow detail", "Fewer far shadows, far fewer draws.")
                    }
                    .pickerStyle(.segmented)
                } header: { title("Quality", "slider.horizontal.3") }
            }
            .formStyle(.grouped)
            Form {
                Section {
                    Picker(selection: $model.settings.fpsCap) {
                        ForEach(FrameRateCap.allCases) { Text($0.label).tag($0) }
                    } label: {
                        label("Frame rate cap", "30 is steadier than an uneven 35-50.")
                    }
                    .pickerStyle(.segmented)
                    Picker(selection: $model.settings.holdFrameRate) {
                        ForEach(HoldFrameRate.allCases) { Text($0.label).tag($0) }
                    } label: {
                        label("Hold frame rate", "Below it the game lowers its detail in heavy scenes.")
                    }
                    .pickerStyle(.segmented)
                    .help("When the frame rate stays below this target, the game lowers its own draw distance, detail and number of objects and lights in steps, and restores them after a few seconds of spare time.")
                    Toggle(isOn: $model.settings.fastShaderMath) {
                        label("Fast shader math", "Up to 9% more FPS in fire and smoke.")
                    }
                    .help("Lets Metal use its faster float arithmetic. A change recompiles the shaders at the next start.")
                } header: { title("Frame rate", "gauge.with.dots.needle.67percent") }
                Section {
                    Picker(selection: $model.settings.particles) {
                        ForEach(ParticleMode.allCases) { Text($0.label).tag($0) }
                    } label: {
                        label("Smoke and sparks", "Auto is the fastest.")
                    }
                    .help("Smoke, sparks, neon and rain are simulated on the GPU. Auto: shared memory (the default, fastest). Off: no GPU particles, but slower on most Macs and it crashed on macOS 26. All particles: exactly as on the PS4, much slower.")
                    Picker(selection: $model.settings.particleResolution) {
                        ForEach(ParticleResolution.allCases) { Text($0.label).tag($0) }
                    } label: {
                        label("Fire and smoke resolution", "Half: up to 13% more FPS in fire scenes.")
                    }
                    .pickerStyle(.segmented)
                    .help("Fire and smoke are drawn at a lower resolution and blended over the picture. Half looks the same in play. Quarter draws the smoke at a quarter (fire stays at half) and adds about 3% in fire scenes at 4K.")
                } header: { title("GPU particles", "flame") }
                Section {
                    Toggle(isOn: $model.settings.gpuProcess) {
                        label("Native GPU process", "Turn off only to test a problem under Rosetta.")
                    }
                } header: { title("Renderer", "cpu") }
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
// LAUNCHER_SNAPSHOT builds (offscreen screenshots of the window) use the plain styles: glass is not captured.
#if LAUNCHER_SNAPSHOT
private let glassAvailable = false
#else
private var glassAvailable: Bool { if #available(macOS 26.0, *) { true } else { false } }
#endif

private extension View {
    @ViewBuilder func glassCapsule(tint: Color) -> some View {
        if #available(macOS 26.0, *), glassAvailable {
            self.glassEffect(.regular.tint(tint.opacity(0.18)), in: .capsule)
        } else {
            self.background(tint.opacity(0.12), in: Capsule())
        }
    }

    @ViewBuilder func glassPanel(tint: Color) -> some View {
        if #available(macOS 26.0, *), glassAvailable {
            self.glassEffect(.regular.tint(tint.opacity(0.15)), in: .rect(cornerRadius: 12))
        } else {
            self.background(tint.opacity(0.12), in: RoundedRectangle(cornerRadius: 8))
        }
    }

    @ViewBuilder func toolButton() -> some View {
        if #available(macOS 26.0, *), glassAvailable { self.buttonStyle(.glass) } else { self.buttonStyle(.bordered) }
    }

    @ViewBuilder func prominentButton() -> some View {
        if #available(macOS 26.0, *), glassAvailable { self.buttonStyle(.glassProminent) } else { self.buttonStyle(.borderedProminent) }
    }
}
