/*
 * smaug.h - hand-configured replacement for the autotools-generated
 * config header (src/smaug.h.in -> smaug.h), for the smaug_legacy
 * bridge library in smaug-modernized.
 *
 * Configured for: Linux, glibc, modern GCC/Clang, x86_64/aarch64.
 *
 * Feature policy: every optional ENABLE_* feature is OFF to keep the
 * bridge surface minimal and 1:1 with stock SMAUG behavior. One header
 * is shared by all legacy TUs, so struct layouts are consistent.
 *
 * RUNDIR is NOT defined here; it comes from the build system
 * (-DRUNDIR=\"...\") so CMake can point it at the fetched data tree.
 */
#ifndef SMAUG_CONFIG_H__
#define SMAUG_CONFIG_H__

/* Platform */
#define LINUX 1
#define SMAUG2 1
#define STDC_HEADERS 1

/* Password encryption: upstream default is CRYPT (libcrypt present). */
#define CRYPT 1
#define HAVE_LIBCRYPT 1

/* Upstream configure.ac default=yes features (mirrored for 1:1 parity).
 * Deliberately OFF vs upstream defaults: ENABLE_HOTBOOT and
 * ENABLE_DNS_RESOLV (their subsystems are replaced by the modern
 * coroutine core), HTTPD/mongoose, OVERLANDCODE, SCRAMBLE, REQUESTS,
 * TIMEFORMAT, REGEX, REQWHOARG. */
#define PLANES 1
#define HONOUR_CODE 1
#define HOUSING_CODE 1
#define HOUSE_MOBS 1
#define EXTENDED_ROOMS 1
#define LIQUIDSYSTEM 1
#define ENABLE_OLC2 1
#define ENABLE_OLC2_EXTRAS 1
#define ENABLE_BUILDWALK 1
#define BILLION_VNUM 1
#define NEWSCORE 1
#define PLRSHOWSTANCE 1
#define ENABLE_GOLD_SILVER_COPPER 1
#define BANK_INSTALLED 1
#define GOLD_MULT 1
#define MARRIAGE 1
#define ENABLE_MORGUE 1
#define ENABLE_UNDERTAKER 1
#define ENABLE_DICE 1
#define BLEEDING 1
#define ENABLE_ALIAS 1
#define ENABLE_WEAPONPROF 1
#define ENABLE_ARCHERY 1
#define ENABLE_ARENA 1
#define ENABLE_COLOR 1
#define ENABLE_MAPPER 1
#define ENABLE_WEATHER 1
#define ENABLE_TIMEZONE 1
#define ENABLE_HOLIDAYS 1
#define ENABLE_QUEST 1
#define ENABLE_MSSP 1

/* Standard headers (glibc) */
#define HAVE_ARPA_INET_H 1
#define HAVE_ARPA_TELNET_H 1
#define HAVE_CTYPE_H 1
#define HAVE_DIRENT_H 1
#define HAVE_DLFCN_H 1
#define HAVE_ENDIAN_H 1
#define HAVE_ERRNO_H 1
#define HAVE_FCNTL_H 1
#define HAVE_INTTYPES_H 1
#define HAVE_LIBINTL_H 1
#define HAVE_LIMITS_H 1
#define HAVE_LOCALE_H 1
#define HAVE_MALLOC_H 1
#define HAVE_MEMORY_H 1
#define HAVE_NETDB_H 1
#define HAVE_NETINET_IN_H 1
#define HAVE_REGEX_H 1
#define HAVE_SIGNAL_H 1
#define HAVE_STDARG_H 1
#define HAVE_STDINT_H 1
#define HAVE_STDIO_H 1
#define HAVE_STDLIB_H 1
#define HAVE_STRINGS_H 1
#define HAVE_STRING_H 1
#define HAVE_SYS_CDEFS_H 1
#define HAVE_SYS_PARAM_H 1
#define HAVE_SYS_SOCKET_H 1
#define HAVE_SYS_STAT_H 1
#define HAVE_SYS_TIME_H 1
#define HAVE_SYS_TYPES_H 1
#define HAVE_SYS_WAIT_H 1
#define HAVE_TIME_H 1
#define HAVE_UNISTD_H 1

/* Standard functions (glibc) */
#define HAVE_ALARM 1
#define HAVE_BZERO 1
#define HAVE_DUP2 1
#define HAVE_FORK 1
#define HAVE_GETCWD 1
#define HAVE_GETHOSTBYADDR 1
#define HAVE_GETHOSTBYNAME 1
#define HAVE_GETHOSTNAME 1
#define HAVE_GETTIMEOFDAY 1
#define HAVE_INET_NTOA 1
#define HAVE_ISASCII 1
#define HAVE_MEMCHR 1
#define HAVE_MEMMOVE 1
#define HAVE_MEMSET 1
#define HAVE_MKDIR 1
#define HAVE_POW 1
#define HAVE_PUTENV 1
#define HAVE_RE_COMP 1
#define HAVE_RMDIR 1
#define HAVE_SELECT 1
#define HAVE_SETLOCALE 1
#define HAVE_SOCKET 1
#define HAVE_SQRT 1
#define HAVE_STRCASECMP 1
#define HAVE_STRCHR 1
#define HAVE_STRCSPN 1
#define HAVE_STRDUP 1
#define HAVE_STRERROR 1
#define HAVE_STRPBRK 1
#define HAVE_STRRCHR 1
#define HAVE_STRSPN 1
#define HAVE_STRSTR 1
#define HAVE_STRTOL 1
#define HAVE_TZSET 1
#define HAVE_VFORK 1
#define HAVE_WORKING_FORK 1
#define HAVE_WORKING_VFORK 1

/* malloc/realloc are glibc-compatible */
#define HAVE_MALLOC 1
#define HAVE_REALLOC 1

/* time.h / sys/time.h interplay */
#define TIME_WITH_SYS_TIME 1
#define TM_IN_SYS_TIME 1
#define HAVE_STRUCT_TM_TM_ZONE 1

/* gettext is present in glibc but NLS stays disabled (ENABLE_NLS off) */
#define HAVE_GETTEXT 1
#define HAVE_DCGETTEXT 1
#define HAVE_TEXTDOMAIN 1
#define HAVE_BINDTEXTDOMAIN 1

/* Directory layout (RUNDIR comes from the build system) */
#define BINDIR "bin/"
#define LOGDIR RUNDIR "log/"
#define LOCKDIR RUNDIR
#define LOCALEDIR RUNDIR "locale/"

/* Package identity */
#define PACKAGE "smaug"
#define PACKAGE_NAME "smaug"
#define PACKAGE_VERSION "2.0"
#define PACKAGE_STRING "SMAUG 2.0"
#define PACKAGE_BUGREPORT "https://github.com/smaugmuds/_smaug_/issues"
#define VERSION "2.0"

#endif /* SMAUG_CONFIG_H__ */
