/*
 * MMCDOS.COM - MMC command prompt for CD/DVD drives (DOS, real mode, 386+)
 *
 * Talks MMC (SCSI Multimedia Commands) directly to:
 *   - ATAPI drives (IDE, and SATA drives running in IDE/compatibility mode)
 *     via legacy ports 1F0/170/1E8/168 and PCI native-mode IDE channels
 *   - SCSI / USB / anything with an ASPI manager (ASPI8DOS.SYS, USBASPI.SYS ...)
 *
 * Built with gcc -m16 as a flat .COM (see build.sh).
 */
typedef unsigned char u8;
typedef unsigned short u16;
typedef unsigned int u32;
#include <stdarg.h>

/* ------------------------------------------------------------ libc bits */
void *memset(void *d, int c, unsigned n) { u8 *p = d; while (n--) *p++ = (u8)c; return d; }
void *memcpy(void *d, const void *s, unsigned n) { u8 *p = d; const u8 *q = s; while (n--) *p++ = *q++; return d; }

static int slen(const char *s) { int n = 0; while (s[n]) n++; return n; }
static char lc(char c) { return (c >= 'A' && c <= 'Z') ? c + 32 : c; }
static int ieq(const char *a, const char *b) {
    while (*a && *b) { if (lc(*a) != lc(*b)) return 0; a++; b++; }
    return *a == *b;
}

/* ------------------------------------------------------- port + BIOS I/O */
static inline u8  inb(u16 p)         { u8 v;  __asm__ volatile("inb %1,%0" : "=a"(v) : "Nd"(p)); return v; }
static inline void outb(u16 p, u8 v) { __asm__ volatile("outb %0,%1" : : "a"(v), "Nd"(p)); }
static inline u16 inw(u16 p)         { u16 v; __asm__ volatile("inw %1,%0" : "=a"(v) : "Nd"(p)); return v; }
static inline void outw(u16 p, u16 v){ __asm__ volatile("outw %0,%1" : : "a"(v), "Nd"(p)); }
static inline u32 inl(u16 p)         { u32 v; __asm__ volatile("inl %1,%0" : "=a"(v) : "Nd"(p)); return v; }
static inline void outl(u16 p, u32 v){ __asm__ volatile("outl %0,%1" : : "a"(v), "Nd"(p)); }

static u32 ticks(void) {              /* BIOS timer, 18.2 Hz */
    u32 ax = 0, cx, dx;
    __asm__ volatile("int $0x1a" : "+a"(ax), "=c"(cx), "=d"(dx) : : "ebx", "esi", "edi", "memory", "cc");
    return ((cx & 0xFFFF) << 16) | (dx & 0xFFFF);
}

static u16 get_cs(void) { u16 s; __asm__ volatile("movw %%cs,%0" : "=r"(s)); return s; }

struct R { u32 a, b, c, d; };
static int dos(struct R *r) {         /* INT 21h; returns 1 if carry set */
    int cf;
    __asm__ volatile("int $0x21\n\tsbbl %1,%1"
                     : "+a"(r->a), "=&S"(cf), "+b"(r->b), "+c"(r->c), "+d"(r->d)
                     : : "edi", "memory", "cc");
    return cf != 0;
}

static u8 peekb(u16 seg, u16 off) {
    u8 v;
    __asm__ volatile("pushw %%es\n\tmovw %1,%%es\n\tmovb %%es:(%2),%0\n\tpopw %%es"
                     : "=q"(v) : "r"(seg), "r"((u32)off) : "memory");
    return v;
}

/* ------------------------------------------------------------- console */
static char obuf[256];
static int olen;

static void oflush(void) {
    struct R r;
    if (!olen) return;
    r.a = 0x4000; r.b = 1; r.c = olen; r.d = (u32)obuf;
    dos(&r);
    olen = 0;
}
static void oc(char c) {
    if (olen >= 250) oflush();
    if (c == '\n') obuf[olen++] = '\r';
    obuf[olen++] = c;
}
static void ostr(const char *s, int w, int left) {
    int n = slen(s), pad = w > n ? w - n : 0, i;
    if (!left) for (i = 0; i < pad; i++) oc(' ');
    while (*s) oc(*s++);
    if (left) for (i = 0; i < pad; i++) oc(' ');
}
static void pf(const char *f, ...) {
    va_list ap;
    va_start(ap, f);
    while (*f) {
        int left = 0, zero = 0, w = 0, i;
        char sp;
        if (*f != '%') { oc(*f++); continue; }
        f++;
        if (*f == '-') { left = 1; f++; }
        if (*f == '0') { zero = 1; f++; }
        while (*f >= '0' && *f <= '9') w = w * 10 + (*f++ - '0');
        if (*f == 'l') f++;
        sp = *f++;
        if (sp == 's') { const char *s = va_arg(ap, const char *); ostr(s ? s : "(null)", w, left); }
        else if (sp == 'c') oc((char)va_arg(ap, int));
        else if (sp == '%') oc('%');
        else {
            char tmp[16];
            u32 v = va_arg(ap, u32), base = (sp == 'x' || sp == 'X') ? 16 : 10;
            int n = 0, neg = 0, pad;
            if (sp == 'd' && (int)v < 0) { neg = 1; v = (u32)(-(int)v); }
            do { u32 g = v % base; tmp[n++] = g < 10 ? '0' + g : (sp == 'x' ? 'a' : 'A') + g - 10; v /= base; } while (v);
            if (neg) tmp[n++] = '-';
            pad = w > n ? w - n : 0;
            if (!left) for (i = 0; i < pad; i++) oc(zero ? '0' : ' ');
            while (n) oc(tmp[--n]);
            if (left) for (i = 0; i < pad; i++) oc(' ');
        }
    }
    va_end(ap);
}

static int readline(char *buf, int max) {
    struct R r;
    int n;
    oflush();
    r.a = 0x3F00; r.b = 0; r.c = max - 1; r.d = (u32)buf;
    if (dos(&r)) return -1;
    n = r.a & 0xFFFF;
    if (n == 0) return -1;
    while (n > 0 && (buf[n - 1] == '\r' || buf[n - 1] == '\n' || buf[n - 1] == 0x1A)) n--;
    buf[n] = 0;
    return n;
}

static void cls(void) {
    u8 rows = peekb(0x40, 0x84), cols = peekb(0x40, 0x4A);
    u32 ax, bx, cx, dx;
    oflush();
    if (rows < 24) rows = 24;
    if (cols < 40) cols = 80;
    ax = 0x0600; bx = 0x0700; cx = 0; dx = ((u32)rows << 8) | (u32)(cols - 1);
    __asm__ volatile("int $0x10" : "+a"(ax), "+b"(bx), "+c"(cx), "+d"(dx) : : "esi", "edi", "ebp", "memory", "cc");
    ax = 0x0200; bx = 0; dx = 0;
    __asm__ volatile("int $0x10" : "+a"(ax), "+b"(bx), "+d"(dx) : : "ecx", "esi", "edi", "ebp", "memory", "cc");
}

/* --------------------------------------------------------------- types */
enum { DIR_NONE, DIR_IN, DIR_OUT };
enum { K_ATAPI, K_ASPI };

typedef struct {
    u8 kind, slave, pktsz, ha, tgt, lun;
    u16 base, ctrl;
    char label[12];
    char name[44];
} Dev;

static Dev devs[16];
static int ndev;
static Dev *cur;
static u8 g_sense[32];

static struct { u16 base, ctrl; } chans[12];
static int nchan;

#define GBUF 8192
static u8 gbuf[GBUF];

/* ------------------------------------------------------------ ATAPI PIO */
#define BSY 0x80
#define DRQ 0x08
#define ERR 0x01

static void dly(u16 c) { inb(c); inb(c); inb(c); inb(c); }

static int wait_nbsy(u16 c, u32 tk) {
    u32 t0 = ticks();
    do { if (!(inb(c) & BSY)) return 1; } while (ticks() - t0 < tk);
    return 0;
}

/* 0 = good, 1 = CHECK CONDITION, -1 = timeout/transport error */
static int atapi_raw(const Dev *d, const u8 *cdb, int n, u8 *buf, int len) {
    u16 b = d->base, c = d->ctrl, lim;
    u8 pk[16], s;
    int i;
    u32 got = 0, t0;

    for (i = 0; i < 16; i++) pk[i] = i < n ? cdb[i] : 0;
    outb(b + 6, 0xA0 | (d->slave << 4)); dly(c);
    if (!wait_nbsy(c, 36)) return -1;
    t0 = ticks();
    while (inb(c) & DRQ) if (ticks() - t0 > 36) return -1;

    outb(c, 0x02);                       /* nIEN: we poll */
    outb(b + 1, 0); outb(b + 2, 0); outb(b + 3, 0);
    lim = len > 0 ? (len > 0xFFFE ? 0xFFFE : (len + 1) & ~1) : 0;
    outb(b + 4, lim & 0xFF); outb(b + 5, lim >> 8);
    outb(b + 7, 0xA0); dly(c);           /* PACKET */

    t0 = ticks();
    for (;;) {
        s = inb(c);
        if (!(s & BSY)) { if (s & ERR) return -1; if (s & DRQ) break; }
        if (ticks() - t0 > 36) return -1;
    }
    for (i = 0; i < d->pktsz; i += 2) outw(b, pk[i] | (pk[i + 1] << 8));
    dly(c);

    t0 = ticks();
    for (;;) {
        u32 cnt, k;
        u8 ir;
        while (inb(c) & BSY) if (ticks() - t0 > 900) return -1;   /* ~50 s */
        s = inb(b + 7);
        if (s & ERR) return 1;
        if (!(s & DRQ)) return 0;
        cnt = inb(b + 4) | ((u32)inb(b + 5) << 8);
        ir = inb(b + 2) & 3;
        if (ir == 2) {                               /* data to host */
            for (k = 0; k < cnt; k += 2) {
                u16 w = inw(b);
                if (got + k < (u32)len) buf[got + k] = (u8)w;
                if (got + k + 1 < (u32)len) buf[got + k + 1] = (u8)(w >> 8);
            }
            got += cnt;
        } else if (ir == 0) {                        /* host to data: send zeros */
            for (k = 0; k < cnt; k += 2) outw(b, 0);
        } else return -1;
        if (ticks() - t0 > 900) return -1;
        if (cnt == 0) return -1;
    }
}

static int ata_ident_packet(u16 b, u16 c, int slave, u16 *id) {
    int i;
    u8 s;
    outb(c, 0x02);
    outb(b + 6, 0xA0 | (slave << 4)); dly(c);
    if (inb(c) == 0xFF) return 0;                    /* floating bus */
    if (!wait_nbsy(c, 36)) return 0;
    outb(b + 7, 0xA1); dly(c);                       /* IDENTIFY PACKET DEVICE */
    s = inb(c);
    if (s == 0 || s == 0xFF) return 0;
    if (!wait_nbsy(c, 54)) return 0;
    s = inb(b + 7);
    if ((s & ERR) || !(s & DRQ)) return 0;           /* ATA disks abort this */
    for (i = 0; i < 256; i++) id[i] = inw(b);
    return 1;
}

/* ----------------------------------------------------------------- ASPI */
typedef struct { u16 off, seg; } FarPtr;
static FarPtr aspi_entry;
static int aspi_ok;

typedef struct __attribute__((packed)) {
    u8 cmd, status, ha, flags; u32 rsvd;
    u8 target, lun; u16 rsvd1;
    u32 buflen; u16 bufoff, bufseg;
    u8 senselen, cdblen, hastat, targstat;
    u32 post; u8 rsvd2[20];
    u8 cdb[16]; u8 sense[16];
} SrbExec;

typedef struct __attribute__((packed)) {
    u8 cmd, status, ha, flags; u32 rsvd;
    u8 count, scsiid; u8 mgr[16]; u8 hid[16]; u8 pad[40];
} SrbInq;

typedef struct __attribute__((packed)) {
    u8 cmd, status, ha, flags; u32 rsvd;
    u8 target, lun, devtype, rsvd1; u8 pad[24];
} SrbDev;

static void aspi_call(void *srb) {
    u16 seg = get_cs(), off = (u16)(u32)srb;
    __asm__ volatile(
        "pushal\n\t"
        "pushw %0\n\t"
        "pushw %1\n\t"
        "lcallw *%2\n\t"
        "addw $4,%%sp\n\t"
        "pushw %%cs\n\tpopw %%ds\n\t"
        "pushw %%cs\n\tpopw %%es\n\t"
        "popal"
        : : "r"(seg), "r"(off), "m"(aspi_entry) : "memory", "cc");
}

static int aspi_open(void) {
    static const char nm[] = "SCSIMGR$";
    struct R r;
    u32 h;
    aspi_ok = 0;
    r.a = 0x3D00; r.b = 0; r.c = 0; r.d = (u32)nm;
    if (dos(&r)) return 0;
    h = r.a & 0xFFFF;
    r.a = 0x4402; r.b = h; r.c = 4; r.d = (u32)&aspi_entry;   /* IOCTL read: far entry ptr */
    if (dos(&r)) aspi_entry.seg = aspi_entry.off = 0;
    r.a = 0x3E00; r.b = h; dos(&r);
    aspi_ok = (aspi_entry.seg | aspi_entry.off) != 0;
    return aspi_ok;
}

/* 0 = good, 1 = CHECK CONDITION, -1 = error */
static int aspi_raw(const Dev *d, const u8 *cdb, int n, u8 *buf, int len, int dir) {
    SrbExec s;
    u32 t0;
    memset(&s, 0, sizeof s);
    s.cmd = 2; s.ha = d->ha;
    s.flags = dir == DIR_IN ? 0x08 : dir == DIR_OUT ? 0x10 : 0x18;
    s.target = d->tgt; s.lun = d->lun;
    s.buflen = len; s.bufoff = (u16)(u32)buf; s.bufseg = get_cs();
    s.senselen = 0;                       /* we issue REQUEST SENSE ourselves */
    s.cdblen = n;
    memcpy(s.cdb, cdb, n);
    aspi_call(&s);
    t0 = ticks();
    while (*(volatile u8 *)&s.status == 0) if (ticks() - t0 > 900) return -1;
    if (s.status == 1) return 0;
    if (s.hastat == 0 && s.targstat == 2) return 1;
    return -1;
}

/* -------------------------------------------------------- transport glue */
static int raw_exec(const Dev *d, const u8 *cdb, int n, void *buf, int len, int dir) {
    return d->kind == K_ATAPI ? atapi_raw(d, cdb, n, (u8 *)buf, len)
                              : aspi_raw(d, cdb, n, (u8 *)buf, len, dir);
}

/* 0 = good, 1 = CHECK CONDITION (g_sense filled), -1 = transport error */
static int mmc_exec(const u8 *cdb, int n, void *buf, int len, int dir) {
    int r;
    memset(g_sense, 0, sizeof g_sense);
    if (!cur) { pf("No drive open. Use: list, then open <n>\n"); return -1; }
    r = raw_exec(cur, cdb, n, buf, len, dir);
    if (r == 1) {
        static const u8 rs[6] = { 3, 0, 0, 0, 18, 0 };
        u8 sb[18];
        memset(sb, 0, sizeof sb);
        if (raw_exec(cur, rs, 6, sb, 18, DIR_IN) == 0) memcpy(g_sense, sb, 18);
    }
    return r;
}

/* ----------------------------------------------------------- text tables */
static const char *sense_key(int k) {
    static const char *n[] = { "NO SENSE", "RECOVERED ERROR", "NOT READY", "MEDIUM ERROR", "HARDWARE ERROR",
        "ILLEGAL REQUEST", "UNIT ATTENTION", "DATA PROTECT", "BLANK CHECK", "VENDOR", "COPY ABORTED",
        "ABORTED COMMAND", "EQUAL", "VOLUME OVERFLOW", "MISCOMPARE", "COMPLETED" };
    return n[k & 15];
}
static const char *asc_text(int asc, int ascq) {
    switch ((asc << 8) | ascq) {
    case 0x0000: return "No additional sense";
    case 0x0400: return "Logical unit not ready, cause not reportable";
    case 0x0401: return "Becoming ready";
    case 0x0402: return "Initializing command required";
    case 0x0404: return "Format in progress";
    case 0x2000: return "Invalid command operation code";
    case 0x2100: return "Logical block address out of range";
    case 0x2400: return "Invalid field in CDB";
    case 0x2600: return "Invalid field in parameter list";
    case 0x2800: return "Not ready to ready change, medium may have changed";
    case 0x2900: return "Power on / reset occurred";
    case 0x3000: return "Incompatible medium installed";
    case 0x3002: return "Cannot read medium - incompatible format";
    case 0x3A00: return "Medium not present";
    case 0x3A01: return "Medium not present - tray closed";
    case 0x3A02: return "Medium not present - tray open";
    case 0x5302: return "Medium removal prevented";
    case 0x6400: return "Illegal mode for this track";
    default: return "(see SCSI/MMC ASC/ASCQ tables)";
    }
}
static const char *profile_name(int p) {
    switch (p) {
    case 0x00: return "No current profile"; case 0x01: return "Non-removable disk";
    case 0x02: return "Removable disk";     case 0x08: return "CD-ROM";
    case 0x09: return "CD-R";               case 0x0A: return "CD-RW";
    case 0x10: return "DVD-ROM";            case 0x11: return "DVD-R (sequential)";
    case 0x12: return "DVD-RAM";            case 0x13: return "DVD-RW (restricted overwrite)";
    case 0x14: return "DVD-RW (sequential)";case 0x15: return "DVD-R DL (sequential)";
    case 0x16: return "DVD-R DL (jump)";    case 0x1A: return "DVD+RW";
    case 0x1B: return "DVD+R";              case 0x2A: return "DVD+RW DL";
    case 0x2B: return "DVD+R DL";           case 0x40: return "BD-ROM";
    case 0x41: return "BD-R (SRM)";         case 0x42: return "BD-R (RRM)";
    case 0x43: return "BD-RE";              case 0x50: return "HD DVD-ROM";
    case 0x51: return "HD DVD-R";           case 0x52: return "HD DVD-RAM";
    default: return "Other/unknown";
    }
}

static u32 be32(const u8 *p) { return ((u32)p[0] << 24) | ((u32)p[1] << 16) | ((u32)p[2] << 8) | p[3]; }
static u32 be16(const u8 *p) { return ((u32)p[0] << 8) | p[1]; }

static void print_sense(void) {
    int k = g_sense[2] & 15;
    pf("CHECK CONDITION: Key=%X (%s)  ASC/ASCQ=%02X/%02X  %s\n",
       k, sense_key(k), g_sense[12], g_sense[13], asc_text(g_sense[12], g_sense[13]));
}

/* run a CDB, report problems; returns 1 on success */
static int send(const u8 *cdb, int n, void *buf, int len, int dir) {
    int r = mmc_exec(cdb, n, buf, len, dir);
    if (r == 0) return 1;
    if (r == 1) print_sense();
    else if (cur) pf("Transport error (timeout or drive not responding).\n");
    return 0;
}

static void hexdump(const u8 *d, int n) {
    int i, j;
    for (i = 0; i < n; i += 16) {
        pf("%04X  ", i);
        for (j = 0; j < 16; j++) { if (i + j < n) pf("%02X ", d[i + j]); else pf("   "); }
        pf(" ");
        for (j = 0; j < 16 && i + j < n; j++) oc(d[i + j] >= 32 && d[i + j] < 127 ? d[i + j] : '.');
        oc('\n');
    }
}

static void trim_copy(char *dst, const u8 *src, int n) {
    int i;
    for (i = 0; i < n; i++) dst[i] = (src[i] >= 32 && src[i] < 127) ? src[i] : ' ';
    dst[n] = 0;
    while (n > 0 && dst[n - 1] == ' ') dst[--n] = 0;
}

/* ------------------------------------------------------------------ PCI */
static u32 pci_r(u32 b, u32 d, u32 f, u32 r) {
    outl(0xCF8, 0x80000000UL | (b << 16) | (d << 11) | (f << 8) | (r & 0xFC));
    return inl(0xCFC);
}
static int pci_present(void) {
    outl(0xCF8, 0x80000000UL);
    return inl(0xCF8) == 0x80000000UL;
}
static void add_chan(u16 base, u16 ctrl) {
    int i;
    for (i = 0; i < nchan; i++) if (chans[i].base == base) return;
    if (nchan < 12) { chans[nchan].base = base; chans[nchan].ctrl = ctrl; nchan++; }
}

/* collect native-mode IDE channels; optionally list storage controllers */
static void pci_scan(int show) {
    u32 b, d, f, nf;
    if (!pci_present()) { if (show) pf("No PCI bus found.\n"); return; }
    for (b = 0; b < 256; b++)
        for (d = 0; d < 32; d++) {
            nf = 1;
            for (f = 0; f < nf; f++) {
                u32 id = pci_r(b, d, f, 0), cl, bc, sc, pi;
                if ((id & 0xFFFF) == 0xFFFF) { if (f == 0) break; continue; }
                if (f == 0 && ((pci_r(b, d, 0, 0x0C) >> 16) & 0x80)) nf = 8;
                cl = pci_r(b, d, f, 8) >> 8;
                bc = (cl >> 16) & 0xFF; sc = (cl >> 8) & 0xFF; pi = cl & 0xFF;
                if (bc != 1) continue;
                if (sc == 1) {                              /* IDE */
                    if (pi & 1) {
                        u32 b0 = pci_r(b, d, f, 0x10), b1 = pci_r(b, d, f, 0x14);
                        if ((b0 & 1) && (b1 & 1)) add_chan((u16)(b0 & 0xFFFC), (u16)((b1 & 0xFFFC) + 2));
                    }
                    if (pi & 4) {
                        u32 b2 = pci_r(b, d, f, 0x18), b3 = pci_r(b, d, f, 0x1C);
                        if ((b2 & 1) && (b3 & 1)) add_chan((u16)(b2 & 0xFFFC), (u16)((b3 & 0xFFFC) + 2));
                    }
                }
                if (show) {
                    const char *kind =
                        sc == 0 ? "SCSI controller" :
                        sc == 1 ? "IDE controller (ATA/ATAPI, usable)" :
                        sc == 4 ? "RAID controller" :
                        (sc == 6 && pi == 1) ? "SATA AHCI controller (NOT usable by this tool)" :
                        sc == 6 ? "SATA controller" :
                        sc == 7 ? "SAS controller" : "storage controller";
                    pf("  %02X:%02X.%u  %04X:%04X  %s", b, d, f, id & 0xFFFF, id >> 16, kind);
                    if (sc == 1) pf("  [ch1 %s, ch2 %s]", (pi & 1) ? "native" : "legacy", (pi & 4) ? "native" : "legacy");
                    pf("\n");
                }
            }
        }
}

/* ----------------------------------------------------------- scan/open */
static void set_label(Dev *d, const char *pre, int a, char sep, int b) {
    int i = 0;
    while (*pre) d->label[i++] = *pre++;
    d->label[i++] = '0' + a;
    if (sep) { d->label[i++] = sep; d->label[i++] = '0' + b; }
    d->label[i] = 0;
}

static void scan_all(void) {
    int c, sl, ha, t;
    ndev = 0; cur = 0; nchan = 0;
    add_chan(0x1F0, 0x3F6); add_chan(0x170, 0x376);
    add_chan(0x1E8, 0x3E6); add_chan(0x168, 0x366);
    pci_scan(0);

    for (c = 0; c < nchan && ndev < 16; c++)
        for (sl = 0; sl < 2 && ndev < 16; sl++) {
            u16 id[256];
            Dev *d = &devs[ndev];
            u8 raw[40];
            int i;
            if (!ata_ident_packet(chans[c].base, chans[c].ctrl, sl, id)) continue;
            if ((id[0] & 0xC000) != 0x8000) continue;             /* not ATAPI */
            if (((id[0] >> 8) & 0x1F) != 5) continue;             /* not CD/DVD */
            for (i = 0; i < 20; i++) { raw[2 * i] = id[27 + i] >> 8; raw[2 * i + 1] = (u8)id[27 + i]; }
            memset(d, 0, sizeof *d);
            d->kind = K_ATAPI; d->slave = sl; d->base = chans[c].base; d->ctrl = chans[c].ctrl;
            d->pktsz = (id[0] & 3) == 1 ? 16 : 12;
            trim_copy(d->name, raw, 40);
            if (sl == 1 && ndev > 0 && devs[ndev - 1].kind == K_ATAPI && devs[ndev - 1].base == d->base) {
                int k = 0;
                while (devs[ndev - 1].name[k] == d->name[k] && d->name[k]) k++;
                if (d->name[k] == 0 && devs[ndev - 1].name[k] == 0) continue;   /* ghost slave */
            }
            set_label(d, "ata", c, 0, 0);
            { int e = slen(d->label); d->label[e] = sl ? 's' : 'm'; d->label[e + 1] = 0; }
            ndev++;
        }

    if (aspi_open()) {
        SrbInq q;
        u8 nha;
        memset(&q, 0, sizeof q);
        q.cmd = 0; q.ha = 0;
        aspi_call(&q);
        { u32 t0 = ticks(); while (*(volatile u8 *)&q.status == 0 && ticks() - t0 < 90) ; }
        nha = q.status == 1 ? q.count : 0;
        if (nha > 8) nha = 8;
        for (ha = 0; ha < nha; ha++) {
            SrbInq hq;
            u8 hostid;
            memset(&hq, 0, sizeof hq);
            hq.cmd = 0; hq.ha = ha;
            aspi_call(&hq);
            { u32 t0 = ticks(); while (*(volatile u8 *)&hq.status == 0 && ticks() - t0 < 90) ; }
            hostid = hq.status == 1 ? hq.scsiid : 7;
            for (t = 0; t < 8 && ndev < 16; t++) {
                SrbDev g;
                Dev *d = &devs[ndev];
                u8 inq[36];
                static const u8 icdb[6] = { 0x12, 0, 0, 0, 36, 0 };
                if (t == hostid) continue;
                memset(&g, 0, sizeof g);
                g.cmd = 1; g.ha = ha; g.target = t; g.lun = 0;
                aspi_call(&g);
                { u32 t0 = ticks(); while (*(volatile u8 *)&g.status == 0 && ticks() - t0 < 90) ; }
                if (g.status != 1 || g.devtype != 5) continue;
                memset(d, 0, sizeof *d);
                d->kind = K_ASPI; d->ha = ha; d->tgt = t; d->lun = 0;
                set_label(d, "aspi", ha, ':', t);
                memset(inq, 0, sizeof inq);
                if (aspi_raw(d, icdb, 6, inq, 36, DIR_IN) == 0) {
                    trim_copy(d->name, inq + 8, 24);
                } else { const char *u = "(ASPI CD/DVD device)"; int k = 0; while (u[k]) { d->name[k] = u[k]; k++; } }
                ndev++;
            }
        }
    }
}

static void cmd_list(void) {
    int i;
    scan_all();
    if (!ndev) {
        pf("No CD/DVD drives found.\n"
           "  - SATA drives must be in IDE/Compatible mode (not AHCI) in the BIOS, or\n"
           "  - load an ASPI driver (ASPI8DOS.SYS / USBASPI.SYS) for SCSI/USB drives.\n"
           "  Type 'pci' to see which storage controllers are present.\n");
        return;
    }
    pf("CD/DVD drives:\n");
    for (i = 0; i < ndev; i++)
        pf("  [%d] %-8s %s  %s\n", i, devs[i].label, devs[i].kind == K_ATAPI ? "ATAPI" : "ASPI ", devs[i].name);
    if (ndev == 1) { cur = &devs[0]; pf("Opened [0] %s (only drive found)\n", cur->label); }
}

static int parse_num(const char **sp, u32 *out, int base0) {
    const char *s = *sp;
    u32 v = 0;
    int base = base0, any = 0;
    while (*s == ' ' || *s == ',') s++;
    if (base0 == 10 && s[0] == '0' && (s[1] == 'x' || s[1] == 'X')) { base = 16; s += 2; }
    for (;;) {
        int dgt;
        char c = *s;
        if (c >= '0' && c <= '9') dgt = c - '0';
        else if (base == 16 && c >= 'a' && c <= 'f') dgt = c - 'a' + 10;
        else if (base == 16 && c >= 'A' && c <= 'F') dgt = c - 'A' + 10;
        else break;
        v = v * base + dgt; s++; any = 1;
    }
    if (!any) return 0;
    *out = v; *sp = s;
    return 1;
}

/* ------------------------------------------------------------- commands */
static void cmd_inquiry(void) {
    static const u8 c[6] = { 0x12, 0, 0, 0, 96, 0 };
    u8 *b = gbuf; char v[9], p[17], r[5];
    memset(b, 0, 96);
    if (!send(c, 6, b, 96, DIR_IN)) return;
    trim_copy(v, b + 8, 8); trim_copy(p, b + 16, 16); trim_copy(r, b + 32, 4);
    pf("Vendor   : %s\nProduct  : %s\nRevision : %s\n", v, p, r);
    pf("Type     : 0x%02X (%s)\nRemovable: %s\n", b[0] & 0x1F, (b[0] & 0x1F) == 5 ? "CD/DVD (MMC)" : "other",
       (b[1] & 0x80) ? "yes" : "no");
}
static void cmd_tur(void) {
    static const u8 c[6] = { 0 };
    if (send(c, 6, 0, 0, DIR_NONE)) pf("Unit is READY (medium present).\n");
}
static void cmd_sense(void) {
    static const u8 c[6] = { 3, 0, 0, 0, 18, 0 };
    u8 *b = gbuf;
    memset(b, 0, 18);
    if (send(c, 6, b, 18, DIR_IN)) { memcpy(g_sense, b, 18); print_sense(); }
}
static void cmd_capacity(void) {
    static const u8 c[10] = { 0x25 };
    u8 *b = gbuf; u32 last, bs, mb;
    memset(b, 0, 8);
    if (!send(c, 10, b, 8, DIR_IN)) return;
    last = be32(b); bs = be32(b + 4);
    mb = bs && (1048576UL % bs) == 0 ? (last + 1) / (1048576UL / bs) : 0;
    pf("Last LBA: %u\nBlock size: %u bytes\nCapacity: %u MiB (%u.%02u GiB)\n",
       last, bs, mb, mb / 1024, (mb % 1024) * 100 / 1024);
}
static void cmd_profile(void) {
    static const u8 c[10] = { 0x46, 0x02, 0, 0, 0, 0, 0, 0, 8, 0 };
    u8 *b = gbuf;
    memset(b, 0, 8);
    if (!send(c, 10, b, 8, DIR_IN)) return;
    pf("Current profile: 0x%04X  %s\n", be16(b + 6), profile_name(be16(b + 6)));
}
static void cmd_config(void) {
    static const u8 c[10] = { 0x46, 0, 0, 0, 0, 0, 0, 0x10, 0, 0 };
    u8 *b = gbuf; u32 len, off;
    memset(b, 0, 4096);
    if (!send(c, 10, b, 4096, DIR_IN)) return;
    len = be32(b) + 4; if (len > 4096) len = 4096;
    pf("Current profile: 0x%04X  %s\nProfiles / features:\n", be16(b + 6), profile_name(be16(b + 6)));
    off = 8;
    while (off + 4 <= len) {
        u32 fc = be16(b + off), alen = b[off + 3], i;
        if (fc == 0) {
            for (i = 0; i + 4 <= alen; i += 4) {
                u32 pr = be16(b + off + 4 + i);
                pf("  Profile 0x%04X %-30s %s\n", pr, profile_name(pr), (b[off + 6 + i] & 1) ? "[current]" : "");
            }
        } else pf("  Feature 0x%04X (%u bytes)%s\n", fc, alen, (b[off + 2] & 1) ? " [current]" : "");
        off += 4 + alen;
    }
}
static void cmd_toc(void) {
    static const u8 c[10] = { 0x43, 0, 0, 0, 0, 0, 1, 0x03, 0x24, 0 };
    u8 *b = gbuf; u32 len, o;
    memset(b, 0, 804);
    if (!send(c, 10, b, 804, DIR_IN)) return;
    len = be16(b) + 2; if (len > 804) len = 804;
    pf("First track: %u   Last track: %u\nTrack    Type   Start LBA\n", b[2], b[3]);
    for (o = 4; o + 8 <= len; o += 8) {
        if (b[o + 2] == 0xAA) pf("%-8s", "lead-out"); else pf("%-8u", b[o + 2]);
        pf(" %-6s %u\n", (b[o + 1] & 4) ? "data" : "audio", be32(b + o + 4));
    }
}
static void cmd_discinfo(void) {
    static const u8 c[10] = { 0x51, 0, 0, 0, 0, 0, 0, 0, 34, 0 };
    static const char *ds[] = { "empty", "incomplete", "finalized", "other" };
    static const char *ss[] = { "empty", "incomplete (appendable)", "complete (finalized)", "random access only" };
    u8 *b = gbuf;
    memset(b, 0, 34);
    if (!send(c, 10, b, 34, DIR_IN)) return;
    pf("Disc status   : %s\nLast session  : %s\nErasable      : %s\n", ds[b[2] & 3], ss[(b[2] >> 2) & 3],
       (b[2] & 0x10) ? "yes" : "no");
    pf("First track   : %u\nSessions      : %u\n", b[3], b[4] | (b[9] << 8));
}
static void cmd_startstop(int loej, int start, const char *msg) {
    u8 c[6]; c[0] = 0x1B; c[1] = c[2] = c[3] = 0; c[4] = (loej << 1) | start; c[5] = 0;
    if (send(c, 6, 0, 0, DIR_NONE)) pf("%s\n", msg);
}
static void cmd_lock(int lock) {
    u8 c[6]; c[0] = 0x1E; c[1] = c[2] = c[3] = 0; c[4] = lock; c[5] = 0;
    if (send(c, 6, 0, 0, DIR_NONE)) pf(lock ? "Medium removal PREVENTED (locked).\n" : "Medium removal ALLOWED (unlocked).\n");
}
static void cmd_read(const char *a) {
    u32 lba, cnt = 1;
    u8 c[10];
    if (!parse_num(&a, &lba, 10)) { pf("Usage: read <lba> [count 1-4]\n"); return; }
    parse_num(&a, &cnt, 10);
    if (cnt < 1) cnt = 1;
    if (cnt > 4) cnt = 4;
    c[0] = 0x28; c[1] = 0; c[2] = lba >> 24; c[3] = lba >> 16; c[4] = lba >> 8; c[5] = lba;
    c[6] = 0; c[7] = 0; c[8] = cnt; c[9] = 0;
    memset(gbuf, 0, 2048 * cnt);
    if (!send(c, 10, gbuf, 2048 * cnt, DIR_IN)) return;
    pf("Read %u sector(s) at LBA %u (first 256 bytes):\n", cnt, lba);
    hexdump(gbuf, 256);
}
static void cmd_speed(const char *a) {
    u32 kb;
    u8 c[12];
    if (!parse_num(&a, &kb, 10)) { pf("Usage: speed <kB/s>   (65535 = max)\n"); return; }
    memset(c, 0, 12);
    c[0] = 0xBB; c[2] = kb >> 8; c[3] = kb; c[4] = 0xFF; c[5] = 0xFF;
    if (send(c, 12, 0, 0, DIR_NONE)) pf("Speed set (%u kB/s).\n", kb);
}
static void cmd_raw(const char *a) {
    u8 c[16];
    int n = 0;
    u32 inlen = 0, v;
    for (;;) {
        while (*a == ' ' || *a == ',') a++;
        if (!*a) break;
        if (lc(a[0]) == 'i' && lc(a[1]) == 'n' && (a[2] == ' ' || a[2] == 0)) {
            a += 2;
            parse_num(&a, &inlen, 10);
            break;
        }
        if (!parse_num(&a, &v, 16) || n >= 16) { n = 0; break; }
        c[n++] = (u8)v;
    }
    if (n < 6) { pf("Need a 6-16 byte CDB (hex), e.g. raw 12 00 00 00 24 00 in 36\n"); return; }
    if (inlen > GBUF) inlen = GBUF;
    memset(gbuf, 0, inlen);
    if (send(c, n, gbuf, inlen, inlen ? DIR_IN : DIR_NONE)) {
        pf("OK\n");
        if (inlen) hexdump(gbuf, inlen > 512 ? 512 : inlen);
    }
}

static void cmd_open(const char *a) {
    u32 n;
    if (!ndev) scan_all();
    if (!parse_num(&a, &n, 10) || n >= (u32)ndev) { pf("Usage: open <n>   (run 'list' first)\n"); return; }
    cur = &devs[n];
    pf("Opened [%u] %s  %s\n", n, cur->label, cur->name);
}

static void help(void) {
    pf("Commands:\n"
       "  list                 scan + list CD/DVD drives (ATAPI and ASPI)\n"
       "  open <n>             open drive n\n"
       "  close                close current drive\n"
       "  pci                  list PCI storage controllers (IDE / SATA / SCSI)\n"
       "  inquiry              vendor / product / revision\n"
       "  tur                  TEST UNIT READY\n"
       "  sense                REQUEST SENSE\n"
       "  capacity             READ CAPACITY\n"
       "  profile              current media profile\n"
       "  config               GET CONFIGURATION\n"
       "  toc                  READ TOC\n"
       "  discinfo             READ DISC INFORMATION\n"
       "  read <lba> [n]       READ(10), hexdump first 256 bytes\n"
       "  eject | load         open / close tray\n"
       "  stop | start         spin down / up\n"
       "  lock | unlock        prevent / allow removal\n"
       "  speed <kB/s>         SET CD SPEED (65535 = max)\n"
       "  raw <cdb> [in N]     e.g. raw 12 00 00 00 24 00 in 36\n"
       "  cls | clear          clear the screen\n"
       "  help | quit\n");
}

static int dispatch(char *line) {
    char *cmd = line, *rest;
    while (*cmd == ' ' || *cmd == '\t') cmd++;
    if (!*cmd) return 0;
    rest = cmd;
    while (*rest && *rest != ' ' && *rest != '\t') rest++;
    if (*rest) *rest++ = 0;
    while (*rest == ' ' || *rest == '\t') rest++;

    if (ieq(cmd, "quit") || ieq(cmd, "exit") || ieq(cmd, "q")) return 1;
    else if (ieq(cmd, "help") || ieq(cmd, "?")) help();
    else if (ieq(cmd, "cls") || ieq(cmd, "clear")) cls();
    else if (ieq(cmd, "list")) cmd_list();
    else if (ieq(cmd, "open")) cmd_open(rest);
    else if (ieq(cmd, "close")) { cur = 0; pf("Closed.\n"); }
    else if (ieq(cmd, "pci")) { pf("PCI storage controllers:\n"); nchan = 0; pci_scan(1); }
    else if (ieq(cmd, "inquiry")) cmd_inquiry();
    else if (ieq(cmd, "tur")) cmd_tur();
    else if (ieq(cmd, "sense")) cmd_sense();
    else if (ieq(cmd, "capacity")) cmd_capacity();
    else if (ieq(cmd, "profile")) cmd_profile();
    else if (ieq(cmd, "config")) cmd_config();
    else if (ieq(cmd, "toc")) cmd_toc();
    else if (ieq(cmd, "discinfo")) cmd_discinfo();
    else if (ieq(cmd, "read")) cmd_read(rest);
    else if (ieq(cmd, "eject")) cmd_startstop(1, 0, "Tray ejected.");
    else if (ieq(cmd, "load")) cmd_startstop(1, 1, "Tray loading.");
    else if (ieq(cmd, "stop")) cmd_startstop(0, 0, "Spindle stopped.");
    else if (ieq(cmd, "start")) cmd_startstop(0, 1, "Spindle started.");
    else if (ieq(cmd, "lock")) cmd_lock(1);
    else if (ieq(cmd, "unlock")) cmd_lock(0);
    else if (ieq(cmd, "speed")) cmd_speed(rest);
    else if (ieq(cmd, "raw")) cmd_raw(rest);
    else pf("Unknown command '%s'. Type 'help'.\n", cmd);
    return 0;
}

int main(void) {
    char line[128];
    pf("MMC command prompt for CD/DVD drives (DOS)  -  type 'help'\n");
    pf("Scanning ATAPI/SATA(IDE) and ASPI drives...\n");
    cmd_list();
    for (;;) {
        pf("mmc%s%s> ", cur ? ":" : "", cur ? cur->label : "");
        if (readline(line, sizeof line) < 0) break;
        if (dispatch(line)) break;
    }
    { int i; for (i = 0; i < nchan; i++) outb(chans[i].ctrl, 0x00); }   /* re-enable IDE interrupts */
    oflush();
    return 0;
}
