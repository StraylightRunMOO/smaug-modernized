/*
 * legacy_shim.c - nanny-lite + I/O shim binding the legacy SMAUG 2.0
 * command/game layer to the modern coroutine core.
 *
 * What lives here (and why):
 *
 *  - Globals that legacy code expects from the (excluded) legacy server
 *    loop src/smaug.c: current_time, mud_down, num_descriptors,
 *    first/last_descriptor, echo_on/off_str.
 *  - Output path: write_to_buffer/write_to_pager route descriptor output
 *    to a modern callback (main.c -> sm_loop_send). d->descriptor carries
 *    the modern connection id **+ 1** (legacy fd 0 is "invalid":
 *    send_to_desc_color drops output when !d->descriptor, which silently
 *    ate everything for cid 0, the first connection after boot).
 *    No socket code exists at this layer.
 *  - close_socket(): never frees a descriptor mid-command (interpret()
 *    callers would UAF). It marks CON_SHIM_DEAD and asks the modern side
 *    to drop the connection; shim_pulse() reaps dead descriptors.
 *  - nanny-lite: CON_GET_NAME -> pfile? password : new char with default
 *    race/class (Warrior/Human), then an adapted copy of the legacy
 *    CON_READ_MOTD finalization (smaug.c) so new chars are statted
 *    exactly like stock SMAUG ones. Password prompts, sex/class/race
 *    selection, MOTD paging and reconnect/link-dead handling are
 *    intentionally deferred (M3): this is the "walk & look" milestone.
 *  - Verbatim copies from smaug.c (kept 1:1; do not "improve"):
 *    check_parse_name, getcolor, colorlen, c_strlen, default_prompt,
 *    default_fprompt, display_prompt.
 *
 * This file is compiled as part of the smaug_legacy target (relaxed
 * flags, gnu99, no -Werror) - it is 1990s C style by design.
 */
#include <stdio.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <ctype.h>
#include <time.h>
#include <sys/stat.h>
#include <arpa/telnet.h>

#include "mud.h"
#include "legacy_shim.h"

/* display_prompt is declared in (excluded) smaug.c, not in mud.h. */
void display_prompt (DESCRIPTOR_DATA * d);
bool is_reserved_name (char *name);
bool check_playing (DESCRIPTOR_DATA * d, char *name, bool kick);
int make_color_sequence (const char *col, char *buf, DESCRIPTOR_DATA * d);
bool pager_output (DESCRIPTOR_DATA * d);
void set_pager_input (DESCRIPTOR_DATA * d, char *argument);

/* The stock pager flushes the socket buffer at page end; the shim's
 * write path is immediate, so flush_buffer is a no-op. */
static bool
shim_flush_buffer (DESCRIPTOR_DATA * d, bool fPrompt)
{
  (void) d; (void) fPrompt;
  return TRUE;
}
#define flush_buffer shim_flush_buffer

#define MORPHNAME(ch)   ((ch->morph&&ch->morph->morph)? \
                         ch->morph->morph->short_desc: \
                         IS_NPC(ch) ? ch->short_descr : ch->name)

/* ------------------------------------------------------------------ */
/* Modern-side callbacks                                               */
/* ------------------------------------------------------------------ */

static shim_output_fn g_out;
static shim_close_fn g_close;
static shim_command_input_fn g_world_input;
static shim_entity_gone_fn g_entity_gone;
static void *g_world_user;
static shim_world_connection_fn g_world_connection;
static shim_world_output_fn g_world_output;
static void shim_emit(uint32_t cid,const char *text,size_t length)
{if(g_world_output&&g_world_output(cid,text,length,g_world_user))return;if(g_out)g_out(cid,text,length);}
void shim_world_output_raw(uint32_t cid,const char *text,size_t length)
{if(g_out)g_out(cid,text,length);}
void shim_set_world_hooks(shim_command_input_fn input,shim_entity_gone_fn gone,shim_world_connection_fn connection,shim_world_output_fn output,void *user)
{g_world_input=input;g_entity_gone=gone;g_world_connection=connection;g_world_output=output;g_world_user=user;}
void shim_entity_gone(int kind,const void *pointer)
{if(g_entity_gone)g_entity_gone(kind,pointer,g_world_user);}


void
shim_set_callbacks (shim_output_fn out, shim_close_fn close_fn)
{
  g_out = out;
  g_close = close_fn;
}

/* ------------------------------------------------------------------ */
/* Globals the legacy tree expects from smaug.c                        */
/* ------------------------------------------------------------------ */

time_t current_time;		/* Time of this pulse           */
bool mud_down;			/* Shutdown                     */
int num_descriptors;
DESCRIPTOR_DATA *first_descriptor;
DESCRIPTOR_DATA *last_descriptor;

const char echo_off_str[] = { IAC, WILL, TELOPT_ECHO, '\0' };
const char echo_on_str[] = { IAC, WONT, TELOPT_ECHO, '\0' };

/* More smaug.c globals the rest of the legacy tree links against. */
FILE *fpReserve;                /* Reserved file handle         */
bool wizlock;                   /* Game is wizlocked            */
int port = 4000;                /* informational (act_wiz)      */
time_t boot_time;               /* boot wall-clock              */
HOUR_MIN_SEC set_boot_time_struct;
HOUR_MIN_SEC *set_boot_time;
struct tm *new_boot_time;
struct tm new_boot_struct;
char str_boot_time[MAX_INPUT_LENGTH];
IMMORTAL_HOST *immortal_host_start;
IMMORTAL_HOST *immortal_host_end;
char lastplayercmd[MAX_INPUT_LENGTH * 2];

/* Dead-descriptor state (not part of the legacy enum). */
#define CON_SHIM_DEAD  99

/* d->descriptor must never be 0: legacy fd semantics treat 0 as
 * invalid (send_to_desc_color drops output when !d->descriptor).
 * The shim stores cid+1 and subtracts on the way out. */
#define DESC_FROM_CID(cid)  ((int)(cid) + 1)
#define CID_FROM_DESC(desc) ((uint32_t)((desc) - 1))

/* ------------------------------------------------------------------ */
/* Logging (legacy logs to files; the bridge logs to stderr)           */
/* ------------------------------------------------------------------ */

/* shutdown_mud() is provided by db.c. */

/* ------------------------------------------------------------------ */
/* Output path                                                         */
/* ------------------------------------------------------------------ */

void
write_to_buffer (DESCRIPTOR_DATA * d, const char *txt, int length)
{
  if (!d || !txt)
    return;
  if (length == 0)
    length = (int) strlen (txt);
  if (length <= 0)
    return;
  if (g_out)
    shim_emit (CID_FROM_DESC (d->descriptor), txt, (size_t) length);
}

/*
 * Lowest level output (smaug.c writes to a socket; the shim reports to
 * the modern output callback. `desc` is the modern connection id.)
 */
bool
write_to_descriptor (int desc, char *txt, int length)
{
  if (!txt || length <= 0)
    return TRUE;
  if (g_out)
    shim_emit (CID_FROM_DESC (desc), txt, (size_t) length);
  return TRUE;
}

/* write_to_pager is provided by color.c (ENABLE_COLOR build). */

/* ------------------------------------------------------------------ */
/* close_socket: mark + defer (never free mid-command)                 */
/* ------------------------------------------------------------------ */

void
close_socket (DESCRIPTOR_DATA * dclose, bool force)
{
  (void) force;
  if (!dclose || dclose->connected == CON_SHIM_DEAD)
    return;
  dclose->connected = CON_SHIM_DEAD;
  if (g_close)
    g_close (CID_FROM_DESC (dclose->descriptor));
}

static void
shim_free_descriptor (DESCRIPTOR_DATA * d)
{
  if (!d)
    return;
  if(g_world_connection)g_world_connection(CID_FROM_DESC(d->descriptor),0,g_world_user);
  if (d->host)
    STRFREE (d->host);
  if (d == first_descriptor)
    first_descriptor = d->next;
  if (d == last_descriptor)
    last_descriptor = d->prev;
  if (d->prev)
    d->prev->next = d->next;
  if (d->next)
    d->next->prev = d->prev;
  if (num_descriptors > 0)
    num_descriptors--;
  DISPOSE (d);
}

static void
shim_reap_dead (void)
{
  DESCRIPTOR_DATA *d, *d_next;

  for (d = first_descriptor; d; d = d_next)
    {
      d_next = d->next;
      if (d->connected == CON_SHIM_DEAD)
	shim_free_descriptor (d);
    }
}

/* ------------------------------------------------------------------ */
/* Descriptor <-> cid                                                  */
/* ------------------------------------------------------------------ */

static DESCRIPTOR_DATA *
shim_find_desc (uint32_t cid)
{
  DESCRIPTOR_DATA *d;

  for (d = first_descriptor; d; d = d->next)
    if (d->descriptor == DESC_FROM_CID (cid))
      return d;
  return NULL;
}

/* ------------------------------------------------------------------ */
/* New-character helpers (nanny-lite)                                  */
/* ------------------------------------------------------------------ */

static int
shim_class_by_name (const char *name)
{
  int i;

  for (i = 0; i < MAX_PC_CLASS && class_table[i]; i++)
    if (class_table[i]->who_name
	&& !str_cmp (class_table[i]->who_name, name))
      return i;
  return 0;
}

static int
shim_race_by_name (const char *name)
{
  int i;

  for (i = 0; i < MAX_PC_RACE && race_table[i]; i++)
    if (!str_cmp (race_table[i]->race_name, name))
      return i;
  return 0;
}

/*
 * Adapted from the legacy CON_READ_MOTD finalization (smaug.c): gives a
 * level-0 char exactly the stats a stock SMAUG new character gets, then
 * drops them into the Academy. Kept 1:1 with the original block.
 */
static void
shim_setup_new_char (CHAR_DATA * ch)
{
  OBJ_DATA *obj;
  int iLang;
  char buf[MAX_STRING_LENGTH];

  ch->pcdata->clan_name = STRALLOC ("");
  ch->pcdata->clan = NULL;
  switch (class_table[ch->class]->attr_prime)
    {
    case APPLY_STR: ch->perm_str = 16; break;
    case APPLY_INT: ch->perm_int = 16; break;
    case APPLY_WIS: ch->perm_wis = 16; break;
    case APPLY_DEX: ch->perm_dex = 16; break;
    case APPLY_CON: ch->perm_con = 16; break;
    case APPLY_CHA: ch->perm_cha = 16; break;
    case APPLY_LCK: ch->perm_lck = 16; break;
    }
  switch (class_table[ch->class]->attr_second)
    {
    case APPLY_STR: ch->perm_str = 14; break;
    case APPLY_INT: ch->perm_int = 14; break;
    case APPLY_WIS: ch->perm_wis = 14; break;
    case APPLY_DEX: ch->perm_dex = 14; break;
    case APPLY_CON: ch->perm_con = 14; break;
    case APPLY_CHA: ch->perm_cha = 14; break;
    case APPLY_LCK: ch->perm_lck = 14; break;
    }
  switch (class_table[ch->class]->attr_deficient)
    {
    case APPLY_STR: ch->perm_str = 9; break;
    case APPLY_INT: ch->perm_int = 9; break;
    case APPLY_WIS: ch->perm_wis = 9; break;
    case APPLY_DEX: ch->perm_dex = 9; break;
    case APPLY_CON: ch->perm_con = 9; break;
    case APPLY_CHA: ch->perm_cha = 9; break;
    case APPLY_LCK: ch->perm_lck = 9; break;
    }

  ch->perm_str += race_table[ch->race]->str_plus;
  ch->perm_int += race_table[ch->race]->int_plus;
  ch->perm_wis += race_table[ch->race]->wis_plus;
  ch->perm_dex += race_table[ch->race]->dex_plus;
  ch->perm_con += race_table[ch->race]->con_plus;
  ch->perm_cha += race_table[ch->race]->cha_plus;
  ch->affected_by = race_table[ch->race]->affected;
  ch->perm_lck += race_table[ch->race]->lck_plus;

  ch->armor += race_table[ch->race]->ac_plus;
  ch->alignment += race_table[ch->race]->alignment;
  ch->attacks = race_table[ch->race]->attacks;
  ch->defenses = race_table[ch->race]->defenses;
  ch->saving_poison_death = race_table[ch->race]->saving_poison_death;
  ch->saving_wand = race_table[ch->race]->saving_wand;
  ch->saving_para_petri = race_table[ch->race]->saving_para_petri;
  ch->saving_breath = race_table[ch->race]->saving_breath;
  ch->saving_spell_staff = race_table[ch->race]->saving_spell_staff;

  ch->height =
    number_range ((int) (race_table[ch->race]->height * .9),
		  (int) (race_table[ch->race]->height * 1.1));
  ch->weight =
    number_range ((int) (race_table[ch->race]->weight * .9),
		  (int) (race_table[ch->race]->weight * 1.1));

  if (ch->class == CLASS_PALADIN)
    ch->alignment = 1000;

  if ((iLang = skill_lookup ("common")) < 0)
    bug ("Nanny: cannot find common language.", 0);
  else
    ch->pcdata->learned[iLang] = 100;

  for (iLang = 0; lang_array[iLang] != LANG_UNKNOWN; iLang++)
    if (lang_array[iLang] == race_table[ch->race]->language)
      break;
  if (lang_array[iLang] == LANG_UNKNOWN)
    bug ("Nanny: invalid racial language.", 0);
  else
    {
      if ((iLang = skill_lookup (lang_names[iLang])) < 0)
	bug ("Nanny: cannot find racial language.", 0);
      else
	ch->pcdata->learned[iLang] = 100;
    }

  name_stamp_stats (ch);

  ch->level = 1;
  ch->exp = 0;
  ch->max_hit += race_table[ch->race]->hit;
  ch->max_mana += race_table[ch->race]->mana;
  ch->hit = UMAX (1, ch->max_hit);
  ch->mana = UMAX (1, ch->max_mana);
  ch->move = ch->max_move;
  ch->gold = 0;
#ifdef ENABLE_GOLD_SILVER_COPPER
  ch->silver = 0;
  ch->copper = 0;
#endif
  sprintf (buf, "the %s",
	   title_table[ch->class][ch->level][ch->sex == SEX_FEMALE ? 1 : 0]);
  set_title (ch, buf);

  xSET_BIT (ch->act, PLR_AUTOGOLD);
  xSET_BIT (ch->act, PLR_AUTOEXIT);
  SET_BIT (ch->pcdata->flags, PCFLAG_HINTS);

  /* Adventurer's guide, as in stock SMAUG. */
  {
    OBJ_INDEX_DATA *obj_ind = get_obj_index (10333);
    if (obj_ind != NULL)
      {
	obj = create_object (obj_ind, 0);
	obj_to_char (obj, ch);
	equip_char (ch, obj, WEAR_HOLD);
      }
  }

  char_to_room (ch, get_room_index (ROOM_VNUM_SCHOOL));
  /* Display_prompt interprets blank as default */
  ch->pcdata->prompt = STRALLOC ("");
  /* Current speaking language (free_char STRFREEs it). */
  ch->pcdata->lang = STRALLOC ("common");
}

/*
 * Entry into the game world (both new and returning chars): adapted
 * from the tail of CON_READ_MOTD in smaug.c.
 */
static void
shim_enter_game (DESCRIPTOR_DATA * d, CHAR_DATA * ch, bool is_new)
{
  char motdbuf[MAX_STRING_LENGTH];

  sprintf (motdbuf, "\nWelcome to %s...\n\r", sysdata.mud_name);
  write_to_buffer (d, motdbuf, 0);

  add_char (ch);
  d->connected = CON_PLAYING;

  if (!IS_NPC (ch) && ch->pcdata->clan)
    add_member (ch, ch->pcdata->clan_name);

  if (xIS_SET (ch->deaf, CHANNEL_SHOUT))
    xREMOVE_BIT (ch->deaf, CHANNEL_SHOUT);
  if (!IS_NPC (ch) && IS_PKILL (ch)
      && IS_SET (ch->pcdata->flags, PCFLAG_NOSUMMON))
    REMOVE_BIT (ch->pcdata->flags, PCFLAG_NOSUMMON);

  if (is_new)
    shim_setup_new_char (ch);
  else if (!IS_IMMORTAL (ch) && ch->pcdata->release_date > 0
	   && ch->pcdata->release_date > current_time)
    {
      if (ch->in_room->vnum == 6 || ch->in_room->vnum == 8
	  || ch->in_room->vnum == 1206)
	char_to_room (ch, ch->in_room);
      else
	char_to_room (ch, get_room_index (8));
    }
  else if (ch->in_room && (IS_IMMORTAL (ch)
			   || (!xIS_SET (ch->in_room->room_flags,
					 ROOM_PROTOTYPE)
			       && !xIS_SET (ch->in_room->room_flags,
					    ROOM_NOLOG))))
    {
      char_to_room (ch, ch->in_room);
    }
  else if (IS_IMMORTAL (ch))
    {
      char_to_room (ch, get_room_index (ROOM_VNUM_CHAT));
    }
  else
    {
      char_to_room (ch, get_room_index (ROOM_VNUM_TEMPLE));
    }

  if (get_timer (ch, TIMER_SHOVEDRAG) > 0)
    remove_timer (ch, TIMER_SHOVEDRAG);

  if (get_timer (ch, TIMER_PKILLED) > 0)
    remove_timer (ch, TIMER_PKILLED);

  if(g_world_connection)g_world_connection(CID_FROM_DESC(d->descriptor),1,g_world_user);

  /* Login trigger by Edmond */
  rprog_login_trigger (ch);
  mprog_login_trigger (ch);

  if (class_table[ch->class]->login_other)
    act (AT_ACTION, class_table[ch->class]->login_other, ch, NULL, NULL,
	 TO_CANSEE);
  else
    act (AT_ACTION, "$n has entered the game.", ch, NULL, NULL,
	 TO_CANSEE);

  do_look (ch, "auto");
  if (!IS_PKILL (ch))
    xSET_BIT (ch->act, PLR_NICE);
  SET_BIT (ch->pcdata->flags, PCFLAG_NORECALL);
}

/* ------------------------------------------------------------------ */
/* nanny-lite                                                          */
/* ------------------------------------------------------------------ */

static void
shim_nanny (DESCRIPTOR_DATA * d, char *argument)
{
  CHAR_DATA *ch;
  bool fOld;
  char namebuf[MAX_INPUT_LENGTH];

  while (isspace (*argument))
    argument++;

  switch (d->connected)
    {
    case CON_GET_NAME:
      if (argument[0] == '\0')
	{
	  close_socket (d, FALSE);
	  return;
	}
      argument[0] = UPPER (argument[0]);

      if (!check_parse_name (argument, TRUE))
	{
	  write_to_buffer (d,
			   "Illegal name, please try another.\n\rName: ", 0);
	  return;
	}

      strncpy (namebuf, argument, sizeof (namebuf) - 1);
      namebuf[sizeof (namebuf) - 1] = '\0';

      fOld = load_char_obj (d, argument, TRUE);
      if (!d->character)
	{
	  sprintf (log_buf, "Bad player file %s@%s.", argument, d->host);
	  log_string (log_buf);
	  write_to_buffer (d, "Your playerfile is corrupt.\n\r", 0);
	  close_socket (d, FALSE);
	  return;
	}
      ch = d->character;

      if (fOld)
	{
	  d->connected = CON_GET_OLD_PASSWORD;
	  write_to_buffer (d, "Password: ", 0);
	  return;
	}

      /* New character: nanny-lite defaults (see file header). */
      ch->sex = SEX_MALE;
      ch->class = (sh_int) shim_class_by_name ("Warrior");
      ch->race = (sh_int) shim_race_by_name ("Human");
      /* pwd is unhashed storage (free_char DISPOSEs it) - str_dup,
       * NOT STRALLOC. */
      ch->pcdata->pwd = str_dup (sha256_crypt ("newplayer", "newplayer"));
      shim_enter_game (d, ch, TRUE);
      break;

    case CON_GET_OLD_PASSWORD:
      ch = d->character;
      write_to_buffer (d, "\n\r", 2);

      if (strcmp (sha256_crypt (argument, ch->pcdata->pwd),
		  ch->pcdata->pwd))
	{
	  write_to_buffer (d, "Wrong password.\n\r", 0);
	  d->character->desc = NULL;
	  close_socket (d, FALSE);
	  return;
	}

      /* Full (non-preload) load, as the legacy nanny does. The name
       * comes from the preloaded char (namebuf is per-call here). */
      strncpy (namebuf, ch->name, sizeof (namebuf) - 1);
      namebuf[sizeof (namebuf) - 1] = '\0';
      d->character->desc = NULL;
      free_char (d->character);
      d->character = NULL;
      fOld = load_char_obj (d, namebuf, FALSE);
      if (!d->character)
	{
	  write_to_buffer (d, "Your playerfile is corrupt.\n\r", 0);
	  close_socket (d, FALSE);
	  return;
	}
      ch = d->character;
      ch->pcdata->filename = STRALLOC (namebuf);

      if (ch->position == POS_FIGHTING || ch->position == POS_EVASIVE
	  || ch->position == POS_DEFENSIVE
	  || ch->position == POS_AGGRESSIVE || ch->position == POS_BERSERK)
	ch->position = POS_STANDING;

      sprintf (log_buf, "%s@%s has connected.", ch->name, d->host);
      log_string (log_buf);
      shim_enter_game (d, ch, FALSE);
      break;

    case CON_PLAYING:
      ch = d->character;
      if (!ch)
	{
	  close_socket (d, FALSE);
	  return;
	}
      if (!g_world_input || !g_world_input(CID_FROM_DESC(d->descriptor),argument,g_world_user))
        interpret (ch, argument);
      if (d->connected == CON_PLAYING && d->character)
	{
	  /* Deliver pager content immediately (non-stop), as if the player
	   * answered 'n' at every page prompt. Interactive paging
	   * (set_pager_input on further lines) is a later refinement. */
	  if (d->pagepoint)
	    {
	      d->pagecmd = 'n';
	      (void) pager_output (d);
	    }
	  display_prompt (d);
	}
      break;

    default:
      /* States nanny-lite does not implement: punt to name prompt. */
      d->connected = CON_GET_NAME;
      write_to_buffer (d, "Name: ", 0);
      break;
    }
}

/* ------------------------------------------------------------------ */
/* Bridge-added player commands (present in classic SMAUG but missing
 * from the upstream 2.0 commands.dat): spells / skills listings.      */
/* ------------------------------------------------------------------ */

static void
shim_list_skills (CHAR_DATA * ch, sh_int type, const char *label)
{
  int sn;

  if (IS_NPC (ch))
    return;
  set_pager_color (AT_MAGIC, ch);
  pager_printf (ch, "%-24s %s\n\r", label, "Learned");
  for (sn = 0; sn < top_sn; sn++)
    {
      SKILLTYPE *skill = skill_table[sn];
      if (!skill || !skill->name)
	break;
      if (skill->type != type)
	continue;
      if (skill->skill_level[ch->class] > LEVEL_AVATAR)
	continue;
      if (ch->pcdata->learned[sn] <= 0
	  && SPELL_FLAG (skill, SF_SECRETSKILL))
	continue;
      pager_printf (ch, "%-24s %3d%%\n\r", skill->name,
		    ch->pcdata->learned[sn]);
    }
}

void
do_spells (CHAR_DATA * ch, char *argument)
{
  (void) argument;
  shim_list_skills (ch, SKILL_SPELL, "Spells");
}

void
do_skills (CHAR_DATA * ch, char *argument)
{
  (void) argument;
  shim_list_skills (ch, SKILL_SKILL, "Skills");
}

static void
shim_register_command (const char *name, DO_FUN * fun)
{
  CMDTYPE *command;

  CREATE (command, CMDTYPE, 1);
  command->name = STRALLOC (name);
  command->do_fun = fun;
  /* position 0 (POS_DEAD == "any"): commands.dat "Position 100" is
   * remapped by fread_command (value - 100); raw 100 is invalid and
   * check_pos silently rejects the command. */
  command->position = 0;
  command->level = 1;
  command->log = 0;
  command->flags = 0;
  add_command (command);
}

/* ------------------------------------------------------------------ */
/* Dynamic verbs (M5: unified Lua/C dispatch). Each registered verb is
 * a first-class command in the legacy hash, dispatching to a modern
 * callback via a per-slot static stub (DO_FUN carries no user data). */
/* ------------------------------------------------------------------ */

#define SHIM_MAX_VERBS 32

static struct {
  int vnum;
  char name[64];
  shim_verb_fn fn;
  void *ctx;
} shim_verbs[SHIM_MAX_VERBS];
static int shim_verb_count;

#define SHIM_VERB_STUB(i)                                       \
  static void shim_verb_fun_##i (CHAR_DATA * ch, char *arg)     \
  {                                                             \
    shim_verbs[i].fn (shim_verbs[i].vnum, shim_verbs[i].name,   \
                      ch->name, arg, shim_verbs[i].ctx);        \
  }

SHIM_VERB_STUB (0)  SHIM_VERB_STUB (1)  SHIM_VERB_STUB (2)
SHIM_VERB_STUB (3)  SHIM_VERB_STUB (4)  SHIM_VERB_STUB (5)
SHIM_VERB_STUB (6)  SHIM_VERB_STUB (7)  SHIM_VERB_STUB (8)
SHIM_VERB_STUB (9)  SHIM_VERB_STUB (10) SHIM_VERB_STUB (11)
SHIM_VERB_STUB (12) SHIM_VERB_STUB (13) SHIM_VERB_STUB (14)
SHIM_VERB_STUB (15) SHIM_VERB_STUB (16) SHIM_VERB_STUB (17)
SHIM_VERB_STUB (18) SHIM_VERB_STUB (19) SHIM_VERB_STUB (20)
SHIM_VERB_STUB (21) SHIM_VERB_STUB (22) SHIM_VERB_STUB (23)
SHIM_VERB_STUB (24) SHIM_VERB_STUB (25) SHIM_VERB_STUB (26)
SHIM_VERB_STUB (27) SHIM_VERB_STUB (28) SHIM_VERB_STUB (29)
SHIM_VERB_STUB (30) SHIM_VERB_STUB (31)

static DO_FUN *const shim_verb_funs[SHIM_MAX_VERBS] = {
  shim_verb_fun_0,  shim_verb_fun_1,  shim_verb_fun_2,  shim_verb_fun_3,
  shim_verb_fun_4,  shim_verb_fun_5,  shim_verb_fun_6,  shim_verb_fun_7,
  shim_verb_fun_8,  shim_verb_fun_9,  shim_verb_fun_10, shim_verb_fun_11,
  shim_verb_fun_12, shim_verb_fun_13, shim_verb_fun_14, shim_verb_fun_15,
  shim_verb_fun_16, shim_verb_fun_17, shim_verb_fun_18, shim_verb_fun_19,
  shim_verb_fun_20, shim_verb_fun_21, shim_verb_fun_22, shim_verb_fun_23,
  shim_verb_fun_24, shim_verb_fun_25, shim_verb_fun_26, shim_verb_fun_27,
  shim_verb_fun_28, shim_verb_fun_29, shim_verb_fun_30, shim_verb_fun_31
};

int
shim_register_verb (int area_vnum, const char *name,
                    shim_verb_fn fn, void *ctx)
{
  int slot;

  if (!name || !fn || shim_verb_count >= SHIM_MAX_VERBS)
    return -1;
  slot = shim_verb_count++;
  shim_verbs[slot].vnum = area_vnum;
  strncpy (shim_verbs[slot].name, name,
           sizeof (shim_verbs[slot].name) - 1);
  shim_verbs[slot].name[sizeof (shim_verbs[slot].name) - 1] = '\0';
  shim_verbs[slot].fn = fn;
  shim_verbs[slot].ctx = ctx;
  shim_register_command (name, shim_verb_funs[slot]);
  return 0;
}

int
shim_say_to (const char *actor, const char *text)
{
  CHAR_DATA *ch;

  if (!actor || !text)
    return 0;
  for (ch = first_char; ch; ch = ch->next)
    if (!IS_NPC (ch) && ch->name && !str_cmp (ch->name, actor)
	&& ch->desc)
      {
	send_to_char (text, ch);
	send_to_char ("\n\r", ch);
	return 1;
      }
  return 0;
}

/* ------------------------------------------------------------------ */
/* Public API                                                          */
/* ------------------------------------------------------------------ */

int
shim_boot (const char *locale)
{
  if (!g_out || !g_close)
    {
      fprintf (stderr, "shim_boot: callbacks not set\n");
      return -1;
    }

  SMAUGlocale = locale ? locale : "en";
  current_time = time (NULL);
  boot_time = time (0);
  strcpy (str_boot_time, ctime (&current_time));
  memset (&set_boot_time_struct, 0, sizeof (set_boot_time_struct));
  set_boot_time = &set_boot_time_struct;

  /* Legacy main() opens the log handle before boot_db (boot_log
   * fcloses it unconditionally). */
  if (!fpLOG)
    fpLOG = fopen (NULL_FILE, "r");

  boot_db ();

  /* Classic commands missing from the upstream 2.0 command table. */
  shim_register_command ("spells", do_spells);
  shim_register_command ("skills", do_skills);
  return 0;
}

void
shim_connect (uint32_t cid)
{
  DESCRIPTOR_DATA *dnew;

  CREATE (dnew, DESCRIPTOR_DATA, 1);
  dnew->next = NULL;
  dnew->descriptor = DESC_FROM_CID (cid);
  dnew->connected = CON_GET_NAME;
  dnew->host = STRALLOC ("local");
  dnew->user = (char *) "";
  dnew->port = 0;
  dnew->idle = 0;
  dnew->lines = 0;
  dnew->scrlen = 24;
  dnew->newstate = 0;
  dnew->prevcolor = 0x07;
  dnew->ifd = -1;
  dnew->ipid = -1;

  if (!first_descriptor)
    first_descriptor = dnew;
  if (last_descriptor)
    {
      last_descriptor->next = dnew;
      dnew->prev = last_descriptor;
    }
  last_descriptor = dnew;
  num_descriptors++;

  write_to_buffer (dnew,
		   "\n\rWelcome to SMAUG (modernized core).\n\r"
		   "By what name do you wish to be known? ", 0);
}

void
shim_disconnect (uint32_t cid)
{
  DESCRIPTOR_DATA *d = shim_find_desc (cid);

  if (!d)
    return;
  /* Link-loss: pull the character out of the game (link-dead idle
   * handling is a later milestone). */
  if (d->character)
    {
      CHAR_DATA *ch = d->character;
      ch->desc = NULL;
      d->character = NULL;
      extract_char (ch, TRUE);
    }
  shim_free_descriptor (d);
}

void
shim_input (uint32_t cid, const char *line)
{
  DESCRIPTOR_DATA *d = shim_find_desc (cid);
  char buf[MAX_INPUT_LENGTH];

  if (!d || !line)
    return;
  strncpy (buf, line, sizeof (buf) - 1);
  buf[sizeof (buf) - 1] = '\0';

  /* Server-side input echo: the modern adapter negotiates WILL ECHO
   * (clients then suppress local echo), so the server must echo.
   * Suppressed for the password prompt only. */
  if (d->connected != CON_GET_OLD_PASSWORD && g_out)
    {
      size_t l = strlen (buf);
      if (l)
	shim_emit (cid, buf, l);
      shim_emit (cid, "\r\n", 2);
    }
  shim_nanny (d, buf);
}

void
shim_pulse (void)
{
  current_time = time (NULL);
  update_handler ();
  shim_reap_dead ();
}

/* ------------------------------------------------------------------ */
/* Verbatim copies from smaug.c (kept 1:1 - do not "improve")          */
/* ------------------------------------------------------------------ */

bool
check_parse_name (char *name, bool newchar)
{
  /*
   * Names checking should really only be done on new characters, otherwise
   * we could end up with people who can't access their characters.  Would
   * have also provided for that new area havoc mentioned below, while still
   * disallowing current area mobnames.  I personally think that if we can
   * have more than one mob with the same keyword, then may as well have
   * players too though, so I don't mind that removal.  -- Alty
   */

  if (is_reserved_name (name) && newchar)
    return FALSE;

  /*
   * Outdated stuff -- Alty
   */
/*     if ( is_name( name, "all auto immortal self someone god supreme demigod dog guard cityguard cat cornholio spock hicaine hithoric death ass fuck shit piss crap quit" ) )
       return FALSE;*/

  /*
   * Length restrictions.
   */
  if (strlen (name) < 3)
    return FALSE;

  if (strlen (name) > 12)
    return FALSE;

  /*
   * Alphanumerics only.
   * Lock out IllIll twits.
   */
  {
    char *pc;
    bool fIll;

    fIll = TRUE;
    for (pc = name; *pc != '\0'; pc++)
      {
	if (!isalpha (*pc))
	  return FALSE;
	if (LOWER (*pc) != 'i' && LOWER (*pc) != 'l')
	  fIll = FALSE;
      }

    if (fIll)
      return FALSE;
  }

  /*
   * Code that followed here used to prevent players from naming
   * themselves after mobs... this caused much havoc when new areas
   * would go in...
   */

  return TRUE;
}

char *
default_fprompt (CHAR_DATA * ch)
{
  static char buf[60];

  strcpy (buf, "&w<&Y%hhp ");
  if (IS_VAMPIRE(ch) || IS_DEMON(ch))
    strcat (buf, "&R%bbp");
  else
    strcat (buf, "&C%mm");
  strcat (buf, " &G%vmv&w> ");
  if (IS_NPC (ch) || IS_IMMORTAL (ch))
    strcat (buf, "%i%R");
  return buf;
}

char *
default_prompt (CHAR_DATA * ch)
{
  static char buf[60];

  strcpy (buf, "&w<&Y%hhp ");
  if (IS_VAMPIRE(ch) || IS_DEMON(ch))
    strcat (buf, "&R%bbp");
  else
    strcat (buf, "&C%mm");
  strcat (buf, " &G%vmv&w> ");
  if (IS_NPC (ch) || IS_IMMORTAL (ch))
    strcat (buf, "%i%R");
  return buf;
}

int
getcolor (char clr)
{
  static const char colors[16] = "xrgObpcwzRGYBPCW";
  int r;

  for (r = 0; r < 16; r++)
    if (clr == colors[r])
      return r;
  return -1;
}

/* This is meant to be used for "%*.*s" type formatters in the *printf family.
   Pass in the color-coded string and a goal length, and it will return the
   number of color-coded characters from the string are required to make the
   goal length visible when drawn to someone's screen.
   If the number of non-color characters in the string is less than the goal,
   then the remainder is added to the total.
   This should mean that code like:
   
   int len = colorlen(somestring, 50);
   ch_printf_color(ch, "%*.*s", len, len, somestring);   
   will _always_ display a 50-character field, regardless of what's contained
   in the string somestring.
 */
int
colorlen (const char *s, int goal)
{
  const char *p = s;

  while (*s && goal > 0)
    {
      switch (*s)
	{
	case '&':
	  if (s[1] == '-')
	    {
	      --goal;
	      s += 2;
	      break;
	    }
	case '^':
	  ++s;
	  if (*s == s[-1])
	    {
	      --goal;
	      ++s;
	    }
	  else if (getcolor (*s) >= 0)
	    {
	      ++s;
	    }
	  break;
	default:
	  --goal;
	  ++s;
	  break;
	}
    }
  return (s - p) + goal;
}

/* This is sort of counterpoint to the above function.  It takes a color-coded
   string and simply returns the display length.  Basically a strlen() but
   ignores color codes.
 */
int
c_strlen (const char *s)
{
  int len = 0;

  while (*s)
    {
      switch (*s)
	{
	case '&':
	  if (s[1] == '-')
	    {
	      ++len;
	      s += 2;
	      break;
	    }
	case '^':
	  ++s;
	  if (*s == s[-1])
	    {
	      ++len;
	      ++s;
	    }
	  else if (getcolor (*s) >= 0)
	    {
	      ++s;
	    }
	  break;
	default:
	  ++len;
	  ++s;
	  break;
	}
    }
  return len;
}

void
display_prompt (DESCRIPTOR_DATA * d)
{
  CHAR_DATA *ch = d->character;
  CHAR_DATA *och = (d->original ? d->original : d->character);
  CHAR_DATA *victim;
  bool ansi = (!IS_NPC (och) && xIS_SET (och->act, PLR_ANSI));
  const char *prompt;
  const char *helpstart = ___("<Type HELP START>");
  char buf[MAX_STRING_LENGTH];
  char *pbuf = buf;
  int stat, percent;

  if (!ch)
    {
      bug (_("display_prompt: NULL ch"));
      return;
    }

  if (!IS_NPC (ch) && !IS_SET (ch->pcdata->flags, PCFLAG_HELPSTART))
    prompt = helpstart;
  else if (!IS_NPC (ch) && ch->substate != SUB_NONE && ch->pcdata->subprompt
	   && ch->pcdata->subprompt[0] != '\0')
    prompt = ch->pcdata->subprompt;
  else if (IS_NPC (ch) || (!ch->fighting && (!ch->pcdata->prompt
					     || !*ch->pcdata->prompt)))
    prompt = default_prompt (ch);
  else if (ch->fighting)
    {
      if (!ch->pcdata->fprompt || !*ch->pcdata->fprompt)
	prompt = default_fprompt (ch);
      else
	prompt = ch->pcdata->fprompt;
    }
  else
    prompt = ch->pcdata->prompt;
  if (ansi)
    {
      /* Most clients, especially mud clients, don't revert to gray but
         to a 'default color' after a reset sequence.  If we set to gray
         the prevcolor field we may experience color bleeding since 
         make_color_sequence will try to curb on redundant codes based
         on prevcolor, hence ignoring explicit requests to set a Gray
         foreground - Luc  09/2000 */
      strcpy (pbuf, "\033[0;37m");
      d->prevcolor = 0x07;
      pbuf += 7;
    }
  for (; *prompt; prompt++)
    {
      /*
       * '&' = foreground color/intensity bit
       * '^' = background color/blink bit
       * '%' = prompt commands
       * Note: foreground changes will revert background to 0 (black)
       */
      if (*prompt != '&' && *prompt != '^' && *prompt != '%')
	{
	  *(pbuf++) = *prompt;
	  continue;
	}
      ++prompt;
      if (!*prompt)
	break;
      if (*prompt == *(prompt - 1))
	{
	  *(pbuf++) = *prompt;
	  continue;
	}
      switch (*(prompt - 1))
	{
	default:
	  bug (_("Display_prompt: bad command char '%c'."), *(prompt - 1));
	  break;
	case '&':
	case '^':
	  stat = make_color_sequence (&prompt[-1], pbuf, d);
	  if (stat < 0)
	    --prompt;
	  else if (stat > 0)
	    pbuf += stat;
	  break;
	case '%':
	  *pbuf = '\0';
	  stat = 0x80000000;
	  switch (*prompt)
	    {
	    case '%':
	      *pbuf++ = '%';
	      *pbuf = '\0';
	      break;
	    case 'a':
	      if (ch->level >= 10)
		stat = ch->alignment;
	      else if (IS_GOOD (ch))
		strcpy (pbuf, "good");
	      else if (IS_EVIL (ch))
		strcpy (pbuf, "evil");
	      else
		strcpy (pbuf, "neutral");
	      break;
	    case 'A':
	      sprintf (pbuf, "%s%s%s",
		       IS_AFFECTED (ch, AFF_INVISIBLE) ? "I" : "",
		       IS_AFFECTED (ch, AFF_HIDE) ? "H" : "", IS_AFFECTED (ch,
									   AFF_SNEAK)
		       ? "S" : "");
	      break;
	    case 'C':		/* Tank */
	      if (!IS_IMMORTAL (ch))
		break;
	      if (!ch->fighting || (victim = ch->fighting->who) == NULL)
		strcpy (pbuf, "N/A");
	      else if (!victim->fighting
		       || (victim = victim->fighting->who) == NULL)
		strcpy (pbuf, "N/A");
	      else
		{
		  if (victim->max_hit > 0)
		    percent = (100 * victim->hit) / victim->max_hit;
		  else
		    percent = -1;
		  if (percent >= 100)
		    strcpy (pbuf, "perfect health");
		  else if (percent >= 90)
		    strcpy (pbuf, "slightly scratched");
		  else if (percent >= 80)
		    strcpy (pbuf, "few bruises");
		  else if (percent >= 70)
		    strcpy (pbuf, "some cuts");
		  else if (percent >= 60)
		    strcpy (pbuf, "several wounds");
		  else if (percent >= 50)
		    strcpy (pbuf, "nasty wounds");
		  else if (percent >= 40)
		    strcpy (pbuf, "bleeding freely");
		  else if (percent >= 30)
		    strcpy (pbuf, "covered in blood");
		  else if (percent >= 20)
		    strcpy (pbuf, "leaking guts");
		  else if (percent >= 10)
		    strcpy (pbuf, "almost dead");
		  else
		    strcpy (pbuf, "DYING");
		}
	      break;
	    case 'c':
	      if (!IS_IMMORTAL (ch) && IS_PKILL (ch))
		break;
	      if (!ch->fighting || (victim = ch->fighting->who) == NULL)
		strcpy (pbuf, "N/A");
	      else
		{
		  if (victim->max_hit > 0)
		    percent = (100 * victim->hit) / victim->max_hit;
		  else
		    percent = -1;
		  if (percent >= 100)
		    strcpy (pbuf, "perfect health");
		  else if (percent >= 90)
		    strcpy (pbuf, "slightly scratched");
		  else if (percent >= 80)
		    strcpy (pbuf, "few bruises");
		  else if (percent >= 70)
		    strcpy (pbuf, "some cuts");
		  else if (percent >= 60)
		    strcpy (pbuf, "several wounds");
		  else if (percent >= 50)
		    strcpy (pbuf, "nasty wounds");
		  else if (percent >= 40)
		    strcpy (pbuf, "bleeding freely");
		  else if (percent >= 30)
		    strcpy (pbuf, "covered in blood");
		  else if (percent >= 20)
		    strcpy (pbuf, "leaking guts");
		  else if (percent >= 10)
		    strcpy (pbuf, "almost dead");
		  else
		    strcpy (pbuf, "DYING");
		}
	      break;
	    case 'h':
	      stat = ch->hit;
	      break;
	    case 'H':
	      stat = ch->max_hit;
	      break;
	    case 'm':
	      if (IS_VAMPIRE(ch) || IS_DEMON(ch))
		stat = 0;
	      else
		stat = ch->mana;
	      break;
	    case 'M':
	      if (IS_VAMPIRE(ch) || IS_DEMON(ch))
		stat = 0;
	      else
		stat = ch->max_mana;
	      break;
	    case 'N':		/* Tank */
	      if (!IS_IMMORTAL (ch))
		break;
	      if (!ch->fighting || (victim = ch->fighting->who) == NULL)
		strcpy (pbuf, "N/A");
	      else if (!victim->fighting
		       || (victim = victim->fighting->who) == NULL)
		strcpy (pbuf, "N/A");
	      else
		{
		  if (ch == victim)
		    strcpy (pbuf, "You");
		  else if (IS_NPC (victim))
		    strcpy (pbuf, victim->short_descr);
		  else
		    strcpy (pbuf, victim->name);
		  pbuf[0] = UPPER (pbuf[0]);
		}
	      break;
	    case 'n':
	      if (!IS_IMMORTAL (ch) && IS_PKILL (ch))
		break;
	      if (!ch->fighting || (victim = ch->fighting->who) == NULL)
		strcpy (pbuf, "N/A");
	      else
		{
		  if (ch == victim)
		    strcpy (pbuf, "You");
		  else if (IS_NPC (victim))
		    strcpy (pbuf, victim->short_descr);
		  else
		    strcpy (pbuf, victim->name);
		  pbuf[0] = UPPER (pbuf[0]);
		}
	      break;
	    case 'T':
	      if (time_info.hour < 5)
		strcpy (pbuf, "night");
	      else if (time_info.hour < 6)
		strcpy (pbuf, "dawn");
	      else if (time_info.hour < 19)
		strcpy (pbuf, "day");
	      else if (time_info.hour < 21)
		strcpy (pbuf, "dusk");
	      else
		strcpy (pbuf, "night");
	      break;
	    case 'b':
	      if (IS_VAMPIRE(ch) || IS_DEMON(ch))
		stat = ch->pcdata->condition[COND_BLOODTHIRST];
	      else
		stat = 0;
	      break;
	    case 'B':
#ifdef ENABLE_BUILDWALK
				if ( !IS_NPC( ch ) )
				{
				    if ( IS_SET( ch->pcdata->flags, PCFLAG_BUILDWALK ) )
				    {
				        strcpy( pbuf, " &C[&GBUILDWALK&C]&c" );
				    }
				}
#endif
	      if (IS_VAMPIRE(ch) || IS_DEMON(ch))
		stat = ch->level + 10;
	      else
		stat = 0;
	      break;
	    case 'u':
	      stat = num_descriptors;
	      break;
	    case 'U':
	      stat = sysdata.maxplayers;
	      break;
	    case 'L':		/* Heck, why not -- Blodkai, 1/5/2001 */
	      if (ch->wait <= 0)
		sprintf (pbuf, " ");
	      else if (ch->wait <= 6)
		sprintf (pbuf, "|");
	      else if (ch->wait <= 12)
		sprintf (pbuf, "||");
	      else if (ch->wait <= 18)
		sprintf (pbuf, "|||");
	      else if (ch->wait <= 24)
		sprintf (pbuf, "||||");
	      else
		sprintf (pbuf, "!!!!!");
	      break;
	    case 'v':
	      stat = ch->move;
	      break;
	    case 'V':
	      stat = ch->max_move;
	      break;
	    case 'g':
	      stat = ch->gold;
	      break;
#ifdef ENABLE_GOLD_SILVER_COPPER
      case 's':
        stat = ch->silver;
        break;
      case 'd':
        stat = ch->copper;
        break;
#endif
	    case 'r':
	      if (IS_IMMORTAL (och))
		stat = ch->in_room->vnum;
	      break;
	    case 'F':
	      if (IS_IMMORTAL (och))
		sprintf (pbuf, "%s",
			 ext_flag_string (&ch->in_room->room_flags, r_flags));
	      break;
	    case 'D':		/*display DND status */
	      if (IS_IMMORTAL (ch))
		{
		  if (IS_SET (ch->pcdata->flags, PCFLAG_DND))
		    strcpy (pbuf, "DND");
		}
	      break;
	    case 'p':		/* display who is on appear list. */
	      if (IS_IMMORTAL (ch))
		sprintf (pbuf, "(%s)",
			 ch->pcdata->see_me[0] ? ch->pcdata->see_me : "");
	      break;
	    case 'R':
	      if (xIS_SET (och->act, PLR_ROOMVNUM))
		sprintf (pbuf, "<#%d> ", ch->in_room->vnum);
	      break;
	    case 'x':
	      stat = ch->exp;
	      break;
	    case 'X':
	      stat = exp_level (ch, ch->level + 1) - ch->exp;
	      break;
	    case 'w':
	      stat = ch->carry_weight;
	      break;
	    case 'W':
	      stat = can_carry_w (ch);
	      break;
	    case 'o':		/* display name of object on auction */
	      if (auction->item)
		strcpy (pbuf, auction->item->name);
	      break;
	    case 'S':
	      if (ch->style == STYLE_BERSERK)
		strcpy (pbuf, "B");
	      else if (ch->style == STYLE_AGGRESSIVE)
		strcpy (pbuf, "A");
	      else if (ch->style == STYLE_DEFENSIVE)
		strcpy (pbuf, "D");
	      else if (ch->style == STYLE_EVASIVE)
		strcpy (pbuf, "E");
	      else
		strcpy (pbuf, "S");
	      break;
	    case 'i':
	      if ((!IS_NPC (ch) && xIS_SET (ch->act, PLR_WIZINVIS)) ||
		  (IS_NPC (ch) && xIS_SET (ch->act, ACT_MOBINVIS)))
		sprintf (pbuf, "(Invis %d) ",
			 (IS_NPC (ch) ? ch->mobinvis : ch->pcdata->wizinvis));
	      else if (IS_AFFECTED (ch, AFF_INVISIBLE))
		sprintf (pbuf, "(Invis) ");
	      break;
	    case 'I':
	      stat =
		(IS_NPC (ch)
		 ? (xIS_SET (ch->act, ACT_MOBINVIS) ? ch->mobinvis : 0)
		 : (xIS_SET (ch->act, PLR_WIZINVIS) ? ch->
		    pcdata->wizinvis : 0));
	      break;
	    }
	  if (stat != 0x80000000)
	    sprintf (pbuf, "%d", stat);
	  pbuf += strlen (pbuf);
	  break;
	}
    }
  *pbuf = '\0';
  write_to_buffer (d, buf, (pbuf - buf));
  return;
}

/* --- smaug.c: is_reserved_name (2550-2565) --- */

bool
is_reserved_name (char *name)
{
  RESERVE_DATA *res;

  for (res = first_reserved; res; res = res->next)
    if ((*res->name == '*' && !str_infix (res->name + 1, name)) ||
	!str_cmp (res->name, name))
      return TRUE;
  return FALSE;
}


/* --- smaug.c: write_to_descriptor: see the rewired version near the top --- */

/* --- smaug.c: myobj/obj_short (3127-3172) --- */

/*
 * Function to strip off the "a" or "an" or "the" or "some" from an object's
 * short description for the purpose of using it in a sentence sent to
 * the owner of the object.  (Ie: an object with the short description
 * "a long dark blade" would return "long dark blade" for use in a sentence
 * like "Your long dark blade".  The object name isn't always appropriate
 * since it contains keywords that may not look proper.		-Thoric
 */
char *
myobj (OBJ_DATA * obj)
{
  if (!str_prefix (_("a "), obj->short_descr))
    return obj->short_descr + 2;
  if (!str_prefix (_("an "), obj->short_descr))
    return obj->short_descr + 3;
  if (!str_prefix (_("the "), obj->short_descr))
    return obj->short_descr + 4;
  if (!str_prefix (_("some "), obj->short_descr))
    return obj->short_descr + 5;
  	return obj->short_descr;
}


char *
obj_short (OBJ_DATA * obj)
{
  static char buf[MAX_STRING_LENGTH];

  if (obj->count > 1)
    {
      sprintf (buf, "%s (%d)", obj->short_descr, obj->count);
      return buf;
    }
  return obj->short_descr;
}

/* --- smaug.c: NAME/act_string (3168-3663) + act + do_name (to 3724) --- */
#define NAME(ch)        (IS_NPC(ch) ? ch->short_descr : ch->name)

char *
act_string (const char *format, CHAR_DATA * to, CHAR_DATA * ch,
	    const void *arg1, const void *arg2, int flags)
{
  static char *const he_she[] = { ___("it"), ___("he"), ___("she") };
  static char *const him_her[] = { ___("it"), ___("him"), ___("her") };
  static char *const his_her[] = { ___("its"), ___("his"), ___("her") };
  static char buf[MAX_STRING_LENGTH];
  char fname[MAX_INPUT_LENGTH];
  char temp[MAX_STRING_LENGTH];
  char *point = buf;
  const char *str = format;
  const char *i;
  CHAR_DATA *vch = (CHAR_DATA *) arg2;
  OBJ_DATA *obj1 = (OBJ_DATA *) arg1;
  OBJ_DATA *obj2 = (OBJ_DATA *) arg2;

  if (str[0] == '$')
    DONT_UPPER = FALSE;

  while (*str != '\0')
    {
      if (*str != '$')
	{
	  *point++ = *str++;
	  continue;
	}
      ++str;
      if (!arg2 && *str >= 'A' && *str <= 'Z')
	{
	  bug (_("Act: missing arg2 for code %c:"), *str);
	  bug (format);
	  i = " <@@@> ";
	}
      else
	{
	  switch (*str)
	    {
	    default:
	      bug (_("Act: bad code %c."), *str);
	      i = " <@@@> ";
	      break;
	    case 't':
	      /* bug fix - Edmond  i = (char *) arg1;         break; */
	      if (arg1)
		i = (char *) arg1;
	      else
		{
		  bug (_("Act: Bad variable $t"));
		  i = " <@@@> ";
		}
	      break;
	    case 'T':
	      /* same bug fix as above -  i = (char *) arg2;          break; */
	      if (arg2)
		i = (char *) arg2;
	      else
		{
		  bug (_("Act: Bad variable $T"));
		  i = " <@@@> ";
		}
	      break;
	    case 'n':
	      if (ch->morph == NULL)
#ifdef OVERLANDCODE
		i = (to ? PERS (ch, to, FALSE) : NAME (ch));
#else
		i = (to ? PERS (ch, to) : NAME (ch));
#endif
	      else if (!IS_SET (flags, STRING_IMM))
#ifdef OVERLANDCODE
		i = (to ? MORPHPERS (ch, to, FALSE) : MORPHNAME (ch));
#else
		i = (to ? MORPHPERS (ch, to) : MORPHNAME (ch));
#endif
	      else
		{
		  sprintf (temp, _("(MORPH) %s"),
#ifdef OVERLANDCODE
			   (to ? PERS (ch, to, FALSE) : NAME (ch)));
#else
			   (to ? PERS (ch, to) : NAME (ch)));
#endif
		  i = temp;
		}
	      break;
	    case 'N':
	      if (vch->morph == NULL)
#ifdef OVERLANDCODE
		i = (to ? PERS (vch, to, FALSE) : NAME (vch));
#else
		i = (to ? PERS (vch, to) : NAME (vch));
#endif
	      else if (!IS_SET (flags, STRING_IMM))
#ifdef OVERLANDCODE
		i = (to ? MORPHPERS (vch, to, FALSE) : MORPHNAME (vch));
#else
		i = (to ? MORPHPERS (vch, to) : MORPHNAME (vch));
#endif
	      else
		{
		  sprintf (temp, _("(MORPH) %s"),
#ifdef OVERLANDCODE
			   (to ? PERS (vch, to, FALSE) : NAME (vch)));
#else
			   (to ? PERS (vch, to) : NAME (vch)));
#endif
		  i = temp;
		}
	      break;

	    case 'e':
	      if (ch->sex > 2 || ch->sex < 0)
		{
		  bug (_("act_string: player %s has sex set at %d!"), ch->name,
		       ch->sex);
		  i = "it";
		}
	      else
		i = he_she[URANGE (0, ch->sex, 2)];
	      break;
	    case 'E':
	      if (vch->sex > 2 || vch->sex < 0)
		{
		  bug (_("act_string: player %s has sex set at %d!"), vch->name,
		       vch->sex);
		  i = "it";
		}
	      else
		i = he_she[URANGE (0, vch->sex, 2)];
	      break;
	    case 'm':
	      if (ch->sex > 2 || ch->sex < 0)
		{
		  bug (_("act_string: player %s has sex set at %d!"), ch->name,
		       ch->sex);
		  i = "it";
		}
	      else
		i = him_her[URANGE (0, ch->sex, 2)];
	      break;
	    case 'M':
	      if (vch->sex > 2 || vch->sex < 0)
		{
		  bug (_("act_string: player %s has sex set at %d!"), vch->name,
		       vch->sex);
		  i = "it";
		}
	      else
		i = him_her[URANGE (0, vch->sex, 2)];
	      break;
	    case 's':
	      if (ch->sex > 2 || ch->sex < 0)
		{
		  bug (_("act_string: player %s has sex set at %d!"), ch->name,
		       ch->sex);
		  i = "its";
		}
	      else
		i = his_her[URANGE (0, ch->sex, 2)];
	      break;
	    case 'S':
	      if (vch->sex > 2 || vch->sex < 0)
		{
		  bug (_("act_string: player %s has sex set at %d!"), vch->name,
		       vch->sex);
		  i = "its";
		}
	      else
		i = his_her[URANGE (0, vch->sex, 2)];
	      break;
	    case 'q':
	      i = (to == ch) ? "" : "s";
	      break;
	    case 'Q':
	      i = (to == ch) ? _("your") : his_her[URANGE (0, ch->sex, 2)];
	      break;
	    case 'p':
	      if (!to || can_see_obj (to, obj1))
		{
		  /* Prevents act programs from triggering off note shorts */
		  if ((!to || IS_NPC (to)) && (obj1->item_type == ITEM_PAPER))
		    i = obj1->pIndexData->short_descr;
		  else
		    i = obj_short (obj1);
		}
	      else
		i = "something";
	      break;
	    case 'P':
	      if (!to || can_see_obj (to, obj2))
		{
		  /* Prevents act programs from triggering off note shorts */
		  if ((!to || IS_NPC (to)) && (obj2->item_type == ITEM_PAPER))
		    i = obj2->pIndexData->short_descr;
		  else
		    i = obj_short (obj2);
		}
	      else
					i = "something";
	      break;
/*      case 'p': i = (!to || can_see_obj(to, obj1)
          ? obj_short(obj1) : "something");         break;
      case 'P': i = (!to || can_see_obj(to, obj2)
          ? obj_short(obj2) : "something");         break;
*/
	    case 'd':
	      if (!arg2 || ((char *) arg2)[0] == '\0')
					i = "door";
	      else
		{
		  one_argument ((char *) arg2, fname);
		  i = fname;
		}
	      break;
	    }
	}
      ++str;
      while ((*point = *i) != '\0')
	++point, ++i;

      /*  #0  0x80c6c62 in act_string (
         format=0x81db42e "$n has reconnected, kicking off old link.", to=0x0, 
         ch=0x94fcc20, arg1=0x0, arg2=0x0, flags=2) at comm.c:2901 */
    }
  strcpy (point, "\n\r");
  if (!DONT_UPPER)
    buf[0] = UPPER (buf[0]);
  return buf;
}

#undef NAME

void
act (sh_int AType, const char *format, CHAR_DATA * ch, const void *arg1,
     const void *arg2, int type)
{
  char *txt;
  const char *str;
  CHAR_DATA *to;
  CHAR_DATA *vch = (CHAR_DATA *) arg2;
#define ACTF_NONE 0
#define ACTF_TXT  BV00
#define ACTF_CH   BV01
#define ACTF_OBJ  BV02

  OBJ_DATA *obj1 = (OBJ_DATA *) arg1;
  OBJ_DATA *obj2 = (OBJ_DATA *) arg2;
  int flags1 = ACTF_NONE, flags2 = ACTF_NONE;

  /*
   * Discard null and zero-length messages.
   */
  if (!format || format[0] == '\0')
    return;

  if (!ch)
    {
      bug (_("Act: null ch. (%s)"), format);
      return;
    }

  // Do some proper type checking here..  Sort of.  We base it on the $* params.
  // This is kinda lame really, but I suppose in some weird sense it beats having
  // to pass like 8 different NULL parameters every time we need to call act()..
  for (str = format; *str; ++str)
    {
      if (*str == '$')
	{
	  if (!*++str)
	    break;
	  switch (*str)
	    {
	    default:
	      bug (_("Act: bad code %c for format %s."), *str, format);
	      break;

	    case 't':
	      flags1 |= ACTF_TXT;
	      obj1 = NULL;
	      break;

	    case 'T':
	    case 'd':
	      flags2 |= ACTF_TXT;
	      vch = NULL;
	      obj2 = NULL;
	      break;

	    case 'n':
	    case 'e':
	    case 'm':
	    case 's':
	    case 'q':
	      break;

	    case 'N':
	    case 'E':
	    case 'M':
	    case 'S':
	    case 'Q':
	      flags2 |= ACTF_CH;
	      obj2 = NULL;
	      break;

	    case 'p':
	      flags1 |= ACTF_OBJ;
	      break;

	    case 'P':
	      flags2 |= ACTF_OBJ;
	      vch = NULL;
	      break;
	    }
	}
    }


  if (flags1 != ACTF_NONE && flags1 != ACTF_TXT && flags1 != ACTF_CH
      && flags1 != ACTF_OBJ)
    {
      bug
	("Act: arg1 has more than one type in format %s.  Setting all NULL.",
	 format);
      obj1 = NULL;
    }

  if (flags2 != ACTF_NONE && flags2 != ACTF_TXT && flags2 != ACTF_CH
      && flags2 != ACTF_OBJ)
    {
      bug
	("Act: arg2 has more than one type in format %s.  Setting all NULL.",
	 format);
      vch = NULL;
      obj2 = NULL;
    }

  if (!ch->in_room)
    to = NULL;
  else if (type == TO_CHAR)
    to = ch;
  else
    to = ch->in_room->first_person;

  /*
   * ACT_SECRETIVE handling
   */
  if (IS_NPC (ch) && xIS_SET (ch->act, ACT_SECRETIVE) && type != TO_CHAR)
    return;

  if (type == TO_VICT)
    {
      if (!vch)
	{
	  bug ("Act: null vch with TO_VICT.");
	  bug ("%s (%s)", ch->name, format);
	  return;
	}
      if (!vch->in_room)
	{
	  bug ("Act: vch in NULL room!");
	  bug ("%s -> %s (%s)", ch->name, vch->name, format);
	  return;
	}
      to = vch;
/*	to = vch->in_room->first_person;*/
    }

  if (MOBtrigger && type != TO_CHAR && type != TO_VICT && to)
    {
      OBJ_DATA *to_obj;

      txt = act_string (format, NULL, ch, arg1, arg2, STRING_IMM);
      if (HAS_PROG (to->in_room, ACT_PROG))
	rprog_act_trigger (txt, to->in_room, ch, obj1, vch, obj2);
      for (to_obj = to->in_room->first_content; to_obj;
	   to_obj = to_obj->next_content)
	if (HAS_PROG (to_obj->pIndexData, ACT_PROG))
	  oprog_act_trigger (txt, to_obj, ch, obj1, vch, obj2);
    }

  /* Anyone feel like telling me the point of looping through the whole
     room when we're only sending to one char anyways..? -- Alty */
  for (; to; to = (type == TO_CHAR || type == TO_VICT)
       ? NULL : to->next_in_room)
    {
      if ((!to->desc
	   && (IS_NPC (to) && !HAS_PROG (to->pIndexData, ACT_PROG)))
	  || !IS_AWAKE (to))
	continue;

#ifdef OVERLANDCODE
	if( type == TO_CHAR )
	{
	   if( to != ch )
	      continue;

	   if( !is_same_map( ch, to ) )
	      continue;
	}
#else
      if (type == TO_CHAR && to != ch)
	continue;
#endif
      if (type == TO_VICT && (to != vch || to == ch))
	continue;
#ifdef OVERLANDCODE
	if( type == TO_ROOM )
	{
	   if( to == ch )
	      continue;

	   if( !is_same_map( ch, to ) )
	      continue;
        }
	if( type == TO_NOTVICT )
	{
	   if( to == ch || to == vch )
	      continue;

	   if( !is_same_map( ch, to ) )
	      continue;
	}
	if( type == TO_CANSEE )
	{
 	   if( to == ch )
		continue;

	   if( IS_IMMORTAL(ch) && IS_PLR_FLAG( ch, PLR_WIZINVIS ) )
	   {
 		if( to->level < ch->pcdata->wizinvis )
		continue;
	   }

	   if( !is_same_map( ch, to ) )
	      continue;
	}
#else
      if (type == TO_ROOM && to == ch)
	continue;
      if (type == TO_NOTVICT && (to == ch || to == vch))
	continue;
      if (type == TO_CANSEE && (to == ch ||
				(!IS_NPC (ch)
				 && (xIS_SET (ch->act, PLR_WIZINVIS)
				     && (get_trust (to) <
					 (ch->pcdata ? ch->
					  pcdata->wizinvis : 0))))))
	    continue;
#endif

#ifdef ENABLE_OLC2
	if ( to->desc && is_inolc(to->desc) )
	continue;
#endif

      if (IS_IMMORTAL (to))
	txt = act_string (format, to, ch, arg1, arg2, STRING_IMM);
      else
	txt = act_string (format, to, ch, arg1, arg2, STRING_NONE);

  if (to->desc)
#ifndef ENABLE_COLOR
	{
	  if (AType == AT_COLORIZE)
	    {
	      if (txt[0] == '&')
		send_to_char_color (txt, to);
	      else
		{
		  set_char_color (AT_MAGIC, to);
		  write_to_buffer (to->desc, txt, strlen (txt));
		}

	    }
	  else
#endif
	    {
	      set_char_color (AType, to);
	      write_to_buffer (to->desc, txt, strlen (txt));
	    }
#ifndef ENABLE_COLOR
		}
#endif

      if (MOBtrigger)
			{
				/* Note: use original string, not string with ANSI. -- Alty */
				mprog_act_trigger (txt, to, ch, obj1, vch, obj2);
			}
    }
  MOBtrigger = TRUE;
  return;
}

void
do_name (CHAR_DATA * ch, char *argument)
{
  char fname[1024];
  struct stat fst;
  CHAR_DATA *tmp;

  if (!NOT_AUTHED (ch) || ch->pcdata->auth_state != 2)
    {
      send_to_char (_("Huh?\n"), ch);
      return;
    }

  argument[0] = UPPER (argument[0]);

  if (!check_parse_name (argument, TRUE))
    {
      send_to_char (_("That name is reserved, please try another.\n"), ch);
      return;
    }

  if (check_playing (ch->desc, argument, FALSE) == BERR)
    return;

  if (!str_cmp (ch->name, argument))
    {
      send_to_char (_("That's already your name!\n"), ch);
      return;
    }

  for (tmp = first_char; tmp; tmp = tmp->next)
    {
      if (!str_cmp (argument, tmp->name))
	break;
    }

  if (tmp)
    {
      send_to_char (_("That name is already taken.  Please choose another.\n"),
		    ch);
      return;
    }

  sprintf (fname, "%s%c/%s", PLAYER_DIR, tolower (argument[0]),
	   capitalize (argument));
  if (stat (fname, &fst) != -1)
    {
      send_to_char (_("That name is already taken.  Please choose another.\n"),
		    ch);
      return;
    }

  STRFREE (ch->name);
  ch->name = STRALLOC (argument);
  STRFREE (ch->pcdata->filename);
  ch->pcdata->filename = STRALLOC (argument);
  send_to_char ("Your name has been changed.  Please apply again.\n\r", ch);
  ch->pcdata->auth_state = 0;
  return;
}

/* --- smaug.c: make_color_sequence (4247-4357) --- */
/* Huge modifications due to a slew of old bugs causing
   color bleeding. See also set_char_color() - Luc 09/2000 */
int
make_color_sequence (const char *col, char *buf, DESCRIPTOR_DATA * d)
{
  int ln = 0;
  const char *ctype = col;
  unsigned char cl;
  CHAR_DATA *och;
  bool ansi;

  och = (d->original ? d->original : d->character);
  ansi = (!IS_NPC (och) && xIS_SET (och->act, PLR_ANSI));
  col++;
  if (!*col)
    ln = -1;
  else if (*ctype != '&' && *ctype != '^')
    {
      bug ("Make_color_sequence: command '%c' not '&' or '^'.", *ctype);
      ln = -1;
    }
  else if (*col == *ctype)
    {
      buf[0] = *col;
      buf[1] = '\0';
      ln = 1;
    }
  else if (!ansi)
    ln = 0;
  else
    {
      cl = d->prevcolor;
      switch (*ctype)
	{
	default:
	  bug ("Make_color_sequence: bad command char '%c'.", *ctype);
	  ln = -1;
	  break;
	case '&':
	  if (*col == '-')
	    {
	      buf[0] = '~';
	      buf[1] = '\0';
	      ln = 1;
	      break;
	    }
	case '^':
	  {
	    /* Getcolor() returns color and intensity infos, 4 bits */
	    int newcol = getcolor (*col);

	    if (newcol < 0)
	      {
		ln = 0;
		break;
	      }
	    else if (*ctype == '&')
	      cl = (cl & 0xF0) | newcol;
	    else
	      cl = (cl & 0x0F) | (newcol << 4);
	  }
	  if (cl == d->prevcolor)
	    {
	      ln = 0;
	      break;
	    }

	  /* Any color-enabled client understands a color-change sequence,
	     but it seems most of them don't understand intensity or blink
	     reset codes, only the 'set' ones or the general reset. Other
	     clients instead do reset to weird foreground colors instead of
	     the standard grey, so to obtain the same behavior through the
	     spectrum we will resend the whole shabang if a reset occur to
	     either intensity or blink :P              
	     Luc - 09/2000 */

	  if (((d->prevcolor ^ cl) & 0x88) & (cl ^ 0x88))
	    {
	      /* One or both the attribs have been reset.  Let's
	         resend the whole color status.  Luc 09/2000 */
	      ln = sprintf (buf, "\033[0;%s%s3%d;",
			    (cl & 0x08) ? "1;" : "",
			    (cl & 0x80) ? "5;" : "", cl & 0x07);
	      if ((cl & 0x70) != 0)
		ln += sprintf (buf + ln, "4%d;", (cl & 0x70) >> 4);
	      buf[ln - 1] = 'm';
	    }
	  else
	    {
	      /* No attribs cleared, so let's send only what's needed,
	         plus a changed attribute can only mean it has been set,
	         not reset, otherwise we would not be here. Luc 09/2000 */
	      unsigned char changes = cl ^ d->prevcolor;

	      ln = sprintf (buf, "\033[");
	      if (changes & 0x08)	/* High Brightness */
		ln += sprintf (buf + ln, "1;");
	      if (changes & 0x80)	/* Blink */
		ln += sprintf (buf + ln, "5;");
	      if (changes & 0x07)	/* Foreground */
		ln += sprintf (buf + ln, "3%d;", cl & 0x07);
	      if (changes & 0x70)	/* Background */
		ln += sprintf (buf + ln, "4%d;", (cl & 0x70) >> 4);
	      buf[ln - 1] = 'm';
	    }
	  d->prevcolor = cl;
	}
    }
  if (ln <= 0)
    *buf = '\0';
  return ln;
}

/* --- smaug.c: check_playing (2707-2775) --- */
/*
 * See if a player is playing, creating or editing a character.
 */
bool
check_playing (DESCRIPTOR_DATA * d, char *name, bool kick)
{
  CHAR_DATA *ch;

  DESCRIPTOR_DATA *dold;
  int cstate;

  for (dold = first_descriptor; dold; dold = dold->next)
    {
      if (dold != d
	  && (dold->character || dold->original)
	  && !str_cmp (name, dold->original
		       ? dold->original->pcdata->filename :
		       dold->character->pcdata->filename))
	{
	  cstate = dold->connected;
	  ch = dold->original ? dold->original : dold->character;
	  if (!ch->name || (cstate != CON_PLAYING && cstate != CON_EDITING))
	    {
	      write_to_buffer (d,
			       _("That character is already connected - try again.\n"),
			       0);
	      sprintf (log_buf, _("%s already connected."),
		       ch->pcdata->filename);
	      log_string_plus (log_buf, LOG_COMM, sysdata.log_level);
	      return BERR;
	    }
	  if (!kick)
	    return TRUE;
	  write_to_buffer (d,
			   _("Already playing... Kicking off old connection.\n"),
			   0);
	  write_to_buffer (dold, _("Kicking off old connection... bye!\n"), 0);
	  close_socket (dold, FALSE);
	  /* clear descriptor pointer to get rid of bug message in log */
	  d->character->desc = NULL;
	  free_char (d->character);
	  d->character = ch;
	  ch->desc = d;
	  ch->timer = 0;
	  if (d->host)
	    ch->pcdata->recent_site = STRALLOC (d->host);
	  if (ch->switched)
	    do_return (ch->switched, "");
	  ch->switched = NULL;
	  send_to_char (_("Reconnecting.\n"), ch);
	  do_look (ch, "auto");
	  check_loginmsg (ch);
	  act (AT_ACTION, _("$n has reconnected, kicking off old link."),
	       ch, NULL, NULL, TO_CANSEE);
	  sprintf (log_buf,
		   _("%s@%s reconnected, kicking off old link. (INRoom %d)"),
		   ch->pcdata->filename, d->host,
		   (ch->in_room ? ch->in_room->vnum : -1));
	  log_string_plus (log_buf, LOG_COMM,
			   UMAX (sysdata.log_level, ch->level));
/*
	    if ( ch->level < LEVEL_SAVIOR )
	      to_channel( log_buf, CHANNEL_MONITOR, "Monitor", ch->level );
*/
	  d->connected = cstate;
	  return TRUE;
	}
    }

  return FALSE;
}

/* --- smaug.c: set_pager_input + pager_output (4360-4479) --- */

void
set_pager_input (DESCRIPTOR_DATA * d, char *argument)
{
  while (isspace (*argument))
    argument++;
  d->pagecmd = *argument;
  return;
}

/* Well, Daltorak figured this could do with some commentting, so here goes -- Alty */
bool
pager_output (DESCRIPTOR_DATA * d)
{
  register char *last;
  CHAR_DATA *ch;
  int pclines;
  register int lines;
  bool ret;

  if (!d || !d->pagepoint || d->pagecmd == -1)
    return TRUE;
  ch = d->original ? d->original : d->character;
  /* Calculate # lines on player's screen */
  pclines = UMAX (ch->pcdata->pagerlen, 5) - 1;
  switch (LOWER (d->pagecmd))
    {
      /* Next page */
    default:
      lines = 0;
      break;
      /* Previous page */
    case 'b':
    case 'v':
      lines = -1 - (pclines * 2);
      break;
      /* Redraw */
    case 'r':
      lines = -1 - pclines;
      break;
      /* Non-stop. */
    case 'n':
      lines = 0;
      pclines = 0x7FFFFFFF;	/* As many lines as possible */
      break;
      /* Quit */
    case 'q':
    case 's':
      d->pagetop = 0;
      d->pagepoint = NULL;
      flush_buffer (d, TRUE);
      DISPOSE (d->pagebuf);
      d->pagesize = MAX_STRING_LENGTH;
      return TRUE;
    }
  /* Search back if we need to. */
  while (lines < 0 && --d->pagepoint >= d->pagebuf)
    if (*d->pagepoint == '\n')
      ++lines;
  /* pagepoint could go out of range in the above loop */
  if (d->pagepoint < d->pagebuf)
    d->pagepoint = d->pagebuf;
  /* Skip a blank line if there is one.  Could make this skip all blanks, but
     that was annoying (screwed up some places where blanks were wanted) */
  if (*d->pagepoint == '\n' && *(++d->pagepoint) == '\r')
    ++d->pagepoint;
  /* Find the end of the page */
  for (lines = 0, last = d->pagepoint; lines < pclines; ++last)
    if (!*last)
      break;
    else if (*last == '\n')
      ++lines;
  if (*last == '\r')
    ++last;
  /* If there's anything to show, show it */
  if (last != d->pagepoint)
    {
      if (!write_to_descriptor (d->descriptor, d->pagepoint,
				(last - d->pagepoint)))
	return FALSE;
      d->pagepoint = last;
    }
  /* If only whitespace remaining, terminate paging */
  while (isspace (*last))
    ++last;
  if (!*last)
    {
      d->pagetop = 0;
      d->pagepoint = NULL;
      flush_buffer (d, TRUE);
      DISPOSE (d->pagebuf);
      d->pagesize = MAX_STRING_LENGTH;
      return TRUE;
    }
  /* Display the pager prompt */
  d->pagecmd = -1;
  if (xIS_SET (ch->act, PLR_ANSI))
    if (write_to_descriptor (d->descriptor, "\033[1;36m", 7) == FALSE)
      return FALSE;
  if ((ret = write_to_descriptor (d->descriptor,
				  _("(C)ontinue, (N)on-stop, (R)efresh, (B)ack, (Q)uit: [C] "),
				  0)) == FALSE)
    return FALSE;
  /* Restore previous color */
  if (xIS_SET (ch->act, PLR_ANSI))
    {
      char buf[32];

      if (d->prevcolor == 7)
	strcpy (buf, "\033[m");
      else
	sprintf (buf, "\033[0;%s%s3%dm",
		 d->prevcolor & 8 ? "1;" : "",
		 d->prevcolor > 15 ? "5;" : "", d->prevcolor & 7);
      ret = write_to_descriptor (d->descriptor, buf, 0);
    }
  return ret;
}



static void shim_fill_exits(shim_entity_view *v,ROOM_INDEX_DATA *room)
{
  static const char *dirs[]={"north","east","south","west","up","down","northeast","northwest","southeast","southwest","somewhere"};
  v->exit_count=0;
  for(EXIT_DATA *ex=room->first_exit;ex&&v->exit_count<11;ex=ex->next){
    if(!ex->to_room||ex->vdir<0||ex->vdir>10)continue;
    if(IS_SET(ex->exit_info,EX_SECRET)||IS_SET(ex->exit_info,EX_HIDDEN))continue;
    v->exit_dir[v->exit_count]=dirs[ex->vdir];
    v->exit_to[v->exit_count]=ex->to_room;
    v->exit_count++;
  }
}
static int shim_visit_room(shim_world_visit_fn visit,void *user,ROOM_INDEX_DATA *room,ROOM_INDEX_DATA **seen,size_t *nseen)
{
  size_t i;for(i=0;i<*nseen;i++)if(seen[i]==room)return 0;
  if(*nseen==32)return 0;
  seen[(*nseen)++]=room;
  shim_entity_view v={SHIM_ENTITY_ROOM,-1,room,NULL,room->name,UINT64_C(35),0,0,0,0,0,0,0,{0},{0}};
  shim_fill_exits(&v,room);
  if(!visit(&v,user))return -2;
  return 0;
}
/* Read-only local scene, breadth-first through visible open containers. */
int shim_world_snapshot(uint32_t cid,shim_world_visit_fn visit,void *user)
{
  DESCRIPTOR_DATA *d=shim_find_desc(cid);OBJ_DATA *queue[256],*obj;size_t count=0,head=0;
  ROOM_INDEX_DATA *seen[32];size_t nseen=0;
  if(!d||d->connected!=CON_PLAYING||!d->character||!d->character->in_room||!visit)return -1;
  CHAR_DATA *ch=d->character;ROOM_INDEX_DATA *room=ch->in_room;
  if(shim_visit_room(visit,user,room,seen,&nseen))return -2;
  shim_entity_view v={SHIM_ENTITY_CHARACTER,SHIM_ENTITY_ROOM,ch,room,ch->name,UINT64_C(19),1,ch->gold,ch->silver,ch->copper,0,0,0,{0},{0}};
  if(!visit(&v,user))return -2;
  for(CHAR_DATA *rch=room->first_person;rch;rch=rch->next_in_room){
    if(rch==ch||!can_see(ch,rch))continue;
    uint64_t flags=UINT64_C(1)|UINT64_C(2);
    if(IS_NPC(rch))flags|=UINT64_C(64);
    else flags|=UINT64_C(16);
    v=(shim_entity_view){SHIM_ENTITY_CHARACTER,SHIM_ENTITY_ROOM,rch,room,rch->name,flags,0,rch->gold,rch->silver,rch->copper,0,IS_NPC(rch)?1:0,0,{0},{0}};
    if(!visit(&v,user))return -2;
    for(obj=rch->first_carrying;obj;obj=obj->next_content){if(count==256)return -2;queue[count++]=obj;}
  }
  shim_entity_view exits={0};
  shim_fill_exits(&exits,room);
  for(int i=0;i<exits.exit_count;i++)
    if(shim_visit_room(visit,user,(ROOM_INDEX_DATA *)exits.exit_to[i],seen,&nseen))return -2;
  for(obj=ch->first_carrying;obj;obj=obj->next_content){if(count==256)return -2;queue[count++]=obj;}
  for(obj=room->first_content;obj;obj=obj->next_content){if(count==256)return -2;queue[count++]=obj;}
  while(head<count) {
    obj=queue[head++];if(obj_extracted(obj)||!can_see_obj(ch,obj))continue;
    const void *location=obj->carried_by?(const void *)obj->carried_by:obj->in_room?(const void *)obj->in_room:(const void *)obj->in_obj;
    int kind=obj->carried_by?SHIM_ENTITY_CHARACTER:obj->in_room?SHIM_ENTITY_ROOM:SHIM_ENTITY_ITEM;
    uint64_t flags=UINT64_C(64);if(CAN_WEAR(obj,ITEM_TAKE))flags|=UINT64_C(4);
    if(obj->item_type==ITEM_CONTAINER){flags|=1;if(!IS_SET(obj->value[1],CONT_CLOSED))flags|=2;if(IS_SET(obj->value[1],CONT_LOCKED))flags|=8;}
    int money=0;
#ifdef ENABLE_GOLD_SILVER_COPPER
    if(obj->item_type==ITEM_GOLD)money=1;else if(obj->item_type==ITEM_SILVER)money=2;else if(obj->item_type==ITEM_COPPER)money=3;
#else
    if(obj->item_type==ITEM_MONEY)money=1;
#endif
    int owned=obj->owner&&*obj->owner&&!str_cmp(obj->owner,ch->name);
    v=(shim_entity_view){SHIM_ENTITY_ITEM,kind,obj,location,obj->short_descr,flags,owned,obj->value[0],0,0,money,0,0,{0},{0}};
    if(!visit(&v,user))return -2;
    if(obj->item_type==ITEM_CONTAINER&&!IS_SET(obj->value[1],CONT_CLOSED))
      for(OBJ_DATA *child=obj->first_content;child;child=child->next_content){if(count==256)return -2;queue[count++]=child;}
  }
  return 0;
}
void shim_world_output(uint32_t cid,const char *text)
{DESCRIPTOR_DATA *d=shim_find_desc(cid);if(d&&text)write_to_buffer(d,text,0);}
static int shim_local_item(CHAR_DATA *ch,OBJ_DATA *obj)
{
  size_t hops=0;
  while(obj->in_obj){obj=obj->in_obj;if(++hops>128||IS_SET(obj->value[1],CONT_CLOSED))return 0;}
  return obj->carried_by==ch||obj->in_room==ch->in_room;
}
int shim_world_move(uint32_t cid,const void *const *items,size_t count,
                    int destination_kind,const void *destination,int apply)
{
  DESCRIPTOR_DATA *d=shim_find_desc(cid);
  if(!d||d->connected!=CON_PLAYING||!d->character||!count||count>128)return -1;
  CHAR_DATA *ch=d->character;OBJ_DATA *container=NULL;CHAR_DATA *victim=ch;int64_t weight=0,number=0;
  if(destination_kind==SHIM_ENTITY_CHARACTER){
    victim=(CHAR_DATA *)destination;
    if(!victim||char_died(victim)||victim->in_room!=ch->in_room)return -1;
  }
  else if(destination_kind==SHIM_ENTITY_ROOM){if(destination!=ch->in_room)return -1;}
  else if(destination_kind==SHIM_ENTITY_ITEM){container=(OBJ_DATA *)destination;
    if(!container||obj_extracted(container)||container->item_type!=ITEM_CONTAINER||IS_SET(container->value[1],CONT_CLOSED)||!can_see_obj(ch,container)||!shim_local_item(ch,container))return -1;
  } else return -1;
  for(size_t i=0;i<count;i++) {
    OBJ_DATA *obj=(OBJ_DATA *)items[i];
    if(!obj||obj_extracted(obj)||!can_see_obj(ch,obj)||!shim_local_item(ch,obj)||obj->wear_loc!=WEAR_NONE||!CAN_WEAR(obj,ITEM_TAKE)||obj->count!=1||IS_OBJ_STAT(obj,ITEM_PROTOTYPE)||IS_OBJ_STAT(obj,ITEM_PERMANENT))return -1;
    if(obj->carried_by==ch&&destination_kind!=SHIM_ENTITY_CHARACTER&&IS_OBJ_STAT(obj,ITEM_NODROP))return -1;
    OBJ_DATA *p=container;size_t hops=0;while(p){if(p==obj||++hops>128)return -1;p=p->in_obj;}
    if(obj->carried_by!=ch){weight+=get_obj_weight(obj);number+=get_obj_number(obj);}
  }
  if(destination_kind==SHIM_ENTITY_CHARACTER&&(victim->carry_weight+weight>can_carry_w(victim)||victim->carry_number+number>can_carry_n(victim)))return -1;
  if(container){int64_t total=get_obj_weight(container);for(size_t i=0;i<count;i++)if(((OBJ_DATA *)items[i])->in_obj!=container)total+=get_obj_weight((OBJ_DATA *)items[i]);if(total>container->value[0])return -1;}
  if(!apply)return 0;
  for(size_t i=0;i<count;i++) {
    OBJ_DATA *obj=(OBJ_DATA *)items[i];
    int getting=obj->carried_by!=ch&&destination_kind==SHIM_ENTITY_CHARACTER&&victim==ch;
    int dropping=destination_kind==SHIM_ENTITY_ROOM;
    int giving=destination_kind==SHIM_ENTITY_CHARACTER&&victim!=ch;
    if(obj->carried_by)obj_from_char(obj);else if(obj->in_obj)obj_from_obj(obj);else if(obj->in_room)obj_from_room(obj);
#ifdef ENABLE_GOLD_SILVER_COPPER
    if(destination_kind==SHIM_ENTITY_CHARACTER&&(obj->item_type==ITEM_GOLD||obj->item_type==ITEM_SILVER||obj->item_type==ITEM_COPPER)){
      int amt=obj->value[0]*obj->count;
      if(obj->item_type==ITEM_GOLD)victim->gold+=amt;
      else if(obj->item_type==ITEM_SILVER)victim->silver+=amt;
      else victim->copper+=amt;
      extract_obj(obj);
      shim_entity_gone(SHIM_ENTITY_ITEM,obj);
      continue;
    }
#else
    if(destination_kind==SHIM_ENTITY_CHARACTER&&obj->item_type==ITEM_MONEY){
      victim->gold+=obj->value[0]*obj->count;
      extract_obj(obj);
      shim_entity_gone(SHIM_ENTITY_ITEM,obj);
      continue;
    }
#endif
    if(destination_kind==SHIM_ENTITY_CHARACTER)(void)obj_to_char(obj,victim);
    else if(destination_kind==SHIM_ENTITY_ITEM)(void)obj_to_obj(obj,container);
    else (void)obj_to_room(obj,ch->in_room);
    if(obj_extracted(obj)||char_died(ch))return -1;
    if(getting)oprog_get_trigger(ch,obj);
    else if(dropping)oprog_drop_trigger(ch,obj);
    else if(giving)mprog_give_trigger(victim,ch,obj);
  }
  return 0;
}
int shim_world_travel(uint32_t cid,const char *direction)
{
  static const char *dirs[]={"north","east","south","west","up","down","northeast","northwest","southeast","southwest"};
  DESCRIPTOR_DATA *d=shim_find_desc(cid);
  if(!d||d->connected!=CON_PLAYING||!d->character||!d->character->in_room||!direction)return -1;
  int dir=-1;
  for(int i=0;i<10;i++)if(!str_cmp(direction,dirs[i]))dir=i;
  if(dir<0)return -1;
  EXIT_DATA *ex=get_exit(d->character->in_room,dir);
  if(!ex||!ex->to_room)return -1;
  return move_char(d->character,ex,0)==rNONE?0:-1;
}

void shim_world_interpret(uint32_t cid,const char *line)
{
  DESCRIPTOR_DATA *d=shim_find_desc(cid);
  if(d&&d->connected==CON_PLAYING&&d->character&&line){
    if(strlen(line)>=MAX_INPUT_LENGTH){write_to_buffer(d,"Rewritten input is too long.\r\n",0);return;}
    char copy[MAX_INPUT_LENGTH];strcpy(copy,line);interpret(d->character,copy);
  }
}
