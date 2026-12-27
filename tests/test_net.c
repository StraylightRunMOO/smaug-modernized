/* greatest suite: telnetty adapter (negotiation, lines, NAWS, MCCP2) */
#include <greatest.h>
#include "sm_net.h"

#include <string.h>
#include <zlib.h>

static sm_region_t *R;
static sm_conn_t   *C;

static char    lines[8][256];
static int     nlines;
static uint8_t outcap[65536];
static size_t  outlen;

static void on_line(sm_conn_t *c, const char *line)
{
    (void)c;
    if (nlines < 8) {
        strncpy(lines[nlines], line, 255);
        lines[nlines][255] = '\0';
        nlines++;
    }
}

static ssize_t cap_write(void *io, const uint8_t *d, size_t n)
{
    (void)io;
    if (outlen + n <= sizeof(outcap)) {
        memcpy(outcap + outlen, d, n);
        outlen += n;
    }
    return (ssize_t)n;
}

static void conn_setup(void *udata)
{
    (void)udata;
    nlines = 0;
    outlen = 0;
    C = sm_conn_create(R, on_line, NULL);
    sm_conn_set_transport(C, NULL, cap_write);
}

static void conn_teardown(void *udata)
{
    (void)udata;
    sm_conn_destroy(C);
    C = NULL;
}

TEST negotiation_burst_starts_will_echo(void)
{
    ssize_t w = sm_conn_flush(C);
    ASSERT(w > 0);
    ASSERT_EQ(255, outcap[0]);          /* IAC  */
    ASSERT_EQ(251, outcap[1]);          /* WILL */
    ASSERT_EQ(1, outcap[2]);            /* ECHO */
    PASS();
}

TEST line_parsing_with_editing(void)
{
    static const uint8_t stream[] = {
        'l', 'o', 'o', 'k', '\r', '\n',
        'n', 'o', 'r', 't', 'h', '\r', 0,
        's', 'a', 'y', ' ', 'h', 'i', 0x7F, '!', '\n'
    };
    ASSERT_EQ(0, sm_conn_input(C, stream, sizeof stream));
    ASSERT_EQ(3, nlines);
    ASSERT_STR_EQ("look", lines[0]);
    ASSERT_STR_EQ("north", lines[1]);
    ASSERT_STR_EQ("say h!", lines[2]);  /* DEL erased the 'i' */
    PASS();
}

TEST naws_subnegotiation(void)
{
    static const uint8_t stream[] = {
        255, 251, 31,                              /* WILL NAWS */
        255, 250, 31, 0, 140, 0, 40, 255, 240      /* SB NAWS 140 40 SE */
    };
    ASSERT_EQ(0, sm_conn_input(C, stream, sizeof stream));
    ASSERT(C->caps.naws);
    ASSERT_EQ(140u, C->caps.naws_cols);
    ASSERT_EQ(40u, C->caps.naws_rows);
    PASS();
}

TEST option_tracking(void)
{
    static const uint8_t stream[] = {
        255, 251, 3,    /* WILL SGA */
        255, 253, 1     /* DO ECHO  */
    };
    ASSERT_EQ(0, sm_conn_input(C, stream, sizeof stream));
    ASSERT(C->caps.sga);
    PASS();
}

TEST send_safe_doubles_iac(void)
{
    const char msg[] = "You see 0xFF\xFF here.\r\n";
    int doubled = 0;
    ASSERT(sm_conn_flush(C)>0);
    outlen = 0;
    ASSERT_EQ(0, sm_conn_send_safe(C, msg));
    ASSERT(sm_conn_flush(C) > 0);
    for (size_t i = 0; i + 1 < outlen; i++)
        if (outcap[i] == 255 && outcap[i + 1] == 255)
            doubled = 1;
    ASSERT(doubled);
    ASSERT_EQ(strlen(msg)+1u,outlen);
    PASS();
}

TEST mccp2_marker_and_deflate_roundtrip(void)
{
    static const uint8_t do_mccp[] = { 255, 253, 86 }; /* IAC DO COMPRESS2 */
    const char *big = "The quick brown fox jumps over the lazy dog. ";
    uint8_t plain[8192];
    z_stream zs;
    uint64_t mi, mo;
    int zrc;

    /* drain the negotiation burst first; the start marker must then be
     * the only bytes emitted by the DO COMPRESS2 exchange */
    ASSERT(sm_conn_flush(C) > 0);
    outlen = 0;
    ASSERT_EQ(0, sm_conn_input(C, do_mccp, sizeof do_mccp));
    ASSERT(C->caps.mccp2);
    /* raw 5-byte start marker, byte-exact, before any compressed data */
    ASSERT_EQ(5u, outlen);
    ASSERT_EQ(255, outcap[0]);
    ASSERT_EQ(250, outcap[1]);
    ASSERT_EQ(86, outcap[2]);
    ASSERT_EQ(255, outcap[3]);
    ASSERT_EQ(240, outcap[4]);

    outlen = 0;
    for (int i = 0; i < 40; i++)
        ASSERT_EQ(0, sm_conn_send(C, big));

    memset(&zs, 0, sizeof zs);
    ASSERT_EQ(Z_OK, inflateInit(&zs));
    zs.next_in = outcap;
    zs.avail_in = (uInt)outlen;
    zs.next_out = plain;
    zs.avail_out = (uInt)sizeof plain;
    zrc = inflate(&zs, Z_SYNC_FLUSH);
    ASSERT(zrc == Z_OK || zrc == Z_BUF_ERROR);
    ASSERT_EQ(strlen(big) * 40u, sizeof plain - zs.avail_out);
    for(size_t i=0;i<40;i++) ASSERT_MEM_EQ(plain+i*strlen(big),big,strlen(big));
    inflateEnd(&zs);

    sm_conn_mccp_stats(C, &mi, &mo);
    ASSERT(mo < mi);        /* repetitive text must compress */
    PASS();
}

TEST mccp2_iac_and_finish(void)
{
    static const uint8_t enable[]={255,253,86}, disable[]={255,254,86};
    static const uint8_t expected[]={'a',255,255,'b'};
    ASSERT(sm_conn_flush(C)>0);outlen=0;
    ASSERT_EQ(0,sm_conn_input(C,enable,sizeof enable));outlen=0;
    ASSERT_EQ(0,sm_conn_send_safe(C,"a\xff" "b"));
    ASSERT_EQ(0,sm_conn_input(C,disable,sizeof disable));
    ASSERT(!C->caps.mccp2);
    uint8_t plain[128];z_stream zs;memset(&zs,0,sizeof zs);
    ASSERT_EQ(Z_OK,inflateInit(&zs));zs.next_in=outcap;zs.avail_in=(uInt)outlen;
    zs.next_out=plain;zs.avail_out=sizeof plain;
    ASSERT_EQ(Z_STREAM_END,inflate(&zs,Z_FINISH));
    ASSERT(sizeof plain-zs.avail_out>=sizeof expected);
    ASSERT_MEM_EQ(expected,plain,sizeof expected);inflateEnd(&zs);PASS();
}

static uint8_t sb_options[2];
static unsigned sb_count;
static void capture_sb(sm_conn_t *c,uint8_t option,const uint8_t *data,size_t len)
{ (void)c; if (sb_count<2 && len==3 && data[0]=='x' && data[1]==255 && data[2]=='y') sb_options[sb_count++]=option; }
TEST fragmented_subnegotiation(void)
{
    static const uint8_t stream[]={255,250,31,0,255,255,0,40,255,240,
        255,250,69,'x',255,255,'y',255,240,255,250,201,'x',255,255,'y',255,240};
    sb_count=0; sm_conn_set_sb_hook(C,capture_sb);
    for (size_t i=0;i<sizeof stream;i++) ASSERT_EQ(0,sm_conn_input(C,stream+i,1));
    ASSERT_EQ(255,C->caps.naws_cols); ASSERT_EQ(40,C->caps.naws_rows);
    ASSERT_EQ(2,sb_count); ASSERT_EQ(69,sb_options[0]); ASSERT_EQ(201,sb_options[1]);
    PASS();
}

SUITE(net_suite)
{
    /* greatest resets hooks between suites: register them here */
    GREATEST_SET_SETUP_CB(conn_setup, NULL);
    GREATEST_SET_TEARDOWN_CB(conn_teardown, NULL);
    RUN_TEST(negotiation_burst_starts_will_echo);
    RUN_TEST(line_parsing_with_editing);
    RUN_TEST(naws_subnegotiation);
    RUN_TEST(option_tracking);
    RUN_TEST(fragmented_subnegotiation);
    RUN_TEST(mccp2_iac_and_finish);
    RUN_TEST(send_safe_doubles_iac);
    RUN_TEST(mccp2_marker_and_deflate_roundtrip);
}

GREATEST_MAIN_DEFS();

int main(int argc, char **argv)
{
    GREATEST_MAIN_BEGIN();
    sm_alloc_system_init();
    R = sm_region_create(1u << 16, 1u << 12);
    RUN_SUITE(net_suite);
    sm_region_destroy(R);
    sm_alloc_system_shutdown();
    GREATEST_MAIN_END();
}
