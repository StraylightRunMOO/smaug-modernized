# DUAF — Diku Unified Area Format v1

DUAF is the compiled/binary form of a diku area. libdiku remains the primary
**loader** for legacy text formats (`.are`, `.wld/.mob/.obj/.zon`,
Merc/ROM/Circle/SMAUG variants); DUAF is the persistence and distribution
format:

```
limbo.are  --libdiku-->  area_t  --sm_duaf-->  limbo.duaf
limbo.duaf --sm_duaf-->  area_t  (zero-parse, ~95 µs for 100 rooms)
limbo.are  --libdiku-->  area_t  --sm_import-->  sm_objects  --sm_persist-->  limbo.db
```

Design rules: bounds-checked everywhere, fuzzable, no endian or alignment
assumptions (explicit little-endian encode/decode, no struct punning),
CRC-32C per section, constant-time rejects for truncated input. The reader
allocates exclusively from a memento arena, so a bad or crafted file costs
at most arena bytes and zero leaks.

## Container layout

All integers little-endian.

| off | size | field |
| --- | --- | --- |
| 0 | 8 | magic: `"DUAF\x0D\x0A\x1A\x0A"` |
| 8 | 1 | container version (1) |
| 9 | 1 | container flags: bit0 LZ4 present, bit1 has SCRP |
| 10 | 2 | section count |
| 12 | 4 | header CRC-32C (bytes 0..11) |
| 16 | 32×N | section directory |

Directory entry (32 bytes):

| size | field |
| --- | --- |
| 4 | fourcc (e.g. `ROOM`) |
| 2 | section version (1) |
| 2 | section flags: bit0 = LZ4-compressed payload |
| 4 | offset (from file start) |
| 4 | stored size (on disk) |
| 4 | raw size (after decompression) |
| 4 | payload CRC-32C (of the *raw* bytes) |
| 4 | reserved0 |
| 4 | reserved1 |

Payloads follow, each 64-byte aligned. A payload is LZ4-compressed iff
section-flags bit0 is set **and** `stored_size < raw_size` (incompressible
sections are stored raw even when LZ4 is enabled).

## Sections (v1)

| fourcc | contents |
| --- | --- |
| `AREA` | fixed record: levels, vnum range, security, version, reset interval, fork format id, counts; name/filename/builders/credits as string ids |
| `STRT` | string table: `u32 count`, then `u32 len` + `len` bytes per string (no NUL on disk) |
| `ROOM` | room records (below) |
| `MOBS` | mobile records |
| `OBJS` | item records |
| `RSET`/`SHOP`/`SPCL`/`HELP` | raw line tables: `u32 count` + string ids — faithful roundtrip of libdiku's raw arrays |
| `XTRA` | unknown/extra sections: per section `name id`, `u32 line_count`, line ids |
| `SCRP` | scripts: per script `name id`, `u8 lang` (1=Lua), `u8 flags`, `u16 reserved`, `u32 source_len`, `source id` |

Strings are referenced by u32 index into `STRT`. The reader interns them
content-keyed (FNV-1a, open addressing): identical text across an entire
world shares one pointer, which is both a memory win and a fast
`ptr == ptr` equality check.

### ROOM record

`vnum, name id, desc id, flags, sector, coord.x, coord.y, coord.z,
coord_assigned (u32 bool), extra_desc_count, exit_bitmask` — then
extra-desc pairs `(keywords id, desc id)`, then for each set exit bit
(direction 0..11): `to_vnum, flags, key_vnum, desc id, keywords id`.

Intra-area exits are relinked at decode: `to_vnum` → direct `room_t *`
into the decoded room array, plus `rooms_by_vnum` is rebuilt.

### MOBS record

`vnum, name/short/long/description ids, level, alignment, sex, race,
act/aff/off/imm/res/vuln (6 × u32), hitroll, damroll, ac[4], hit[3],
mana[3], damage[3], start_pos, default_pos, gold (u64), silver (u64),
form, parts, size, material id` — then `extra_count` + line ids, then
`inventory_count` + `(item vnum, wear_loc)` pairs. Inventory item vnums
are relinked to direct `item_t *` at decode (decode order is STRT → AREA
→ OBJS → MOBS → rest for exactly this reason).

### OBJS record

`vnum, name/short/long/description ids, type, value[5], weight, cost,
level, extra_flags, wear_flags, material id` — then `affect_count` +
`(location, modifier)`, `extra_desc_count` + pairs, `extra_count` +
line ids.

## Scripts (SCRP)

A script is a MOO-style **verb body**: the loader wraps it as
`function(actor, arg) … end`, executes the wrapper once at load, and
registers the result as `mud.verb["<area low_vnum>:<name>"]`. Unknown
commands typed by a player fall through to this registry
(see `src/main.c`, `sm_lua.c`).

## API

```c
sm_duaf_err_t sm_duaf_write_file(sm_region_t *, const area_t *,
                                 const sm_duaf_scripts_t *,
                                 const sm_duaf_write_opts_t *, const char *path);
sm_duaf_err_t sm_duaf_read_file (sm_region_t *, const char *path,
                                 area_t **, sm_duaf_scripts_t *);
bool          sm_duaf_probe     (const uint8_t *img, size_t len);
```

Error codes: `OK, IO, TRUNCATED, BADMAGIC, VERSION, CRC, BOUNDS, LIMIT,
LZ4, NOMEM, BADARG` — see `sm_duaf_strerror()`. Fuzz guards cap section
count (16), interned strings (4M), records (4M), and raw-line size (64 KiB).
