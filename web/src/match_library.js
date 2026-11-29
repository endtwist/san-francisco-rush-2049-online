// web/src/match_library.js -- the module's imports for the online match's snapshots (web/src/web_match.c). They forward to the
// object the page installs as Module.rushSnapshotImports: LinearMemorySnapshots.imports() (web/online/src/wasm-game-timeline.ts).
addToLibrary({
  rush_snapshot_save: (tick) => { Module['rushSnapshotImports'].rush_snapshot_save(tick); },
  rush_snapshot_restore: (tick) => Module['rushSnapshotImports'].rush_snapshot_restore(tick),
  rush_snapshot_hash: (outAddress) => { Module['rushSnapshotImports'].rush_snapshot_hash(outAddress >>> 0); },
});
