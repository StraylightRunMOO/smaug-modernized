/*
 * sm_game.h - Composed world prototypes, physical scenes and gameplay services.
 * Native kernel mutations are trusted host APIs. Script services authorize with
 * the current call's actor and never turn object flags into administrator
 * rights. Scene traversal is breadth-first; physical containment and behavior
 * parts are distinct relations. Caller owns game lifetime; destroy the object
 * world (or retire all game code) before freeing game services. Clean under:
 * -std=c11 -pedantic -Wall -Wextra -Werror
 */
#ifndef SM_GAME_H
#define SM_GAME_H
#include "sm_command.h"
#include "sm_connection.h"
#include "sm_pigeon.h"
typedef struct sm_game sm_game;
typedef enum {
    SM_GAME_OBJECT,
    SM_GAME_PLAYER,
    SM_GAME_ROOM,
    SM_GAME_THING,
    SM_GAME_CONTAINER,
    SM_GAME_TYPES
} sm_game_type;
typedef sm_object_status (*sm_game_write_fn)(void *, sm_object_id actor,
                                             sm_object_id target, const char *,
                                             const sm_value *);
typedef sm_object_status (*sm_game_move_fn)(void *, sm_object_id,
                                            const sm_object_id *, size_t,
                                            sm_object_id);
sm_game *sm_game_create(sm_objects *, sm_region_t *);
/* Bind a game to an already-populated world (persistence restore). */
sm_game *sm_game_bind(sm_objects *, sm_region_t *,
                      const sm_object_id prototypes[SM_GAME_TYPES],
                      sm_object_id system);
void sm_game_destroy(sm_game *);
typedef sm_object_status (*sm_game_travel_fn)(void *, sm_object_id,
                                              const char *);
void sm_game_set_travel_hook(sm_game *, sm_game_travel_fn, void *);
sm_object_status sm_game_travel(sm_game *, sm_object_id actor, const char *);
sm_objects *sm_game_objects(sm_game *);
sm_object_id sm_game_system(const sm_game *);
/* Borrowed bindings: clear before destroying bindings. */
void sm_game_set_connections(sm_game *, sm_connections *);
sm_object_status sm_game_notify(sm_game *, sm_object_id actor,
                                sm_object_id target, const char *);
/* Unique live objects with at least one connection binding. */
sm_object_status sm_game_connected(sm_game *, sm_value *out);
sm_object_status sm_game_call(sm_game *, sm_object_id actor, sm_object_id,
                              const char *verb, const sm_value *args, size_t,
                              sm_value *result);
sm_object_status sm_game_attach(sm_game *, sm_object_id actor, sm_object_id,
                                const char *role, sm_object_id part);
sm_object_status sm_game_detach(sm_game *, sm_object_id actor, sm_object_id,
                                const char *role, sm_object_id part);
sm_object_status sm_game_recycle(sm_game *, sm_object_id actor, sm_object_id);
void sm_game_seed(sm_game *, uint64_t seed);
double sm_game_random(sm_game *);
int64_t sm_game_dice(sm_game *, int64_t n, int64_t sides);
int64_t sm_game_time(void);
uint64_t sm_game_pulses(const sm_game *);
/* Increment the pulse counter and invoke System.heartbeat when present. */
sm_object_status sm_game_pulse(sm_game *);
sm_object_id sm_game_prototype(const sm_game *, sm_game_type);
sm_object_status sm_game_install_class(sm_game *, sm_object_id target,
                                       const char *module, const char *source,
                                       const char *class_name);
/* target is Object, Player, Room, Thing, Container, System, or Exit. */
sm_object_status sm_game_install_named(sm_game *, const char *target,
                                       const char *module, const char *source,
                                       const char *class_name);
typedef struct sm_game_package {
    const char *target;
    const char *module;
    const char *class_name;
    const char *source;
} sm_game_package;
const sm_game_package *sm_game_packages(size_t *count);
sm_object_status sm_game_install_packages(sm_game *);
/* Host bootstrap/import bypasses script creation policy (e.g. authenticated
 * Player). */
sm_object_status sm_game_spawn(sm_game *, sm_game_type, sm_object_id owner,
                               const char *name, sm_object_id *);
sm_object_status sm_game_install(sm_game *, const char *source);
const char *sm_game_core_source(void);
/* Strip ROM `{X` color and CR. oneline collapses embedded newlines to spaces. */
size_t sm_game_plain(char *dst, size_t cap, const char *src, bool oneline);
/* Hook returns NOT_FOUND for entirely native objects; other statuses are final.
 */
/* NOT_FOUND delegates to the native property service; other statuses are final.
 */
void sm_game_set_write_hook(sm_game *, sm_game_write_fn, void *);
void sm_game_set_move_hook(sm_game *, sm_game_move_fn, void *);
sm_object_status sm_game_move(sm_game *, sm_object_id actor,
                              const sm_object_id *, size_t,
                              sm_object_id destination);
/* LambdaMOO-style relocation: dest.accepts(obj), old.do_leave(obj, dest),
 * kernel _location write, dest.do_arrive(obj). Missing verbs use Object
 * defaults (open container accepts; leave/arrive are no-ops). */
sm_object_status sm_game_relocate(sm_game *, sm_object_id actor, sm_object_id,
                                  sm_object_id destination);
/* Hidden exit object in `from`, dest=to, exit_<dir> room pointer, reverse
 * sibling when the other room already has the opposite direction. */
sm_object_status sm_game_link_exit(sm_game *, sm_object_id from, const char *dir,
                                   sm_object_id to);
sm_object_status sm_game_read(sm_game *, sm_object_id, const char *,
                              sm_value *);
sm_object_status sm_game_write(sm_game *, sm_object_id actor, sm_object_id,
                               const char *, const sm_value *);
sm_object_status sm_game_instantiate(sm_game *, sm_object_id actor,
                                     sm_object_id prototype, const char *name,
                                     sm_object_id *);
/* Scene storage is owned by game and replaced on the next scene build. */
sm_command_status sm_game_scene(sm_game *, sm_object_id actor,
                                sm_command_scene *);
/* Return NO_MATCH only for an unclaimed command; all claimed failures are
 * final. Text is owned by caller and may be NULL for a nil/number verb result.
 */
/* Does any live provider claim the first word? No scene or game execution. */
bool sm_game_claims(sm_game *, const char *);
bool sm_game_clarifying(sm_game *, sm_object_id actor);
sm_command_status sm_game_input(sm_game *, sm_object_id actor, const char *,
                                char **text);
#endif
