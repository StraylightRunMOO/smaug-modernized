/* Legacy-only fixture: deliberately separate from C11 headers (mud.h bool ABI).
 */
#define _DEFAULT_SOURCE
#include "mud.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/types.h>
static OBJ_INDEX_DATA templates[4];
static OBJ_DATA *make(size_t i, const char *name, int container)
{
    OBJ_INDEX_DATA *p = &templates[i];
    memset(p, 0, sizeof *p);
    p->vnum = 190000 + (int)i;
    p->name = STRALLOC(name);
    p->short_descr = STRALLOC(name);
    p->description = STRALLOC(name);
    p->action_desc = STRALLOC("");
    p->item_type = container ? ITEM_CONTAINER : ITEM_TREASURE;
    p->wear_flags = ITEM_TAKE;
    p->weight = 1;
    p->value[0] = 1000;
    return create_object(p, 1);
}
void legacy_game_fixture(void *actor, void **jar, void **bag, void **a,
                         void **b)
{
    CHAR_DATA *ch = actor;
    OBJ_DATA *j = make(0, "jar", 1), *pack = make(1, "backpack", 1);
    OBJ_DATA *one = make(2, "red ball", 0), *two = make(3, "red ball", 0);
    STRFREE(pack->owner);
    pack->owner = QUICKLINK(ch->name);
    obj_to_room(j, ch->in_room);
    obj_to_char(pack, ch);
    obj_to_obj(one, j);
    obj_to_obj(two, j);
    *jar = j;
    *bag = pack;
    *a = one;
    *b = two;
}
int legacy_game_at(void *item, void *parent)
{
    OBJ_DATA *obj = item;
    return obj->in_obj == parent || obj->in_room == parent ||
           obj->carried_by == parent;
}
void legacy_game_extract(void *item) { extract_obj(item); }
