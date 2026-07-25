/*
 * sm_net.h - telnetty.h integration for SMAUG connections
 *
 * Wraps a telnetty_context_t per connection and exposes a MUD-shaped API:
 * bytes in -> protocol handled -> complete lines out; text in -> protocol
 * correct -> bytes out. The adapter is transport-agnostic: the caller
 * supplies read/write pumps (suspenders hoses natively, WebSocket frames
 * under Emscripten, plain memory buffers in unit tests).
 *
 * Replaces the hand-rolled IAC scanning in legacy smaug.c
 * (read_from_descriptor's telnet option splicing and the old MCCP path)
 * with telnetty's negotiated state machine. MCCP2 deflate is implemented
 * locally in this adapter (see sm_net.c header comment for the upstream
 * audit that forced that decision); MSDP/GMCP arrive as raw SB events.
 *
 * Line policy (classic Diku):
 *   - LF, CRLF, or CR-NUL terminates a line
 *   - BS/DEL erase one character
 *   - lines > SM_CONN_MAXLINE are truncated and flagged
 *
 * Clean under: -std=c11 -pedantic -Wall -Wextra -Werror
 *              -fsanitize=address,undefined
 */
#ifndef SM_NET_H
#define SM_NET_H

#include <stddef.h>
#include <stdint.h>
#include <stdbool.h>
#include <sys/types.h>   /* ssize_t */

#include "sm_alloc.h"

#ifdef __cplusplus
extern "C" {
#endif

/* ------------------------------------------------------------------ */
/* Telnet option codes (self-contained; arpa/telnet.h lacks MUD opts)  */
/* ------------------------------------------------------------------ */

#define SM_TELNET_SE      240
#define SM_TELNET_SB      250
#define SM_TELNET_WILL    251
#define SM_TELNET_WONT    252
#define SM_TELNET_DO      253
#define SM_TELNET_DONT    254
#define SM_TELNET_IAC     255

#define SM_OPT_ECHO       1
#define SM_OPT_SGA        3
#define SM_OPT_NAWS       31
#define SM_OPT_CHARSET    42
#define SM_OPT_MSDP       69
#define SM_OPT_MCCP2      86
#define SM_OPT_MCCP3      87
#define SM_OPT_GMCP       201

#define SM_CONN_MAXLINE   8192u

/* ------------------------------------------------------------------ */
/* Connection                                                          */
/* ------------------------------------------------------------------ */

typedef struct sm_conn_t sm_conn_t;

/* transport pumps (return bytes moved, <=0 on would-block/error) */
typedef ssize_t (*sm_conn_write_fn)(void *io, const uint8_t *data, size_t len);

/* game callbacks */
typedef void (*sm_conn_line_fn)(sm_conn_t *c, const char *line);
typedef void (*sm_conn_sb_fn)(sm_conn_t *c, uint8_t option,
                              const uint8_t *data, size_t len);
typedef void (*sm_conn_close_fn)(sm_conn_t *c);

typedef struct sm_conn_caps_t {
    bool echo;
    bool sga;
    bool naws;
    bool utf8;
    bool msdp;
    bool gmcp;
    bool mccp2;
    uint16_t naws_cols;
    uint16_t naws_rows;
} sm_conn_caps_t;

struct sm_conn_t {
    sm_region_t      *region;
    void             *tn;          /* telnetty_context_t (opaque here)    */
    void             *mccp;        /* adapter-local MCCP2 state           */
    sm_conn_caps_t    caps;

    /* transport */
    void             *io;
    sm_conn_write_fn  write_fn;

    /* game hooks */
    sm_conn_line_fn   on_line;
    sm_conn_sb_fn     on_sb;       /* raw SB passthrough (MSDP/GMCP/etc.) */
    sm_conn_close_fn  on_close;
    void             *user;        /* DESCRIPTOR_DATA* when glued         */

    /* partial-line accumulator (heap, per-conn) */
    char             *inbuf;
    size_t            inlen;
    size_t            incap;
    bool              line_overflow;

    /* stats */
    uint64_t          bytes_in;
    uint64_t          bytes_out;
    uint64_t          lines_in;
};

/* Create a connection. Negotiation (WILL ECHO/SGA/MCCP2/MSDP/GMCP,
 * DO SGA/NAWS/CHARSET) is queued immediately; pump with sm_conn_flush()
 * after attaching the transport. */
sm_conn_t *sm_conn_create(sm_region_t *region,
                          sm_conn_line_fn on_line,
                          void *user);

void       sm_conn_destroy(sm_conn_t *c);

/* Attach transport + optional callbacks. */
void sm_conn_set_transport(sm_conn_t *c, void *io, sm_conn_write_fn write_fn);
void sm_conn_set_sb_hook(sm_conn_t *c, sm_conn_sb_fn on_sb);
void sm_conn_set_close_hook(sm_conn_t *c, sm_conn_close_fn on_close);

/* Feed inbound bytes from the transport. Extracted lines are delivered
 * via on_line synchronously. Returns 0 ok, -1 on protocol error. */
int sm_conn_input(sm_conn_t *c, const uint8_t *data, size_t len);

/* Queue outbound text (protocol-correct; MCCP2 applied when negotiated). */
int sm_conn_send(sm_conn_t *c, const char *text);
int sm_conn_send_len(sm_conn_t *c, const uint8_t *data, size_t len);

/* Pump pending output through the transport.
 * Returns total bytes written (>=0) or -1 on transport error. */
ssize_t sm_conn_flush(sm_conn_t *c);

/* IAC-escaping passthrough for player-visible content. */
int sm_conn_send_safe(sm_conn_t *c, const char *text);

/* MCCP2 compression ratio snapshot (for @stats-style commands). */
void sm_conn_mccp_stats(const sm_conn_t *c, uint64_t *in, uint64_t *out);

/* Query current option state (for the legacy "compressing" flag etc.). */
bool sm_conn_option_enabled(const sm_conn_t *c, uint8_t option);

#ifdef __cplusplus
}
#endif
#endif /* SM_NET_H */
