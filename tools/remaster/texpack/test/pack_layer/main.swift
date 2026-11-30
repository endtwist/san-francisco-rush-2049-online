// tools/remaster/texpack/test/pack_layer/main.swift — the texture pack overlay of RHLETextureCache
// (Rush2049-Mac/Sources/RenderHLE): a key is taken from the pack before the resources folder, by file
// or by the pack's aliases.json, and falls through to the resources folder when the pack lacks it.
// Built and run by tools/remaster/texpack/test.sh with the RenderHLE sources.
import Foundation
import Metal

var failures = 0
func check(_ ok: Bool, _ what: String) {
    print((ok ? "PASS " : "FAIL ") + what)
    if !ok { failures += 1 }
}

let fm = FileManager.default
let tmp = URL(fileURLWithPath: NSTemporaryDirectory()).appendingPathComponent("pack_layer_\(getpid())")
let resources = tmp.appendingPathComponent("res"), pack = tmp.appendingPathComponent("pack")
for d in [resources, pack] { try! fm.createDirectory(at: d.appendingPathComponent("textures"), withIntermediateDirectories: true) }
func touch(_ u: URL) { fm.createFile(atPath: u.path, contents: Data()) }
touch(resources.appendingPathComponent("textures/00000000000000A1.png"))   // only in the resources
touch(resources.appendingPathComponent("textures/00000000000000B2.png"))   // in both
touch(pack.appendingPathComponent("textures/00000000000000B2.png"))
touch(pack.appendingPathComponent("textures/00000000000000C3.png"))        // only in the pack
try! #"{"00000000000000D4": "00000000000000C3", "00000000000000A1": "hires_a1.png"}"#
    .write(to: pack.appendingPathComponent("textures/aliases.json"), atomically: true, encoding: .utf8)

guard let dev = MTLCreateSystemDefaultDevice() else { print("SKIP no Metal device"); exit(0) }
let cache = RHLETextureCache(device: dev, resources: resources)
func file(_ k: UInt64) -> String? {
    cache.replacementFile(k).map { $0.deletingLastPathComponent().deletingLastPathComponent().lastPathComponent + "/" + $0.lastPathComponent }
}
check(file(0xB2) == "res/00000000000000B2.png", "no pack: the resources folder's file")
check(file(0xC3) == nil, "no pack: a key the resources lack is not replaced")
cache.setTexturePack(pack)
check(file(0xB2) == "pack/00000000000000B2.png", "pack: its file wins over the resources folder's")
check(file(0xC3) == "pack/00000000000000C3.png", "pack: a key only the pack has")
check(file(0xD4) == "pack/00000000000000C3.png", "pack: aliases.json to another key")
check(file(0xA1) == "pack/hires_a1.png", "pack: aliases.json to a file name, before the resources folder's own file")
check(file(0xE5) == nil, "pack: a key nobody has is not replaced")
check(cache.texturePackCount == 4, "pack: 2 files + 2 aliases counted (\(cache.texturePackCount))")
cache.setTexturePack(nil)
check(file(0xB2) == "res/00000000000000B2.png" && file(0xA1) == "res/00000000000000A1.png", "pack cleared: back to the resources folder")
try? fm.removeItem(at: tmp)
exit(failures == 0 ? 0 : 1)
