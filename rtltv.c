/*
 * rtltv - skaitmeninė antžeminė televizija (DVB-T) su RTL-SDR (RTL2832U) macOS sistemoje.
 *
 * macOS neturi DVB tvarkyklės, todėl šita programa pati per libusb perjungia RTL2832U
 * į DVB-T demoduliatoriaus režimą (kaip Linux dvb_usb_rtl28xxu + rtl2832 tvarkyklės),
 * derina R820T/R828D imtuvą (librtlsdr, RTL-SDR Blog V4 palaikymas), skaito MPEG
 * transporto srautą (TS), atrenka vieną programą ir paduoda ją ffplay arba VLC.
 *
 * Licencija: GPL-2.0-or-later (registrų reikšmės iš Linux rtl2832.c, librtlsdr GPL-2.0+).
 */
#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <string.h>
#include <unistd.h>
#include <pthread.h>
#include <signal.h>
#include <errno.h>
#include <math.h>
#include <time.h>
#include <fcntl.h>
#include <iconv.h>
#include <ctype.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include "rtl-sdr.h"

/* librtlsdr vidinės funkcijos (sukompiliuotos kartu) */
uint16_t rtlsdr_demod_read_reg(rtlsdr_dev_t *dev, uint8_t page, uint16_t addr, uint8_t len);
int rtlsdr_demod_write_reg(rtlsdr_dev_t *dev, uint8_t page, uint16_t addr, uint16_t val, uint8_t len);
int rtlsdr_write_reg(rtlsdr_dev_t *dev, uint8_t block, uint16_t addr, uint16_t val, uint8_t len);
uint16_t rtlsdr_read_reg(rtlsdr_dev_t *dev, uint8_t block, uint16_t addr, uint8_t len);
void rtlsdr_set_i2c_repeater(rtlsdr_dev_t *dev, int on);
extern int r82xx_vga_pin_mode;
extern int r82xx_imr_cal;

#define USBB 1
#define SYSB 2
#define USB_SYSCTL       0x2000
#define USB_EPA_MAXPKT   0x2158
#define USB_EPA_FIFO_CFG 0x2160
#define DEMOD_CTL        0x3000

#define RTL_XTAL 28800000u

/* ------------------------------------------------------------------ */
/* RTL2832 demoduliatoriaus registrai (Linux drivers/media/dvb-frontends/rtl2832.c) */

typedef struct { uint16_t addr; uint8_t msb, lsb; } field_t;

static const field_t SOFT_RST = {0x101, 2, 2};
static const field_t FSM_STAGE = {0x351, 6, 3};
static const field_t EN_BBIN = {0x1b1, 0, 0};
static const field_t PSET_IFFREQ = {0x119, 21, 0};
static const field_t RSAMP_RATIO = {0x19f, 27, 2};
static const field_t CFREQ_OFF_RATIO = {0x19d, 23, 4};

typedef struct { field_t f; uint32_t v; } regval_t;

static const regval_t init_regs[] = {
	{{0x008, 7, 7}, 0x1},     /* AD_EN_REG */
	{{0x008, 6, 6}, 0x1},     /* AD_EN_REG1 */
	{{0x18f, 15, 0}, 0x2800}, /* RSD_BER_FAIL_VAL */
	{{0x195, 7, 0}, 0x10}, {{0x196, 7, 0}, 0x20}, {{0x197, 7, 0}, 0x20}, {{0x198, 7, 0}, 0x40},
	{{0x199, 7, 0}, 0x22}, {{0x19a, 7, 0}, 0x32}, {{0x19b, 7, 0}, 0x37}, {{0x19c, 7, 0}, 0x39},
	{{0x1a6, 7, 7}, 0x0},     /* EN_BK_TRK */
	{{0x161, 4, 4}, 0x0},     /* EN_CACQ_NOTCH */
	{{0x009, 6, 0}, 0x2a},    /* AD_AV_REF */
	{{0x00a, 2, 0}, 0x6},     /* REG_PI */
	{{0x021, 3, 3}, 0x0},     /* PIP_ON */
	{{0x17d, 3, 0}, 0x8}, {{0x17d, 7, 4}, 0x8}, /* CDIV_PH0/1 */
	{{0x292, 7, 0}, 0x4}, {{0x293, 7, 0}, 0xb0}, {{0x2a7, 7, 0}, 0x78}, {{0x2a9, 7, 0}, 0x28},
	{{0x2aa, 7, 0}, 0x59}, {{0x2ab, 7, 0}, 0x83}, {{0x2ac, 7, 0}, 0xd4}, {{0x2b0, 7, 0}, 0x65},
	{{0x2b1, 7, 0}, 0x43},
	{{0x164, 3, 1}, 0x1}, {{0x164, 6, 4}, 0x4}, {{0x165, 2, 0}, 0x7}, /* KB_P1..3 */
	{{0x2ad, 9, 4}, 0xa},     /* K1_CR_STEP12 */
	{{0x00d, 7, 7}, 0x1},     /* REG_GPE */
	{{0x17c, 4, 4}, 0x0},     /* SERIAL */
	{{0x17d, 3, 0}, 0x9}, {{0x17d, 7, 4}, 0x9},
	{{0x006, 7, 7}, 0x0},     /* MPEG_IO_OPT_2_2 */
	{{0x007, 7, 6}, 0x0},     /* MPEG_IO_OPT_1_0 */
	{{0x16f, 2, 0}, 0x4}, {{0x170, 5, 3}, 0x7}, {{0x172, 3, 0}, 0x6}, {{0x175, 2, 0}, 0x5},
	{{0x176, 7, 6}, 0x1},
	/* R820T / R828D */
	{{0x112, 7, 0}, 0x39},    /* DAGC_TRG_VAL */
	{{0x102, 0, 0}, 0x0},     /* AGC_TARG_VAL_0 */
	{{0x103, 7, 0}, 0x40},    /* AGC_TARG_VAL_8_1 */
	{{0x1c7, 5, 1}, 0x16},    /* AAGC_LOOP_GAIN */
	{{0x104, 4, 1}, 0x8},     /* LOOP_GAIN2_3_0 */
	{{0x105, 7, 7}, 0x1},     /* LOOP_GAIN2_4 */
	{{0x1c8, 4, 0}, 0x18},    /* LOOP_GAIN3 */
	{{0x106, 5, 0}, 0x35}, {{0x1c9, 5, 0}, 0x21}, {{0x1ca, 5, 0}, 0x21}, /* VTOP1..3 */
	{{0x1cb, 7, 0}, 0x0}, {{0x107, 7, 0}, 0x40}, {{0x1cd, 7, 0}, 0x10}, {{0x1ce, 7, 0}, 0x10},
	{{0x108, 7, 0}, 0x80}, {{0x109, 7, 0}, 0x7f}, {{0x10a, 7, 0}, 0x80}, {{0x10b, 7, 0}, 0x7f},
	{{0x00e, 1, 1}, 0x0}, {{0x00e, 0, 0}, 0x0}, /* POLAR_RF/IF_AGC */
	{{0x011, 15, 0}, 0xe9f4}, /* AD7_SETTING */
	{{0x115, 0, 0}, 0x1},     /* SPEC_INV */
};

static const uint8_t bw_params[3][32] = {
	{0xf5, 0xff, 0x15, 0x38, 0x5d, 0x6d, 0x52, 0x07, 0xfa, 0x2f, 0x53, 0xf5, 0x3f, 0xca, 0x0b, 0x91,
	 0xea, 0x30, 0x63, 0xb2, 0x13, 0xda, 0x0b, 0xc4, 0x18, 0x7e, 0x16, 0x66, 0x08, 0x67, 0x19, 0xe0},
	{0xe7, 0xcc, 0xb5, 0xba, 0xe8, 0x2f, 0x67, 0x61, 0x00, 0xaf, 0x86, 0xf2, 0xbf, 0x59, 0x04, 0x11,
	 0xb6, 0x33, 0xa4, 0x30, 0x15, 0x10, 0x0a, 0x42, 0x18, 0xf8, 0x17, 0xd9, 0x07, 0x22, 0x19, 0x10},
	{0x09, 0xf6, 0xd2, 0xa7, 0x9a, 0xc9, 0x27, 0x77, 0x06, 0xbf, 0xec, 0xf4, 0x4f, 0x0b, 0xfc, 0x01,
	 0x63, 0x35, 0x54, 0xa7, 0x16, 0x66, 0x08, 0xb4, 0x19, 0x6e, 0x19, 0x65, 0x05, 0xc8, 0x19, 0xe0},
};

static rtlsdr_dev_t *dev;
static pthread_mutex_t usb_lk = PTHREAD_MUTEX_INITIALIZER; /* valdymo komandos */

static uint8_t drd(uint16_t reg)
{
	return rtlsdr_demod_read_reg(dev, reg >> 8, reg & 0xff, 1) & 0xff;
}

static void dwr(uint16_t reg, uint8_t v)
{
	rtlsdr_demod_write_reg(dev, reg >> 8, reg & 0xff, v, 1);
}

static uint32_t frd(field_t f)
{
	int len = (f.msb >> 3) + 1, i;
	uint32_t raw = 0, mask = (uint32_t)((1ull << (f.msb - f.lsb + 1)) - 1);
	for (i = 0; i < len; i++)
		raw = (raw << 8) | drd(f.addr + i);
	return (raw >> f.lsb) & mask;
}

static void fwr(field_t f, uint32_t v)
{
	int len = (f.msb >> 3) + 1, i;
	uint32_t raw = 0, mask = (uint32_t)((1ull << (f.msb - f.lsb + 1)) - 1);
	uint8_t old[4];
	for (i = 0; i < len; i++) {
		old[i] = drd(f.addr + i);
		raw = (raw << 8) | old[i];
	}
	raw = (raw & ~(mask << f.lsb)) | ((v & mask) << f.lsb);
	for (i = 0; i < len; i++) {
		uint8_t b = (raw >> ((len - 1 - i) * 8)) & 0xff;
		if (b != old[i])
			dwr(f.addr + i, b);
	}
}

static uint32_t cur_bw;
static int init_spec_inv = 1;

/* Linux rtl2832_init() atitikmuo; demoduliatorius prieš tai atstatomas į pradinę būseną */
static int dvbt_demod_init(void)
{
	size_t i;
	uint8_t por;

	/* USB galinis taškas TS srautui (rtl28xxu_init) */
	rtlsdr_write_reg(dev, USBB, USB_SYSCTL, 0x09, 1);
	rtlsdr_write_reg(dev, USBB, USB_EPA_MAXPKT, 0x0002, 2);
	rtlsdr_write_reg(dev, USBB, USB_EPA_FIFO_CFG, 0x1400, 2);

	/* demoduliatoriaus aparatinis atstatymas: librtlsdr jį buvo perjungęs į SDR režimą */
	rtlsdr_write_reg(dev, SYSB, DEMOD_CTL, 0xc8, 1);
	usleep(20000);
	rtlsdr_write_reg(dev, SYSB, DEMOD_CTL, 0xe8, 1);
	usleep(20000);

	por = drd(0x1b1);
	if (por != 0x1f) {
		/* atstatymas neveikė - grąžinam DVB režimą rankiniu būdu (Linux rtl2832_sdr unset_adc) */
		static const uint8_t r115[4] = {0x06, 0x3f, 0xce, 0xcc};
		dwr(0x061, 0xe0);
		dwr(0x019, 0x20);
		dwr(0x017, 0x11); dwr(0x018, 0x10);
		dwr(0x192, 0x00); dwr(0x193, 0x0f); dwr(0x194, 0xff);
		dwr(0x13e, 0x40); dwr(0x13f, 0x00);
		for (i = 0; i < 4; i++) dwr(0x115 + i, r115[i]);
		dwr(0x1b1, 0x1f);
		dwr(0x008, 0x0d);
		dwr(0x006, 0x80);
		dwr(0x104, 0xc0);
	}

	fwr(SOFT_RST, 0);
	for (i = 0; i < sizeof(init_regs) / sizeof(init_regs[0]); i++)
		fwr(init_regs[i].f, init_regs[i].v);
	return por == 0x1f ? 0 : 1;
}

static void dvbt_set_frontend(uint32_t bw)
{
	int idx = bw <= 6000000 ? 0 : (bw <= 7000000 ? 1 : 2);
	uint64_t bw_mode = idx == 0 ? 48000000 : (idx == 1 ? 56000000 : 64000000);
	uint32_t if_freq = bw > 6000000 ? 4570000 : 3570000; /* librtlsdr r82xx_set_bandwidth */
	uint64_t v;
	int j;

	fwr(EN_BBIN, 0);
	fwr((field_t){0x115, 0, 0}, init_spec_inv);
	v = (uint64_t)(if_freq % RTL_XTAL) * 0x400000 / RTL_XTAL;
	fwr(PSET_IFFREQ, (uint32_t)(-(int64_t)v) & 0x3fffff);

	for (j = 0; j < 32; j++)
		dwr(0x11c + j, bw_params[idx][j]);

	v = (uint64_t)RTL_XTAL * 7 * 0x400000 / bw_mode;
	fwr(RSAMP_RATIO, (uint32_t)v & 0x3ffffff);

	v = (bw_mode << 20) / ((uint64_t)RTL_XTAL * 7);
	fwr(CFREQ_OFF_RATIO, (uint32_t)(-(int64_t)v) & 0xfffff);

	fwr(SOFT_RST, 1);
	fwr(SOFT_RST, 0);
}

/* ------------------------------------------------------------------ */
/* MPEG-TS / DVB SI */

static uint32_t crc_tab[256];
static void crc_init(void)
{
	for (uint32_t i = 0; i < 256; i++) {
		uint32_t c = i << 24;
		for (int j = 0; j < 8; j++)
			c = (c & 0x80000000) ? (c << 1) ^ 0x04c11db7 : c << 1;
		crc_tab[i] = c;
	}
}
static uint32_t crc32_mpeg(const uint8_t *d, int n)
{
	uint32_t c = 0xffffffff;
	while (n--)
		c = (c << 8) ^ crc_tab[((c >> 24) ^ *d++) & 0xff];
	return c;
}

/* DVB tekstas -> UTF-8 (EN 300 468 A priedas) */
static void dvb_text(const uint8_t *s, int n, char *out, size_t osz)
{
	char tmp[512];
	const char *cs = "ISO-8859-1";
	int t = 0;

	out[0] = 0;
	if (n <= 0) return;
	if (s[0] < 0x20) {
		if (s[0] >= 0x01 && s[0] <= 0x0b) { static char b[16]; snprintf(b, sizeof b, "ISO-8859-%d", s[0] + 4); cs = b; s++; n--; }
		else if (s[0] == 0x10 && n >= 3) { static char b[16]; snprintf(b, sizeof b, "ISO-8859-%d", s[2]); cs = b; s += 3; n -= 3; }
		else if (s[0] == 0x11) { cs = "UCS-2BE"; s++; n--; }
		else if (s[0] == 0x15) { cs = "UTF-8"; s++; n--; }
		else { s++; n--; }
	}
	for (int i = 0; i < n && t < (int)sizeof(tmp) - 1; i++) {
		uint8_t c = s[i];
		if (strcmp(cs, "UCS-2BE") != 0 && strcmp(cs, "UTF-8") != 0) {
			if (c == 0x8a) { tmp[t++] = ' '; continue; }
			if (c >= 0x80 && c <= 0x9f) continue;
			if (c < 0x20) continue;
		}
		tmp[t++] = (char)c;
	}
	iconv_t ic = iconv_open("UTF-8", cs);
	if (ic == (iconv_t)-1) {
		snprintf(out, osz, "%.*s", t, tmp);
	} else {
		char *ip = tmp, *op = out;
		size_t il = t, ol = osz - 1;
		while (il > 0) {
			if (iconv(ic, &ip, &il, &op, &ol) == (size_t)-1) {
				if (errno == E2BIG) break;
				ip++; il--; /* praleidžiam netinkamą baitą */
			}
		}
		*op = 0;
		iconv_close(ic);
	}
	/* nukarpom tarpus */
	size_t L = strlen(out);
	while (L && out[L - 1] == ' ') out[--L] = 0;
}

typedef struct {
	uint8_t type;
	uint16_t pid;
	char lang[4];
	int kind; /* 1 vaizdas, 2 garsas, 3 subtitrai, 4 teletekstas, 0 kita */
} es_t;

typedef struct {
	uint16_t sid, pmt_pid, pcr_pid;
	int have_pmt, have_sdt;
	int nes;
	es_t es[24];
	uint8_t stype;
	char name[128], provider[128];
	char ev_name[2][256], ev_text[2][512];
	time_t ev_start[2];
	int ev_dur[2], have_ev[2];
} svc_t;

typedef struct {
	int have_pat, tsid;
	int nsvc;
	svc_t svc[64];
	uint32_t sdt_seen;
	int sdt_last, sdt_done;
	uint16_t onid;
} mux_t;

typedef struct {
	uint8_t buf[4096 + 8];
	int len, need, active;
} sect_t;

/* bendra būsena (saugoma rx_lk) */
static pthread_mutex_t rx_lk = PTHREAD_MUTEX_INITIALIZER;
static mux_t mux;
static sect_t *sect[8192];
static uint8_t is_pmt[8192];
static uint8_t last_cc[8192];
static int discard = 1;
static uint8_t carry[188];
static int carry_n;
static uint64_t pkt_total, pkt_err, pkt_cc;

/* pasirinkta programa */
static int sel_sid = -1;
static uint8_t fwd[8192];
static uint8_t pat_cc;

/* išvestis (saugoma out_lk) */
static pthread_mutex_t out_lk = PTHREAD_MUTEX_INITIALIZER;
static int out_fd = -1;
static FILE *rec_fp;
static uint8_t *obuf;
static size_t obuf_n, obuf_cap;

static svc_t *svc_get(uint16_t sid, int create)
{
	for (int i = 0; i < mux.nsvc; i++)
		if (mux.svc[i].sid == sid) return &mux.svc[i];
	if (!create || mux.nsvc >= 64) return NULL;
	svc_t *s = &mux.svc[mux.nsvc++];
	memset(s, 0, sizeof(*s));
	s->sid = sid;
	return s;
}

static void out_put(const uint8_t *p)
{
	if (obuf_n + 188 > obuf_cap) {
		obuf_cap = obuf_cap ? obuf_cap * 2 : 1 << 20;
		obuf = realloc(obuf, obuf_cap);
	}
	memcpy(obuf + obuf_n, p, 188);
	obuf_n += 188;
}

static void emit_pat(void)
{
	svc_t *s = sel_sid >= 0 ? svc_get(sel_sid, 0) : NULL;
	uint8_t p[188];
	if (!s || !s->pmt_pid) return;
	memset(p, 0xff, sizeof p);
	p[0] = 0x47; p[1] = 0x40; p[2] = 0x00; p[3] = 0x10 | (pat_cc++ & 0x0f);
	p[4] = 0; /* pointer */
	uint8_t *t = p + 5;
	t[0] = 0x00; t[1] = 0xb0; t[2] = 13;
	t[3] = mux.tsid >> 8; t[4] = mux.tsid & 0xff;
	t[5] = 0xc1; t[6] = 0; t[7] = 0;
	t[8] = s->sid >> 8; t[9] = s->sid & 0xff;
	t[10] = 0xe0 | (s->pmt_pid >> 8); t[11] = s->pmt_pid & 0xff;
	uint32_t c = crc32_mpeg(t, 12);
	t[12] = c >> 24; t[13] = c >> 16; t[14] = c >> 8; t[15] = c;
	out_put(p);
}

static void update_fwd(void)
{
	memset(fwd, 0, sizeof fwd);
	svc_t *s = sel_sid >= 0 ? svc_get(sel_sid, 0) : NULL;
	if (!s) return;
	if (s->pmt_pid) fwd[s->pmt_pid] = 1;
	if (s->have_pmt) {
		if (s->pcr_pid && s->pcr_pid < 0x1fff) fwd[s->pcr_pid] = 1;
		for (int i = 0; i < s->nes; i++) fwd[s->es[i].pid] = 1;
	}
	fwd[0x14] = 1; /* TDT/TOT laikas */
}

static int bcd(uint8_t b) { return (b >> 4) * 10 + (b & 0x0f); }

static time_t dvb_time(const uint8_t *p)
{
	int mjd = (p[0] << 8) | p[1];
	if (mjd == 0xffff) return 0;
	int y = (int)((mjd - 15078.2) / 365.25);
	int m = (int)((mjd - 14956.1 - (int)(y * 365.25)) / 30.6001);
	int d = mjd - 14956 - (int)(y * 365.25) - (int)(m * 30.6001);
	int k = (m == 14 || m == 15) ? 1 : 0;
	struct tm tm = {0};
	tm.tm_year = y + k;
	tm.tm_mon = m - 1 - k * 12 - 1;
	tm.tm_mday = d;
	tm.tm_hour = bcd(p[2]);
	tm.tm_min = bcd(p[3]);
	tm.tm_sec = bcd(p[4]);
	return timegm(&tm);
}

static void on_section(uint16_t pid, const uint8_t *s, int len)
{
	int tid = s[0];
	if (len < 12 || crc32_mpeg(s, len) != 0) return;
	int ext = (s[3] << 8) | s[4];
	int secnum = s[6], lastsec = s[7];
	const uint8_t *end = s + len - 4;

	if (pid == 0 && tid == 0x00) {
		mux.tsid = ext;
		for (const uint8_t *p = s + 8; p + 4 <= end; p += 4) {
			int prog = (p[0] << 8) | p[1];
			int ppid = ((p[2] & 0x1f) << 8) | p[3];
			if (prog == 0) continue;
			svc_t *sv = svc_get(prog, 1);
			if (!sv) continue;
			if (sv->pmt_pid != ppid) { sv->pmt_pid = ppid; sv->have_pmt = 0; }
			is_pmt[ppid] = 1;
		}
		mux.have_pat = 1;
		if (sel_sid >= 0) { update_fwd(); emit_pat(); }
	} else if (tid == 0x02 && is_pmt[pid]) {
		svc_t *sv = svc_get(ext, 0);
		if (!sv || sv->pmt_pid != pid) return;
		sv->pcr_pid = ((s[8] & 0x1f) << 8) | s[9];
		int pil = ((s[10] & 0x0f) << 8) | s[11];
		const uint8_t *p = s + 12 + pil;
		sv->nes = 0;
		while (p + 5 <= end && sv->nes < 24) {
			es_t *e = &sv->es[sv->nes];
			memset(e, 0, sizeof *e);
			e->type = p[0];
			e->pid = ((p[1] & 0x1f) << 8) | p[2];
			int eil = ((p[3] & 0x0f) << 8) | p[4];
			const uint8_t *d = p + 5, *de = p + 5 + eil;
			if (de > end) break;
			switch (e->type) {
			case 0x01: case 0x02: case 0x1b: case 0x24: e->kind = 1; break;
			case 0x03: case 0x04: case 0x0f: case 0x11: case 0x81: case 0x87: e->kind = 2; break;
			}
			while (d + 2 <= de) {
				int tag = d[0], dl = d[1];
				if (d + 2 + dl > de) break;
				if (tag == 0x0a && dl >= 3) { memcpy(e->lang, d + 2, 3); e->lang[3] = 0; }
				if (tag == 0x6a || tag == 0x7a || tag == 0x7c) e->kind = 2; /* AC-3, E-AC-3, AAC */
				if (tag == 0x59) { e->kind = 3; if (dl >= 3) { memcpy(e->lang, d + 2, 3); e->lang[3] = 0; } }
				if (tag == 0x56) e->kind = 4;
				d += 2 + dl;
			}
			sv->nes++;
			p = de;
		}
		sv->have_pmt = 1;
		if (sel_sid == ext) update_fwd();
	} else if (pid == 0x11 && tid == 0x42) {
		mux.onid = (s[8] << 8) | s[9];
		for (const uint8_t *p = s + 11; p + 5 <= end;) {
			int sid = (p[0] << 8) | p[1];
			int dll = ((p[3] & 0x0f) << 8) | p[4];
			const uint8_t *d = p + 5, *de = p + 5 + dll;
			if (de > end) break;
			svc_t *sv = svc_get(sid, 1);
			while (sv && d + 2 <= de) {
				int tag = d[0], dl = d[1];
				if (d + 2 + dl > de) break;
				if (tag == 0x48 && dl >= 3) {
					int pl = d[3];
					if (4 + pl < 2 + dl) {
						int nl = d[4 + pl];
						sv->stype = d[2];
						dvb_text(d + 4, pl, sv->provider, sizeof sv->provider);
						if (5 + pl + nl <= 2 + dl)
							dvb_text(d + 5 + pl, nl, sv->name, sizeof sv->name);
						sv->have_sdt = 1;
					}
				}
				d += 2 + dl;
			}
			p = de;
		}
		if (secnum < 32) mux.sdt_seen |= 1u << secnum;
		mux.sdt_last = lastsec;
		uint32_t want = lastsec >= 31 ? 0xffffffffu : ((1u << (lastsec + 1)) - 1);
		if ((mux.sdt_seen & want) == want) mux.sdt_done = 1;
	} else if (pid == 0x12 && tid == 0x4e) {
		svc_t *sv = svc_get(ext, 0);
		if (!sv || secnum > 1) return;
		const uint8_t *p = s + 14;
		if (p + 12 > end) { sv->have_ev[secnum] = 0; return; }
		sv->ev_start[secnum] = dvb_time(p + 2);
		sv->ev_dur[secnum] = bcd(p[7]) * 3600 + bcd(p[8]) * 60 + bcd(p[9]);
		int dll = ((p[10] & 0x0f) << 8) | p[11];
		const uint8_t *d = p + 12, *de = p + 12 + dll;
		if (de > end) de = end;
		sv->ev_name[secnum][0] = sv->ev_text[secnum][0] = 0;
		while (d + 2 <= de) {
			int tag = d[0], dl = d[1];
			if (d + 2 + dl > de) break;
			if (tag == 0x4d && dl >= 5) {
				int nl = d[5];
				dvb_text(d + 6, nl, sv->ev_name[secnum], sizeof sv->ev_name[0]);
				if (6 + nl < 2 + dl) {
					int tl = d[6 + nl];
					if (7 + nl + tl <= 2 + dl)
						dvb_text(d + 7 + nl, tl, sv->ev_text[secnum], sizeof sv->ev_text[0]);
				}
			}
			d += 2 + dl;
		}
		sv->have_ev[secnum] = 1;
	}
}

static void sect_push(uint16_t pid, sect_t *s, const uint8_t *d, int n)
{
	while (n > 0 && s->active) {
		int take;
		if (s->len < 3) {
			take = 3 - s->len;
			if (take > n) take = n;
			memcpy(s->buf + s->len, d, take);
			s->len += take; d += take; n -= take;
			if (s->len == 3) {
				if (s->buf[0] == 0xff) { s->active = 0; return; }
				s->need = 3 + (((s->buf[1] & 0x0f) << 8) | s->buf[2]);
				if (s->need > 4096) { s->active = 0; return; }
			}
			continue;
		}
		take = s->need - s->len;
		if (take > n) take = n;
		memcpy(s->buf + s->len, d, take);
		s->len += take; d += take; n -= take;
		if (s->len == s->need) {
			on_section(pid, s->buf, s->len);
			s->len = 0;
		}
	}
}

static void on_packet(const uint8_t *p)
{
	int pid = ((p[1] & 0x1f) << 8) | p[2];
	pkt_total++;
	if (p[1] & 0x80) { pkt_err++; return; }
	if (pid == 0x1fff) return;

	int afc = (p[3] >> 4) & 3;
	int cc = p[3] & 0x0f;
	int cc_ok = 1;
	if (afc & 1) {
		if (last_cc[pid] != 0xff && ((last_cc[pid] + 1) & 0x0f) != cc && last_cc[pid] != cc) { pkt_cc++; cc_ok = 0; }
		last_cc[pid] = cc;
	}

	if (pid == 0 || pid == 0x11 || pid == 0x12 || is_pmt[pid]) {
		if (!sect[pid]) sect[pid] = calloc(1, sizeof(sect_t));
		sect_t *s = sect[pid];
		if (!cc_ok) s->active = 0;
		if (afc & 1) {
			int o = 4;
			if (afc & 2) o += 1 + p[4];
			if (o < 188) {
				const uint8_t *d = p + o;
				int n = 188 - o;
				if (p[1] & 0x40) {
					int ptr = d[0];
					d++; n--;
					if (ptr <= n) {
						if (s->active && s->len > 0) sect_push(pid, s, d, ptr);
						s->active = 1; s->len = 0;
						sect_push(pid, s, d + ptr, n - ptr);
					}
				} else {
					sect_push(pid, s, d, n);
				}
			}
		}
	}

	if (sel_sid >= 0) {
		if (pid == 0) {
			if (p[1] & 0x40) emit_pat();
		} else if (fwd[pid]) {
			out_put(p);
		}
	}
}

static void ts_input(const uint8_t *b, size_t n)
{
	size_t i = 0;
	if (carry_n) {
		size_t need = 188 - carry_n;
		if (n >= need) {
			memcpy(carry + carry_n, b, need);
			if (carry[0] == 0x47 && (n == need || b[need] == 0x47)) {
				on_packet(carry);
				i = need;
			}
			carry_n = 0;
		} else {
			memcpy(carry + carry_n, b, n);
			carry_n += n;
			return;
		}
	}
	while (i + 188 <= n) {
		if (b[i] == 0x47 && (i + 188 == n || b[i + 188] == 0x47)) {
			on_packet(b + i);
			i += 188;
		} else {
			i++;
		}
	}
	if (i < n && b[i] == 0x47) {
		carry_n = n - i;
		memcpy(carry, b + i, carry_n);
	}
}

static void mux_reset(void)
{
	memset(&mux, 0, sizeof mux);
	for (int i = 0; i < 8192; i++) {
		if (sect[i]) sect[i]->active = 0;
		is_pmt[i] = 0;
		last_cc[i] = 0xff;
	}
	carry_n = 0;
	pkt_total = pkt_err = pkt_cc = 0;
}

static void rx_cb(unsigned char *buf, uint32_t len, void *ctx)
{
	(void)ctx;
	pthread_mutex_lock(&out_lk);
	pthread_mutex_lock(&rx_lk);
	obuf_n = 0;
	if (!discard) ts_input(buf, len);
	pthread_mutex_unlock(&rx_lk);
	if (obuf_n) {
		if (out_fd >= 0) {
			size_t o = 0;
			while (o < obuf_n) {
				ssize_t w = write(out_fd, obuf + o, obuf_n - o);
				if (w < 0) {
					if (errno == EINTR) continue;
					close(out_fd);
					out_fd = -1;
					break;
				}
				o += (size_t)w;
			}
		}
		if (rec_fp) fwrite(obuf, 1, obuf_n, rec_fp);
	}
	pthread_mutex_unlock(&out_lk);
}

static pthread_t rx_thr;
static volatile int rx_running;

static void *rx_main(void *a)
{
	(void)a;
	rtlsdr_read_async(dev, rx_cb, NULL, 12, 16 * 16384);
	rx_running = 0;
	return NULL;
}

/* ------------------------------------------------------------------ */
/* Derinimas */

static uint32_t cur_freq;

static int fe_locked(void)
{
	pthread_mutex_lock(&usb_lk);
	int st = (int)frd(FSM_STAGE);
	pthread_mutex_unlock(&usb_lk);
	return st == 11;
}

static int tune(uint32_t freq, uint32_t bw, int timeout_ms)
{
	pthread_mutex_lock(&rx_lk);
	discard = 1;
	mux_reset();
	pthread_mutex_unlock(&rx_lk);

	pthread_mutex_lock(&usb_lk);
	if (bw != cur_bw) {
		rtlsdr_set_tuner_bandwidth(dev, bw);
		cur_bw = bw;
	}
	int r = rtlsdr_set_center_freq(dev, freq);
	rtlsdr_set_i2c_repeater(dev, 0);
	dvbt_set_frontend(bw);
	pthread_mutex_unlock(&usb_lk);
	cur_freq = freq;
	if (r < 0) return 0;

	int locked = 0;
	for (int t = 0; t < timeout_ms; t += 50) {
		usleep(50000);
		if (fe_locked()) { locked = 1; break; }
	}
	pthread_mutex_lock(&rx_lk);
	mux_reset();
	discard = 0;
	pthread_mutex_unlock(&rx_lk);
	return locked;
}

typedef struct { int pct; double cnr; int ber; int locked; } sigq_t;

static sigq_t signal_info(void)
{
	sigq_t s = {0};
	pthread_mutex_lock(&usb_lk);
	int st = (int)frd(FSM_STAGE);
	s.locked = st == 11;
	if (st >= 10) {
		uint8_t dagc = drd(0x305);
		s.pct = (int)((uint8_t)~dagc) * 100 / 255;
		static const double cst[3][4] = {
			{85387325, 85387325, 85387325, 85387325},
			{86676178, 86676178, 87167949, 87795660},
			{87659938, 87659938, 87885178, 88241743},
		};
		uint8_t tps = drd(0x33c);
		int con = (tps >> 2) & 3, hie = (tps >> 4) & 7;
		uint16_t raw = (drd(0x40c) << 8) | drd(0x40d);
		if (con < 3 && hie < 4 && raw)
			s.cnr = (cst[con][hie] / 16777216.0 - log10(raw)) * 10.0;
		s.ber = (drd(0x34e) << 8) | drd(0x34f);
	}
	pthread_mutex_unlock(&usb_lk);
	return s;
}

/* ------------------------------------------------------------------ */
/* Kanalų sąrašas */

typedef struct {
	uint32_t freq, bw;
	uint16_t sid;
	uint8_t stype;
	char name[128];
} chan_t;

static chan_t chans[512];
static int nchans;
static char chan_path[1024];

static const char *stype_name(int t)
{
	switch (t) {
	case 0x01: case 0x11: case 0x16: case 0x19: case 0x1f: return "TV";
	case 0x02: case 0x0a: return "radijas";
	case 0x0c: return "duomenys";
	default: return "kita";
	}
}

static int stype_is_tv(int t) { return t == 0x01 || t == 0x11 || t == 0x16 || t == 0x19 || t == 0x1f; }
static int stype_is_radio(int t) { return t == 0x02 || t == 0x0a; }

static void chans_save(void)
{
	FILE *f = fopen(chan_path, "w");
	if (!f) { fprintf(stderr, "Nepavyko įrašyti %s\n", chan_path); return; }
	fprintf(f, "# dažnis_Hz|plotis_Hz|programos_id|tipas|pavadinimas\n");
	for (int i = 0; i < nchans; i++)
		fprintf(f, "%u|%u|%u|%u|%s\n", chans[i].freq, chans[i].bw, chans[i].sid, chans[i].stype, chans[i].name);
	fclose(f);
}

static void chans_load(void)
{
	FILE *f = fopen(chan_path, "r");
	char line[512];
	nchans = 0;
	if (!f) return;
	while (fgets(line, sizeof line, f) && nchans < 512) {
		unsigned fr, bw, sid, st;
		char name[256] = "";
		if (line[0] == '#') continue;
		line[strcspn(line, "\r\n")] = 0;
		if (sscanf(line, "%u|%u|%u|%u|%255[^\n]", &fr, &bw, &sid, &st, name) >= 4) {
			chan_t *c = &chans[nchans++];
			c->freq = fr; c->bw = bw; c->sid = sid; c->stype = st;
			snprintf(c->name, sizeof c->name, "%s", name);
		}
	}
	fclose(f);
}

static void print_list(void)
{
	if (!nchans) { printf("Kanalų sąrašas tuščias. Įveskite s, kad skenuotumėte.\n"); return; }
	printf("Kanalai:\n");
	for (int i = 0; i < nchans; i++)
		printf("%d. %s, %s, %.1f MHz\n", i + 1, chans[i].name, stype_name(chans[i].stype), chans[i].freq / 1e6);
	fflush(stdout);
}

/* ------------------------------------------------------------------ */
/* Grotuvas */

static int use_vlc;
static int video_on = 1;
static pid_t player_pid;
static int cur_chan = -1;

static void player_stop(void)
{
	if (player_pid > 0) {
		kill(player_pid, SIGTERM);
		for (int i = 0; i < 40; i++) {
			if (waitpid(player_pid, NULL, WNOHANG) != 0) { player_pid = 0; break; }
			usleep(50000);
		}
		if (player_pid > 0) { kill(player_pid, SIGKILL); waitpid(player_pid, NULL, 0); }
		player_pid = 0;
	}
	pthread_mutex_lock(&out_lk);
	if (out_fd >= 0) { close(out_fd); out_fd = -1; }
	pthread_mutex_unlock(&out_lk);
}

static const char *find_ffplay(void)
{
	static const char *c[] = {"/opt/homebrew/bin/ffplay", "/usr/local/bin/ffplay", NULL};
	for (int i = 0; c[i]; i++)
		if (access(c[i], X_OK) == 0) return c[i];
	return "ffplay";
}

static void player_start(const char *title, int audio_only)
{
	int p[2];
	if (pipe(p) < 0) return;
	pid_t pid = fork();
	if (pid == 0) {
		dup2(p[0], 0);
		close(p[0]); close(p[1]);
		int nul = open("/dev/null", O_WRONLY);
		if (nul >= 0) { dup2(nul, 1); dup2(nul, 2); close(nul); }
		if (use_vlc) {
			const char *vlc = "/Applications/VLC.app/Contents/MacOS/VLC";
			if (audio_only)
				execl(vlc, "VLC", "--intf", "dummy", "--no-video", "--meta-title", title, "-", (char *)NULL);
			else
				execl(vlc, "VLC", "--meta-title", title, "--no-video-title-show", "-", (char *)NULL);
		} else {
			const char *ff = find_ffplay();
			if (audio_only)
				execlp(ff, "ffplay", "-hide_banner", "-loglevel", "quiet", "-nostats", "-nodisp", "-i", "pipe:0", (char *)NULL);
			else
				execlp(ff, "ffplay", "-hide_banner", "-loglevel", "quiet", "-nostats", "-window_title", title, "-x", "1024", "-y", "576", "-i", "pipe:0", (char *)NULL);
		}
		_exit(127);
	}
	close(p[0]);
	if (pid < 0) { close(p[1]); return; }
	fcntl(p[1], F_SETFD, FD_CLOEXEC);
	player_pid = pid;
	pthread_mutex_lock(&out_lk);
	out_fd = p[1];
	pthread_mutex_unlock(&out_lk);
}

static void rec_stop(void)
{
	pthread_mutex_lock(&out_lk);
	if (rec_fp) { fclose(rec_fp); rec_fp = NULL; printf("Įrašymas sustabdytas.\n"); }
	pthread_mutex_unlock(&out_lk);
}

static void select_none(void)
{
	pthread_mutex_lock(&rx_lk);
	sel_sid = -1;
	memset(fwd, 0, sizeof fwd);
	pthread_mutex_unlock(&rx_lk);
}

static int watch(int idx)
{
	if (idx < 0 || idx >= nchans) { printf("Tokio kanalo nėra.\n"); return 0; }
	chan_t *c = &chans[idx];
	rec_stop();
	player_stop();
	select_none();
	printf("%d. %s\n", idx + 1, c->name);
	fflush(stdout);
	if (c->freq != cur_freq || !fe_locked()) {
		if (!tune(c->freq, c->bw, 3000)) {
			printf("Nėra signalo %.1f MHz dažnyje.\n", c->freq / 1e6);
			fflush(stdout);
			cur_chan = idx;
			return 0;
		}
	}
	pthread_mutex_lock(&rx_lk);
	sel_sid = c->sid;
	pat_cc = 0;
	update_fwd();
	pthread_mutex_unlock(&rx_lk);
	player_start(c->name, !video_on || stype_is_radio(c->stype));
	cur_chan = idx;
	return 1;
}

static void fmt_time(time_t t, char *o, size_t n)
{
	struct tm tm;
	localtime_r(&t, &tm);
	strftime(o, n, "%H:%M", &tm);
}

static void info(void)
{
	if (cur_chan < 0) { printf("Kanalas nepasirinktas.\n"); return; }
	chan_t *c = &chans[cur_chan];
	sigq_t s = signal_info();
	pthread_mutex_lock(&rx_lk);
	uint64_t tot = pkt_total, err = pkt_err, cce = pkt_cc;
	svc_t sv;
	svc_t *p = svc_get(c->sid, 0);
	int have = p != NULL;
	if (have) sv = *p;
	pthread_mutex_unlock(&rx_lk);

	printf("%d. %s, %.1f MHz.\n", cur_chan + 1, c->name, c->freq / 1e6);
	if (!s.locked) printf("Signalo nėra.\n");
	else printf("Signalas %d%%, signalo ir triukšmo santykis %.1f dB, klaidų %d.\n", s.pct, s.cnr, s.ber);
	if (tot) printf("Paketų su klaidomis: %.2f%%.\n", 100.0 * (err + cce) / tot);
	if (have) {
		for (int k = 0; k < 2; k++) {
			if (!sv.have_ev[k] || !sv.ev_name[k][0]) continue;
			char a[16], b[16];
			fmt_time(sv.ev_start[k], a, sizeof a);
			fmt_time(sv.ev_start[k] + sv.ev_dur[k], b, sizeof b);
			printf("%s %s–%s: %s.", k == 0 ? "Dabar" : "Toliau", a, b, sv.ev_name[k]);
			if (sv.ev_text[k][0]) printf(" %s", sv.ev_text[k]);
			printf("\n");
		}
		int na = 0, ns = 0;
		for (int i = 0; i < sv.nes; i++) {
			if (sv.es[i].kind == 2) na++;
			if (sv.es[i].kind == 3) ns++;
		}
		if (sv.have_pmt) {
			printf("Garso takelių: %d", na);
			for (int i = 0; i < sv.nes; i++)
				if (sv.es[i].kind == 2 && sv.es[i].lang[0]) printf(", %s", sv.es[i].lang);
			if (ns) printf(". Subtitrų: %d", ns);
			printf(".\n");
		}
	}
	pthread_mutex_lock(&out_lk);
	if (rec_fp) printf("Įrašoma.\n");
	pthread_mutex_unlock(&out_lk);
	fflush(stdout);
}

static void record_toggle(void)
{
	pthread_mutex_lock(&out_lk);
	int on = rec_fp != NULL;
	pthread_mutex_unlock(&out_lk);
	if (on) { rec_stop(); return; }
	if (cur_chan < 0) { printf("Pirmiausia pasirinkite kanalą.\n"); return; }
	char dir[1024], path[1200], ts[32], nm[128];
	snprintf(dir, sizeof dir, "%s/Movies/rtltv", getenv("HOME"));
	mkdir(dir, 0755);
	time_t now = time(NULL);
	struct tm tm;
	localtime_r(&now, &tm);
	strftime(ts, sizeof ts, "%Y-%m-%d_%H-%M", &tm);
	snprintf(nm, sizeof nm, "%s", chans[cur_chan].name);
	for (char *q = nm; *q; q++) if (*q == '/' || *q == ':') *q = '_';
	snprintf(path, sizeof path, "%s/%s_%s.ts", dir, nm, ts);
	FILE *f = fopen(path, "wb");
	if (!f) { printf("Nepavyko sukurti failo.\n"); return; }
	pthread_mutex_lock(&out_lk);
	rec_fp = f;
	pthread_mutex_unlock(&out_lk);
	printf("Įrašoma į %s\n", path);
}

/* ------------------------------------------------------------------ */
/* Skenavimas */

static int scan_vhf;

static void scan(void)
{
	chan_t found[512];
	int nf = 0;
	rec_stop();
	player_stop();
	select_none();
	cur_chan = -1;

	struct { int lo, hi; uint32_t base, step, bw; const char *band; } bands[] = {
		{5, 12, 177500000, 7000000, 7000000, "VHF"},
		{21, 69, 474000000, 8000000, 8000000, "UHF"},
	};
	printf("Skenuojama%s UHF 21–69 kanalai. Tai užtruks apie 2 minutes.\n", scan_vhf ? " VHF 5–12 ir" : "");
	fflush(stdout);
	for (int b = scan_vhf ? 0 : 1; b < 2; b++) {
		for (int ch = bands[b].lo; ch <= bands[b].hi; ch++) {
			uint32_t f = bands[b].base + (uint32_t)(ch - bands[b].lo) * bands[b].step;
			if (!tune(f, bands[b].bw, 2000)) continue;
			/* laukiam PAT ir SDT */
			for (int t = 0; t < 6000; t += 100) {
				usleep(100000);
				pthread_mutex_lock(&rx_lk);
				int done = mux.have_pat && mux.sdt_done;
				pthread_mutex_unlock(&rx_lk);
				if (done && t >= 500) break;
			}
			sigq_t s = signal_info();
			pthread_mutex_lock(&rx_lk);
			int n0 = nf;
			for (int i = 0; i < mux.nsvc && nf < 512; i++) {
				svc_t *sv = &mux.svc[i];
				if (!sv->pmt_pid && !sv->have_sdt) continue;
				if (sv->have_sdt && !stype_is_tv(sv->stype) && !stype_is_radio(sv->stype)) continue;
				chan_t *c = &found[nf++];
				c->freq = f; c->bw = bands[b].bw; c->sid = sv->sid; c->stype = sv->have_sdt ? sv->stype : 1;
				if (sv->name[0]) snprintf(c->name, sizeof c->name, "%s", sv->name);
				else snprintf(c->name, sizeof c->name, "Programa %u", sv->sid);
			}
			pthread_mutex_unlock(&rx_lk);
			if (nf == n0) {
				printf("Kanalas %d, %.0f MHz: transliacija yra, bet signalas per silpnas (kokybė %.0f dB, reikia apie 23). Pabandykite: a %.0f\n", ch, f / 1e6, s.cnr, f / 1e6);
				fflush(stdout);
				continue;
			}
			printf("Kanalas %d, %.1f MHz, signalas %d%%: rasta programų: %d.", ch, f / 1e6, s.pct, nf - n0);
			for (int i = n0; i < nf; i++) printf("%s %s", i == n0 ? "" : ",", found[i].name);
			printf("\n");
			fflush(stdout);
		}
	}
	/* TV pirma, radijas po to; išlaikant dažnio tvarką */
	nchans = 0;
	for (int pass = 0; pass < 2; pass++)
		for (int i = 0; i < nf; i++)
			if ((pass == 0) == !stype_is_radio(found[i].stype))
				chans[nchans++] = found[i];
	if (nchans) {
		chans_save();
		printf("Skenavimas baigtas. Rasta kanalų: %d.\n", nchans);
	} else {
		printf("Nieko nerasta. Patikrinkite anteną. Jei antena aktyvi (su stiprintuvu), paleiskite su --bias.\n");
	}
	fflush(stdout);
}

/* ------------------------------------------------------------------ */

/* Antenos nukreipimas: kas sekundę kokybė ir klaidos (VoiceOver perskaito) */
static void align(uint32_t freq, int seconds)
{
	uint32_t bw = freq < 300000000 ? 7000000 : 8000000;
	rec_stop();
	player_stop();
	select_none();
	cur_chan = -1;
	printf("Antenos nukreipimas, %.1f MHz, %d sekundžių. Gerai, kai kokybė virš 23 dB ir klaidų 0%%.\n", freq / 1e6, seconds);
	fflush(stdout);
	tune(freq, bw, 3000);
	uint64_t t0 = 0, e0 = 0;
	for (int k = 0; k < seconds; k++) {
		sleep(1);
		sigq_t s = signal_info();
		pthread_mutex_lock(&rx_lk);
		uint64_t t = pkt_total, e = pkt_err + pkt_cc;
		pthread_mutex_unlock(&rx_lk);
		uint64_t dt = t - t0, de = e - e0;
		t0 = t; e0 = e;
		if (!s.locked && s.cnr == 0) {
			printf("Nėra signalo.\n");
			if (!s.locked) { pthread_mutex_lock(&usb_lk); fwr(SOFT_RST, 1); fwr(SOFT_RST, 0); pthread_mutex_unlock(&usb_lk); }
		} else {
			int pct = dt ? (int)(100 * de / dt) : 100;
			printf("Kokybė %.0f dB, klaidų %d%%. %s\n", s.cnr, pct,
			       pct == 0 ? "Gerai." : (pct < 20 ? "Beveik." : "Per silpna."));
		}
		fflush(stdout);
	}
	printf("Nukreipimas baigtas.\n");
}

static void help(void)
{
	printf("Komandos: kanalo numeris ir Enter - žiūrėti; + arba Enter - kitas; - ankstesnis; "
	       "i - informacija ir laidų programa; l - kanalų sąrašas; v - vaizdas įjungti/išjungti; "
	       "r - įrašyti; a - antenos nukreipimas; s - skenuoti iš naujo; h - pagalba; q - baigti.\n");
	fflush(stdout);
}

static void usage(const char *a)
{
	fprintf(stderr,
		"Naudojimas: %s [parinktys] [kanalo_numeris]\n"
		"  --scan        skenuoti iš naujo\n"
		"  --vhf         skenuojant tikrinti ir VHF 5–12 kanalus\n"
		"  --vlc         rodyti per VLC (vietoje ffplay)\n"
		"  --audio       tik garsas, be vaizdo lango\n"
		"  --bias        įjungti antenos maitinimą (bias-tee) aktyviai antenai\n"
		"  --align MHz  antenos nukreipimas: kokybė kas sekundę\n"
		"  --tune MHz [-o failas.ts]   įrašyti visą multipleksą (testavimui)\n", a);
}

static volatile sig_atomic_t stop_flag;
static void on_sig(int s) { (void)s; stop_flag = 1; }

int main(int argc, char **argv)
{
	int do_scan = 0, bias = 0, start_chan = -1;
	double tune_mhz = 0;
	double diag_mhz = 0;
	double align_mhz = 0;
	int diag_inv = -1;
	int pin_mode = 0, man_gain = -1;
	const char *out_path = NULL;

	setvbuf(stdout, NULL, _IOLBF, 0);
	for (int i = 1; i < argc; i++) {
		if (!strcmp(argv[i], "--scan")) do_scan = 1;
		else if (!strcmp(argv[i], "--vhf")) scan_vhf = 1;
		else if (!strcmp(argv[i], "--vlc")) use_vlc = 1;
		else if (!strcmp(argv[i], "--audio")) video_on = 0;
		else if (!strcmp(argv[i], "--bias")) bias = 1;
		else if (!strcmp(argv[i], "--tune") && i + 1 < argc) tune_mhz = atof(argv[++i]);
		else if (!strcmp(argv[i], "--align") && i + 1 < argc) align_mhz = atof(argv[++i]);
		else if (!strcmp(argv[i], "--diag") && i + 1 < argc) diag_mhz = atof(argv[++i]);
		else if (!strcmp(argv[i], "--pin")) pin_mode = 1;
		else if (!strcmp(argv[i], "--imr")) r82xx_imr_cal = 1;
		else if (!strcmp(argv[i], "--gain") && i + 1 < argc) man_gain = (int)(atof(argv[++i]) * 10);
		else if (!strcmp(argv[i], "--inv") && i + 1 < argc) diag_inv = atoi(argv[++i]);
		else if (!strcmp(argv[i], "-o") && i + 1 < argc) out_path = argv[++i];
		else if (isdigit((unsigned char)argv[i][0])) start_chan = atoi(argv[i]) - 1;
		else { usage(argv[0]); return 1; }
	}

	signal(SIGPIPE, SIG_IGN);
	crc_init();
	snprintf(chan_path, sizeof chan_path, "%s/.config", getenv("HOME"));
	mkdir(chan_path, 0755);
	strncat(chan_path, "/rtltv", sizeof chan_path - strlen(chan_path) - 1);
	mkdir(chan_path, 0755);
	strncat(chan_path, "/kanalai.txt", sizeof chan_path - strlen(chan_path) - 1);

	if (rtlsdr_get_device_count() < 1) {
		fprintf(stderr, "RTL-SDR imtuvas nerastas. Patikrinkite USB jungtį.\n");
		return 1;
	}
	if (rtlsdr_open(&dev, 0) < 0) {
		fprintf(stderr, "Nepavyko atidaryti RTL-SDR (gal jį naudoja kita programa?).\n");
		return 1;
	}
	if (rtlsdr_get_tuner_type(dev) != RTLSDR_TUNER_R820T && rtlsdr_get_tuner_type(dev) != RTLSDR_TUNER_R828D) {
		fprintf(stderr, "Palaikomi tik R820T / R828D imtuvai (RTL-SDR Blog V3/V4).\n");
		rtlsdr_close(dev);
		return 1;
	}
	if (bias) rtlsdr_set_bias_tee(dev, 1);
	r82xx_vga_pin_mode = pin_mode;
	if (man_gain >= 0) { rtlsdr_set_tuner_gain_mode(dev, 1); rtlsdr_set_tuner_gain(dev, man_gain); }
	else rtlsdr_set_tuner_gain_mode(dev, 0);
	int fallback = dvbt_demod_init();
	if (fallback) fprintf(stderr, "(demoduliatorius perjungtas atsarginiu būdu)\n");
	cur_bw = 0;
	pthread_mutex_lock(&usb_lk);
	rtlsdr_set_tuner_bandwidth(dev, 8000000);
	cur_bw = 8000000;
	pthread_mutex_unlock(&usb_lk);
	rtlsdr_reset_buffer(dev);

	rx_running = 1;
	pthread_create(&rx_thr, NULL, rx_main, NULL);

	if (align_mhz > 0) { align((uint32_t)(align_mhz * 1e6 + 0.5), 600); goto out; }

	if (diag_mhz > 0) {
		uint32_t f = (uint32_t)(diag_mhz * 1e6 + 0.5);
		if (diag_inv >= 0) init_spec_inv = diag_inv;
		tune(f, f < 300000000 ? 7000000 : 8000000, 3000);
		static const char *mod[] = {"QPSK", "16QAM", "64QAM", "?"};
		static const char *cr[] = {"1/2", "2/3", "3/4", "5/6", "7/8", "?", "?", "?"};
		static const char *gi[] = {"1/32", "1/16", "1/8", "1/4"};
		for (int k = 0; k < 10; k++) {
			usleep(500000);
			pthread_mutex_lock(&usb_lk);
			int st = (int)frd(FSM_STAGE);
			uint8_t t0 = drd(0x33c), t1 = drd(0x33d), t2 = drd(0x351);
			uint32_t rf = frd((field_t){0x35b, 13, 0}), ifa = frd((field_t){0x359, 13, 0});
			uint32_t cfo = frd((field_t){0x35f, 17, 0});
			uint8_t dagc = drd(0x305);
			pthread_mutex_unlock(&usb_lk);
			sigq_t s = signal_info();
			pthread_mutex_lock(&rx_lk);
			uint64_t tot = pkt_total, err = pkt_err;
			pthread_mutex_unlock(&rx_lk);
			fprintf(stderr, "fsm=%d %s %s GI%s %s cnr=%.1f ber=%d rfagc=%u ifagc=%u dagc=%u cfo=%u ts=%llu tei=%llu\n",
				st, mod[(t0 >> 2) & 3], cr[(t1 >> 3) & 7], gi[t2 & 3], (t2 & 4) ? "8K" : "2K",
				s.cnr, s.ber, rf, ifa, dagc, cfo, (unsigned long long)tot, (unsigned long long)err);
		}
		goto out;
	}

	if (tune_mhz > 0) {
		/* testinis režimas: visas multipleksas į failą arba stdout */
		uint32_t f = (uint32_t)(tune_mhz * 1e6 + 0.5);
		int locked = tune(f, f < 300000000 ? 7000000 : 8000000, 3000);
		fprintf(stderr, "%.1f MHz: %s\n", tune_mhz, locked ? "signalas pagautas" : "signalo nėra");
		if (locked) {
			int fd = out_path ? open(out_path, O_WRONLY | O_CREAT | O_TRUNC, 0644) : 1;
			signal(SIGINT, on_sig);
			signal(SIGTERM, on_sig);
			/* visas srautas: rodom visas PID per tiesioginį įrašymą */
			pthread_mutex_lock(&rx_lk);
			discard = 1;
			pthread_mutex_unlock(&rx_lk);
			rtlsdr_cancel_async(dev);
			pthread_join(rx_thr, NULL);
			unsigned char buf[16 * 16384];
			int n;
			while (!stop_flag && rtlsdr_read_sync(dev, buf, sizeof buf, &n) == 0 && n > 0)
				if (write(fd, buf, n) < 0) break;
			if (fd != 1) close(fd);
			rtlsdr_close(dev);
			return 0;
		}
		goto out;
	}

	chans_load();
	if (do_scan || nchans == 0) scan();
	if (nchans) {
		print_list();
		help();
		if (start_chan >= 0) watch(start_chan);
		else watch(0);
	}

	char line[256];
	for (;;) {
		printf("> ");
		fflush(stdout);
		if (!fgets(line, sizeof line, stdin)) break;
		line[strcspn(line, "\r\n")] = 0;
		char *c = line;
		while (*c == ' ') c++;
		if (!rx_running) { printf("Imtuvas atsijungė.\n"); break; }
		if (player_pid > 0 && waitpid(player_pid, NULL, WNOHANG) == player_pid) {
			player_pid = 0;
			pthread_mutex_lock(&out_lk);
			if (out_fd >= 0) { close(out_fd); out_fd = -1; }
			pthread_mutex_unlock(&out_lk);
		}
		if (*c == 0 || !strcmp(c, "+")) { if (nchans) watch((cur_chan + 1) % nchans); }
		else if (!strcmp(c, "-")) { if (nchans) watch((cur_chan - 1 + nchans) % nchans); }
		else if (isdigit((unsigned char)*c)) watch(atoi(c) - 1);
		else if (*c == 'i') info();
		else if (*c == 'l') print_list();
		else if (*c == 'h' || *c == '?') help();
		else if (*c == 'r') record_toggle();
		else if (*c == 'v') {
			video_on = !video_on;
			printf("Vaizdas %s.\n", video_on ? "įjungtas" : "išjungtas, tik garsas");
			if (cur_chan >= 0) watch(cur_chan);
		}
		else if (*c == 'a') {
			uint32_t f = cur_chan >= 0 ? chans[cur_chan].freq : (nchans ? chans[0].freq : 0);
			if (c[1] == ' ' && atof(c + 2) > 0) f = (uint32_t)(atof(c + 2) * 1e6 + 0.5);
			if (f) { int ch = cur_chan; align(f, 30); if (ch >= 0) watch(ch); }
			else printf("Nurodykite dažnį, pvz.: a 658\n");
		}
		else if (*c == 's') { scan(); print_list(); if (nchans) watch(0); }
		else if (*c == 'q') break;
		else help();
	}

out:
	rec_stop();
	player_stop();
	rtlsdr_cancel_async(dev);
	pthread_join(rx_thr, NULL);
	rtlsdr_close(dev);
	printf("Viso gero.\n");
	return 0;
}
