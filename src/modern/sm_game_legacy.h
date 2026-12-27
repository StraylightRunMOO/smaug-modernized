/* Legacy scene/transfer adapter: old layouts stay in legacy_shim.c.
 * Clean under: -std=c11 -pedantic -Wall -Wextra -Werror */
#ifndef SM_GAME_LEGACY_H
#define SM_GAME_LEGACY_H
#include "sm_game.h"
typedef struct sm_game_legacy sm_game_legacy;
/* Only one legacy shim can be attached process-wide. Destroy before game/world.
 */
sm_game_legacy *sm_game_legacy_create(sm_game *);
void sm_game_legacy_destroy(sm_game_legacy *);
sm_object_id sm_game_legacy_actor(sm_game_legacy *, uint32_t connection);
#endif
