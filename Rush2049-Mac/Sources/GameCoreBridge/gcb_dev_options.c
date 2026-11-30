/* gcb_dev_options.c — development switches on the game's options, for review frames (declared in gcb.h, which is not included:
 * the game's types.h and the system headers gcb.h pulls in both name `clock`). Host code; not ROM behaviour. */
#define clock game_clock   /* the game's `clock` global, renamed here: the system's clock() is visible in this target */
#include "native/types.h"
#undef clock

void gcb_dev_fog_option(int level);
void gcb_dev_fog_option(int level) { options.fog_level = (s8)level; }
