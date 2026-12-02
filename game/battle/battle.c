/*
 * battle — the battle mode code as one translation unit.
 *
 * The files of src/ share static helpers and one set of headers; the whole mode (damage, weapons, pickups, the HUD, the score rules, the
 * frame update) is compiled here.
 */
#include "pp_rt.h"
#include "native/types.h"
#include "native/layout.h"
#include "native/level_obj.h"
#include "src/battle.h"
#include "src/battle_core.c"
#include "src/battle_hud.c"
#include "src/battle_hud2.c"
#include "src/stunt_board.c"
#include "src/battle_hud3.c"
#include "src/battle_main.c"
#include "src/battle_main2.c"
#include "src/battle_update.c"
#include "src/battle_weapons.c"
#include "src/battle_rules.c"
