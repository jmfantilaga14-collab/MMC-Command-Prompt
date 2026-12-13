/*
 * MMC command prompt for CD/DVD drives - Termux (Android) version
 *
 * Talks MMC commands to an external USB CD/DVD drive (USB OTG) over the USB Mass Storage
 * "Bulk-Only" protocol, using libusb and the USB file descriptor that Termux:API hands over.
 *
 * Setup (once):   pkg install clang libusb termux-api      (+ install the Termux:API app)
 * Build:          clang -O2 -o mmct mmct.c -lusb-1.0
 * Run:            ./mmct.sh            (asks Android for USB permission, then starts the prompt)
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <ctype.h>
#include <signal.h>
#include <unistd.h>
#include <errno.h>
#include <strings.h>
#include <libusb-1.0/libusb.h>
#if defined(__i386__) || defined(__x86_64__)
  #include <cpuid.h>
#endif

#define STRICMP strcasecmp

enum { DIR_NONE, DIR_IN, DIR_OUT };

typedef int dev_t_;
#define BAD_DEV (-1)
static dev_t_ g_dev = BAD_DEV;            /* 0 = drive open */
static char   g_name[64] = "";
static uint8_t g_sense[32];

/* ---------------- USB Mass Storage Bulk-Only transport ---------------- */
#define BOT_TIMEOUT 30000
#define BOT_CHUNK   16384

static libusb_context *g_ctx;
static libusb_device_handle *g_h;
static int g_iface = -1, g_ein, g_eout;
static uint32_t g_tag = 1;

static void le32(uint8_t *b, uint32_t v) { b[0] = v; b[1] = v >> 8; b[2] = v >> 16; b[3] = v >> 24; }

static void bot_recover(void) {            /* Bulk-Only reset recovery */
    libusb_control_transfer(g_h, 0x21, 0xFF, 0, g_iface, NULL, 0, 1000);
    libusb_clear_halt(g_h, g_ein);
    libusb_clear_halt(g_h, g_eout);
}

/* CSW status: 0 good, 1 failed, 2 phase error, -1 transport error */
static int bot_transfer(const uint8_t *cdb, int n, void *buf, int len, int dir_in) {
    uint8_t cbw[31], csw[13];
    int got = 0, r, done = 0;
    memset(cbw, 0, sizeof cbw);
    cbw[0] = 'U'; cbw[1] = 'S'; cbw[2] = 'B'; cbw[3] = 'C';
    le32(cbw + 4, g_tag++);
    le32(cbw + 8, len);
    cbw[12] = (len > 0 && dir_in) ? 0x80 : 0;
    cbw[14] = n;
    memcpy(cbw + 15, cdb, n);
    if (libusb_bulk_transfer(g_h, g_eout, cbw, 31, &got, BOT_TIMEOUT) || got != 31) { bot_recover(); return -1; }

    if (buf && len > 0) {
        int ep = dir_in ? g_ein : g_eout;
        while (done < len) {
            int chunk = len - done > BOT_CHUNK ? BOT_CHUNK : len - done;
            got = 0;
            r = libusb_bulk_transfer(g_h, ep, (uint8_t *)buf + done, chunk, &got, BOT_TIMEOUT);
            if (r == LIBUSB_ERROR_PIPE) { libusb_clear_halt(g_h, ep); break; }
            if (r) { bot_recover(); return -1; }
            done += got;
            if (dir_in && got < chunk) break;         /* short transfer: no more data */
        }
    }

    got = 0;
    r = libusb_bulk_transfer(g_h, g_ein, csw, 13, &got, BOT_TIMEOUT);
    if (r == LIBUSB_ERROR_PIPE) { libusb_clear_halt(g_h, g_ein); got = 0; r = libusb_bulk_transfer(g_h, g_ein, csw, 13, &got, BOT_TIMEOUT); }
    if (r || got != 13 || csw[0] != 'U' || csw[1] != 'S' || csw[2] != 'B' || csw[3] != 'S') { bot_recover(); return -1; }
    return csw[12];
}

static void close_dev(void) {
    if (g_dev == BAD_DEV) return;
    if (g_h) { if (g_iface >= 0) libusb_release_interface(g_h, g_iface); libusb_close(g_h); g_h = NULL; }
    if (g_ctx) { libusb_exit(g_ctx); g_ctx = NULL; }
    g_iface = -1; g_dev = BAD_DEV; g_name[0] = 0;
}

/* name = the USB file descriptor number that termux-usb passes to the program */
static int open_dev(const char *name) {
    int fd = atoi(name);
    struct libusb_config_descriptor *cfg = NULL;
    int i, j, k, ifnum = -1, ein = 0, eout = 0, r;
    close_dev();
    libusb_set_option(NULL, LIBUSB_OPTION_NO_DEVICE_DISCOVERY);
    if (libusb_init(&g_ctx)) { fprintf(stderr, "libusb_init failed\n"); return -1; }
    r = libusb_wrap_sys_device(g_ctx, (intptr_t)fd, &g_h);
    if (r) { fprintf(stderr, "Cannot use USB descriptor %d: %s\n", fd, libusb_error_name(r)); libusb_exit(g_ctx); g_ctx = NULL; return -1; }
    r = libusb_get_active_config_descriptor(libusb_get_device(g_h), &cfg);
    if (r) { fprintf(stderr, "Cannot read USB configuration: %s\n", libusb_error_name(r)); close_dev(); return -1; }
    for (i = 0; i < cfg->bNumInterfaces && ifnum < 0; i++)
        for (j = 0; j < cfg->interface[i].num_altsetting && ifnum < 0; j++) {
            const struct libusb_interface_descriptor *d = &cfg->interface[i].altsetting[j];
            int a = 0, b = 0;
            if (d->bInterfaceClass != 8 || d->bInterfaceProtocol != 0x50) continue;   /* mass storage, BOT */
            for (k = 0; k < d->bNumEndpoints; k++) {
                const struct libusb_endpoint_descriptor *e = &d->endpoint[k];
                if ((e->bmAttributes & 3) != 2) continue;                              /* bulk */
                if (e->bEndpointAddress & 0x80) a = e->bEndpointAddress; else b = e->bEndpointAddress;
            }
            if (a && b) { ifnum = d->bInterfaceNumber; ein = a; eout = b; }
        }
    libusb_free_config_descriptor(cfg);
    if (ifnum < 0) { fprintf(stderr, "This USB device is not a Bulk-Only mass-storage (CD/DVD) drive.\n"); close_dev(); return -1; }
    r = libusb_claim_interface(g_h, ifnum);
    if (r) { fprintf(stderr, "Cannot claim the drive interface: %s\n", libusb_error_name(r)); close_dev(); return -1; }
    g_iface = ifnum; g_ein = ein; g_eout = eout; g_dev = 0;
    snprintf(g_name, sizeof g_name, "usb%d", fd);
    return 0;
}

/* returns 0 = good, 1 = CHECK CONDITION (g_sense filled), -1 = transport error */
static int mmc_exec(const uint8_t *cdb, int cdblen, void *buf, int buflen, int dir) {
    int st;
    memset(g_sense, 0, sizeof g_sense);
    if (g_dev == BAD_DEV) { fprintf(stderr, "No drive open.\n"); return -1; }
    st = bot_transfer(cdb, cdblen, buf, buflen, dir != DIR_OUT);
    if (st == 0) return 0;
    if (st == 1) {
        static const uint8_t rs[6] = {3, 0, 0, 0, 18, 0};
        uint8_t sb[18];
        memset(sb, 0, sizeof sb);
        if (bot_transfer(rs, 6, sb, 18, 1) == 0) memcpy(g_sense, sb, 18);
        return 1;
    }
    if (st == 2) bot_recover();
    fprintf(stderr, "USB transport error (drive unplugged, no power, or not responding).\n");
    return -1;
}

/* ---------------- helpers ---------------- */

static const char *sense_key_name(int k) {
    static const char *n[] = {"NO SENSE","RECOVERED ERROR","NOT READY","MEDIUM ERROR","HARDWARE ERROR",
        "ILLEGAL REQUEST","UNIT ATTENTION","DATA PROTECT","BLANK CHECK","VENDOR","COPY ABORTED",
        "ABORTED COMMAND","EQUAL","VOLUME OVERFLOW","MISCOMPARE","COMPLETED"};
    return n[k & 15];
}

static const char *asc_text(int asc, int ascq) {
    int c = (asc << 8) | ascq;
    switch (c) {
    case 0x0000: return "No additional sense";
    case 0x0400: return "Logical unit not ready, cause not reportable";
    case 0x0401: return "Becoming ready";
    case 0x0402: return "Initializing command required";
    case 0x0404: return "Format in progress";
    case 0x0500: return "Illegal mode for this track / unsupported";
    case 0x2000: return "Invalid command operation code";
    case 0x2100: return "Logical block address out of range";
    case 0x2400: return "Invalid field in CDB";
    case 0x2600: return "Invalid field in parameter list";
    case 0x2800: return "Not ready to ready change, medium may have changed";
    case 0x2900: return "Power on / reset / bus device reset occurred";
    case 0x3000: return "Incompatible medium installed";
    case 0x3A00: return "Medium not present";
    case 0x3A01: return "Medium not present - tray closed";
    case 0x3A02: return "Medium not present - tray open";
    case 0x5302: return "Medium removal prevented";
    case 0x6400: return "Illegal mode for this track";
    case 0x3002: return "Cannot read medium - incompatible format";
    case 0x3003: return "Cleaning cartridge installed";
    default: return "(see SCSI/MMC ASC/ASCQ tables)";
    }
}

static void print_sense(void) {
    int key = g_sense[2] & 15, asc = g_sense[12], ascq = g_sense[13];
    printf("CHECK CONDITION: Key=%X (%s)  ASC/ASCQ=%02X/%02X  %s\n",
           key, sense_key_name(key), asc, ascq, asc_text(asc, ascq));
}

static int run(const uint8_t *cdb, int len, void *buf, int blen, int dir) {
    int r = mmc_exec(cdb, len, buf, blen, dir);
    if (r == 1) print_sense();
    return r;
}

static void hexdump(const uint8_t *d, int n) {
    for (int i = 0; i < n; i += 16) {
        printf("%04X  ", i);
        for (int j = 0; j < 16; j++) { if (i + j < n) printf("%02X ", d[i + j]); else printf("   "); }
        printf(" ");
        for (int j = 0; j < 16 && i + j < n; j++) putchar(isprint(d[i + j]) ? d[i + j] : '.');
        putchar('\n');
    }
}

static void trim_copy(char *dst, const uint8_t *src, int n) {
    memcpy(dst, src, n); dst[n] = 0;
    for (int i = n - 1; i >= 0 && dst[i] == ' '; i--) dst[i] = 0;
}

static uint32_t be32(const uint8_t *p) { return (uint32_t)p[0] << 24 | p[1] << 16 | p[2] << 8 | p[3]; }
static uint16_t be16(const uint8_t *p) { return p[0] << 8 | p[1]; }

static const char *profile_name(int p) {
    switch (p) {
    case 0x00: return "No current profile";
    case 0x01: return "Non-removable disk";
    case 0x02: return "Removable disk";
    case 0x08: return "CD-ROM";
    case 0x09: return "CD-R";
    case 0x0A: return "CD-RW";
    case 0x10: return "DVD-ROM";
    case 0x11: return "DVD-R (sequential)";
    case 0x12: return "DVD-RAM";
    case 0x13: return "DVD-RW (restricted overwrite)";
    case 0x14: return "DVD-RW (sequential)";
    case 0x15: return "DVD-R DL (sequential)";
    case 0x16: return "DVD-R DL (jump)";
    case 0x1A: return "DVD+RW";
    case 0x1B: return "DVD+R";
    case 0x2A: return "DVD+RW DL";
    case 0x2B: return "DVD+R DL";
    case 0x40: return "BD-ROM";
    case 0x41: return "BD-R (SRM)";
    case 0x42: return "BD-R (RRM)";
    case 0x43: return "BD-RE";
    case 0x50: return "HD DVD-ROM";
    case 0x51: return "HD DVD-R";
    case 0x52: return "HD DVD-RAM";
    default:   return "Other/unknown";
    }
}

/* ---------------- commands ---------------- */

static void cmd_inquiry(void) {
    uint8_t cdb[6] = {0x12, 0, 0, 0, 96, 0}, b[96] = {0};
    if (run(cdb, 6, b, sizeof b, DIR_IN)) return;
    char v[9], p[17], r[5];
    trim_copy(v, b + 8, 8); trim_copy(p, b + 16, 16); trim_copy(r, b + 32, 4);
    printf("Vendor   : %s\nProduct  : %s\nRevision : %s\n", v, p, r);
    printf("Type     : 0x%02X (%s)\nRemovable: %s\n", b[0] & 0x1F,
           (b[0] & 0x1F) == 5 ? "CD/DVD (MMC)" : "other", (b[1] & 0x80) ? "yes" : "no");
}

static void cmd_tur(void) {
    uint8_t cdb[6] = {0};
    if (run(cdb, 6, NULL, 0, DIR_NONE) == 0) printf("Unit is READY (medium present).\n");
}

static void cmd_capacity(void) {
    uint8_t cdb[10] = {0x25}, b[8] = {0};
    if (run(cdb, 10, b, 8, DIR_IN)) return;
    uint32_t last = be32(b), bs = be32(b + 4);
    double mb = ((double)last + 1) * bs / (1024.0 * 1024.0);
    printf("Last LBA: %u\nBlock size: %u bytes\nCapacity: %.1f MiB (%.2f GiB)\n", last, bs, mb, mb / 1024);
}

static void cmd_profile(void) {
    uint8_t cdb[10] = {0x46, 0x02, 0, 0, 0, 0, 0, 0, 8, 0}, b[8] = {0};
    if (run(cdb, 10, b, 8, DIR_IN)) return;
    int p = be16(b + 6);
    printf("Current profile: 0x%04X  %s\n", p, profile_name(p));
}

static void cmd_config(void) {
    static uint8_t b[4096];
    uint8_t cdb[10] = {0x46, 0x00, 0, 0, 0, 0, 0, 0x10, 0x00, 0};
    memset(b, 0, sizeof b);
    if (run(cdb, 10, b, sizeof b, DIR_IN)) return;
    uint32_t len = be32(b) + 4; if (len > sizeof b) len = sizeof b;
    printf("Current profile: 0x%04X  %s\nProfiles / features:\n", be16(b + 6), profile_name(be16(b + 6)));
    uint32_t off = 8;
    while (off + 4 <= len) {
        int fc = be16(b + off), alen = b[off + 3];
        if (fc == 0x0000) {
            for (int i = 0; i + 4 <= alen; i += 4) {
                int pr = be16(b + off + 4 + i);
                printf("  Profile 0x%04X %-32s %s\n", pr, profile_name(pr), (b[off + 6 + i] & 1) ? "[current]" : "");
            }
        } else printf("  Feature 0x%04X (%d bytes)%s\n", fc, alen, (b[off + 2] & 1) ? " [current]" : "");
        off += 4 + alen;
    }
}

static void cmd_toc(void) {
    static uint8_t b[804];
    uint8_t cdb[10] = {0x43, 0, 0, 0, 0, 0, 1, 0x03, 0x24, 0};
    memset(b, 0, sizeof b);
    if (run(cdb, 10, b, sizeof b, DIR_IN)) return;
    int len = be16(b) + 2; if (len > (int)sizeof b) len = sizeof b;
    printf("First track: %d   Last track: %d\n", b[2], b[3]);
    printf("Track  Type   Start LBA\n");
    for (int o = 4; o + 8 <= len; o += 8) {
        int tn = b[o + 2];
        char lbl[16];
        if (tn == 0xAA) snprintf(lbl, sizeof lbl, "lead-out"); else snprintf(lbl, sizeof lbl, "%d", tn);
        printf("%-8s %-6s %u\n", lbl, (b[o + 1] & 4) ? "data" : "audio", be32(b + o + 4));
    }
}

static void cmd_discinfo(void) {
    uint8_t cdb[10] = {0x51, 0, 0, 0, 0, 0, 0, 0, 34, 0}, b[34] = {0};
    if (run(cdb, 10, b, sizeof b, DIR_IN)) return;
    static const char *st[] = {"empty", "incomplete (appendable)", "complete (finalized)", "random access only"};
    static const char *ds[] = {"empty", "incomplete", "finalized", "other"};
    printf("Disc status   : %s\nLast session  : %s\nErasable      : %s\n",
           ds[b[2] & 3], st[(b[2] >> 2) & 3], (b[2] & 0x10) ? "yes" : "no");
    printf("First track   : %d\nSessions      : %d\nFirst trk/last session: %d\nLast trk/last session : %d\n",
           b[3], b[4] | (b[9] << 8), b[5] | (b[10] << 8), b[6] | (b[11] << 8));
}

static void cmd_startstop(int loej, int start, const char *msg) {
    uint8_t cdb[6] = {0x1B, 0, 0, 0, (uint8_t)((loej << 1) | start), 0};
    if (run(cdb, 6, NULL, 0, DIR_NONE) == 0) printf("%s\n", msg);
}

static void cmd_lock(int lock) {
    uint8_t cdb[6] = {0x1E, 0, 0, 0, (uint8_t)lock, 0};
    if (run(cdb, 6, NULL, 0, DIR_NONE) == 0) printf("Medium removal %s.\n", lock ? "PREVENTED (locked)" : "ALLOWED (unlocked)");
}

static void cmd_sense(void) {
    uint8_t cdb[6] = {0x03, 0, 0, 0, 18, 0}, b[18] = {0};
    if (mmc_exec(cdb, 6, b, 18, DIR_IN) == 0) { memcpy(g_sense, b, 18); print_sense(); }
}

static void cmd_read(uint32_t lba, int count) {
    static uint8_t b[2048 * 16];
    if (count < 1) count = 1;
    if (count > 16) count = 16;
    uint8_t cdb[10] = {0x28, 0, lba >> 24, lba >> 16, lba >> 8, lba, 0, 0, (uint8_t)count, 0};
    if (run(cdb, 10, b, 2048 * count, DIR_IN)) return;
    printf("Read %d sector(s) at LBA %u (first 256 bytes):\n", count, lba);
    hexdump(b, 256);
}

static void cmd_speed(int kb) {
    /* SET CD SPEED (BBh): read speed in kB/s (0xFFFF = max), write speed max */
    uint8_t cdb[12] = {0xBB, 0, (uint8_t)(kb >> 8), (uint8_t)kb, 0xFF, 0xFF, 0, 0, 0, 0, 0, 0};
    if (run(cdb, 12, NULL, 0, DIR_NONE) == 0) printf("Speed set (%d kB/s; 65535 = max).\n", kb);
}

static int parse_hex(const char *s, uint8_t *out, int max) {
    int n = 0;
    while (*s && n < max) {
        while (*s == ' ' || *s == ',' || *s == ':') s++;
        if (!isxdigit((unsigned char)*s)) break;
        char *e; out[n++] = (uint8_t)strtoul(s, &e, 16);
        if (e == s) break;
        s = e;
    }
    return n;
}

/* raw <hex cdb...> [in N] */
static void cmd_raw(char *args) {
    uint8_t cdb[16]; static uint8_t b[65536]; int in = 0;
    char *p = strstr(args, " in ");
    if (!p && strncmp(args, "in ", 3) == 0) p = args - 1;
    if (p) { *p = 0; in = atoi(p + 4); if (in > (int)sizeof b) in = sizeof b; }
    int n = parse_hex(args, cdb, 16);
    if (n < 6) { printf("Need a 6-16 byte CDB, e.g. raw 12 00 00 00 24 00 in 36\n"); return; }
    memset(b, 0, sizeof b);
    int r = run(cdb, n, b, in, in ? DIR_IN : DIR_NONE);
    if (r == 0) { printf("OK\n"); if (in) hexdump(b, in > 512 ? 512 : in); }
}

/* ---------------- CD-RW / DVD-RW erase & format ---------------- */

static void msleep(int ms) {
#ifdef _WIN32
    Sleep(ms);
#else
    usleep(ms * 1000);
#endif
}

static int confirm(const char *what) {
    char l[32];
    printf("\n*** WARNING: PERMANENT DATA LOSS ***\n"
           "This will %s the disc in %s.\n"
           "ALL DATA ON THE DISC WILL BE ERASED and CANNOT be recovered.\n"
           "The drive will be LOCKED while it runs. Do NOT press the eject button,\n"
           "turn off the PC or unplug the drive, or the disc may be ruined.\n"
           "Ctrl+C is disabled while it runs.\n"
           "Type YES in capital letters to continue, anything else cancels: ",
           what, g_name[0] ? g_name : "?");
    fflush(stdout);
    if (!fgets(l, sizeof l, stdin)) return 0;
    l[strcspn(l, "\r\n")] = 0;
    if (strcmp(l, "YES") == 0) return 1;
    printf("Cancelled. Nothing was changed.\n");
    return 0;
}

static int set_lock(int lock) {            /* PREVENT/ALLOW MEDIUM REMOVAL */
    uint8_t cdb[6] = {0x1E, 0, 0, 0, (uint8_t)lock, 0};
    return mmc_exec(cdb, 6, NULL, 0, DIR_NONE) == 0;
}

/* lock the drive and ignore Ctrl+C; returns 1 if safe to start */
static int erase_begin(void) {
    if (!set_lock(1)) {
        printf("Aborted: the drive would not lock, so it could be ejected mid-operation.\n");
        return 0;
    }
#ifdef _WIN32
    SetConsoleCtrlHandler(NULL, TRUE);
#else
    signal(SIGINT, SIG_IGN);
#endif
    printf("Drive locked. Do not eject or power off until it says finished.\n");
    return 1;
}

static void erase_end(void) {
#ifdef _WIN32
    SetConsoleCtrlHandler(NULL, FALSE);
#else
    signal(SIGINT, SIG_DFL);
#endif
    if (set_lock(0)) printf("Drive unlocked.\n");
    else printf("Could not unlock the drive - use the 'unlock' command.\n");
}

static int cur_profile(void) {
    uint8_t cdb[10] = {0x46, 0x02, 0, 0, 0, 0, 0, 0, 8, 0}, b[8] = {0};
    if (run(cdb, 10, b, 8, DIR_IN)) return -1;
    return be16(b + 6);
}

/* Poll TEST UNIT READY until the drive finishes a long operation (IMMED mode). */
static int wait_progress(const char *what) {
    uint8_t cdb[6] = {0};
    printf("%s started...\n", what);
    for (int i = 0; i < 7200; i++) {
        int r = mmc_exec(cdb, 6, NULL, 0, DIR_NONE);
        if (r == 0) { printf("\r%s finished.                    \n", what); return 0; }
        if (r < 0) { printf("\nTransport error while waiting.\n"); return -1; }
        if ((g_sense[2] & 15) == 2 && g_sense[12] == 0x04) {           /* NOT READY: in progress */
            if (g_sense[15] & 0x80)
                printf("\rProgress: %u%%   ", (unsigned)(((g_sense[16] << 8) | g_sense[17]) * 100u / 65536u));
            else
                printf("\rWorking...   ");
            fflush(stdout);
        } else if ((g_sense[2] & 15) != 6) {                            /* not UNIT ATTENTION */
            printf("\n");
            print_sense();
            return -1;
        }
        msleep(1000);
    }
    printf("\nTimed out waiting for the drive.\n");
    return -1;
}

static void cmd_blank(const char *arg) {
    int full = (arg && STRICMP(arg, "full") == 0);
    int p = cur_profile();
    if (p < 0) return;
    if (p != 0x0A && p != 0x13 && p != 0x14) {
        printf("BLANK only applies to CD-RW and DVD-RW. Current profile: 0x%04X %s\n", p, profile_name(p));
        return;
    }
    if (!confirm(full ? "FULL-BLANK" : "FAST-BLANK")) return;
    if (!erase_begin()) return;
    uint8_t cdb[12] = {0xA1, (uint8_t)(0x10 | (full ? 0 : 1))};   /* IMMED + blanking type */
    if (!run(cdb, 12, NULL, 0, DIR_NONE)) wait_progress("Blank");
    erase_end();
}

typedef struct { uint32_t blocks; uint8_t raw[8]; } FmtDesc;

static int read_fmtcaps(FmtDesc *out, int max, int verbose) {
    uint8_t cdb[10] = {0x23, 0, 0, 0, 0, 0, 0, 0x01, 0x00, 0}, b[256];
    memset(b, 0, sizeof b);
    if (run(cdb, 10, b, sizeof b, DIR_IN)) return -1;
    int len = b[3]; if (len > 252) len = 252;
    if (verbose) {
        static const char *ty[] = {"?", "unformatted media", "formatted media", "no media"};
        printf("Current/maximum: %u blocks, %s, block length %u\n",
               be32(b + 4), ty[b[8] & 3], (b[9] << 16) | (b[10] << 8) | b[11]);
    }
    int n = 0;
    for (int o = 12; o + 8 <= 4 + len && n < max; o += 8) {
        memcpy(out[n].raw, b + o, 8);
        out[n].blocks = be32(b + o);
        n++;
    }
    return n;
}

static const char *fmt_type_name(int t) {
    switch (t) {
    case 0x00: return "Full format";
    case 0x01: return "Spare area expansion";
    case 0x04: return "Quick certification";
    case 0x10: return "CD-RW/DVD-RW full format";
    case 0x11: return "CD-RW/DVD-RW grow session";
    case 0x12: return "CD-RW/DVD-RW add session";
    case 0x13: case 0x14: case 0x15: return "DVD-RW quick format variant";
    case 0x26: return "DVD+RW full format";
    case 0x30: return "BD-RE with spare areas";
    case 0x31: return "BD-RE without spare areas";
    default:   return "other";
    }
}

static void cmd_fmtcap(void) {
    FmtDesc d[16];
    int n = read_fmtcaps(d, 16, 1);
    if (n < 0) return;
    if (n == 0) { printf("No formattable capacities reported for this disc.\n"); return; }
    printf("Formattable capacities (use: format <n>):\n");
    for (int i = 0; i < n; i++)
        printf("  [%d] type 0x%02X  %-30s %u blocks  param %02X%02X%02X\n", i, d[i].raw[4] >> 2,
               fmt_type_name(d[i].raw[4] >> 2), d[i].blocks, d[i].raw[5], d[i].raw[6], d[i].raw[7]);
}

static void cmd_format(const char *arg) {
    FmtDesc d[16];
    int n = read_fmtcaps(d, 16, 0), pick = -1;
    if (n < 0) return;
    if (n == 0) { printf("The drive reports no formattable capacity for this disc.\n"); return; }
    if (arg && *arg) {
        pick = atoi(arg);
        if (pick < 0 || pick >= n) { printf("No such format. Use 'fmtcap' to list them.\n"); return; }
    } else {
        static const int pref[] = {0x26, 0x10, 0x30, 0x00};
        for (int k = 0; k < 4 && pick < 0; k++)
            for (int i = 0; i < n; i++) if ((d[i].raw[4] >> 2) == pref[k]) { pick = i; break; }
        if (pick < 0) pick = 0;
    }
    printf("Using [%d] type 0x%02X (%s), %u blocks\n", pick, d[pick].raw[4] >> 2,
           fmt_type_name(d[pick].raw[4] >> 2), d[pick].blocks);
    if (!confirm("FORMAT")) return;
    if (!erase_begin()) return;
    uint8_t cdb[6] = {0x04, 0x11, 0, 0, 0, 0};                 /* FORMAT UNIT, FmtData, format code 1 */
    uint8_t pl[12] = {0, 0x82, 0, 8};                           /* list header: FOV + IMMED, descriptor len 8 */
    memcpy(pl + 4, d[pick].raw, 8);                             /* descriptor exactly as the drive reported it */
    if (!run(cdb, 6, pl, 12, DIR_OUT)) wait_progress("Format");
    erase_end();
}


static void cmd_list(void) {
    uint8_t cdb[6] = {0x12, 0, 0, 0, 36, 0}, b[36] = {0};
    char v[9], p[17];
    int i;
    if (g_dev == BAD_DEV) { printf("No drive open.\n"); return; }
    if (mmc_exec(cdb, 6, b, sizeof b, DIR_IN) != 0) return;
    memcpy(v, b + 8, 8); v[8] = 0; memcpy(p, b + 16, 16); p[16] = 0;
    for (i = 7; i >= 0 && v[i] == ' '; i--) v[i] = 0;
    for (i = 15; i >= 0 && p[i] == ' '; i--) p[i] = 0;
    printf("Open drive: %s  %s %s\n", g_name, v, p);
}

static void cmd_cls(void) {
#ifdef _WIN32
    system("cls");
#else
    printf("\033[2J\033[H"); fflush(stdout);
#endif
}

static void help(void) {
    puts(
"Commands:\n"
"  list                    show the open USB drive\n"
"  open                    (the drive is chosen when you start mmct.sh)\n"
"  close                   close current drive\n"
"  inquiry                 INQUIRY (vendor/product/revision)\n"
"  tur                     TEST UNIT READY\n"
"  sense                   REQUEST SENSE\n"
"  capacity                READ CAPACITY\n"
"  profile                 current media profile (CD-R, DVD+RW, ...)\n"
"  config                  GET CONFIGURATION (all profiles/features)\n"
"  toc                     READ TOC\n"
"  discinfo                READ DISC INFORMATION\n"
"  read <lba> [count]      READ(10) sectors, hexdump the first 256 bytes\n"
"  eject | load            open / close the tray\n"
"  stop | start            spin down / up\n"
"  lock | unlock           prevent / allow medium removal\n"
"  speed <kB/s>            SET CD SPEED (65535 = max)\n"
"  raw <cdb hex> [in N]    send any CDB, e.g.  raw 12 00 00 00 24 00 in 36\n"
"  fmtcap                  list formats the drive offers for this disc\n"
"  format [n]              FORMAT UNIT (CD-RW/DVD-RW/DVD+RW/BD-RE) - ERASES disc\n"
"  blank [fast|full]       BLANK CD-RW / DVD-RW - ERASES disc\n"
"  cls | clear             clear the screen\n"
"  help | quit");
}

/* ---------------- main loop ---------------- */

/* ---------------- virtual machine refusal ----------------
 * This tool is for real hardware only: emulated drives do not implement real MMC. */

static const char *const vm_words[] = {
    "VirtualBox", "innotek", "VBOX", "VMware", "QEMU", "Bochs", "BOCHS", "KVM", "Xen ",
    "Parallels", "Hyper-V", "Virtual Machine", "Virtual HD", "Generic 1234", "DOSBox", NULL };

static const char *vm_match(const char *s) {
    for (int i = 0; vm_words[i]; i++) {
        size_t n = strlen(vm_words[i]);
        for (const char *p = s; *p; p++) {
            size_t k = 0;
            while (k < n && p[k] && tolower((unsigned char)p[k]) == tolower((unsigned char)vm_words[i][k])) k++;
            if (k == n) return vm_words[i];
        }
    }
    return NULL;
}

static void vm_die(const char *why) {
    fprintf(stderr, "\nThis program cannot run in a virtual machine or emulator\n(detected: %s).\n"
                    "Virtual drives do not implement real MMC commands.\n"
                    "Run it on real hardware with a real CD/DVD drive.\n", why);
    exit(1);
}

static const char *android_emulator(void) {
    static const char *const words[] = {"goldfish", "ranchu", "emulator", "sdk_gphone", "generic_x86",
        "Android SDK built for", "vbox86", "genymotion", "nox", "bluestacks", NULL};
    static char line[128];
    FILE *p = popen("{ getprop ro.kernel.qemu; getprop ro.hardware; getprop ro.product.device; "
                    "getprop ro.product.model; getprop ro.product.manufacturer; } 2>/dev/null", "r");
    const char *hit = NULL;
    if (!p) return NULL;
    while (!hit && fgets(line, sizeof line, p)) {
        line[strcspn(line, "\r\n")] = 0;
        if (!strcmp(line, "1")) { hit = "Android emulator"; break; }
        for (int i = 0; words[i] && !hit; i++) {
            size_t n = strlen(words[i]);
            for (const char *q = line; *q && !hit; q++) {
                size_t k = 0;
                while (k < n && q[k] && tolower((unsigned char)q[k]) == tolower((unsigned char)words[i][k])) k++;
                if (k == n) hit = words[i];
            }
        }
    }
    pclose(p);
    return hit;
}

static const char *vm_detect(void) {
    { const char *e = android_emulator(); if (e) return e; }
#ifdef _WIN32
    if (GetProcAddress(GetModuleHandleA("ntdll.dll"), "wine_get_version")) return "Wine";
#endif
#if defined(__i386__) || defined(__x86_64__)
    unsigned a, b, c, d;
    static char vend[13];
    __cpuid(0, a, b, c, d);
    if (a >= 1) {
        __cpuid(1, a, b, c, d);
        if (c & (1u << 31)) {                          /* "running under a hypervisor" */
            __cpuid(0x40000000u, a, b, c, d);
            memcpy(vend, &b, 4); memcpy(vend + 4, &c, 4); memcpy(vend + 8, &d, 4);
            vend[12] = 0;
            return vend[0] >= 32 ? vend : "hypervisor";
        }
    }
#endif
    static char buf[256];
#ifdef _WIN32
    static const char *vals[] = {"SystemManufacturer", "SystemProductName", "BIOSVendor", "BaseBoardProduct", NULL};
    HKEY k;
    if (RegOpenKeyExA(HKEY_LOCAL_MACHINE, "HARDWARE\\DESCRIPTION\\System\\BIOS", 0, KEY_READ, &k) == ERROR_SUCCESS) {
        for (int i = 0; vals[i]; i++) {
            DWORD n = sizeof buf - 1, ty = 0;
            memset(buf, 0, sizeof buf);
            if (RegQueryValueExA(k, vals[i], NULL, &ty, (LPBYTE)buf, &n) == ERROR_SUCCESS && ty == REG_SZ) {
                const char *m = vm_match(buf);
                if (m) { RegCloseKey(k); return m; }
            }
        }
        RegCloseKey(k);
    }
#else
    static const char *files[] = {"/sys/class/dmi/id/sys_vendor", "/sys/class/dmi/id/product_name",
        "/sys/class/dmi/id/bios_vendor", "/sys/class/dmi/id/board_vendor", NULL};
    for (int i = 0; files[i]; i++) {
        FILE *f = fopen(files[i], "r");
        if (!f) continue;
        memset(buf, 0, sizeof buf);
        if (fgets(buf, sizeof buf, f)) { const char *m = vm_match(buf); if (m) { fclose(f); return m; } }
        fclose(f);
    }
#endif
    return NULL;
}

/* check the drive's own INQUIRY name; call right after a drive is opened */
static void vm_drive_check(void) {
    uint8_t cdb[6] = {0x12, 0, 0, 0, 96, 0}, b[96] = {0};
    char name[40];
    if (mmc_exec(cdb, 6, b, sizeof b, DIR_IN) != 0) return;
    memcpy(name, b + 8, 24); name[24] = ' ';
    memcpy(name + 25, b + 32, 4); name[29] = 0;
    for (int i = 0; i < 29; i++) if (name[i] < 32 || name[i] > 126) name[i] = ' ';
    const char *m = vm_match(name);
    if (m) { close_dev(); vm_die(m); }
}


static int dispatch(char *line) {
    char *cmd = strtok(line, " \t\r\n");
    if (!cmd) return 0;
    char *rest = strtok(NULL, "\r\n"); if (!rest) rest = (char *)"";
    while (*rest == ' ') rest++;

    if (!STRICMP(cmd, "quit") || !STRICMP(cmd, "exit") || !STRICMP(cmd, "q")) return 1;
    else if (!STRICMP(cmd, "help") || !STRICMP(cmd, "?")) help();
    else if (!STRICMP(cmd, "cls") || !STRICMP(cmd, "clear")) cmd_cls();
    else if (!STRICMP(cmd, "list")) cmd_list();
    else if (!STRICMP(cmd, "open")) {
        puts("The drive is chosen when the program starts (termux-usb passes it in). Use 'list'.");
    }
    else if (!STRICMP(cmd, "close")) close_dev();
    else if (!STRICMP(cmd, "inquiry")) cmd_inquiry();
    else if (!STRICMP(cmd, "tur")) cmd_tur();
    else if (!STRICMP(cmd, "sense")) cmd_sense();
    else if (!STRICMP(cmd, "capacity")) cmd_capacity();
    else if (!STRICMP(cmd, "profile")) cmd_profile();
    else if (!STRICMP(cmd, "config")) cmd_config();
    else if (!STRICMP(cmd, "toc")) cmd_toc();
    else if (!STRICMP(cmd, "discinfo")) cmd_discinfo();
    else if (!STRICMP(cmd, "read")) {
        char *e; uint32_t lba = strtoul(rest, &e, 0); int c = strtol(e, NULL, 0);
        cmd_read(lba, c);
    }
    else if (!STRICMP(cmd, "eject")) cmd_startstop(1, 0, "Tray ejected.");
    else if (!STRICMP(cmd, "load")) cmd_startstop(1, 1, "Tray loading.");
    else if (!STRICMP(cmd, "stop")) cmd_startstop(0, 0, "Spindle stopped.");
    else if (!STRICMP(cmd, "start")) cmd_startstop(0, 1, "Spindle started.");
    else if (!STRICMP(cmd, "lock")) cmd_lock(1);
    else if (!STRICMP(cmd, "unlock")) cmd_lock(0);
    else if (!STRICMP(cmd, "speed")) cmd_speed(atoi(rest));
    else if (!STRICMP(cmd, "fmtcap")) cmd_fmtcap();
    else if (!STRICMP(cmd, "format")) cmd_format(rest);
    else if (!STRICMP(cmd, "blank")) cmd_blank(rest);
    else if (!STRICMP(cmd, "raw")) cmd_raw(rest);
    else printf("Unknown command '%s'. Type 'help'.\n", cmd);
    return 0;
}

int main(int argc, char **argv) {
    { const char *w = vm_detect(); if (w) vm_die(w); }
    puts("MMC command prompt for CD/DVD drives (Termux)  -  type 'help'");
    if (argc < 2) {
        fprintf(stderr, "Start it with ./mmct.sh  (it asks Android for USB permission and passes the drive in).\n");
        return 1;
    }
    if (open_dev(argv[1])) return 1;
    printf("Opened USB drive (descriptor %s)\n", argv[1]);
    vm_drive_check();
    char line[512];
    for (;;) {
        printf("mmc%s%s> ", g_name[0] ? ":" : "", g_name);
        fflush(stdout);
        if (!fgets(line, sizeof line, stdin)) break;
        if (dispatch(line)) break;
    }
    close_dev();
    return 0;
}
