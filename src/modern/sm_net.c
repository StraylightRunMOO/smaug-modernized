/*
 * sm_net.c - telnetty.h integration (implementation)
 *
 * telnetty.h is header-only; this is the single translation unit that
 * instantiates it (TELNETTY_IMPLEMENTATION).
 *
 * Upstream audit (full list in docs/INTEGRATION.md):
 *  - telnetty_enable_msdp/gmcp/mccp2 are stubs: they allocate per-option
 *    data, never register it into the context ("In full implementation,
 *    this would be integrated with the core"), and leak it. The MCCP2
 *    send path cannot reach its stream and always fails.
 *  - This adapter therefore drives MCCP2 locally (zlib deflate +
 *    Z_SYNC_FLUSH, standard MUD wire behavior) and advertises MSDP/GMCP
 *    with raw WILLs; SB payloads arrive through the generic
 *    TELNETTY_EVENT_SB path, which is all a MUD needs for MSDP/GMCP.
 *  - Net effect: no leaky helpers, working compression, and telnetty
 *    doing what it's good at - the IAC state machine, negotiation,
 *    buffering.
 */
#include "sm_net.h"

#include <stdlib.h>
#include <string.h>
#include <zlib.h>

#define TELNETTY_IMPLEMENTATION

/* Vendored header shield: telnetty's implementation sections carry
 * -Wunused-function noise. CMake also treats these as SYSTEM includes.
 * This file's own code stays fully strict. */
#if defined(__GNUC__)
    #pragma GCC diagnostic push
    #pragma GCC diagnostic ignored "-Wunused-function"
#endif
#include <telnetty_core.h>
#if defined(__GNUC__)
    #pragma GCC diagnostic pop
#endif

/* ------------------------------------------------------------------ */
/* MCCP2 (adapter-local)                                               */
/* ------------------------------------------------------------------ */

typedef struct sm_mccp_t {
    z_stream  strm;
    bool      active;
    uint8_t  *out;           /* deflate scratch (per-conn, heap) */
    size_t    outcap;
    uint64_t  in_bytes;
    uint64_t  out_bytes;
} sm_mccp_t;

#define SM_MCCP_SCRATCH 8192u

static void mccp_destroy(sm_conn_t *c, sm_mccp_t *m)
{
    if (!m)
        return;
    if (m->active)
        deflateEnd(&m->strm);
    if (m->out)
        sm_heap_free(c->region, m->out);
    sm_heap_free(c->region, m);
}

static sm_mccp_t *mccp_create(sm_conn_t *c)
{
    sm_mccp_t *m = (sm_mccp_t *)sm_heap_calloc_tag(c->region, 1, sizeof(*m),
                                                   SM_TAG_BUFFER);
    if (!m)
        return NULL;
    m->out = (uint8_t *)sm_heap_alloc_tag(c->region, SM_MCCP_SCRATCH,
                                          SM_TAG_BUFFER);
    if (!m->out) {
        sm_heap_free(c->region, m);
        return NULL;
    }
    m->outcap = SM_MCCP_SCRATCH;
    return m;
}

/* forward: raw (uncompressed) out_buffer flush, used by mccp_begin */
static ssize_t conn_flush_raw(sm_conn_t *c);

/* client agreed (DO COMPRESS2): flush pending raw output, emit the start
 * SB raw, then activate deflate. Wire order is load-bearing: the marker
 * itself must never be compressed. */
static int mccp_begin(sm_conn_t *c)
{
    static const uint8_t start_seq[] = {
        SM_TELNET_IAC, SM_TELNET_SB, SM_OPT_MCCP2, SM_TELNET_IAC, SM_TELNET_SE
    };
    sm_mccp_t *m = (sm_mccp_t *)c->mccp;
    int zrc;

    if (!m || m->active)
        return 0;

    if (c->write_fn) {
        ssize_t w;
        conn_flush_raw(c);
        w = c->write_fn(c->io, start_seq, sizeof start_seq);
        if (w != (ssize_t)sizeof start_seq)
            return -1;
    }

    memset(&m->strm, 0, sizeof(m->strm));
    zrc = deflateInit(&m->strm, Z_DEFAULT_COMPRESSION);
    if (zrc != Z_OK)
        return -1;
    m->active = true;
    return 0;
}

static void mccp_end(sm_conn_t *c)
{
    sm_mccp_t *m = (sm_mccp_t *)c->mccp;
    if (!m || !m->active)
        return;
    deflateEnd(&m->strm);
    m->active = false;
}

/* deflate one chunk straight to the transport */
static int mccp_send(sm_conn_t *c, const uint8_t *data, size_t len)
{
    sm_mccp_t *m = (sm_mccp_t *)c->mccp;

    if (!c->write_fn)
        return -1;
    m->strm.next_in = (Bytef *)(uintptr_t)data;   /* zlib API is non-const */
    m->strm.avail_in = (uInt)len;
    m->in_bytes += len;

    do {
        int zrc;
        size_t produced;

        m->strm.next_out = m->out;
        m->strm.avail_out = (uInt)m->outcap;
        zrc = deflate(&m->strm, Z_SYNC_FLUSH);
        if (zrc != Z_OK)
            return -1;
        produced = m->outcap - m->strm.avail_out;
        if (produced) {
            ssize_t w = c->write_fn(c->io, m->out, produced);
            if (w != (ssize_t)produced)
                return -1;
            m->out_bytes += produced;
        }
    } while (m->strm.avail_in > 0 || m->strm.avail_out == 0);
    return 0;
}

/* ------------------------------------------------------------------ */
/* Line assembly                                                       */
/* ------------------------------------------------------------------ */

static bool conn_inbuf_reserve(sm_conn_t *c, size_t extra)
{
    size_t need = c->inlen + extra + 1u;
    size_t cap;
    char *nb;

    if (need <= c->incap)
        return true;
    cap = c->incap ? c->incap : 256u;
    while (cap < need)
        cap *= 2u;
    if (cap > SM_CONN_MAXLINE + 1u)
        cap = SM_CONN_MAXLINE + 1u;
    nb = (char *)sm_heap_alloc_tag(c->region, cap, SM_TAG_BUFFER);
    if (!nb)
        return false;
    if (c->inbuf) {
        memcpy(nb, c->inbuf, c->inlen);
        sm_heap_free(c->region, c->inbuf);
    }
    c->inbuf = nb;
    c->incap = cap;
    return true;
}

static void conn_line_byte(sm_conn_t *c, uint8_t b)
{
    if (c->line_overflow) {
        if (b == '\n' || b == '\r')
            c->line_overflow = false;      /* resync at terminator */
        return;
    }
    if (c->inlen + 1u >= SM_CONN_MAXLINE) {
        c->line_overflow = true;
        c->inlen = 0;
        return;
    }
    if (!conn_inbuf_reserve(c, 1))
        return;
    c->inbuf[c->inlen++] = (char)b;
}

static void conn_line_commit(sm_conn_t *c)
{
    if (!c->inbuf || c->inlen == 0) {
        c->inlen = 0;
        return;
    }
    c->inbuf[c->inlen] = '\0';
    c->lines_in++;
    if (c->on_line)
        c->on_line(c, c->inbuf);
    c->inlen = 0;
}

/* telnetty DATA events are post-protocol bytes (IAC stripped). */
static void conn_data_bytes(sm_conn_t *c, const uint8_t *data, size_t len)
{
    size_t i;

    for (i = 0; i < len; i++) {
        uint8_t b = data[i];
        if (b == '\r' || b == '\n') {
            conn_line_commit(c);
        } else if (b == 0x08 || b == 0x7F) {      /* BS / DEL */
            if (c->inlen > 0)
                c->inlen--;
        } else if (b >= 0x20 || b == '\t' || b >= 0x80) {
            conn_line_byte(c, b);
        }
        /* other control bytes: dropped (protocol handled by telnetty) */
    }
}

/* ------------------------------------------------------------------ */
/* telnetty event bridge                                               */
/* ------------------------------------------------------------------ */

static void conn_event_cb(telnetty_context_t *ctx,
                          telnetty_event_type_t event,
                          const telnetty_event_data_union_t *data,
                          void *user_data)
{
    sm_conn_t *c = (sm_conn_t *)user_data;
    (void)ctx;

    switch (event) {
    case TELNETTY_EVENT_DATA:
        conn_data_bytes(c, data->data.data, data->data.length);
        c->bytes_in += data->data.length;
        break;

    case TELNETTY_EVENT_WILL:
        switch (data->option.option) {
        case SM_OPT_SGA:     c->caps.sga = true;  break;
        case SM_OPT_NAWS:    c->caps.naws = true; break;
        case SM_OPT_CHARSET: c->caps.utf8 = true; break;
        case SM_OPT_MSDP:    c->caps.msdp = true; break;
        case SM_OPT_GMCP:    c->caps.gmcp = true; break;
        default: break;
        }
        break;

    case TELNETTY_EVENT_DO:
        switch (data->option.option) {
        case SM_OPT_ECHO:  c->caps.echo = true; break;
        case SM_OPT_SGA:   c->caps.sga = true;  break;
        case SM_OPT_MCCP2:
            if (mccp_begin(c) == 0)
                c->caps.mccp2 = true;
            break;
        default: break;
        }
        break;

    case TELNETTY_EVENT_DONT:
        if (data->option.option == SM_OPT_MCCP2) {
            mccp_end(c);
            c->caps.mccp2 = false;
        }
        break;

    case TELNETTY_EVENT_WONT:
        if (data->option.option == SM_OPT_NAWS) c->caps.naws = false;
        if (data->option.option == SM_OPT_MSDP) c->caps.msdp = false;
        if (data->option.option == SM_OPT_GMCP) c->caps.gmcp = false;
        break;

    case TELNETTY_EVENT_SB: {
        uint8_t opt = data->sub.option;
        const uint8_t *payload = data->sub.data;
        size_t plen = data->sub.length;

        /* upstream quirk (patched at build time, tolerated here): the SB
         * option byte lands in the payload and sub.option stays 0 */
        if (opt == 0 && plen > 0) {
            opt = payload[0];
            payload++;
            plen--;
        }

        if (opt == SM_OPT_NAWS && plen >= 4u) {
            /* RFC 1073: two big-endian u16s (cols, rows) */
            c->caps.naws_cols = (uint16_t)((payload[0] << 8) | payload[1]);
            c->caps.naws_rows = (uint16_t)((payload[2] << 8) | payload[3]);
            c->caps.naws = true;
        }
        if (c->on_sb)
            c->on_sb(c, opt, payload, plen);
        break;
    }

    case TELNETTY_EVENT_ERROR:
        /* protocol violations are logged by the loop layer, not fatal */
        break;

    default:
        break;
    }
}

/* ------------------------------------------------------------------ */
/* Public API                                                          */
/* ------------------------------------------------------------------ */

sm_conn_t *sm_conn_create(sm_region_t *region,
                          sm_conn_line_fn on_line,
                          void *user)
{
    sm_conn_t *c;
    telnetty_context_t *tn;

    if (!region)
        return NULL;
    c = (sm_conn_t *)sm_heap_calloc_tag(region, 1, sizeof(*c),
                                        SM_TAG_DESCRIPTOR);
    if (!c)
        return NULL;

    tn = telnetty_create(conn_event_cb, c);
    if (!tn) {
        sm_heap_free(region, c);
        return NULL;
    }
    tn->config.flags |= TELNETTY_FLAG_SERVER;

    c->region = region;
    c->tn = tn;
    c->on_line = on_line;
    c->user = user;
    c->caps.naws_cols = 80;
    c->caps.naws_rows = 24;
    c->mccp = mccp_create(c);
    if (!c->mccp) {
        telnetty_destroy(tn);
        sm_heap_free(region, c);
        return NULL;
    }

    /* server negotiation burst (raw WILLs; upstream enable_* helpers are
     * leaky stubs - see header comment) */
    telnetty_send_option(tn, SM_TELNET_WILL, SM_OPT_ECHO);
    telnetty_send_option(tn, SM_TELNET_WILL, SM_OPT_SGA);
    telnetty_send_option(tn, SM_TELNET_DO,   SM_OPT_SGA);
    telnetty_send_option(tn, SM_TELNET_DO,   SM_OPT_NAWS);
    telnetty_send_option(tn, SM_TELNET_DO,   SM_OPT_CHARSET);
    telnetty_send_option(tn, SM_TELNET_WILL, SM_OPT_MCCP2);
    telnetty_send_option(tn, SM_TELNET_WILL, SM_OPT_MSDP);
    telnetty_send_option(tn, SM_TELNET_WILL, SM_OPT_GMCP);

    return c;
}

void sm_conn_destroy(sm_conn_t *c)
{
    if (!c)
        return;
    mccp_destroy(c, (sm_mccp_t *)c->mccp);
    if (c->tn)
        telnetty_destroy((telnetty_context_t *)c->tn);
    if (c->inbuf)
        sm_heap_free(c->region, c->inbuf);
    sm_heap_free(c->region, c);
}

void sm_conn_set_transport(sm_conn_t *c, void *io, sm_conn_write_fn write_fn)
{
    c->io = io;
    c->write_fn = write_fn;
}

void sm_conn_set_sb_hook(sm_conn_t *c, sm_conn_sb_fn on_sb)  { c->on_sb = on_sb; }
void sm_conn_set_close_hook(sm_conn_t *c, sm_conn_close_fn f) { c->on_close = f; }

int sm_conn_input(sm_conn_t *c, const uint8_t *data, size_t len)
{
    if (!c || !data || len == 0)
        return 0;
    return telnetty_process((telnetty_context_t *)c->tn, data, len) < 0
           ? -1 : 0;
}

int sm_conn_send_len(sm_conn_t *c, const uint8_t *data, size_t len)
{
    if (!c || (!data && len))
        return -1;
    if (len == 0)
        return 0;
    c->bytes_out += len;

    /* MCCP2: once active, everything deflates and goes straight to the
     * transport (telnetty's out_buffer stays uncompressed-only) */
    if (c->caps.mccp2 && ((sm_mccp_t *)c->mccp)->active)
        return mccp_send(c, data, len);

    return telnetty_send((telnetty_context_t *)c->tn, data, len) < 0 ? -1 : 0;
}

int sm_conn_send(sm_conn_t *c, const char *text)
{
    if (!text)
        return 0;
    return sm_conn_send_len(c, (const uint8_t *)text, strlen(text));
}

int sm_conn_send_safe(sm_conn_t *c, const char *text)
{
    /* IAC-escape: any 0xFF in player-visible content must be doubled */
    const uint8_t *p = (const uint8_t *)text;
    uint8_t chunk[512];
    size_t n = 0;
    int rc = 0;

    if (!text)
        return 0;
    while (*p && rc == 0) {
        if (*p == SM_TELNET_IAC && n + 2u <= sizeof chunk) {
            chunk[n++] = SM_TELNET_IAC;
            chunk[n++] = SM_TELNET_IAC;
        } else {
            chunk[n++] = *p;
        }
        if (n >= sizeof chunk - 2u) {
            rc = sm_conn_send_len(c, chunk, n);
            n = 0;
        }
        p++;
    }
    if (n && rc == 0)
        rc = sm_conn_send_len(c, chunk, n);
    return rc;
}

/* raw out_buffer flush (no compression). Used pre-MCCP and by mccp_begin
 * to drain pending bytes before the start marker. */
static ssize_t conn_flush_raw(sm_conn_t *c)
{
    telnetty_context_t *tn;
    telnetty_buffer_t *buf;
    ssize_t total = 0;

    if (!c || !c->tn || !c->write_fn)
        return 0;
    tn = (telnetty_context_t *)c->tn;
    buf = telnetty_get_output_buffer(tn);

    while (buf) {
        size_t pending = buf->length - buf->offset;
        if (pending > 0) {
            ssize_t w = c->write_fn(c->io, buf->data + buf->offset, pending);
            if (w <= 0)
                return total > 0 ? total : -1;
            total += w;
            if ((size_t)w < pending) {
                buf->offset += (size_t)w;   /* partial: keep remainder */
                return total;
            }
        }
        buf = buf->next;
    }
    telnetty_buffer_reset(telnetty_get_output_buffer(tn));
    return total;
}

ssize_t sm_conn_flush(sm_conn_t *c)
{
    telnetty_buffer_t *buf;
    ssize_t total = 0;

    if (!c || !c->tn || !c->write_fn)
        return 0;

    /* MCCP2 active: everything still queued must deflate to stay
     * wire-correct (compression covers the whole stream after the marker) */
    if (c->caps.mccp2 && ((sm_mccp_t *)c->mccp)->active) {
        buf = telnetty_get_output_buffer((telnetty_context_t *)c->tn);
        while (buf) {
            size_t pending = buf->length - buf->offset;
            if (pending > 0) {
                if (mccp_send(c, buf->data + buf->offset, pending) != 0)
                    return -1;
                total += (ssize_t)pending;
            }
            buf = buf->next;
        }
        telnetty_buffer_reset(
            telnetty_get_output_buffer((telnetty_context_t *)c->tn));
        return total;
    }

    return conn_flush_raw(c);
}

void sm_conn_mccp_stats(const sm_conn_t *c, uint64_t *in, uint64_t *out)
{
    const sm_mccp_t *m = (const sm_mccp_t *)c->mccp;
    if (in)  *in  = m ? m->in_bytes : 0;
    if (out) *out = m ? m->out_bytes : 0;
}

bool sm_conn_option_enabled(const sm_conn_t *c, uint8_t option)
{
    if (!c || !c->tn)
        return false;
    return telnetty_is_option_enabled((telnetty_context_t *)c->tn, option);
}
