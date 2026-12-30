// SPDX-License-Identifier: GPL-2.0-or-later
// ISS launcher settings: port/launch.conf, shell assignments that run_macos.sh reads (the app
// sources it too). Lines the launcher does not know are kept as they are.
import Foundation

enum FramePacing: String, CaseIterable, Identifiable {
    case smooth = "0", vblank60 = "60"
    var id: String { rawValue }
    var label: String { self == .smooth ? "Smooth (uncapped)" : "60 Hz steps" }
}

/// The frame rate cap (TLG_FPS_LIMIT): the display's refresh rate (at most 120) unless a lower cap is
/// chosen. 30 suits slower Macs: steadier than an uneven 35-50.
enum FrameRateCap: String, CaseIterable, Identifiable {
    case display = "", fps60 = "60", fps30 = "30"
    var id: String { rawValue }
    var label: String {
        switch self {
        case .display: "Display"
        case .fps60: "60"
        case .fps30: "30"
        }
    }
}

/// The game's render size as a percentage of 1080p (TLG_RENDER_SCALE, the eboot's native resolution
/// patch): fewer pixels to shade on slower Macs; the picture is scaled up to the window.
enum RenderScale: String, CaseIterable, Identifiable {
    case full = "", p85 = "85", p75 = "75", p67 = "67", p50 = "50", p33 = "33", p25 = "25"
    var id: String { rawValue }
    var label: String { self == .full ? "100%" : "\(rawValue)%" }
}

/// The game's output resolution (TLG_NATIVE_OUTPUT, the eboot's native resolution patch): the
/// original 1080p frame, or the game drawn natively at 1440p or 4K. Wins over tlg.ini's iss_native_output.
enum OutputResolution: String, CaseIterable, Identifiable {
    case original = "", p1440 = "2", p4K = "4"
    var id: String { rawValue }
    var label: String {
        switch self {
        case .original: "1080p"
        case .p1440: "1440p"
        case .p4K: "4K"
        }
    }
    /// The temporal upscaler's target (TLG_ISS_OUTPUT; its default is 1920x1080, #254).
    var upscalerTarget: String? {
        switch self {
        case .original: nil
        case .p1440: "2560x1440"
        case .p4K: "3840x2160"
        }
    }
}

/// Temporal upscaler (TLG_ISS_UPSCALER, with the game-side jitter hooks TLG_ISS_TEMPORAL): replaces the
/// game's anti-aliasing; below 100% render scale it upscales to 1080p with the HUD drawn at full size.
enum Upscaler: String, CaseIterable, Identifiable {
    case off = "", fsr = "fsr", metalfx = "metalfx"
    var id: String { rawValue }
    var label: String {
        switch self {
        case .off: "Off"
        case .fsr: "FSR 3"
        case .metalfx: "MetalFX"
        }
    }
}

/// The player's own DLSS 5 neural-rendering weights, extracted from nvngx_dlssnr.dll (never shipped):
/// <data>/dlss5/NeuralRendering-Small.dlssmodel, optionally NeuralRendering.dlssmodel (the large network).
enum NeuralWeights {
    static func folder(data: URL) -> URL { data.appendingPathComponent("dlss5") }
    static func installed(data: URL) -> Bool {
        FileManager.default.fileExists(atPath: folder(data: data).appendingPathComponent("NeuralRendering-Small.dlssmodel").path)
    }
}

/// Hold frame rate (TLG_QUALITY_TARGET_FPS): the game's own dynamic quality levels, raised when the frame
/// rate stays under the target and given back after a few seconds of spare time (gpu/shim/tlg_quality.h).
enum HoldFrameRate: String, CaseIterable, Identifiable {
    case off = "", fps30 = "30", fps45 = "45", fps60 = "60"
    var id: String { rawValue }
    var label: String { self == .off ? "Off" : rawValue }
}

/// How many sun-shadow cascades the game draws (TLG_SHADOW_CASCADES): Full leaves the variable unset;
/// fewer cascades mean far fewer draws in open scenes, with coarser or missing distant shadows.
enum ShadowDetail: String, CaseIterable, Identifiable {
    case full = "", lower = "-2", lowest = "-3"
    var id: String { rawValue }
    var label: String {
        switch self {
        case .full: "Full"
        case .lower: "Lower"
        case .lowest: "Lowest"
        }
    }
}

/// How large fire and smoke are drawn (TLG_PARTICLES_HALF, TLG_PARTICLES_DIV): full resolution, half, or a
/// quarter of each side. Quarter measured +4% in the burning village at 4K (M3 Max, 37.5 -> 39.0 FPS), softer
/// flames; truck +0.7%.
enum ParticleResolution: String, CaseIterable, Identifiable {
    case full, half, quarter
    var id: String { rawValue }
    var label: String {
        switch self {
        case .full: "Full"
        case .half: "Half"
        case .quarter: "Quarter"
        }
    }
}

/// One frame counter at a time: the game's own FPS counter (TLG_SHOW_FPS) or Apple's Metal
/// Performance HUD (MTL_HUD_ENABLED).
enum FrameCounter: String, CaseIterable, Identifiable {
    case off, game, metal
    var id: String { rawValue }
    var label: String {
        switch self {
        case .off: "Off"
        case .game: "Game"
        case .metal: "Metal HUD"
        }
    }
}

enum QualityPreset: String, CaseIterable, Identifiable {
    case original = "", low = "low", lowest = "office"
    var id: String { rawValue }
    var label: String {
        switch self {
        case .original: "Original"
        case .low: "Lower"
        case .lowest: "Lowest"
        }
    }
}

/// How the game gets the results of its GPU particle simulation (smoke, sparks, neon, rain): it
/// reads survivor counts back from GPU memory every frame. Shared: the GPU writes straight into
/// the game's memory (TLG_UNIFIED_MEMORY) and the game reads the counts one frame later
/// (TLG_PARTICLE_LATE_READ). Precise: copies, read back on demand (TLG_READBACKS=2, as the Windows
/// port; slow). Off: Relaxed readbacks, the game never sees the counts and draws no GPU particles.
enum ParticleMode: String, CaseIterable, Identifiable {
    case auto = "", off = "off", precise = "precise", shared = "shared"
    var id: String { rawValue }
    var label: String {
        switch self {
        case .auto: "Auto"
        case .off: "Off"
        case .precise: "All particles"
        case .shared: "Shared memory"
        }
    }
}

/// Text: the PS4 system language (TLG_LANGUAGE), which also picks the voices unless a voice
/// language is chosen (TLG_AUDIO_LANGUAGE: the game's art/cache/lang_<name>_audio packs).
enum GameLanguage {
    static let text: [(code: String, label: String)] = [
        ("1", "English (US)"), ("18", "English (UK)"), ("8", "Russian"), ("2", "French"),
        ("22", "French (Canada)"), ("4", "German"), ("5", "Italian"), ("3", "Spanish"),
        ("20", "Spanish (Latin America)"), ("7", "Portuguese"), ("17", "Portuguese (Brazil)"),
        ("16", "Polish"), ("6", "Dutch"), ("19", "Turkish"), ("14", "Danish"), ("12", "Finnish"),
        ("15", "Norwegian"), ("13", "Swedish"),
    ]
    static let voices: [(name: String, label: String)] = [
        ("", "Same as text"), ("english", "English"), ("russian", "Russian"), ("french", "French"),
        ("german", "German"), ("italian", "Italian"), ("spanish", "Spanish"), ("portuguese", "Portuguese"),
        ("polish", "Polish"), ("dutch", "Dutch"), ("turkish", "Turkish"),
    ]
}

/// One choice that sets detail, frame rate cap, render scale and GPU particles together. Slower Macs
/// (fewer GPU cores, 4 performance cores) are limited by the GPU first: fewer pixels and a 30 FPS cap
/// give a steady picture. Nothing is measured on such Macs yet: the values are a starting point.
enum PerformancePreset: String, CaseIterable, Identifiable {
    case standard, slower, slowest
    var id: String { rawValue }
    var label: String {
        switch self {
        case .standard: "Default"
        case .slower: "Slower Mac"
        case .slowest: "Slowest"
        }
    }
    var quality: QualityPreset {
        switch self {
        case .standard: .original
        case .slower: .low
        case .slowest: .lowest
        }
    }
    var fpsCap: FrameRateCap { self == .standard ? .display : .fps30 }
    var renderScale: RenderScale {
        switch self {
        case .standard: .full
        case .slower: .p67
        case .slowest: .p50
        }
    }
    /// Auto for every preset: Off (no shared memory, write-tracked guest pages) measured 23-25% slower on an
    /// M3 Max (truck 85 -> 65, village 77 -> 59) and crashed Rosetta on macOS 26.6 (issue #71).
    var particles: ParticleMode { .auto }
    /// Fire and smoke at half resolution on every preset (2026-12-02, owner looked at it: village 1080p
    /// 77.2 -> 83.1 FPS, 4K: Lower 32.1 -> 36.4; truck, bridge, Seattle unchanged).
    var particleResolution: ParticleResolution { .half }
    var shadowDetail: ShadowDetail { .full }
}

struct LaunchSettings: Equatable {
    var gameDir: URL?
    var showLauncher = true
    var fullscreen = true
    var stretch = true
    var pacing = FramePacing.smooth
    var showFPS = true
    var metalHUD = false
    var quality = QualityPreset.original
    var fpsCap = FrameRateCap.display
    var renderScale = RenderScale.full
    var outputResolution = OutputResolution.original
    /// TLG_HIGH_DPI: a drawable in the display's pixels (Retina) instead of points: sharper with
    /// Resolution 1440p/4K, a few % slower.
    var retina = false
    var upscaler = Upscaler.off
    /// Experimental DLSS 5 neural rendering (TLG_NEURAL) before MetalFX; needs the player's own weights
    /// (NeuralWeights). Written only with MetalFX.
    var neural = false
    /// TLG_FAST_SHADER_MATH: shaders without Metal's precise float forms (more FPS where the GPU is the limit).
    var fastShaderMath = true
    var holdFrameRate = HoldFrameRate.off
    var shadowDetail = ShadowDetail.full
    var particles = ParticleMode.auto
    /// TLG_PARTICLES_HALF / TLG_PARTICLES_DIV: fire and smoke drawn at a lower resolution (GPU-bound Macs).
    var particleResolution = ParticleResolution.half
    var textLanguage = "1"
    var voiceLanguage = ""
    var gpuProcess = true
    /// Keyboard and mouse bindings (TLG_KEY_MAP; Controls… page).
    var keys = KeyMap()

    /// An upscaler at 100% render scale has nothing to upscale: it only replaces the game's anti-aliasing and costs
    /// about 1.5 ms a frame (fewer FPS: #147). The launcher says so next to the choice.
    var upscalerOnlySmooths: Bool { upscaler != .off && renderScale == .full }

    /// Show FPS and the Metal HUD as one choice; a file with both on reads as the Metal HUD.
    var counter: FrameCounter {
        get { metalHUD ? .metal : showFPS ? .game : .off }
        set {
            showFPS = newValue == .game
            metalHUD = newValue == .metal
        }
    }

    /// The preset the four settings match, nil when they were changed one by one ("Custom").
    var preset: PerformancePreset? {
        get {
            PerformancePreset.allCases.first {
                $0.quality == quality && $0.fpsCap == fpsCap && $0.renderScale == renderScale && $0.particles == particles
                    && $0.shadowDetail == shadowDetail && $0.particleResolution == particleResolution
            }
        }
        set {
            guard let p = newValue else { return }
            quality = p.quality
            fpsCap = p.fpsCap
            renderScale = p.renderScale
            particles = p.particles
            shadowDetail = p.shadowDetail
            particleResolution = p.particleResolution
        }
    }

    private var ini = IniFile()

    init() {}

    init(contentsOf url: URL) {
        ini = IniFile(contentsOf: url)
        func value(_ key: String) -> String? { ini[key].map(Shell.unquote) }
        func flag(_ key: String, _ fallback: Bool) -> Bool { value(key).map { $0 != "0" } ?? fallback }
        if let path = value("TLG_GAME_DIR"), !path.isEmpty { gameDir = URL(fileURLWithPath: path) }
        showLauncher = flag("TLG_SHOW_LAUNCHER", true)
        fullscreen = flag("TLG_FULLSCREEN", true)
        stretch = flag("TLG_STRETCH", true)
        pacing = value("TLG_VBLANK_HZ").flatMap(FramePacing.init(rawValue:)) ?? .smooth
        showFPS = flag("TLG_SHOW_FPS", true)
        metalHUD = flag("MTL_HUD_ENABLED", false)
        if metalHUD { showFPS = false } // one counter at a time
        quality = value("TLG_PERF_MODE").flatMap(QualityPreset.init(rawValue:)) ?? .original
        fpsCap = value("TLG_FPS_LIMIT").flatMap(FrameRateCap.init(rawValue:)) ?? .display
        renderScale = value("TLG_RENDER_SCALE").flatMap(RenderScale.init(rawValue:)) ?? .full
        outputResolution = value("TLG_NATIVE_OUTPUT").flatMap(OutputResolution.init(rawValue:)) ?? .original
        retina = flag("TLG_HIGH_DPI", false)
        upscaler = value("TLG_ISS_UPSCALER").flatMap(Upscaler.init(rawValue:)) ?? .off
        neural = flag("TLG_NEURAL", false)
        fastShaderMath = flag("TLG_FAST_SHADER_MATH", true)
        holdFrameRate = value("TLG_QUALITY_TARGET_FPS").flatMap(HoldFrameRate.init(rawValue:)) ?? .off
        shadowDetail = value("TLG_SHADOW_CASCADES").flatMap(ShadowDetail.init(rawValue:)) ?? .full
        textLanguage = value("TLG_LANGUAGE").flatMap { code in GameLanguage.text.contains { $0.code == code } ? code : nil } ?? "1"
        voiceLanguage = value("TLG_AUDIO_LANGUAGE") ?? ""
        particles = value("TLG_PARTICLES").flatMap(ParticleMode.init(rawValue:)) ?? .auto
        particleResolution = !flag("TLG_PARTICLES_HALF", true) ? .full : value("TLG_PARTICLES_DIV") == "4" ? .quarter : .half
        gpuProcess = flag("TLG_GPU_PROCESS", true)
        keys = KeyMap(string: value(KeyMap.variable))
    }

    /// The file's text with the settings written in.
    var text: String {
        var out = ini
        func set(_ key: String, _ value: String?) { out[key] = value.map(Shell.quote) }
        set("TLG_GAME_DIR", gameDir?.path)
        set("TLG_SHOW_LAUNCHER", showLauncher ? "1" : "0")
        set("TLG_FULLSCREEN", fullscreen ? "1" : "0")
        set("TLG_STRETCH", stretch ? "1" : "0")
        set("TLG_VBLANK_HZ", pacing.rawValue)
        set("TLG_SHOW_FPS", showFPS ? "1" : "0")
        set("MTL_HUD_ENABLED", metalHUD ? "1" : "0")
        set("TLG_PERF_MODE", quality == .original ? nil : quality.rawValue)
        set("TLG_FPS_LIMIT", fpsCap == .display ? nil : fpsCap.rawValue)
        set("TLG_RENDER_SCALE", renderScale == .full ? nil : renderScale.rawValue)
        set("TLG_NATIVE_OUTPUT", outputResolution == .original ? nil : outputResolution.rawValue)
        set("TLG_ISS_OUTPUT", outputResolution.upscalerTarget)
        // 1440p and 4K need the display's full pixels, or the extra detail never reaches the screen.
        set("TLG_HIGH_DPI", retina || outputResolution != .original ? "1" : nil)
        set("TLG_ISS_UPSCALER", upscaler == .off ? nil : upscaler.rawValue)
        set("TLG_FAST_SHADER_MATH", fastShaderMath ? "1" : "0")
        set("TLG_ISS_TEMPORAL", upscaler == .off ? nil : "1")
        set("TLG_ISS_TEMPORAL_READY", upscaler == .off ? nil : "1")
        set("TLG_NEURAL", neural && upscaler == .metalfx ? "1" : nil)
        set("TLG_QUALITY_TARGET_FPS", holdFrameRate == .off ? nil : holdFrameRate.rawValue)
        set("TLG_SHADOW_CASCADES", shadowDetail == .full ? nil : shadowDetail.rawValue)
        set("TLG_PARTICLES", particles == .auto ? nil : particles.rawValue)
        set("TLG_PARTICLES_HALF", particleResolution == .full ? "0" : "1")
        set("TLG_PARTICLES_DIV", particleResolution == .quarter ? "4" : nil)
        set("TLG_LANGUAGE", textLanguage)
        set("TLG_AUDIO_LANGUAGE", voiceLanguage.isEmpty ? nil : voiceLanguage)
        set("TLG_GPU_PROCESS", gpuProcess ? nil : "0")
        set(KeyMap.variable, keys.fits ? keys.string : nil)
        return out.text
    }

    func write(to url: URL) throws {
        try text.write(to: url, atomically: true, encoding: .utf8)
    }

    /// Every assignment of the file (the settings above and any other TLG_/MTL_/MVK_ lines).
    var environment: [String: String] {
        var env: [String: String] = [:]
        for case let .entry(key, value) in IniFile(text: text).lines { env[key] = Shell.unquote(value) }
        return env
    }

    /// For the session log and crash reports.
    var summary: [String] {
        var items = [fullscreen ? "full screen" : "windowed", stretch ? "stretched" : "16:9", "pacing \(pacing.label)",
         "quality \(quality.label)", "FPS cap \(fpsCap.label)", "output \(outputResolution.label)\(retina || outputResolution != .original ? " Retina" : "")", "render scale \(renderScale.label)", "upscaler \(upscaler.label)", fastShaderMath ? "fast shader math" : "precise shader math", "hold frame rate \(holdFrameRate.label)", "shadow detail \(shadowDetail.label)",
         "particles \(particles.label)", gpuProcess ? "GPU process" : "single process"]
        if !keys.isDefault { items.append("custom keys") }
        return items
    }

    static func == (a: LaunchSettings, b: LaunchSettings) -> Bool { a.text == b.text }
}

enum Shell {
    /// Single-quoted for bash: it's -> 'it'\''s'.
    static func quote(_ s: String) -> String {
        "'" + s.replacingOccurrences(of: "'", with: "'\\''") + "'"
    }
    /// The value of a shell word: single quotes, double quotes and backslash escapes.
    static func unquote(_ s: String) -> String {
        var out = ""
        var single = false, double = false, escaped = false
        for c in s {
            if escaped {
                out.append(c)
                escaped = false
            } else if single {
                if c == "'" { single = false } else { out.append(c) }
            } else if c == "\\" {
                escaped = true
            } else if c == "'" && !double {
                single = true
            } else if c == "\"" {
                double.toggle()
            } else {
                out.append(c)
            }
        }
        return out
    }
}
