/* GameCoreBridge -- the host side of the ONLINE screens (NEW, not original behaviour; references/front-end-screens.md).
 * The screens (game/boot/boot_online.c) read one OnlineState and post OnlineActions; the contract and every type is
 * game/boot/online_link.h. A host serves it in one of three ways:
 *   - gcb_online_use_demo(): made-up rooms, no network (the default when nothing else is installed);
 *   - gcb_online_use_lobby(url, name): the native development bridge, a lobby (cd online && npm run dev) over HTTP;
 *   - its own provider: publish states with gcb_online_publish and drain actions with gcb_online_take_action (the web
 *     host does this from TypeScript, web/online).
 * Install before gcb_boot_start, with gcb_set_online_option(1). */
#ifndef GCB_ONLINE_H
#define GCB_ONLINE_H
#include "../../../../game/boot/online_link.h"
#ifdef __cplusplus
extern "C" {
#endif

void gcb_online_publish(const OnlineState *state);
/* open the ONLINE screens from wherever the front end is, on the room lobby when the published state has the player in a room, else on
 * ONLINE with its status line (online_link.h online_link_request_open): a room link. Publish first. */
void gcb_online_request_open(void);
int  gcb_online_take_action(OnlineAction *out);
void gcb_online_use_demo(void);
/* the native development bridge (gcb_online_lobby.c): base_url like "http://127.0.0.1:8787", the player's name
 * (NULL: "RACER"). Requests run on the game's thread between frames, a few per second at most, with short timeouts.
 * Returns 0, or -1 when the URL is not a plain http://host:port URL or the build has no bridge. */
int  gcb_online_use_lobby(const char *base_url, const char *player_name);

/* ---- the match (gcb_online_match.c) ----
 * gcb_online_match_install: the screens' countdown end (boot_online_match_start) keeps the match request; gcb_online_match_pending
 * hands it to the host once (1), which starts the match instance between fields: gcb_match_config_from_online (0, or -1 for a match
 * the quick start cannot build: CIRCUIT, more than two humans in a race until the 16-seat start) and gcb_match_begin. After the race:
 * gcb_match_results (the places in finishing order, times in ms, -1 for a car that did not finish) and gcb_online_match_done, which
 * posts ONLINE_ACT_MATCH_DONE and leaves the results for the screens' host to publish (gcb_online_results_take; the lobby bridge does). */
void gcb_online_match_install(void);
int  gcb_online_match_pending(OnlineMatch *out);
int  gcb_online_results_take(OnlineResults *out);
void gcb_online_match_done(const OnlineResults *results);
void gcb_online_handoff_regions(void (*add)(void *user, const void *p, size_t n), void *user);   /* its statics: view regions */

#ifdef __cplusplus
}
#endif
#endif
