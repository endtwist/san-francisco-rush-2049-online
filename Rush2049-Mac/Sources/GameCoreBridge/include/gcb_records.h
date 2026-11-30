/* GameCoreBridge -- the host side of the online records (NEW, not original behaviour; references/front-end-screens.md
 * "Online records"). The records screens (RECORDS, the post-race top-5 table; game/frontend/records_online.c) read one
 * RecordsState and post RecordsActions; the contract and every type is game/frontend/records_link.h. A host serves it:
 *   - its own provider: publish states with gcb_records_publish and drain actions with gcb_records_take_action (the web
 *     host does this from TypeScript: web/online/src/records-host.ts, through web/src/web_online.c);
 *   - gcb_records_use_demo(): made-up boards, no network (development frames of the screens: the Mac app's
 *     RUSH_RECORDS_DEMO=1).
 * Nothing is installed by default: the records screens then are the original ones. */
#ifndef GCB_RECORDS_H
#define GCB_RECORDS_H
#include "../../../../game/frontend/records_link.h"
#ifdef __cplusplus
extern "C" {
#endif

void gcb_records_publish(const RecordsState *state);
int  gcb_records_take_action(RecordsAction *out);
void gcb_records_use_demo(void);

#ifdef __cplusplus
}
#endif
#endif
