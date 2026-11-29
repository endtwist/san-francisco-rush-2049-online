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
int  gcb_online_take_action(OnlineAction *out);
void gcb_online_use_demo(void);
/* the native development bridge (gcb_online_lobby.c): base_url like "http://127.0.0.1:8787", the player's name
 * (NULL: "RACER"). Requests run on the game's thread between frames, a few per second at most, with short timeouts.
 * Returns 0, or -1 when the URL is not a plain http://host:port URL or the build has no bridge. */
int  gcb_online_use_lobby(const char *base_url, const char *player_name);

#ifdef __cplusplus
}
#endif
#endif
