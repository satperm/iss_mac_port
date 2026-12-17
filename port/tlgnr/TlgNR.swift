// SPDX-License-Identifier: GPL-2.0-or-later
// C entry points for the port's experimental DLSS 5 neural rendering (gpu/shim/tlg_metalfx.mm loads
// this library with dlopen). Built on MLX-DLSS (third_party/MLX-DLSS, Apache-2.0) by
// scripts/macos/build_tlgnr.sh. The network weights are the player's own: never bundled.
import DLSSCore
import DLSSMLX
import Foundation

final class TlgNRState: @unchecked Sendable {
  var backend: NeuralRenderingFirstFrameBackend?
  var temporal: MLXNeuralRenderingDeviceTemporalBackend?
  var temporalHT: MLXNeuralRenderingDeviceTemporalBackend?
  var htPath: String = ""
  var htFailed = false
  var model: Int32 = 0
  var lastModel: Int32 = 0
  var frame: UInt64 = 0
  var controls: (Int32, Float, Float, Float) = (0, 1, 1, 1)
  var applied: (Int32, Float, Float, Float)? = nil
  var sequence: UInt64 = 0
}
let tlgnrState = TlgNRState()

/// Loads the model package. 0 on success.
@_cdecl("tlgnr_init")
public func tlgnr_init(_ path: UnsafePointer<CChar>, _ profile: Int32) -> Int32 {
  do {
    let head = try MLXNeuralRenderer(
      packageURL: URL(fileURLWithPath: String(cString: path)), executionMode: .metalFused,
      computePrecision: .float16)
    let prof: NeuralRenderingControlProfile = profile == 1 ? .natural : (profile == 2 ? .cinematic : .standard)
    tlgnrState.backend = NeuralRenderingFirstFrameBackend(head: head, profile: prof)
    return 0
  } catch {
    print("TlgNR: init failed: \(error)")
    return 1
  }
}

/// In place: rgb = [h][w][3] float32 in 0...1. Blocks until done. 0 on success.
@_cdecl("tlgnr_process")
public func tlgnr_process(_ rgb: UnsafeMutablePointer<Float>, _ width: Int32, _ height: Int32) -> Int32 {
  guard let backend = tlgnrState.backend else { return 1 }
  let count = Int(width) * Int(height) * 3
  let w = Int(width), h = Int(height)
  let data = Data(bytes: rgb, count: count * 4)
  tlgnrState.sequence &+= 1
  let seq = tlgnrState.sequence
  let sem = DispatchSemaphore(value: 0)
  final class Box: @unchecked Sendable { var out: Data?; var err: Error? }
  let box = Box()
  Task.detached {
    do {
      let color = try HostTensor(
        descriptor: TensorDescriptor(name: "color", shape: [1, h, w, 3], dataType: .float32, layout: .nhwc),
        bytes: data)
      let result = try await backend.render(NeuralRenderRequest(sequenceID: seq, inputs: [color]))
      box.out = result.output(named: "color")?.bytes
    } catch { box.err = error }
    sem.signal()
  }
  sem.wait()
  guard let out = box.out, out.count == count * 4 else {
    if let e = box.err { print("TlgNR: render failed: \(e)") }
    return 2
  }
  out.withUnsafeBytes { src in
    rgb.update(from: src.bindMemory(to: Float.self).baseAddress!, count: count)
  }
  return 0
}

/// Temporal device path. motion: [h][w][2] float32 history-UV offsets, depth: [h][w] float32 (reversed Z).
@_cdecl("tlgnr_init_temporal")
public func tlgnr_init_temporal(_ path: UnsafePointer<CChar>, _ depthInverted: Int32) -> Int32 {
  do {
    tlgnrState.temporal = try MLXNeuralRenderingDeviceTemporalBackend(
      packageURL: URL(fileURLWithPath: String(cString: path)), executionMode: .metalFused,
      computePrecision: .float16, depthInverted: depthInverted != 0)
    return 0
  } catch {
    print("TlgNR: temporal init failed: \(error)")
    return 1
  }
}

@_cdecl("tlgnr_process_temporal")
public func tlgnr_process_temporal(_ rgb: UnsafeMutablePointer<Float>, _ motion: UnsafePointer<Float>,
                                   _ depth: UnsafePointer<Float>, _ width: Int32, _ height: Int32,
                                   _ reset: Int32) -> Int32 {
  var chosen = tlgnrState.temporal
  if tlgnrState.model == 1 && !tlgnrState.htFailed {
    if tlgnrState.temporalHT == nil {
      do {
        tlgnrState.temporalHT = try MLXNeuralRenderingDeviceTemporalBackend(
          packageURL: URL(fileURLWithPath: tlgnrState.htPath), executionMode: .metalFused,
          computePrecision: .float16, depthInverted: true)
        tlgnrState.applied = nil
        print("TlgNR: HT network loaded")
      } catch {
        print("TlgNR: HT init failed: \(error)")
        tlgnrState.htFailed = true
      }
    }
    if let ht = tlgnrState.temporalHT { chosen = ht }
  }
  if tlgnrState.lastModel != tlgnrState.model { tlgnrState.applied = nil; tlgnrState.lastModel = tlgnrState.model }
  guard let backend = chosen else { return 1 }
  let w = Int(width), h = Int(height), n = w * h
  let c = Data(bytesNoCopy: UnsafeMutableRawPointer(rgb), count: n * 12, deallocator: .none)
  let m = Data(bytesNoCopy: UnsafeMutableRawPointer(mutating: motion), count: n * 8, deallocator: .none)
  let d = Data(bytesNoCopy: UnsafeMutableRawPointer(mutating: depth), count: n * 4, deallocator: .none)
  if reset != 0 { tlgnrState.frame &+= 2 } else { tlgnrState.frame &+= 1 }
  let idx = tlgnrState.frame
  let sem = DispatchSemaphore(value: 0)
  final class Box: @unchecked Sendable { var out: Data?; var err: Error? }
  let box = Box()
  Task.detached {
    do {
      let color = try HostTensor(descriptor: TensorDescriptor(name: "color", shape: [1, h, w, 3], dataType: .float32, layout: .nhwc), bytes: c)
      let mo = try HostTensor(descriptor: TensorDescriptor(name: "motion", shape: [1, h, w, 2], dataType: .float32, layout: .nhwc), bytes: m)
      let de = try HostTensor(descriptor: TensorDescriptor(name: "depth", shape: [1, h, w, 1], dataType: .float32, layout: .nhwc), bytes: d)
      let want = tlgnrState.controls
      if tlgnrState.applied.map({ $0 != want }) ?? true {
        await backend.setControls(style: Int(want.0), tone: want.1, structure: want.2, intensity: want.3)
        tlgnrState.applied = want
      }
      let req = try NeuralRenderRequest(sequenceID: 1, temporalContext: NeuralRenderFrameContext(streamID: 1, frameIndex: idx), inputs: [color, mo, de])
      box.out = try await backend.render(req).output(named: "color")?.bytes
    } catch { box.err = error }
    sem.signal()
  }
  sem.wait()
  guard let out = box.out, out.count == n * 12 else {
    if let e = box.err { print("TlgNR: temporal render failed: \(e)") }
    return 2
  }
  out.withUnsafeBytes { src in rgb.update(from: src.bindMemory(to: Float.self).baseAddress!, count: n * 3) }
  return 0
}

/// Live controls: style 0 standard, 1 natural, 2 cinematic; tone, structure 0...2; intensity 0...2.
@_cdecl("tlgnr_set_controls")
public func tlgnr_set_controls(_ style: Int32, _ tone: Float, _ structure: Float, _ intensity: Float) {
  tlgnrState.controls = (style, tone, structure, intensity)
}

/// The HT (heavy) package, loaded on first use. model: 0 small, 1 HT.
@_cdecl("tlgnr_set_model")
public func tlgnr_set_model(_ htPath: UnsafePointer<CChar>, _ model: Int32) {
  tlgnrState.htPath = String(cString: htPath)
  tlgnrState.model = model
}
