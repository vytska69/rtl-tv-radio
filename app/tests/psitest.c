/* psitest – how much PSI/SI can be recovered from a damaged transport stream?
 *
 *   psitest capture.ts
 *
 * A: the current engine parser (dvbcore.c, unchanged): a section counts only if all its packets arrive intact in a row.
 * B: experimental "gap-aware cross-repetition" assembler: tables are broadcast again and again with identical bytes, so
 *    the pieces of a section that arrive intact in different repetitions are put at their byte positions (the continuity
 *    counter tells how many packets were lost in between) and merged until the CRC-32 of the whole section is correct.
 *    Only CRC-valid sections are used – nothing is guessed.
 * Prints when (stream seconds) PAT, each PMT, SDT and NIT were first recovered by each method.
 */
#include "../Core/dvbcore.c"

#define PPS 2000.0   /* raw packets per second in the capture, set from file size / duration */
static double pps = PPS;

/* ---------------- B: experimental assembler ---------------- */

typedef struct {
	int used; uint16_t pid; uint8_t tid, secnum, ver; uint16_t ext; int len;   /* len = full section length incl. 3-byte header */
	uint8_t buf[4100]; uint8_t have[4100]; int nhave;
	int done;
} sec_t;

#define MAXSEC 2048
static sec_t S[MAXSEC];
typedef struct { int active, known; int pos; int sidx; int lastcc; } pidst_t;
static pidst_t P[8192];
static int is_psi[8192];

static struct {
	double pat_t; int nprog; uint16_t prog[64], pmtpid[64];
	double pmt_t[64]; int pmt_es[64];
	int sdt_secs, nit_secs, sdt_names; double sdt_t, nit_t;
	char names[64][64];
} R;

static double tnow;

static void got_section(uint16_t pid, const uint8_t *s, int len)
{
	int tid = s[0], ext = (s[3] << 8) | s[4];
	if (pid == 0 && tid == 0) {
		if (R.pat_t < 0) {
			R.pat_t = tnow;
			for (int p = 8; p + 4 <= len - 4; p += 4) {
				int prog = (s[p] << 8) | s[p + 1], ppid = ((s[p + 2] & 0x1f) << 8) | s[p + 3];
				if (prog && R.nprog < 64) { R.prog[R.nprog] = (uint16_t)prog; R.pmtpid[R.nprog] = (uint16_t)ppid; R.pmt_t[R.nprog] = -1; is_psi[ppid] = 1; R.nprog++; }
			}
		}
	} else if (tid == 2) {
		for (int i = 0; i < R.nprog; i++) if (R.prog[i] == ext && R.pmt_t[i] < 0) {
			R.pmt_t[i] = tnow;
			int pil = ((s[10] & 0x0f) << 8) | s[11], n = 0;
			for (int p = 12 + pil; p + 5 <= len - 4; p += 5 + (((s[p + 3] & 0x0f) << 8) | s[p + 4])) n++;
			R.pmt_es[i] = n;
		}
	} else if (pid == 0x11 && tid == 0x42) {
		if (R.sdt_t < 0) R.sdt_t = tnow;
		R.sdt_secs++;
		const uint8_t *end = s + len - 4;
		for (const uint8_t *p = s + 11; p + 5 <= end;) {
			int dll = ((p[3] & 0x0f) << 8) | p[4];
			const uint8_t *d = p + 5, *de = p + 5 + dll;
			if (de > end) break;
			while (d + 2 <= de) {
				if (d[0] == 0x48 && d[1] >= 3) {
					int pl = d[3]; int nl = d[4 + pl];
					if (R.sdt_names < 64) {
						int k = 0;
						for (int j = 0; j < nl && k < 63; j++) { uint8_t ch = d[5 + pl + j]; if (ch >= 0x20) R.names[R.sdt_names][k++] = (char)ch; }
						R.names[R.sdt_names][k] = 0; R.sdt_names++;
					}
				}
				d += 2 + d[1];
			}
			p = de;
		}
	} else if (pid == 0x10 && (tid == 0x40 || tid == 0x41)) {
		if (R.nit_t < 0) R.nit_t = tnow;
		R.nit_secs++;
	}
}

static sec_t *find_sec(uint16_t pid, const uint8_t *h, int len)
{
	int tid = h[0], ext = (h[3] << 8) | h[4], ver = (h[5] >> 1) & 31, sn = h[6];
	int fre = -1;
	for (int i = 0; i < MAXSEC; i++) {
		if (!S[i].used) { if (fre < 0) fre = i; continue; }
		if (S[i].pid == pid && S[i].tid == tid && S[i].ext == ext && S[i].ver == ver && S[i].secnum == sn && S[i].len == len) return &S[i];
	}
	if (fre < 0) return NULL;
	sec_t *x = &S[fre];
	memset(x, 0, sizeof *x);
	x->used = 1; x->pid = pid; x->tid = (uint8_t)tid; x->ext = (uint16_t)ext; x->ver = (uint8_t)ver; x->secnum = (uint8_t)sn; x->len = len;
	return x;
}

/* put bytes at section position pos; returns bytes consumed */
static void put(sec_t *x, int pos, const uint8_t *d, int n)
{
	for (int i = 0; i < n && pos + i < x->len; i++) {
		if (!x->have[pos + i]) { x->have[pos + i] = 1; x->nhave++; }
		x->buf[pos + i] = d[i];
	}
	if (!x->done && x->nhave == x->len) {
		if (crc32_mpeg(x->buf, x->len) == 0) { x->done = 1; got_section(x->pid, x->buf, x->len); }
		else { memset(x->have, 0, sizeof x->have); x->nhave = 0; }   /* a wrong byte somewhere: start this section again */
	}
}

static void start_section(uint16_t pid, pidst_t *st, const uint8_t *d, int n)
{
	/* d = start of a section; needs at least 8 header bytes in this packet to identify it */
	st->active = 0;
	if (n < 8 || d[0] == 0xff) return;
	int len = 3 + (((d[1] & 0x0f) << 8) | d[2]);
	if (len < 12 || len > 4096 || !(d[1] & 0x80)) return;
	sec_t *x = find_sec(pid, d, len);
	if (!x) return;
	st->active = 1; st->known = 1; st->pos = 0; st->sidx = (int)(x - S);
	int take = n < len ? n : len;
	put(x, 0, d, take);
	st->pos = take;
	if (take < n && take == len) start_section(pid, st, d + take, n - take);   /* another section in the same packet */
}

static void b_packet(const uint8_t *p)
{
	int pid = ((p[1] & 0x1f) << 8) | p[2];
	if (!is_psi[pid]) return;
	if (p[1] & 0x80) return;                       /* damaged: skip, the next good packet's counter tells the gap */
	int afc = (p[3] >> 4) & 3, cc = p[3] & 15;
	if (!(afc & 1)) return;
	int o = 4 + ((afc & 2) ? 1 + p[4] : 0);
	if (o >= 188) return;
	pidst_t *st = &P[pid];
	int gap = st->lastcc >= 0 ? ((cc - st->lastcc - 1) & 15) : 0;
	st->lastcc = cc;
	const uint8_t *d = p + o; int n = 188 - o;
	if (p[1] & 0x40) {
		int ptr = d[0]; d++; n--;
		if (ptr > n) { st->active = 0; return; }
		if (st->active && st->known) { st->pos += gap * 184; put(&S[st->sidx], st->pos, d, ptr); }
		start_section((uint16_t)pid, st, d + ptr, n - ptr);
	} else if (st->active && st->known) {
		st->pos += gap * 184;
		sec_t *x = &S[st->sidx];
		if (st->pos >= x->len) { st->active = 0; return; }
		put(x, st->pos, d, n);
		st->pos += n;
	}
}

/* ---------------- main ---------------- */

int main(int argc, char **argv)
{
	FILE *f = fopen(argv[1], "rb");
	if (!f) { perror("open"); return 1; }
	fseek(f, 0, SEEK_END); long sz = ftell(f); fseek(f, 0, SEEK_SET);
	double dur = argc > 2 ? atof(argv[2]) : 90;
	pps = sz / 188.0 / dur;
	/* A: real engine context, fed packet by packet */
	dvb_ctx *c = calloc(1, sizeof *c);
	pthread_mutex_init(&c->usb_lk, NULL); pthread_mutex_init(&c->rx_lk, NULL); pthread_mutex_init(&c->out_lk, NULL); pthread_mutex_init(&c->net_lk, NULL);
	c->sel_sid = -1; c->known_mode_gi = -1;
	mux_reset(c);
	double a_pat = -1, a_sdt = -1; int a_pmt = 0; double a_pmt_t[64]; for (int i = 0; i < 64; i++) a_pmt_t[i] = -1;
	memset(&R, 0, sizeof R); R.pat_t = R.sdt_t = R.nit_t = -1;
	for (int i = 0; i < 8192; i++) P[i].lastcc = -1;
	is_psi[0] = is_psi[0x10] = is_psi[0x11] = 1;
	uint8_t pk[188]; long n = 0, tei = 0, psi_tei = 0, psi_all = 0;
	double inject = argc > 3 ? atof(argv[3]) : 0;   /* extra damage: share of packets marked corrupt (random) */
	int loops = argc > 4 ? atoi(argv[4]) : 1;
	unsigned rng = 12345;
	for (int lp = 0; lp < loops; lp++, fseek(f, 0, SEEK_SET))
	while (fread(pk, 1, 188, f) == 188) {
		if (inject > 0) { rng = rng * 1103515245u + 12345u; if ((rng >> 8) / 16777216.0 < inject) pk[1] |= 0x80; }
		n++; tnow = n / pps;
		int pid = ((pk[1] & 0x1f) << 8) | pk[2];
		if (pk[1] & 0x80) tei++;
		if (is_psi[pid]) { psi_all++; if (pk[1] & 0x80) psi_tei++; }
		on_packet(c, pk);
		b_packet(pk);
		if (a_pat < 0 && c->mux.have_pat) a_pat = tnow;
		if (a_sdt < 0 && c->mux.sdt_seen) a_sdt = tnow;
		for (int i = 0; i < c->mux.nsvc && i < 64; i++) if (a_pmt_t[i] < 0 && c->mux.svc[i].have_pmt) { a_pmt_t[i] = tnow; a_pmt++; }
	}
	dur *= loops;
	printf("%s: %.0f s, %ld packets, %.1f %% damaged (PSI packets: %ld, %.1f %% damaged)\n\n", argv[1], dur, n, 100.0 * tei / n, psi_all, psi_all ? 100.0 * psi_tei / psi_all : 0);
	printf("                     A: current parser        B: cross-repetition assembler\n");
	printf("PAT                  %-24s %s\n", a_pat < 0 ? "never" : (char[32]){0}, R.pat_t < 0 ? "never" : "");
	if (a_pat >= 0) printf("  A got PAT at %.1f s\n", a_pat);
	if (R.pat_t >= 0) printf("  B got PAT at %.1f s, %d programmes\n", R.pat_t, R.nprog);
	int b_pmt = 0; for (int i = 0; i < R.nprog; i++) if (R.pmt_t[i] >= 0) b_pmt++;
	printf("PMT (programmes with PIDs)  A: %d   B: %d of %d\n", a_pmt, b_pmt, R.nprog);
	for (int i = 0; i < R.nprog; i++)
		printf("  programme %5u (PMT PID %4u): B %s", R.prog[i], R.pmtpid[i], R.pmt_t[i] < 0 ? "never" : "");
	printf("\n");
	for (int i = 0; i < R.nprog; i++) if (R.pmt_t[i] >= 0) printf("  B: programme %u PMT at %.1f s, %d elementary streams\n", R.prog[i], R.pmt_t[i], R.pmt_es[i]);
	int a_names = 0; for (int i = 0; i < c->mux.nsvc; i++) if (c->mux.svc[i].have_sdt) a_names++;
	printf("SDT (names)          A: %d names%s   B: %d sections, %d names%s\n", a_names, a_sdt >= 0 ? "" : " (never)", R.sdt_secs, R.sdt_names, R.sdt_t >= 0 ? "" : " (never)");
	for (int i = 0; i < c->mux.nsvc; i++) if (c->mux.svc[i].have_sdt) printf("  A name: %s\n", c->mux.svc[i].name);
	for (int i = 0; i < R.sdt_names; i++) printf("  B name: %s\n", R.names[i]);
	printf("NIT                  B: %d sections%s\n", R.nit_secs, R.nit_t >= 0 ? "" : " (never)");
	return 0;
}
