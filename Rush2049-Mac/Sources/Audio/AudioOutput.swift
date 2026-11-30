// Rush2049-Mac/Sources/Audio/AudioOutput.swift — CoreAudio output for gamecore's
// high-level MusyX mixer.
//
// Pull model: an AVAudioSourceNode render block (CoreAudio real-time thread) calls
// the C bridge gc_audio_render() (game/audio/audio_out.h), which copies float
// stereo frames out of a lock-free ring that the game thread fills through
// gc_audio_submit_task() each time the game starts a MusyX audio task. This file
// adds no game logic: what plays is whatever the ROM's MusyX engine wrote into the
// RDRAM mirror, synthesised by game/audio/mixer.c.
//
// The bridge is linked: GameCoreBridge (gcb.c) wraps game/audio/audio_out.h
// (gcb_audio_*), so the symbols are always present in the app.
//
// WHAT YOU HEAR: the decompiled MusyX engine (audio thread -> frame callback
// 0x80013DEC: sequencer, SoundMacro VM, voices, SFD build) driven once per 60 Hz
// tick by gcb (gc_audio_vi_tick), synthesised by the high-level mixer. Menus play
// from the main-menu image (menu song), races from their start image ( P5).
//
// Usage: AudioOutput.shared.start() at app start-up (main.swift).
// Env: RUSH_AUDIO=0 disables output; RUSH_AUDIO_GAIN=<linear> sets master gain;
// RUSH_AUDIO_REC=<file.wav> records exactly what the device pulls (48k float ->
// 16-bit WAV, written at quit; up to 10 minutes).

import AVFoundation
import Foundation
import GameCoreBridge

final class AudioOutput {
    static let shared = AudioOutput()

    private var engine: AVAudioEngine?
    private var source: AVAudioSourceNode?
    private let maxChunk = 4096
    private let scratch: UnsafeMutablePointer<Float>
    private(set) var sampleRate: Double = 0
    private(set) var running = false

    // RUSH_AUDIO_REC: preallocated so the real-time thread never allocates
    private let recPath = ProcessInfo.processInfo.environment["RUSH_AUDIO_REC"]
    private var rec: UnsafeMutablePointer<Float>? = nil
    private var recCap = 0
    private let recCount = UnsafeMutablePointer<Int>.allocate(capacity: 1)

    private init() {
        scratch = UnsafeMutablePointer<Float>.allocate(capacity: 2 * 4096)
        scratch.initialize(repeating: 0, count: 2 * 4096)
        recCount.pointee = 0
        if recPath != nil {
            recCap = 48000 * 600
            rec = UnsafeMutablePointer<Float>.allocate(capacity: 2 * recCap)
        }
    }

    /// Write the recording (RUSH_AUDIO_REC) as a 16-bit stereo WAV at the device rate.
    func saveRecording() {
        guard let path = recPath, let rec = rec else { return }
        let n = recCount.pointee
        var d = Data()
        func u32(_ v: UInt32) { var x = v.littleEndian; d.append(Data(bytes: &x, count: 4)) }
        func u16(_ v: UInt16) { var x = v.littleEndian; d.append(Data(bytes: &x, count: 2)) }
        let rate = UInt32(sampleRate > 0 ? sampleRate : 48000)
        d.append("RIFF".data(using: .ascii)!); u32(36 + UInt32(n * 4)); d.append("WAVEfmt ".data(using: .ascii)!)
        u32(16); u16(1); u16(2); u32(rate); u32(rate * 4); u16(4); u16(16)
        d.append("data".data(using: .ascii)!); u32(UInt32(n * 4))
        var pcm = [Int16](repeating: 0, count: 2 * n)
        for i in 0..<(2 * n) { let x = rec[i] * 32768; pcm[i] = Int16(max(-32768, min(32767, x < 0 ? x - 0.5 : x + 0.5))) }
        pcm.withUnsafeBytes { d.append(contentsOf: $0) }
        try? d.write(to: URL(fileURLWithPath: path))
        NSLog("AudioOutput: recorded %d frames -> %@ (underrun fill %u frames, dropped %u frames; audio tasks %ld, buffered %d)", n, path, gcb_audio_underruns(), gcb_audio_dropped(), gcb_audio_tasks(), gcb_audio_buffered())
    }

    /// Start output at the device's rate. Returns false when disabled (RUSH_AUDIO=0)
    /// or when the audio engine cannot start.
    @discardableResult
    func start() -> Bool {
        if running { return true }
        if ProcessInfo.processInfo.environment["RUSH_AUDIO"] == "0" { return false }
        // background mode (RUSH_BACKGROUND, automated runs) is silent: the mixer is set up as usual (the game's audio tasks feed it
        // each tick; a full ring drops frames, the sim never waits on it) but no output device is opened. With RUSH_AUDIO_REC the
        // device is still pulled, for the recording, and handed zeros.
        let silent = AppDelegate.background
        if silent && recPath == nil {
            gcb_audio_init(48000, 1)   // GC_MIX_INTERP_SINC
            if let g = ProcessInfo.processInfo.environment["RUSH_AUDIO_GAIN"], let gain = Float(g) { gcb_audio_set_gain(gain) }
            NSLog("AudioOutput: background mode, no output device opened")
            return false
        }
        let engine = AVAudioEngine()
        let hw = engine.outputNode.outputFormat(forBus: 0)
        let rate = hw.sampleRate > 0 ? hw.sampleRate : 48000
        guard let format = AVAudioFormat(standardFormatWithSampleRate: rate, channels: 2) else { return false }
        gcb_audio_init(rate, 1)   // GC_MIX_INTERP_SINC
        if let g = ProcessInfo.processInfo.environment["RUSH_AUDIO_GAIN"], let gain = Float(g) { gcb_audio_set_gain(gain) }
        let scratch = self.scratch, maxChunk = self.maxChunk
        let rec = self.rec, recCap = self.recCap, recCount = self.recCount
        // Jitter buffer (host presentation, no game logic): ticks are scheduled by wall
        // time on the main thread (735-800 frames per 1/60 s), the device pulls on its own
        // clock. Consumption starts only once `prime` frames (~50 ms) are queued, and a
        // callback that cannot be served whole outputs silence and re-primes, so the
        // game's sample stream is never split by partial underrun fill.
        let prime = Int(rate * 0.05)
        let priming = UnsafeMutablePointer<Bool>.allocate(capacity: 1); priming.pointee = true
        let node = AVAudioSourceNode(format: format) { _, _, frameCount, abl -> OSStatus in
            let buffers = UnsafeMutableAudioBufferListPointer(abl)
            guard buffers.count >= 2,
                  let l = buffers[0].mData?.assumingMemoryBound(to: Float.self),
                  let r = buffers[1].mData?.assumingMemoryBound(to: Float.self) else { return noErr }
            var done = 0
            let total = Int(frameCount)
            let avail = Int(gcb_audio_buffered())
            if priming.pointee && avail >= prime { priming.pointee = false }
            if priming.pointee || avail < total {
                priming.pointee = true
                for i in 0..<total { l[i] = 0; r[i] = 0 }
                return noErr
            }
            while done < total {
                let n = min(maxChunk, total - done)
                _ = gcb_audio_render(scratch, Int32(n))            // zero-fills on underrun
                for i in 0..<n {
                    l[done + i] = scratch[2 * i]
                    r[done + i] = scratch[2 * i + 1]
                }
                if let rec = rec, recCount.pointee + n <= recCap {
                    (rec + 2 * recCount.pointee).update(from: scratch, count: 2 * n)
                    recCount.pointee += n
                }
                if silent {
                    for i in 0..<n { l[done + i] = 0; r[done + i] = 0 }
                }
                done += n
            }
            return noErr
        }
        engine.attach(node)
        engine.connect(node, to: engine.mainMixerNode, format: format)
        do {
            try engine.start()
        } catch {
            NSLog("AudioOutput: AVAudioEngine start failed: \(error)")
            return false
        }
        self.engine = engine
        self.source = node
        sampleRate = rate
        running = true
        NSLog("AudioOutput: running at %.0f Hz (gamecore mixer, decompiled MusyX engine driven per tick, references/audio-musyx.md)", rate)
        return true
    }

    /// Diagnostics for the debug line.
    var status: String {
        running ? "audio \(Int(sampleRate / 1000))k tasks \(gcb_audio_tasks()) buf \(gcb_audio_buffered()) underruns \(gcb_audio_underruns())" : "audio off"
    }

    func stop() {
        engine?.stop()
        if let n = source { engine?.detach(n) }
        engine = nil
        source = nil
        running = false
    }
}
