/* gmon - how much of the machine is in use (ring 3)
 *
 * Twice a second it asks the kernel for its figures (sys_sysinfo) and
 * shows them: a capsule filled as far as the memory is used, the
 * numbers behind it, how long the machine has been up - and a strip of
 * the last minute, because "how much" means little without "and is it
 * growing".
 *
 * Drawn the way the desktop draws, in the theme's colours, asked for
 * every time so that a switch of the theme is followed at once.
 *
 * Under the Weave style it is the design's Monitor
 * (docs/weave/canvas/MonitorW.dc.html): four cards - the cores, the
 * memory, the disk, the network - each with its figure and a line of
 * the last minute, and under them the programs, what each takes of
 * the processor and the memory, what goes through its sockets, its
 * threads, and a way to end it. The figures are the kernel's
 * (SYS64_MACHSTAT, SYS64_PROCSTAT): ticks each core had work in, ticks
 * each thread was found running on, the pages of each program's
 * space. The other styles keep the small gauge above.
 */

#include "udraw.h"
#include "ubytes.h"

#define W 220                 /* the content */
#define H 132
#define PAD 12
#define HIST 60               /* half-second samples: the last thirty seconds */

/* Weave: the design's window, or a smaller one on a smaller screen */
#define WV_W 1240
#define WV_H 720
#define WV_W1 940
#define WV_H1 600
#define WV_PAD 18
#define WV_SEG_Y 10           /* Programs, Cores, Disks, Network */
#define WV_SEG_H 32
#define WV_SEG_PX 12
#define WV_SEG_IN 12          /* a tab's padding at each side */
#define WV_CARDS_Y 54
#define WV_CARD_H 136
#define WV_GAP 14
#define WV_CARD_IN 16         /* a card's padding */
#define WV_NAME_PX 12         /* CORES, MEMORY .. */
#define WV_NAME_BASE 30       /* from the card's top */
#define WV_VALUE_PX 20
#define WV_VALUE_BASE 32
#define WV_LINE_Y 44          /* the last minute's line, 54 tall */
#define WV_LINE_H 54
#define WV_SUB_PX 12
#define WV_SUB_BASE 120
#define WV_HEAD_H 34          /* the list's heading */
#define WV_HEAD_PX 11
#define WV_ROW_H 40
#define WV_ROW_PX 13
#define WV_TILE 22            /* a program's tile */
#define WV_COL_GAP 12
#define WV_CPU_W 90
#define WV_MEM_W 100
#define WV_NET_W 90
#define WV_TH_W 80
#define WV_END_W 120
#define WV_BTN_H 28
#define WV_BTN_PX 12
#define WV_HIST 60            /* a sample a second: the last minute */
#define DISK_FLOOR 1048576    /* the least a disk line is scaled to, B/s */
#define NET_FLOOR 65536       /* and a network one */
#define WV_MAXP 48
#define WV_MAXT 512

typedef struct sysinfo64 info_t;

static int history[HIST];     /* percent used, oldest first */
static int samples;

/* A number with a thin space every three digits: 130 560 reads, 130560
   has to be counted */
static void num(char *d, uint32_t v)
{
    char tmp[16];
    int n = 0, k = 0;
    do {
        if (k && k % 3 == 0)
            tmp[n++] = ' ';
        tmp[n++] = (char)('0' + v % 10);
        v /= 10;
        k++;
    } while (v);
    int j = 0;
    while (n)
        d[j++] = tmp[--n];
    d[j] = '\0';
}

static void cat(char *d, const char *s)
{
    while (*d)
        d++;
    while (*s)
        *d++ = *s++;
    *d = '\0';
}

static void row(int w, const struct ud_look *l, int y, const char *label,
                const char *value)
{
    int base = ud_baseline(y, 18, UD_PX);
    ud_text_l(w, PAD, base, label, l->dim, UD_SANS, UD_PX);
    ud_text_right(w, W - PAD, base, value, l->text, UD_SANS, UD_PX);
}

/* The small gauge, as it always was */
static void classic(int w)
{
    info_t si;
    sys_sysinfo(&si);
    struct ud_look l;
    ud_look(&l);

    int pct = si.ram_kib ? (int)(si.used_kib * 100 / si.ram_kib)
                         : 0;
    if (samples < HIST) {
        history[samples++] = pct;
    } else {
        for (int i = 1; i < HIST; i++)
            history[i - 1] = history[i];
        history[HIST - 1] = pct;
    }

    ud_fill(w, 0, 0, W, H, l.bg);

    /* The heading, and the share in the accent at the other end */
    char p[8];
    num(p, (uint32_t)pct);
    cat(p, "%");
    ud_text_l(w, PAD, ud_baseline(6, 18, 13), "Memory", l.text, UD_BOLD,
              13);
    ud_text_right(w, W - PAD, ud_baseline(6, 18, 13), p, l.accent,
                  UD_BOLD, 13);

    /* The capsule: the track, and as much of it filled as is used */
    int bw = W - 2 * PAD;
    int fill = si.ram_kib ? (int)(si.used_kib * (uint32_t)bw /
                                  si.ram_kib) : 0;
    if (fill < 8 && si.used_kib)
        fill = 8;
    ud_round(w, PAD, 30, bw, 8, 4, l.row);
    if (fill > 0)
        ud_round(w, PAD, 30, fill, 8, 4, l.accent);

    char v[32];
    format_bytes((uint64_t)si.used_kib * 1024, v, sizeof(v));
    row(w, &l, 44, "Used", v);
    format_bytes((uint64_t)si.ram_kib * 1024, v, sizeof(v));
    row(w, &l, 62, "Total", v);
    num(v, si.uptime_s);
    cat(v, " s");
    row(w, &l, 80, "Up for", v);

    /* The last half minute, as a line: flat is good news */
    int gy = 104, gh = 20;
    ud_round(w, PAD, gy, bw, gh, 4, l.field);
    for (int i = 1; i < samples; i++) {
        int x0 = PAD + 2 + (i - 1) * (bw - 4) / (HIST - 1);
        int x1 = PAD + 2 + i * (bw - 4) / (HIST - 1);
        int y0 = gy + gh - 3 - history[i - 1] * (gh - 6) / 100;
        int y1 = gy + gh - 3 - history[i] * (gh - 6) / 100;
        ud_line(w, x0, y0, x1, y1, 20, l.accent);
    }
}

/* --- Weave --------------------------------------------------------- */

static int cw, ch;
static int tab;               /* 0 Programs, 1 Cores, 2 Disks, 3 Network */
static const char *const tab_names[4] = {
    "Programs", "Cores", "Disks", "Network"
};
static int tab_x[5];          /* where each starts, and the last's end */
static int me;                /* this program: it does not end itself */

/* A program as the list shows it: its threads summed */
struct prog {
    int tgid;
    char name[16];
    int named;                /* by its first thread */
    uint64_t ticks, net, mem;
    int threads;
    uint32_t pct10;           /* tenths of a percent of the machine */
    uint64_t net_rate;        /* bytes a second */
};
static struct prog progs[WV_MAXP];
static int nprogs;
static struct { int tgid; uint64_t ticks, net; } prev[WV_MAXP];
static int nprev;
static int chosen = -1;       /* the tgid picked; -1: the heaviest */

/* Where each row's End it stands, for the click */
static struct { int tgid, y, x0, x1; } ends[WV_MAXP];
static int nends;
static int rows_y0;
static int rows_tgid[WV_MAXP];
static int nrows;

/* The machine, sample by sample */
static struct machstat last_m;
static uint64_t last_at;      /* sys_ticks() then */
static int have_last;
static int cores_pct, mem_pct;
static uint32_t cores_n, threads_n;
static uint64_t disk_rate, read_rate, write_rate, net_rate, rx_rate, tx_rate;
static uint64_t used_bytes, ram_bytes;
static char disk_kind[16], net_kind[24];

/* The last minute of each: percents, and rates scaled when drawn */
static int h_cores[WV_HIST], h_mem[WV_HIST];
static uint64_t h_disk[WV_HIST], h_net[WV_HIST];
static uint64_t h_read[WV_HIST], h_write[WV_HIST];
static uint64_t h_rx[WV_HIST], h_tx[WV_HIST];
static int h_core[MACHSTAT_CORES][WV_HIST];
static int h_n;

static void say(const char *a, const char *b)
{
    print("[monitor] ");
    print(a);
    print(b);
    print("\n");
}

static int s_eq(const char *a, const char *b)
{
    while (*a && *a == *b) {
        a++;
        b++;
    }
    return *a == *b;
}

static void s_copy(char *d, const char *s, int cap)
{
    int i = 0;
    for (; s[i] && i < cap - 1; i++)
        d[i] = s[i];
    d[i] = 0;
}

/* The names the desktop gives the programs it starts */
static const struct { const char *prog, *label; int dye; } known[] = {
    { "gclock", "Clock", UD_SAFFRON }, { "gfiles", "Files", UD_INDIGO },
    { "gmon", "Monitor", UD_COCHINEAL }, { "gterm", "Term", UD_INDIGO },
    { "gweb", "Web", UD_WOAD }, { "weft", "Weft", UD_WOAD },
    { "gsettings", "Settings", UD_INDIGO }, { "gedit", "Editor", UD_WELD },
    { "gtasks", "Tasks", UD_MADDER }, { "gmikser", "Mixer", UD_COCHINEAL },
    { "gcalc", "Calculator", UD_SAFFRON }, { "gcal", "Calendar", UD_MADDER },
    { "gpaint", "Paint", UD_COCHINEAL }, { "gcode", "Code", UD_WOAD },
    { "gusers", "Accounts", UD_WELD }, { "ggallery", "Gallery", UD_COCHINEAL },
    { "gcamera", "Camera", UD_WELD }, { "grecord", "Recorder", UD_MADDER },
    { "gswatch", "Swatch", UD_SAFFRON }, { "gfind", "Find", UD_INDIGO },
    { "gnotes", "Notes", UD_SAFFRON }, { "gmend", "Mend", UD_WELD },
    { "gskein", "Skein", UD_COCHINEAL }, { "gmedia", "Media", UD_COCHINEAL },
    { "gmarket", "Market", UD_COCHINEAL }, { "gformat", "Format", UD_INDIGO },
};
#define KNOWN_N ((int)(sizeof(known) / sizeof(known[0])))

static const char *label_of(const char *name, int *dye)
{
    for (int i = 0; i < KNOWN_N; i++)
        if (s_eq(known[i].prog, name)) {
            *dye = known[i].dye;
            return known[i].label;
        }
    uint32_t hsh = 0;
    for (const char *p = name; *p; p++)
        hsh = hsh * 31 + (uint8_t)*p;
    *dye = (int)(hsh % 6);
    return name;
}

static uint64_t since(uint64_t now, uint64_t then)
{
    return now >= then ? now - then : 0;
}

/* Bytes a second over 'ms' milliseconds */
static uint64_t per_s(uint64_t bytes, uint64_t ms)
{
    return ms ? bytes * 1000 / ms : 0;
}

static void push(int *h, int v)
{
    if (h_n < WV_HIST)
        h[h_n] = v;
    else {
        for (int i = 1; i < WV_HIST; i++)
            h[i - 1] = h[i];
        h[WV_HIST - 1] = v;
    }
}

static void push64(uint64_t *h, uint64_t v)
{
    if (h_n < WV_HIST)
        h[h_n] = v;
    else {
        for (int i = 1; i < WV_HIST; i++)
            h[i - 1] = h[i];
        h[WV_HIST - 1] = v;
    }
}

/* One sample a second: what each core had work in since the last, what
   each program had of that, and the rest's rates */
static void sample(void)
{
    struct machstat m;
    uint8_t *z = (uint8_t *)&m;
    for (unsigned i = 0; i < sizeof(m); i++)
        z[i] = 0;
    sys_machstat(&m);
    uint64_t now = sys_ticks();
    uint64_t ms = have_last ? since(now, last_at) * 10 : 0;

    uint64_t all = 0, busy = 0;
    cores_n = m.cores ? m.cores : 1;
    if (cores_n > MACHSTAT_CORES)
        cores_n = MACHSTAT_CORES;
    for (uint32_t c = 0; c < cores_n; c++) {
        uint64_t t = have_last ? since(m.ticks[c], last_m.ticks[c]) : 0;
        uint64_t b = have_last ? since(m.busy[c], last_m.busy[c]) : 0;
        all += t;
        busy += b;
        push(h_core[c], t ? (int)(b * 100 / t) : 0);
    }
    cores_pct = all ? (int)(busy * 100 / all) : 0;
    used_bytes = (uint64_t)m.used_kib * 1024;
    ram_bytes = (uint64_t)m.ram_kib * 1024;
    mem_pct = m.ram_kib ? (int)((uint64_t)m.used_kib * 100 / m.ram_kib) : 0;
    read_rate = have_last ? per_s(since(m.disk_read, last_m.disk_read), ms)
                          : 0;
    write_rate = have_last ? per_s(since(m.disk_written,
                                         last_m.disk_written), ms) : 0;
    rx_rate = have_last ? per_s(since(m.net_rx, last_m.net_rx), ms) : 0;
    tx_rate = have_last ? per_s(since(m.net_tx, last_m.net_tx), ms) : 0;
    disk_rate = read_rate + write_rate;
    net_rate = rx_rate + tx_rate;
    s_copy(disk_kind, m.disk, sizeof(disk_kind));
    s_copy(net_kind, m.net, sizeof(net_kind));

    /* the programs: the threads of each summed under its first's id */
    nprogs = 0;
    threads_n = 0;
    for (int i = 0; i < WV_MAXT; i++) {
        struct procstat st;
        if (sys_procstat(i, &st) < 0)
            break;
        if (st.state == 3 || st.core_idle)     /* a zombie, an idle task */
            continue;
        threads_n++;
        if (!st.ring3)
            continue;
        struct prog *p = 0;
        for (int k = 0; k < nprogs; k++)
            if (progs[k].tgid == st.tgid)
                p = &progs[k];
        if (!p) {
            if (nprogs >= WV_MAXP)
                continue;
            p = &progs[nprogs++];
            uint8_t *pz = (uint8_t *)p;
            for (unsigned b = 0; b < sizeof(*p); b++)
                pz[b] = 0;
            p->tgid = st.tgid;
        }
        if (!p->named || st.pid == st.tgid) {
            s_copy(p->name, st.name, sizeof(p->name));
            p->named = st.pid == st.tgid;
        }
        p->ticks += st.cpu_ticks;
        p->net += st.net_bytes;
        if (st.mem_bytes)
            p->mem = st.mem_bytes;
        p->threads++;
    }
    for (int k = 0; k < nprogs; k++) {
        struct prog *p = &progs[k];
        for (int j = 0; j < nprev; j++)
            if (prev[j].tgid == p->tgid && have_last) {
                uint64_t dt = since(p->ticks, prev[j].ticks);
                p->pct10 = all ? (uint32_t)(dt * 1000 / all) : 0;
                if (p->pct10 > 1000)
                    p->pct10 = 1000;
                p->net_rate = per_s(since(p->net, prev[j].net), ms);
            }
    }
    nprev = nprogs;
    for (int k = 0; k < nprogs; k++) {
        prev[k].tgid = progs[k].tgid;
        prev[k].ticks = progs[k].ticks;
        prev[k].net = progs[k].net;
    }
    /* the heaviest first: what the processor goes to, then the memory */
    for (int a = 1; a < nprogs; a++)
        for (int b = a; b > 0; b--) {
            struct prog *x = &progs[b - 1], *y = &progs[b];
            int swap = y->pct10 > x->pct10 ||
                       (y->pct10 == x->pct10 && y->mem > x->mem);
            if (!swap)
                break;
            struct prog t;
            uint8_t *ts = (uint8_t *)&t, *xs = (uint8_t *)x,
                    *ys = (uint8_t *)y;
            for (unsigned i = 0; i < sizeof(t); i++)
                ts[i] = xs[i];
            for (unsigned i = 0; i < sizeof(t); i++)
                xs[i] = ys[i];
            for (unsigned i = 0; i < sizeof(t); i++)
                ys[i] = ts[i];
        }

    push(h_cores, cores_pct);
    push(h_mem, mem_pct);
    push64(h_disk, disk_rate);
    push64(h_net, net_rate);
    push64(h_read, read_rate);
    push64(h_write, write_rate);
    push64(h_rx, rx_rate);
    push64(h_tx, tx_rate);
    if (h_n < WV_HIST)
        h_n++;

    uint8_t *lm = (uint8_t *)&last_m;
    for (unsigned i = 0; i < sizeof(m); i++)
        lm[i] = z[i];
    last_at = now;
    have_last = 1;
}

/* --- drawing -- */

static uint32_t mixc(uint32_t a, uint32_t b, int t)
{
    uint32_t r = (((a >> 16) & 255) * (uint32_t)t +
                  ((b >> 16) & 255) * (uint32_t)(255 - t)) / 255;
    uint32_t g = (((a >> 8) & 255) * (uint32_t)t +
                  ((b >> 8) & 255) * (uint32_t)(255 - t)) / 255;
    uint32_t bl = ((a & 255) * (uint32_t)t + (b & 255) * (uint32_t)(255 - t))
                  / 255;
    return (r << 16) | (g << 8) | bl;
}

/* "38 %" */
static void pct_text(char *d, uint32_t tenths)
{
    d[0] = 0;
    num(d, (tenths + 5) / 10);
    cat(d, " %");
}

static void rate_text(char *d, uint64_t r)
{
    if (!r) {
        d[0] = '0';
        d[1] = 0;
        return;
    }
    format_bytes(r, d, 24);
    cat(d, "/s");
}

/* Capitals a step apart, as the design sets its small headings */
static void caps(int w, int x, int y, const char *s, uint32_t c, int px)
{
    char one[2] = { 0, 0 };
    for (const char *p = s; *p; p++) {
        one[0] = *p;
        ud_text(w, x, y, one, c, UD_BOLD, px);
        x += ud_width(one, UD_BOLD, px) + 1;
    }
}

static void dashes(int w, int x, int y, int len, uint32_t c)
{
    for (int i = 0; i < len; i += 6)
        ud_fill(w, x + i, y, len - i < 2 ? len - i : 2, 1, c);
}

/* A line of the last minute, 0..100 of its band */
static void spark(int w, int x, int y, int bw, int bh, const int *h, int n,
                  uint32_t c, uint32_t mid)
{
    dashes(w, x, y + bh / 2, bw, mid);
    for (int i = 1; i < n; i++) {
        int x0 = x + (i - 1) * bw / (WV_HIST - 1);
        int x1 = x + i * bw / (WV_HIST - 1);
        int y0 = y + bh - 3 - h[i - 1] * (bh - 6) / 100;
        int y1 = y + bh - 3 - h[i] * (bh - 6) / 100;
        ud_line(w, x0, y0, x1, y1, 40, c);
    }
}

/* Rates as a line: scaled to the most the minute has seen, but never
 * to less than floor, or a few kilobytes of the desktop's own reading
 * would fill the band as if the disk were busy. */
static void spark64(int w, int x, int y, int bw, int bh, const uint64_t *h,
                    int n, uint64_t floor, uint32_t c, uint32_t mid)
{
    uint64_t most = floor ? floor : 1;
    for (int i = 0; i < n; i++)
        if (h[i] > most)
            most = h[i];
    int v[WV_HIST];
    for (int i = 0; i < n; i++)
        v[i] = (int)(h[i] * 100 / most);
    spark(w, x, y, bw, bh, v, n, c, mid);
}

struct ink {
    uint32_t bg, card, table, line, row_line, text, soft, dim, head;
};

static void ink_of(const struct ud_look *l, struct ink *k)
{
    k->bg = l->dark ? 0x16181E : 0xF3F0E9;
    k->card = l->dark ? 0x1F2229 : 0xFCFBF8;
    k->table = l->dark ? 0x1A1C23 : 0xFBFAF6;
    k->line = l->dark ? 0x2E323D : 0xE3DDD1;
    k->row_line = l->dark ? 0x22252E : 0xECE7DD;
    k->text = l->text;
    k->soft = l->dark ? 0xC9CDD8 : 0x3A3833;
    k->dim = l->dark ? 0x9AA0AE : 0x6E6A62;
    k->head = l->dark ? 0x8A90A0 : 0x7A756C;
}

static void draw_tabs(int w, const struct ud_look *l, const struct ink *k)
{
    int x = WV_PAD, y = WV_SEG_Y;
    int total = 6;
    for (int i = 0; i < 4; i++)
        total += ud_width(tab_names[i], UD_BOLD, WV_SEG_PX) + 2 * WV_SEG_IN
                 + (i ? 2 : 0);
    ud_round(w, x, y, total, WV_SEG_H, 9, k->line);
    ud_round(w, x + 1, y + 1, total - 2, WV_SEG_H - 2, 8,
             l->dark ? 0x17191F : 0xEFEBE3);
    int tx = x + 3;
    for (int i = 0; i < 4; i++) {
        int tw = ud_width(tab_names[i], UD_BOLD, WV_SEG_PX) + 2 * WV_SEG_IN;
        tab_x[i] = tx;
        if (i == tab) {
            ud_round(w, tx, y + 3, tw, WV_SEG_H - 6, 6,
                     l->dark ? 0x2A2D36 : 0xFFFFFF);
            ud_fill(w, tx + 4, y + WV_SEG_H - 5, tw - 8, 2, l->accent);
        }
        ud_text(w, tx + WV_SEG_IN, ud_baseline(y + 3, WV_SEG_H - 6,
                                               WV_SEG_PX),
                tab_names[i], i == tab ? (l->dark ? 0xFFFFFF : k->text)
                                       : k->dim, UD_BOLD, WV_SEG_PX);
        tx += tw + 2;
    }
    tab_x[4] = tx;
}

static void card(int w, const struct ink *k, int x, int y, int cwid,
                 const char *name, const char *value, uint32_t dye,
                 const char *sub)
{
    ud_round(w, x, y, cwid, WV_CARD_H, 12, k->line);
    ud_round(w, x + 1, y + 1, cwid - 2, WV_CARD_H - 2, 11, k->card);
    caps(w, x + WV_CARD_IN, y + WV_NAME_BASE, name, k->dim, WV_NAME_PX);
    ud_text_right(w, x + cwid - WV_CARD_IN, y + WV_VALUE_BASE, value, dye,
                  UD_MONO, WV_VALUE_PX);
    ud_text(w, x + WV_CARD_IN, y + WV_SUB_BASE, sub, k->dim, UD_SANS,
            WV_SUB_PX);
}

static void tile(int w, int x, int y, const char *label, uint32_t dye)
{
    ud_round(w, x, y, WV_TILE, WV_TILE, 6, dye);
    char one[2] = { label[0], 0 };
    if (one[0] >= 'a' && one[0] <= 'z')
        one[0] = (char)(one[0] - 32);
    ud_text_mid(w, x, y, WV_TILE, WV_TILE, one, 0xFFFFFF, UD_BOLD, 12);
}

/* The columns, from the right: End it, Threads, Network, Memory, CPU */
static int col_end(int x1) { return x1 - WV_END_W; }
static int col_th(int x1) { return col_end(x1) - WV_COL_GAP - WV_TH_W; }
static int col_net(int x1) { return col_th(x1) - WV_COL_GAP - WV_NET_W; }
static int col_mem(int x1) { return col_net(x1) - WV_COL_GAP - WV_MEM_W; }
static int col_cpu(int x1) { return col_mem(x1) - WV_COL_GAP - WV_CPU_W; }

static void head_right(int w, int x_end, int y, const char *s, uint32_t c)
{
    int tw = 0;
    char one[2] = { 0, 0 };
    for (const char *p = s; *p; p++) {
        one[0] = *p;
        tw += ud_width(one, UD_BOLD, WV_HEAD_PX) + 1;
    }
    caps(w, x_end - tw + 1, y, s, c, WV_HEAD_PX);
}

static void draw_programs(int w, const struct ud_look *l,
                          const struct ink *k, int x0, int y0, int x1,
                          int y1)
{
    int hb = ud_baseline(y0, WV_HEAD_H, WV_HEAD_PX);
    int px0 = x0 + 16, px1 = x1 - 16;
    caps(w, px0, hb, "PROGRAM", k->head, WV_HEAD_PX);
    head_right(w, col_cpu(px1) + WV_CPU_W, hb, "CPU", k->head);
    head_right(w, col_mem(px1) + WV_MEM_W, hb, "MEMORY", k->head);
    head_right(w, col_net(px1) + WV_NET_W, hb, "NETWORK", k->head);
    head_right(w, col_th(px1) + WV_TH_W, hb, "THREADS", k->head);
    head_right(w, px1, hb, "", k->head);
    dashes(w, x0, y0 + WV_HEAD_H - 1, x1 - x0, k->line);

    int pick = chosen;
    int there = 0;
    for (int i = 0; i < nprogs; i++)
        if (progs[i].tgid == pick)
            there = 1;
    if (!there)
        pick = nprogs ? progs[0].tgid : -1;

    nends = 0;
    nrows = 0;
    rows_y0 = y0 + WV_HEAD_H;
    int y = rows_y0;
    for (int i = 0; i < nprogs && y + WV_ROW_H <= y1; i++, y += WV_ROW_H) {
        const struct prog *p = &progs[i];
        int on = p->tgid == pick;
        rows_tgid[nrows++] = p->tgid;
        if (on)
            ud_fill(w, x0 + 1, y, x1 - x0 - 2, WV_ROW_H,
                    mixc(l->accent, k->table, 31));
        int dye;
        const char *label = label_of(p->name, &dye);
        tile(w, px0, y + (WV_ROW_H - WV_TILE) / 2, label, l->dye[dye]);
        int b = ud_baseline(y, WV_ROW_H, WV_ROW_PX);
        ud_text(w, px0 + WV_TILE + 10, b, label, k->text,
                on ? UD_BOLD : UD_SANS, WV_ROW_PX);
        char v[32];
        pct_text(v, p->pct10);
        ud_text_right(w, col_cpu(px1) + WV_CPU_W, b, v,
                      on ? l->dye[UD_SAFFRON] : k->soft, UD_MONO, WV_ROW_PX);
        format_bytes(p->mem, v, sizeof(v));
        ud_text_right(w, col_mem(px1) + WV_MEM_W, b, v, k->soft, UD_MONO,
                      WV_ROW_PX);
        rate_text(v, p->net_rate);
        ud_text_right(w, col_net(px1) + WV_NET_W, b, v, k->dim, UD_MONO,
                      WV_ROW_PX);
        v[0] = 0;
        num(v, (uint32_t)p->threads);
        ud_text_right(w, col_th(px1) + WV_TH_W, b, v, k->dim, UD_MONO,
                      WV_ROW_PX);
        /* End it - not for Monitor itself */
        const char *e = "End it";
        int bw = ud_width(e, UD_BOLD, WV_BTN_PX) + 20;
        int bx = px1 - bw, by = y + (WV_ROW_H - WV_BTN_H) / 2;
        int mine = p->tgid == me;
        uint32_t edge = on ? mixc(l->dye[UD_MADDER], k->table, 128) : k->line;
        uint32_t fg = on ? (l->dark ? 0xFF8A8D : l->dye[UD_MADDER]) : k->dim;
        if (!on)
            fg = mixc(fg, k->table, 153);
        if (!mine) {
            ud_round(w, bx, by, bw, WV_BTN_H, 7, edge);
            ud_round(w, bx + 1, by + 1, bw - 2, WV_BTN_H - 2, 6,
                     on ? mixc(l->accent, k->table, 31) : k->table);
            ud_text_mid(w, bx, by, bw, WV_BTN_H, e, fg, UD_BOLD, WV_BTN_PX);
            ends[nends].tgid = p->tgid;
            ends[nends].y = y;
            ends[nends].x0 = bx;
            ends[nends].x1 = bx + bw;
            nends++;
        }
        dashes(w, x0, y + WV_ROW_H - 1, x1 - x0, k->row_line);
    }
}

/* A row of a figure and its minute, for Cores, Disks and Network */
static void line_row(int w, const struct ud_look *l, const struct ink *k,
                     int x0, int x1, int y, const char *label, uint32_t dye,
                     const char *value, const int *h, const uint64_t *h64,
                     uint64_t floor)
{
    int px0 = x0 + 16, px1 = x1 - 16;
    tile(w, px0, y + (WV_ROW_H - WV_TILE) / 2, label, dye);
    int b = ud_baseline(y, WV_ROW_H, WV_ROW_PX);
    ud_text(w, px0 + WV_TILE + 10, b, label, k->text, UD_SANS, WV_ROW_PX);
    int vx = px0 + 220;
    ud_text_right(w, vx, b, value, dye, UD_MONO, WV_ROW_PX);
    int sx = vx + 30;
    if (h)
        spark(w, sx, y + 6, px1 - sx, WV_ROW_H - 12, h, h_n, dye, k->line);
    else
        spark64(w, sx, y + 6, px1 - sx, WV_ROW_H - 12, h64, h_n, floor,
                dye, k->line);
    dashes(w, x0, y + WV_ROW_H - 1, x1 - x0, k->row_line);
    (void)l;
}

static void draw_lines_tab(int w, const struct ud_look *l,
                           const struct ink *k, int x0, int y0, int x1,
                           int y1)
{
    int hb = ud_baseline(y0, WV_HEAD_H, WV_HEAD_PX);
    const char *what = tab == 1 ? "CORE" : tab == 2 ? "DISK" : "NETWORK";
    caps(w, x0 + 16, hb, what, k->head, WV_HEAD_PX);
    head_right(w, x0 + 16 + 220, hb, tab == 1 ? "BUSY" : "A SECOND", k->head);
    caps(w, x0 + 16 + 250, hb, "THE LAST MINUTE", k->head, WV_HEAD_PX);
    dashes(w, x0, y0 + WV_HEAD_H - 1, x1 - x0, k->line);
    int y = y0 + WV_HEAD_H;
    char v[32], name[24];
    nrows = 0;
    nends = 0;
    if (tab == 1) {
        for (uint32_t c = 0; c < cores_n && y + WV_ROW_H <= y1;
             c++, y += WV_ROW_H) {
            s_copy(name, "Core ", sizeof(name));
            char n[8];
            n[0] = 0;
            num(n, c);
            cat(name, n);
            int last = h_n ? h_core[c][h_n - 1] : 0;
            v[0] = 0;
            num(v, (uint32_t)last);
            cat(v, " %");
            line_row(w, l, k, x0, x1, y, name, l->dye[UD_INDIGO], v,
                     h_core[c], 0, 0);
        }
    } else if (tab == 2) {
        rate_text(v, read_rate);
        line_row(w, l, k, x0, x1, y, "Read", l->dye[UD_SAFFRON], v, 0,
                 h_read, DISK_FLOOR);
        y += WV_ROW_H;
        rate_text(v, write_rate);
        line_row(w, l, k, x0, x1, y, "Written", l->dye[UD_MADDER], v, 0,
                 h_write, DISK_FLOOR);
        y += WV_ROW_H;
        /* the system's file system: how full */
        uint64_t u[2] = { 0, 0 };
        if (sys_fs_usage(u) == 0 && y + WV_ROW_H <= y1) {
            char a[24], b2[24], line[80];
            format_bytes(u[0], a, sizeof(a));
            format_bytes(u[1], b2, sizeof(b2));
            s_copy(line, a, sizeof(line));
            cat(line, " used of ");
            cat(line, b2);
            cat(line, " \xC2\xB7 ");
            cat(line, disk_kind);
            int px0 = x0 + 16;
            tile(w, px0, y + (WV_ROW_H - WV_TILE) / 2, "System disk",
                 l->dye[UD_WELD]);
            int b = ud_baseline(y, WV_ROW_H, WV_ROW_PX);
            ud_text(w, px0 + WV_TILE + 10, b, "System disk", k->text,
                    UD_SANS, WV_ROW_PX);
            ud_text(w, px0 + 250, b, line, k->soft, UD_SANS, WV_ROW_PX);
            dashes(w, x0, y + WV_ROW_H - 1, x1 - x0, k->row_line);
        }
    } else {
        rate_text(v, rx_rate);
        line_row(w, l, k, x0, x1, y, "Received", l->dye[UD_WOAD], v, 0,
                 h_rx, NET_FLOOR);
        y += WV_ROW_H;
        rate_text(v, tx_rate);
        line_row(w, l, k, x0, x1, y, "Sent", l->dye[UD_INDIGO], v, 0, h_tx,
                 NET_FLOOR);
        y += WV_ROW_H;
        /* and who: the programs, by what went through their sockets */
        for (int i = 0; i < nprogs && y + WV_ROW_H <= y1; i++) {
            const struct prog *p = &progs[i];
            if (!p->net_rate)
                continue;
            int dye;
            const char *label = label_of(p->name, &dye);
            int px0 = x0 + 16;
            tile(w, px0, y + (WV_ROW_H - WV_TILE) / 2, label, l->dye[dye]);
            int b = ud_baseline(y, WV_ROW_H, WV_ROW_PX);
            ud_text(w, px0 + WV_TILE + 10, b, label, k->text, UD_SANS,
                    WV_ROW_PX);
            rate_text(v, p->net_rate);
            ud_text_right(w, px0 + 220, b, v, l->dye[dye], UD_MONO,
                          WV_ROW_PX);
            dashes(w, x0, y + WV_ROW_H - 1, x1 - x0, k->row_line);
            y += WV_ROW_H;
        }
    }
}

static void weave(int w)
{
    struct ud_look l;
    ud_look(&l);
    struct ink k;
    ink_of(&l, &k);
    ud_hold(w, 1);
    ud_fill(w, 0, 0, cw, ch, k.bg);
    draw_tabs(w, &l, &k);

    int cwid = (cw - 2 * WV_PAD - 3 * WV_GAP) / 4;
    int y = WV_CARDS_Y;
    char v[32], sub[96], a[24], b[24];

    pct_text(v, (uint32_t)cores_pct * 10);
    sub[0] = 0;
    num(sub, cores_n);
    cat(sub, cores_n == 1 ? " core \xC2\xB7 " : " cores \xC2\xB7 ");
    a[0] = 0;
    num(a, threads_n);
    cat(sub, a);
    cat(sub, " threads");
    int x = WV_PAD;
    card(w, &k, x, y, cwid, "Cores", v, l.dye[UD_INDIGO], sub);
    spark(w, x + WV_CARD_IN, y + WV_LINE_Y, cwid - 2 * WV_CARD_IN,
          WV_LINE_H, h_cores, h_n, l.dye[UD_INDIGO], k.line);

    x += cwid + WV_GAP;
    format_bytes(used_bytes, v, sizeof(v));
    format_bytes(ram_bytes, a, sizeof(a));
    s_copy(sub, "of ", sizeof(sub));
    cat(sub, a);
    card(w, &k, x, y, cwid, "Memory", v, l.dye[UD_COCHINEAL], sub);
    spark(w, x + WV_CARD_IN, y + WV_LINE_Y, cwid - 2 * WV_CARD_IN,
          WV_LINE_H, h_mem, h_n, l.dye[UD_COCHINEAL], k.line);

    x += cwid + WV_GAP;
    rate_text(v, disk_rate);
    s_copy(sub, disk_kind, sizeof(sub));
    if (disk_rate) {
        rate_text(a, read_rate);
        rate_text(b, write_rate);
        cat(sub, " \xC2\xB7 ");
        cat(sub, a);
        cat(sub, " read, ");
        cat(sub, b);
        cat(sub, " written");
    } else {
        cat(sub, " \xC2\xB7 quiet");
    }
    card(w, &k, x, y, cwid, "Disk", v, l.dye[UD_SAFFRON], sub);
    spark64(w, x + WV_CARD_IN, y + WV_LINE_Y, cwid - 2 * WV_CARD_IN,
            WV_LINE_H, h_disk, h_n, DISK_FLOOR, l.dye[UD_SAFFRON], k.line);

    x += cwid + WV_GAP;
    rate_text(v, net_rate);
    s_copy(sub, net_kind, sizeof(sub));
    /* who is talking: the two programs most of it goes through */
    int named = 0;
    int first = -1, second = -1;
    for (int i = 0; i < nprogs; i++) {
        if (!progs[i].net_rate)
            continue;
        if (first < 0 || progs[i].net_rate > progs[first].net_rate) {
            second = first;
            first = i;
        } else if (second < 0 || progs[i].net_rate > progs[second].net_rate) {
            second = i;
        }
    }
    int dye;
    if (first >= 0) {
        cat(sub, " \xC2\xB7 ");
        cat(sub, label_of(progs[first].name, &dye));
        named = 1;
    }
    if (second >= 0) {
        cat(sub, ", ");
        cat(sub, label_of(progs[second].name, &dye));
    }
    if (!named)
        cat(sub, " \xC2\xB7 quiet");
    card(w, &k, x, y, cwid, "Network", v, l.dye[UD_WOAD], sub);
    spark64(w, x + WV_CARD_IN, y + WV_LINE_Y, cwid - 2 * WV_CARD_IN,
            WV_LINE_H, h_net, h_n, NET_FLOOR, l.dye[UD_WOAD], k.line);

    /* the list under them */
    int ty = WV_CARDS_Y + WV_CARD_H + WV_GAP;
    int tx0 = WV_PAD, tx1 = cw - WV_PAD, ty1 = ch - WV_PAD;
    ud_round(w, tx0, ty, tx1 - tx0, ty1 - ty, 12, k.line);
    ud_round(w, tx0 + 1, ty + 1, tx1 - tx0 - 2, ty1 - ty - 2, 11, k.table);
    if (tab == 0)
        draw_programs(w, &l, &k, tx0, ty, tx1, ty1 - 2);
    else
        draw_lines_tab(w, &l, &k, tx0, ty, tx1, ty1 - 2);
    ud_hold(w, 0);
}

static const char *name_of_tgid(int tgid)
{
    int dye;
    for (int i = 0; i < nprogs; i++)
        if (progs[i].tgid == tgid)
            return label_of(progs[i].name, &dye);
    return "?";
}

static void weave_click(int x, int y)
{
    if (y >= WV_SEG_Y && y < WV_SEG_Y + WV_SEG_H) {
        for (int i = 0; i < 4; i++)
            if (x >= tab_x[i] && x < tab_x[i + 1] - 2 && tab != i) {
                tab = i;
                say("tab ", tab_names[i]);
            }
        return;
    }
    if (tab != 0)
        return;
    for (int i = 0; i < nends; i++)
        if (y >= ends[i].y && y < ends[i].y + WV_ROW_H &&
            x >= ends[i].x0 && x < ends[i].x1) {
            say("ended ", name_of_tgid(ends[i].tgid));
            sys_kill(ends[i].tgid, SIGKILL);
            return;
        }
    if (y >= rows_y0) {
        int r = (y - rows_y0) / WV_ROW_H;
        if (r >= 0 && r < nrows)
            chosen = rows_tgid[r];
    }
}

void _start(void)
{
    struct ud_look l0;
    ud_look(&l0);
    int w = -1;
    int wv = 0;
    if (l0.style == UD_STYLE_WEAVE) {
        static const int sz[2][2] = { { WV_W, WV_H }, { WV_W1, WV_H1 } };
        for (int i = 0; i < 2 && w < 0; i++) {
            w = (int)win_create(sz[i][0], sz[i][1], "Monitor");
            cw = sz[i][0];
            ch = sz[i][1];
        }
        wv = w >= 0;
    }
    if (w < 0)
        w = (int)win_create(W, H, "Monitor");
    if (w < 0)
        sys_exit(1);
    me = (int)sys_getpid();
    if (wv) {
        /* Plain digits for the serial line: num() groups thousands for
         * the eye, which a reader of the log would have to undo. */
        print("[monitor] weave ");
        print_dec((uint32_t)cw);
        print(" ");
        print_dec((uint32_t)ch);
        print("\n");
        sample();
    }

    uint64_t next = 0;
    for (;;) {
        ulocale_window_title(w, "Monitor", "Monitor");
        struct win_event ev;
        int again = 0;
        while (win_poll(w, &ev) == 1) {
            if (ev.type == WEV_CLOSE)
                sys_exit(0);
            if (wv && ev.type == WEV_CLICK) {
                weave_click(ev.x, ev.y);
                again = 1;
            }
            if (wv && ev.type == WEV_SIZE && ev.x > 0 && ev.y > 0) {
                cw = ev.x;
                ch = ev.y;
                again = 1;
            }
            if (ev.type == WEV_LOOK)
                again = 1;
        }

        if (!wv) {
            classic(w);
            sys_sleep(500);
            continue;
        }
        uint64_t now = sys_ticks();
        if (now >= next) {
            sample();
            next = now + 100;
            again = 1;
        }
        if (again)
            weave(w);
        sys_sleep(50);
    }
}
