// web/src/match_exports.js (--post-js) -- the online match's exports under the names web/online's WasmGameTimeline uses
// (MatchModuleExports), all taking and returning 32-bit numbers. They call the web_* glue of web/src/web_match.c: the module is
// wasm64 lowered to wasm32, so the C functions themselves would take BigInt pointers, and a call that runs the game switches fibers
// and returns its result through web_match_result instead of the export's own return value.
function rushRun(call) { call(); return Module['_web_match_result'](); }
Module['_malloc'] = (bytes) => Module['_web_malloc'](bytes >>> 0);
Module['_free'] = (ptr) => Module['_web_free'](ptr >>> 0);
Module['_gcb_web_match_begin'] = (resources, venue, car, players, seed, startAfter, hashInterval) =>
  rushRun(() => Module['_web_match_begin'](resources >>> 0, venue, car, players, seed >>> 0, startAfter, hashInterval));
Module['_gcb_match_advance'] = (tickInputs) => rushRun(() => Module['_web_match_advance'](tickInputs >>> 0));
Module['_gcb_match_rollback_to'] = (tick) => rushRun(() => Module['_web_match_rollback_to'](tick));
Module['_gcb_match_reset_to_start'] = () => rushRun(() => Module['_web_match_reset_to_start']());
Module['_gcb_match_forget_shown'] = () => Module['_web_match_forget_shown']();
Module['_gcb_match_state_hash'] = (tick, out) => Module['_web_match_state_hash'](tick, out >>> 0);
Module['_gcb_match_simulated_tick'] = () => Module['_web_match_simulated_tick']();
Module['_gcb_match_over'] = () => Module['_web_match_over']();
// the linear memory (LinearMemorySnapshots reads and writes it; .buffer is re-read after every call, so growth is seen)
Module['memory'] = wasmMemory;
// the match from the ONLINE screens' request (an OnlineMatch in this module's memory) and its results (web_match.c)
Module['_gcb_web_match_begin_online'] = (resources, onlineMatch) =>
  rushRun(() => Module['_web_match_begin_online'](resources >>> 0, onlineMatch >>> 0));
Module['_gcb_web_match_results'] = (onlineMatch, out) => Module['_web_match_results'](onlineMatch >>> 0, out >>> 0);
Module['_gcb_web_autopilot_stick'] = (port) => Module['_web_autopilot_stick'](port);
// each car slot's battle team and whether its paint is that team's colour (i32 pairs at out, 16 slots; tests of the team pick)
Module['_gcb_web_match_car_teams'] = (out) => Module['_web_match_car_teams'](out >>> 0);
Module['_gcb_web_frame_recording'] = (on) => Module['_web_match_frame_recording'](on);
// desync diagnosis (web_match.c): the live sim hash, what the hash leaves out, what a byte of the state is
Module['_gcb_web_live_hash'] = (out) => Module['_web_match_live_hash'](out >>> 0);
Module['_gcb_web_hash_holes'] = (out, max, stacks) => Module['_web_hash_holes'](out >>> 0, max, stacks);
Module['_gcb_web_describe_address'] = (address, out, max) => Module['_web_describe_address'](address >>> 0, out >>> 0, max);
// leaderboard runs (web_match.c "leaderboard runs"): the solo start from a board's rules, the run's result, the car's pose, the ghost car
Module['_gcb_web_match_begin_solo'] = (resources, mode, track, direction, car, paint, seed, hashInterval) =>
  rushRun(() => Module['_web_match_begin_solo'](resources >>> 0, mode, track, direction, car, paint, seed >>> 0, hashInterval));
Module['_gcb_web_solo_result'] = (out) => Module['_web_solo_result'](out >>> 0);
Module['_gcb_web_car_pose'] = (out) => Module['_web_car_pose'](out >>> 0);
Module['_gcb_web_ghost_set'] = (active, pose) => Module['_web_ghost_set'](active, pose >>> 0);
Module['_gcb_web_ghost_models_drawn'] = () => Module['_web_ghost_models_drawn']();
Module['_gcb_web_solo_phase'] = (out) => Module['_web_solo_phase'](out >>> 0);
// the other players' names over their cars (web_match.c): the page's setting, and the tags a view drew last frame
Module['_gcb_web_name_tags_set'] = (on) => Module['_web_name_tags_set'](on ? 1 : 0);
Module['_gcb_web_name_tags'] = (view, out, max) => Module['_web_name_tags'](view, out >>> 0, max);
// a spectator (web_match.c "a spectator"): the memory for another machine's state, that state adopted, the watched car and its line
Module['_gcb_web_match_reserve'] = (end) => Module['_web_match_reserve'](end >>> 0);
Module['_gcb_web_match_state_adopted'] = () => Module['_web_match_state_adopted']();
Module['_gcb_web_set_view_car'] = (car) => Module['_web_set_view_car'](car);
Module['_gcb_web_view_car_step'] = (direction) => Module['_web_view_car_step'](direction);
Module['_gcb_web_spectate_info'] = (out) => Module['_web_spectate_info'](out >>> 0);
