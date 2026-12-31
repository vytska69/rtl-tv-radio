/*
 * dvbcore - DVB-T reception with RTL2832U dongles (R820T/R828D) in user space.
 *
 * macOS has no DVB driver, so the RTL2832U is switched into its DVB-T demodulator mode
 * here (register values from the Linux rtl2832 / rtl28xxu drivers), the tuner is driven
 * by librtlsdr (with RTL-SDR Blog V4 support), and the MPEG transport stream is read
 * from the bulk endpoint and parsed (PAT/PMT/SDT/NIT/EIT/TDT).
 *
 * GPL-3.0-or-later
 */
#include "dvbcore.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <pthread.h>
#include <errno.h>
#include <math.h>
#include <time.h>
#include "rtl-sdr.h"
int rtlsdr_tuner_reg(rtlsdr_dev_t *dev, int reg, int val, int mask);
int rtlsdr_set_lna_mix(rtlsdr_dev_t *dev, int lna, int mix);
#ifdef _WIN32
#include <windows.h>
#define timegm _mkgmtime
#elif defined(__ANDROID__)
#include "charsets.h"
#else
#include <iconv.h>
#endif

uint16_t rtlsdr_demod_read_reg(rtlsdr_dev_t *dev, uint8_t page, uint16_t addr, uint8_t len);
int rtlsdr_demod_write_reg(rtlsdr_dev_t *dev, uint8_t page, uint16_t addr, uint16_t val, uint8_t len);
int rtlsdr_write_reg(rtlsdr_dev_t *dev, uint8_t block, uint16_t addr, uint16_t val, uint8_t len);
void rtlsdr_set_i2c_repeater(rtlsdr_dev_t *dev, int on);

#define USBB 1
#define SYSB 2
#define USB_SYSCTL 0x2000
#define USB_EPA_MAXPKT 0x2158
#define USB_EPA_FIFO_CFG 0x2160
#define DEMOD_CTL 0x3000
#define RTL_XTAL 28800000u

typedef struct { uint16_t addr; uint8_t msb, lsb; } field_t;
typedef struct { field_t f; uint32_t v; } regval_t;

static const field_t SOFT_RST = {0x101, 2, 2};
static const field_t FSM_STAGE = {0x351, 6, 3};
static const field_t EN_BBIN = {0x1b1, 0, 0};
static const field_t SPEC_INV = {0x115, 0, 0};
static const field_t PSET_IFFREQ = {0x119, 21, 0};
static const field_t RSAMP_RATIO = {0x19f, 27, 2};
static const field_t CFREQ_OFF_RATIO = {0x19d, 23, 4};

/* RSD_BER_FAIL_VAL (0x18f) is 0x6800 instead of the Linux/Realtek 0x2800: at 0x2800 a multiplex at the edge
 * (pre-RS BER above ~1 %) made the demodulator reset itself every 2-4 s although Reed-Solomon still corrected
 * the stream; measured at 570 MHz (64QAM 2/3): dropouts 2-4 per 15 s -> 0, good packets +5 %. */
static const regval_t init_regs[] = {
	{{0x008, 7, 7}, 0x1}, {{0x008, 6, 6}, 0x1}, {{0x18f, 15, 0}, 0x6800},
	{{0x195, 7, 0}, 0x10}, {{0x196, 7, 0}, 0x20}, {{0x197, 7, 0}, 0x20}, {{0x198, 7, 0}, 0x40},
	{{0x199, 7, 0}, 0x22}, {{0x19a, 7, 0}, 0x32}, {{0x19b, 7, 0}, 0x37}, {{0x19c, 7, 0}, 0x39},
	{{0x1a6, 7, 7}, 0x0}, {{0x161, 4, 4}, 0x0}, {{0x009, 6, 0}, 0x2a}, {{0x00a, 2, 0}, 0x6},
	{{0x021, 3, 3}, 0x0}, {{0x17d, 3, 0}, 0x8}, {{0x17d, 7, 4}, 0x8},
	{{0x292, 7, 0}, 0x4}, {{0x293, 7, 0}, 0xb0}, {{0x2a7, 7, 0}, 0x78}, {{0x2a9, 7, 0}, 0x28},
	{{0x2aa, 7, 0}, 0x59}, {{0x2ab, 7, 0}, 0x83}, {{0x2ac, 7, 0}, 0xd4}, {{0x2b0, 7, 0}, 0x65},
	{{0x2b1, 7, 0}, 0x43}, {{0x164, 3, 1}, 0x1}, {{0x164, 6, 4}, 0x4}, {{0x165, 2, 0}, 0x7},
	{{0x2ad, 9, 4}, 0xa}, {{0x00d, 7, 7}, 0x1}, {{0x17c, 4, 4}, 0x0},
	{{0x17d, 3, 0}, 0x9}, {{0x17d, 7, 4}, 0x9}, {{0x006, 7, 7}, 0x0}, {{0x007, 7, 6}, 0x0},
	{{0x16f, 2, 0}, 0x4}, {{0x170, 5, 3}, 0x7}, {{0x172, 3, 0}, 0x6}, {{0x175, 2, 0}, 0x5},
	{{0x176, 7, 6}, 0x1},
	/* R820T / R828D */
	{{0x112, 7, 0}, 0x39}, {{0x102, 0, 0}, 0x0}, {{0x103, 7, 0}, 0x40}, {{0x1c7, 5, 1}, 0x16},
	{{0x104, 4, 1}, 0x8}, {{0x105, 7, 7}, 0x1}, {{0x1c8, 4, 0}, 0x18}, {{0x106, 5, 0}, 0x35},
	{{0x1c9, 5, 0}, 0x21}, {{0x1ca, 5, 0}, 0x21}, {{0x1cb, 7, 0}, 0x0}, {{0x107, 7, 0}, 0x40},
	{{0x1cd, 7, 0}, 0x10}, {{0x1ce, 7, 0}, 0x10}, {{0x108, 7, 0}, 0x80}, {{0x109, 7, 0}, 0x7f},
	{{0x10a, 7, 0}, 0x80}, {{0x10b, 7, 0}, 0x7f}, {{0x00e, 1, 1}, 0x0}, {{0x00e, 0, 0}, 0x0},
	{{0x011, 15, 0}, 0xe9f4}, {{0x115, 0, 0}, 0x1},
};

static const uint8_t bw_params[3][32] = {
	{0xf5, 0xff, 0x15, 0x38, 0x5d, 0x6d, 0x52, 0x07, 0xfa, 0x2f, 0x53, 0xf5, 0x3f, 0xca, 0x0b, 0x91,
	 0xea, 0x30, 0x63, 0xb2, 0x13, 0xda, 0x0b, 0xc4, 0x18, 0x7e, 0x16, 0x66, 0x08, 0x67, 0x19, 0xe0},
	{0xe7, 0xcc, 0xb5, 0xba, 0xe8, 0x2f, 0x67, 0x61, 0x00, 0xaf, 0x86, 0xf2, 0xbf, 0x59, 0x04, 0x11,
	 0xb6, 0x33, 0xa4, 0x30, 0x15, 0x10, 0x0a, 0x42, 0x18, 0xf8, 0x17, 0xd9, 0x07, 0x22, 0x19, 0x10},
	{0x09, 0xf6, 0xd2, 0xa7, 0x9a, 0xc9, 0x27, 0x77, 0x06, 0xbf, 0xec, 0xf4, 0x4f, 0x0b, 0xfc, 0x01,
	 0x63, 0x35, 0x54, 0xa7, 0x16, 0x66, 0x08, 0xb4, 0x19, 0x6e, 0x19, 0x65, 0x05, 0xc8, 0x19, 0xe0},
};

/* ------------------------------------------------------------------ */

typedef struct {
	uint8_t buf[4096 + 8];
	int len, need, active;
} sect_t;

typedef struct {
	uint16_t sid, pmt_pid, pcr_pid;
	int have_pmt, have_sdt;
	int lcn;
	int type, scrambled;
	int has_video, has_audio;
	int nes;
	uint16_t es_pid[32];
	uint8_t es_video[32];
	char name[128], provider[128];
} svc_t;

#define MAX_SVC 128

typedef struct {
	int have_pat, tsid, onid;
	int nsvc;
	svc_t svc[MAX_SVC];
	uint32_t sdt_seen;
	int sdt_done;
} mux_t;

#define MAX_NET 512
#define MAX_NETTS 64
typedef struct { uint16_t onid, tsid; uint32_t freq, bw; } netts_t;

typedef struct {
	dvb_event e;
	int used;
} ev_slot;

struct dvb_ctx {
	rtlsdr_dev_t *dev;
	pthread_t thr;
	volatile int running;
	pthread_mutex_t usb_lk, rx_lk, out_lk;
	uint32_t cur_freq, cur_bw;
	int ppm;                 /* applied frequency correction (crystal error) */

	int discard;
	uint8_t carry[188];
	int carry_n;
	sect_t *sect[8192];
	uint8_t is_pmt[8192];
	uint8_t last_cc[8192];
	uint64_t pkt_total, pkt_err;
	uint64_t per_total0, per_err0;
	mux_t mux;

	int sel_sid;
	uint8_t fwd[8192];
	uint8_t pat_cc;
	dvb_ts_cb cb;
	void *cb_user;
	FILE *rec;
	uint8_t *obuf;
	size_t obuf_n, obuf_cap;

	ev_slot *ev;
	int nev, evcap;
	unsigned epg_ver, epg_sections;
	int64_t tdt;
	dvb_netsvc net[MAX_NET];
	int nnet;
	netts_t netts[MAX_NETTS];
	int nnetts;
	pthread_mutex_t net_lk;
	FILE *raw;          /* research: every received TS packet, including damaged ones */
	/* channel energy: raw I/Q bytes taken from the running stream while the demodulator is in SDR mode */
	int iq_on;
	uint8_t *iq_buf;
	size_t iq_need, iq_got, iq_skip;
	int user_gain;
	int auto_gain;                     /* gain in use when user_gain < 0 (own control, not the tuner AGC) */
	struct { uint32_t f; int g; } ag_cache[16]; int ag_next;
	int known_mode_gi;  /* FFT mode + guard interval seen on a locked multiplex (-1 unknown) */
	int def0a;          /* tuner reg 0x0a after init (filter calibration) */
	dvb_tuning tun;
};

static int64_t now_s(void) { return (int64_t)time(NULL); }

/* ---- demod register access ---- */

static uint8_t drd(dvb_ctx *c, uint16_t reg)
{
	return rtlsdr_demod_read_reg(c->dev, reg >> 8, reg & 0xff, 1) & 0xff;
}

static void dwr(dvb_ctx *c, uint16_t reg, uint8_t v)
{
	rtlsdr_demod_write_reg(c->dev, reg >> 8, reg & 0xff, v, 1);
}

static uint32_t frd(dvb_ctx *c, field_t f)
{
	int len = (f.msb >> 3) + 1;
	uint32_t raw = 0, mask = (uint32_t)((1ull << (f.msb - f.lsb + 1)) - 1);
	for (int i = 0; i < len; i++)
		raw = (raw << 8) | drd(c, f.addr + i);
	return (raw >> f.lsb) & mask;
}

static void fwr(dvb_ctx *c, field_t f, uint32_t v)
{
	int len = (f.msb >> 3) + 1;
	uint32_t raw = 0, mask = (uint32_t)((1ull << (f.msb - f.lsb + 1)) - 1);
	uint8_t old[4];
	for (int i = 0; i < len; i++) {
		old[i] = drd(c, f.addr + i);
		raw = (raw << 8) | old[i];
	}
	raw = (raw & ~(mask << f.lsb)) | ((v & mask) << f.lsb);
	for (int i = 0; i < len; i++) {
		uint8_t b = (raw >> ((len - 1 - i) * 8)) & 0xff;
		if (b != old[i])
			dwr(c, f.addr + i, b);
	}
}

static void demod_init_usb(dvb_ctx *c, int usb)
{
	if (usb) {
		rtlsdr_write_reg(c->dev, USBB, USB_SYSCTL, 0x09, 1);
		rtlsdr_write_reg(c->dev, USBB, USB_EPA_MAXPKT, 0x0002, 2);
		rtlsdr_write_reg(c->dev, USBB, USB_EPA_FIFO_CFG, 0x1400, 2);
	}

	/* hardware reset of the demodulator: librtlsdr put it into SDR mode */
	rtlsdr_write_reg(c->dev, SYSB, DEMOD_CTL, 0xc8, 1);
	usleep(20000);
	rtlsdr_write_reg(c->dev, SYSB, DEMOD_CTL, 0xe8, 1);
	usleep(20000);

	if (drd(c, 0x1b1) != 0x1f) {
		static const uint8_t r115[4] = {0x06, 0x3f, 0xce, 0xcc};
		dwr(c, 0x061, 0xe0);
		dwr(c, 0x019, 0x20);
		dwr(c, 0x017, 0x11); dwr(c, 0x018, 0x10);
		dwr(c, 0x192, 0x00); dwr(c, 0x193, 0x0f); dwr(c, 0x194, 0xff);
		dwr(c, 0x13e, 0x40); dwr(c, 0x13f, 0x00);
		for (int i = 0; i < 4; i++) dwr(c, 0x115 + i, r115[i]);
		dwr(c, 0x1b1, 0x1f);
		dwr(c, 0x008, 0x0d);
		dwr(c, 0x006, 0x80);
		dwr(c, 0x104, 0xc0);
	}
	fwr(c, SOFT_RST, 0);
	for (size_t i = 0; i < sizeof(init_regs) / sizeof(init_regs[0]); i++)
		fwr(c, init_regs[i].f, init_regs[i].v);
}

static void demod_init(dvb_ctx *c) { demod_init_usb(c, 1); }

static void demod_set_frontend(dvb_ctx *c, uint32_t bw, int32_t if_off)
{
	int idx = bw <= 6000000 ? 0 : (bw <= 7000000 ? 1 : 2);
	uint64_t bw_mode = idx == 0 ? 48000000 : (idx == 1 ? 56000000 : 64000000);
	uint32_t if_freq = (uint32_t)((int32_t)(bw > 6000000 ? 4570000 : 3570000) + if_off);
	uint64_t v;

	fwr(c, EN_BBIN, 0);
	fwr(c, SPEC_INV, 1);
	v = (uint64_t)(if_freq % RTL_XTAL) * 0x400000 / RTL_XTAL;
	fwr(c, PSET_IFFREQ, (uint32_t)(-(int64_t)v) & 0x3fffff);
	for (int j = 0; j < 32; j++)
		dwr(c, 0x11c + j, bw_params[idx][j]);
	v = (uint64_t)RTL_XTAL * 7 * 0x400000 / bw_mode;
	fwr(c, RSAMP_RATIO, (uint32_t)v & 0x3ffffff);
	v = (bw_mode << 20) / ((uint64_t)RTL_XTAL * 7);
	fwr(c, CFREQ_OFF_RATIO, (uint32_t)(-(int64_t)v) & 0xfffff);
	fwr(c, SOFT_RST, 1);
	fwr(c, SOFT_RST, 0);
}

/* ---- CRC / text ---- */

static uint32_t crc_tab[256];
static pthread_once_t crc_once = PTHREAD_ONCE_INIT;
static void crc_init(void)
{
	for (uint32_t i = 0; i < 256; i++) {
		uint32_t k = i << 24;
		for (int j = 0; j < 8; j++)
			k = (k & 0x80000000) ? (k << 1) ^ 0x04c11db7 : k << 1;
		crc_tab[i] = k;
	}
}
static uint32_t crc32_mpeg(const uint8_t *d, int n)
{
	uint32_t k = 0xffffffff;
	while (n--)
		k = (k << 8) ^ crc_tab[((k >> 24) ^ *d++) & 0xff];
	return k;
}

/* DVB string (EN 300 468 annex A) -> UTF-8 */
static void dvb_text(const uint8_t *s, int n, char *out, size_t osz)
{
	char tmp[4096];
	char csb[24];
	const char *cs = "ISO-8859-1";
	int t = 0, wide = 0;

	out[0] = 0;
	if (n <= 0 || osz < 2) return;
	if (s[0] < 0x20) {
		if (s[0] >= 0x01 && s[0] <= 0x0b) { snprintf(csb, sizeof csb, "ISO-8859-%d", s[0] + 4); cs = csb; s++; n--; }
		else if (s[0] == 0x10 && n >= 3) { snprintf(csb, sizeof csb, "ISO-8859-%d", s[2]); cs = csb; s += 3; n -= 3; }
		else if (s[0] == 0x11) { cs = "UCS-2BE"; wide = 1; s++; n--; }
		else if (s[0] == 0x15) { cs = "UTF-8"; wide = 1; s++; n--; }
		else { s++; n--; }
	}
	for (int i = 0; i < n && t < (int)sizeof(tmp) - 1; i++) {
		uint8_t ch = s[i];
		if (!wide) {
			if (ch == 0x8a) { tmp[t++] = '\n'; continue; }
			if (ch >= 0x80 && ch <= 0x9f) continue;
			if (ch < 0x20) continue;
		}
		tmp[t++] = (char)ch;
	}
#if defined(__ANDROID__)
	{
		int part = 1, ucs = 0, u8 = 0;
		if (!strncmp(cs, "ISO-8859-", 9)) part = atoi(cs + 9);
		else if (!strcmp(cs, "UCS-2BE")) ucs = 1;
		else if (!strcmp(cs, "UTF-8")) u8 = 1;
		charset_to_utf8(part, ucs, u8, (const unsigned char *)tmp, (size_t)t, out, osz);
	}
#elif defined(_WIN32)
	{
		/* code page conversion through UTF-16 */
		int cp = 28591;
		wchar_t wbuf[4096];
		int wn = 0;
		if (!strncmp(cs, "ISO-8859-", 9)) cp = 28590 + atoi(cs + 9);
		else if (!strcmp(cs, "UTF-8")) cp = CP_UTF8;
		if (!strcmp(cs, "UCS-2BE")) {
			for (int i = 0; i + 1 < t && wn < 4095; i += 2) wbuf[wn++] = (wchar_t)(((uint8_t)tmp[i] << 8) | (uint8_t)tmp[i + 1]);
		} else {
			wn = MultiByteToWideChar(cp, 0, tmp, t, wbuf, 4095);
			if (wn <= 0) wn = MultiByteToWideChar(28591, 0, tmp, t, wbuf, 4095);
		}
		int on = wn > 0 ? WideCharToMultiByte(CP_UTF8, 0, wbuf, wn, out, (int)osz - 1, NULL, NULL) : 0;
		out[on > 0 ? on : 0] = 0;
	}
#else
	iconv_t ic = iconv_open("UTF-8", cs);
	if (ic == (iconv_t)-1) {
		snprintf(out, osz, "%.*s", t, tmp);
	} else {
		char *ip = tmp, *op = out;
		size_t il = (size_t)t, ol = osz - 1;
		while (il > 0) {
			if (iconv(ic, &ip, &il, &op, &ol) == (size_t)-1) {
				if (errno == E2BIG) break;
				ip++; il--;
			}
		}
		*op = 0;
		iconv_close(ic);
	}
#endif
	size_t L = strlen(out);
	while (L && (out[L - 1] == ' ' || out[L - 1] == '\n')) out[--L] = 0;
}

static int bcd(uint8_t b) { return (b >> 4) * 10 + (b & 0x0f); }

static int64_t dvb_time(const uint8_t *p)
{
	int mjd = (p[0] << 8) | p[1];
	if (mjd == 0xffff || mjd == 0) return 0;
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
	return (int64_t)timegm(&tm);
}

/* ---- services ---- */

static svc_t *svc_get(dvb_ctx *c, uint16_t sid, int create)
{
	for (int i = 0; i < c->mux.nsvc; i++)
		if (c->mux.svc[i].sid == sid) return &c->mux.svc[i];
	if (!create || c->mux.nsvc >= MAX_SVC) return NULL;
	svc_t *s = &c->mux.svc[c->mux.nsvc++];
	memset(s, 0, sizeof(*s));
	s->sid = sid;
	s->lcn = -1;
	return s;
}

static void out_put(dvb_ctx *c, const uint8_t *p)
{
	if (c->obuf_n + 188 > c->obuf_cap) {
		size_t nc = c->obuf_cap ? c->obuf_cap * 2 : (1 << 20);
		uint8_t *nb = realloc(c->obuf, nc);
		if (!nb) return;
		c->obuf = nb;
		c->obuf_cap = nc;
	}
	memcpy(c->obuf + c->obuf_n, p, 188);
	c->obuf_n += 188;
}

static void emit_pat(dvb_ctx *c)
{
	svc_t *s = c->sel_sid >= 0 ? svc_get(c, (uint16_t)c->sel_sid, 0) : NULL;
	uint8_t p[188];
	if (!s || !s->pmt_pid) return;
	memset(p, 0xff, sizeof p);
	p[0] = 0x47; p[1] = 0x40; p[2] = 0x00; p[3] = 0x10 | (c->pat_cc++ & 0x0f);
	p[4] = 0;
	uint8_t *t = p + 5;
	t[0] = 0x00; t[1] = 0xb0; t[2] = 13;
	t[3] = (uint8_t)(c->mux.tsid >> 8); t[4] = (uint8_t)c->mux.tsid;
	t[5] = 0xc1; t[6] = 0; t[7] = 0;
	t[8] = s->sid >> 8; t[9] = s->sid & 0xff;
	t[10] = 0xe0 | (s->pmt_pid >> 8); t[11] = s->pmt_pid & 0xff;
	uint32_t k = crc32_mpeg(t, 12);
	t[12] = k >> 24; t[13] = k >> 16; t[14] = k >> 8; t[15] = k;
	out_put(c, p);
}

static void update_fwd(dvb_ctx *c)
{
	memset(c->fwd, 0, sizeof c->fwd);
	svc_t *s = c->sel_sid >= 0 ? svc_get(c, (uint16_t)c->sel_sid, 0) : NULL;
	if (!s) return;
	if (s->pmt_pid) c->fwd[s->pmt_pid] = 1;
	if (s->have_pmt) {
		if (s->pcr_pid && s->pcr_pid < 0x1fff) c->fwd[s->pcr_pid] = 1;
		for (int i = 0; i < s->nes; i++) c->fwd[s->es_pid[i]] = s->es_video[i] ? 2 : 1;
	}
	c->fwd[0x14] = 1;
}

/* ---- EPG ---- */

static ev_slot *ev_find(dvb_ctx *c, uint16_t onid, uint16_t tsid, uint16_t sid, uint16_t eid)
{
	for (int i = 0; i < c->nev; i++) {
		dvb_event *e = &c->ev[i].e;
		if (c->ev[i].used && e->event_id == eid && e->sid == sid && e->tsid == tsid && e->onid == onid)
			return &c->ev[i];
	}
	return NULL;
}

static void ev_prune(dvb_ctx *c)
{
	int64_t cutoff = now_s() - 6 * 3600;
	int j = 0;
	for (int i = 0; i < c->nev; i++) {
		if (c->ev[i].used && c->ev[i].e.start + c->ev[i].e.duration < cutoff) {
			free(c->ev[i].e.title);
			free(c->ev[i].e.text);
			continue;
		}
		c->ev[j++] = c->ev[i];
	}
	c->nev = j;
}

static void ev_store(dvb_ctx *c, uint16_t onid, uint16_t tsid, uint16_t sid, uint16_t eid,
	int64_t start, int dur, const char *title, const char *text, int content, int rating)
{
	ev_slot *s = ev_find(c, onid, tsid, sid, eid);
	if (!s) {
		/* same service and start time with a different id replaces the old event */
		for (int i = 0; i < c->nev; i++) {
			dvb_event *e = &c->ev[i].e;
			if (e->sid == sid && e->tsid == tsid && e->onid == onid && e->start == start) { s = &c->ev[i]; break; }
		}
	}
	if (!s) {
		if (c->nev == c->evcap) {
			if (c->evcap >= 60000) ev_prune(c);
			if (c->nev == c->evcap) {
				int nc = c->evcap ? c->evcap * 2 : 1024;
				ev_slot *n = realloc(c->ev, sizeof(ev_slot) * nc);
				if (!n) return;
				c->ev = n;
				c->evcap = nc;
			}
		}
		s = &c->ev[c->nev++];
		memset(s, 0, sizeof *s);
		s->used = 1;
	}
	dvb_event *e = &s->e;
	int changed = !e->title || e->start != start || e->duration != dur || strcmp(e->title, title) != 0 ||
		(text[0] && (!e->text || strcmp(e->text, text) != 0));
	e->onid = onid; e->tsid = tsid; e->sid = sid; e->event_id = eid;
	e->start = start; e->duration = dur;
	if (content >= 0) e->content = content;
	else if (!e->title) e->content = -1;
	if (rating) e->rating = rating;
	if (!e->title || strcmp(e->title, title) != 0) { free(e->title); e->title = strdup(title); }
	/* keep the longer description (schedule tables often carry extended text) */
	if (!e->text || (text[0] && strlen(text) >= strlen(e->text) && strcmp(e->text, text) != 0)) {
		free(e->text);
		e->text = strdup(text);
	}
	if (changed) c->epg_ver++;
}

static void parse_eit(dvb_ctx *c, const uint8_t *s, int len)
{
	const uint8_t *end = s + len - 4;
	uint16_t sid = (s[3] << 8) | s[4];
	uint16_t tsid = (s[8] << 8) | s[9];
	uint16_t onid = (s[10] << 8) | s[11];
	const uint8_t *p = s + 14;
	char title[512], text[4096], ext[4096], tmp[2048];

	c->epg_sections++;
	while (p + 12 <= end) {
		uint16_t eid = (p[0] << 8) | p[1];
		int64_t start = dvb_time(p + 2);
		int dur = bcd(p[7]) * 3600 + bcd(p[8]) * 60 + bcd(p[9]);
		int dll = ((p[10] & 0x0f) << 8) | p[11];
		const uint8_t *d = p + 12, *de = p + 12 + dll;
		if (de > end) break;
		int content = -1, rating = 0;
		title[0] = text[0] = ext[0] = 0;
		while (d + 2 <= de) {
			int tag = d[0], dl = d[1];
			const uint8_t *b = d + 2;
			if (b + dl > de) break;
			if (tag == 0x4d && dl >= 5) {
				int nl = b[3];
				if (4 + nl <= dl) {
					dvb_text(b + 4, nl, title, sizeof title);
					if (4 + nl < dl) {
						int tl = b[4 + nl];
						if (5 + nl + tl <= dl) dvb_text(b + 5 + nl, tl, text, sizeof text);
					}
				}
			} else if (tag == 0x4e && dl >= 6) {
				int items = b[4];
				const uint8_t *q = b + 5 + items;
				if (q < b + dl) {
					int tl = q[0];
					if (q + 1 + tl <= b + dl) {
						dvb_text(q + 1, tl, tmp, sizeof tmp);
						strncat(ext, tmp, sizeof ext - strlen(ext) - 1);
					}
				}
			} else if (tag == 0x54 && dl >= 2) {
				content = b[0];
			} else if (tag == 0x55 && dl >= 4) {
				int r = b[3];
				if (r >= 1 && r <= 0x0f) rating = r + 3;
			}
			d += 2 + dl;
		}
		if (start && title[0]) {
			if (ext[0] && strlen(ext) > strlen(text)) {
				if (text[0] && strncmp(ext, text, strlen(text)) != 0) {
					char both[8192];
					snprintf(both, sizeof both, "%s\n%s", text, ext);
					ev_store(c, onid, tsid, sid, eid, start, dur, title, both, content, rating);
				} else {
					ev_store(c, onid, tsid, sid, eid, start, dur, title, ext, content, rating);
				}
			} else {
				ev_store(c, onid, tsid, sid, eid, start, dur, title, text, content, rating);
			}
		}
		p = de;
	}
}

/* ---- network directory ---- */

static dvb_netsvc *net_get(dvb_ctx *c, uint16_t onid, uint16_t tsid, uint16_t sid)
{
	for (int i = 0; i < c->nnet; i++)
		if (c->net[i].onid == onid && c->net[i].tsid == tsid && c->net[i].sid == sid) return &c->net[i];
	if (c->nnet >= MAX_NET) return NULL;
	dvb_netsvc *n = &c->net[c->nnet++];
	memset(n, 0, sizeof *n);
	n->onid = onid; n->tsid = tsid; n->sid = sid; n->lcn = -1;
	return n;
}

static void netts_set(dvb_ctx *c, uint16_t onid, uint16_t tsid, uint32_t freq, uint32_t bw)
{
	for (int i = 0; i < c->nnetts; i++)
		if (c->netts[i].onid == onid && c->netts[i].tsid == tsid) { c->netts[i].freq = freq; c->netts[i].bw = bw; return; }
	if (c->nnetts >= MAX_NETTS) return;
	c->netts[c->nnetts++] = (netts_t){onid, tsid, freq, bw};
}

/* SDT actual or other: names of services of transport stream onid/tsid */
static void sdt_to_net(dvb_ctx *c, const uint8_t *s, const uint8_t *end, uint16_t tsid)
{
	uint16_t onid = (uint16_t)((s[8] << 8) | s[9]);
	pthread_mutex_lock(&c->net_lk);
	for (const uint8_t *p = s + 11; p + 5 <= end;) {
		int sid = (p[0] << 8) | p[1];
		int free_ca = (p[3] >> 4) & 1;
		int dll = ((p[3] & 0x0f) << 8) | p[4];
		const uint8_t *d = p + 5, *de = p + 5 + dll;
		if (de > end) break;
		dvb_netsvc *n = net_get(c, onid, tsid, (uint16_t)sid);
		if (n) n->scrambled = free_ca;
		while (n && d + 2 <= de) {
			int tag = d[0], dl = d[1];
			if (d + 2 + dl > de) break;
			if (tag == 0x48 && dl >= 3) {
				int pl = d[3];
				if (4 + pl < 2 + dl) {
					int nl = d[4 + pl];
					n->type = d[2];
					dvb_text(d + 4, pl, n->provider, sizeof n->provider);
					if (5 + pl + nl <= 2 + dl) dvb_text(d + 5 + pl, nl, n->name, sizeof n->name);
				}
			}
			d += 2 + dl;
		}
		p = de;
	}
	pthread_mutex_unlock(&c->net_lk);
}

/* NIT actual/other: frequency of every transport stream and logical channel numbers */
static void nit_to_net(dvb_ctx *c, const uint8_t *s, const uint8_t *end)
{
	int ndl = ((s[8] & 0x0f) << 8) | s[9];
	const uint8_t *p = s + 10 + ndl;
	if (p + 2 > end) return;
	int tsl = ((p[0] & 0x0f) << 8) | p[1];
	p += 2;
	const uint8_t *tend = p + tsl;
	if (tend > end) tend = end;
	pthread_mutex_lock(&c->net_lk);
	while (p + 6 <= tend) {
		uint16_t tsid = (uint16_t)((p[0] << 8) | p[1]), onid = (uint16_t)((p[2] << 8) | p[3]);
		int tdl = ((p[4] & 0x0f) << 8) | p[5];
		const uint8_t *d = p + 6, *de = p + 6 + tdl;
		if (de > tend) break;
		while (d + 2 <= de) {
			int tag = d[0], dl = d[1];
			if (d + 2 + dl > de) break;
			if (tag == 0x5a && dl >= 5) {
				uint32_t f = ((uint32_t)d[2] << 24) | ((uint32_t)d[3] << 16) | ((uint32_t)d[4] << 8) | d[5];
				static const uint32_t bws[4] = {8000000, 7000000, 6000000, 5000000};
				int bi = (d[6] >> 5) & 7;
				if (f) netts_set(c, onid, tsid, f * 10, bi < 4 ? bws[bi] : 8000000);
			} else if (tag == 0x83) {
				for (int k = 0; k + 4 <= dl; k += 4) {
					const uint8_t *q = d + 2 + k;
					int lcn = ((q[2] & 0x03) << 8) | q[3];
					dvb_netsvc *n = net_get(c, onid, tsid, (uint16_t)((q[0] << 8) | q[1]));
					if (n && lcn > 0) n->lcn = lcn;
				}
			}
			d += 2 + dl;
		}
		p = de;
	}
	pthread_mutex_unlock(&c->net_lk);
}

int dvb_get_network(dvb_ctx *c, dvb_netsvc *out, int max)
{
	int n = 0;
	pthread_mutex_lock(&c->net_lk);
	for (int i = 0; i < c->nnet && n < max; i++) {
		dvb_netsvc v = c->net[i];
		if (!v.name[0]) continue;                       /* only named services (from an SDT) */
		v.freq = 0; v.bw = 0;
		for (int k = 0; k < c->nnetts; k++)
			if (c->netts[k].onid == v.onid && c->netts[k].tsid == v.tsid) { v.freq = c->netts[k].freq; v.bw = c->netts[k].bw; }
		out[n++] = v;
	}
	pthread_mutex_unlock(&c->net_lk);
	return n;
}

int dvb_network_muxes(dvb_ctx *c, uint32_t *freq, uint32_t *bw, int max)
{
	int n = 0;
	pthread_mutex_lock(&c->net_lk);
	for (int k = 0; k < c->nnetts && n < max; k++) { freq[n] = c->netts[k].freq; bw[n] = c->netts[k].bw; n++; }
	pthread_mutex_unlock(&c->net_lk);
	return n;
}

/* ---- section dispatch ---- */

static void on_section(dvb_ctx *c, uint16_t pid, const uint8_t *s, int len)
{
	int tid = s[0];
	if (len < 12 || crc32_mpeg(s, len) != 0) return;
	int ext = (s[3] << 8) | s[4];
	int secnum = s[6], lastsec = s[7];
	const uint8_t *end = s + len - 4;

	if (pid == 0 && tid == 0x00) {
		c->mux.tsid = ext;
		for (const uint8_t *p = s + 8; p + 4 <= end; p += 4) {
			int prog = (p[0] << 8) | p[1];
			int ppid = ((p[2] & 0x1f) << 8) | p[3];
			if (prog == 0) continue;
			svc_t *sv = svc_get(c, (uint16_t)prog, 1);
			if (!sv) continue;
			if (sv->pmt_pid != ppid) { sv->pmt_pid = (uint16_t)ppid; sv->have_pmt = 0; }
			c->is_pmt[ppid] = 1;
		}
		c->mux.have_pat = 1;
		if (c->sel_sid >= 0) update_fwd(c);
	} else if (tid == 0x02 && c->is_pmt[pid]) {
		svc_t *sv = svc_get(c, (uint16_t)ext, 0);
		if (!sv || sv->pmt_pid != pid) return;
		sv->pcr_pid = ((s[8] & 0x1f) << 8) | s[9];
		int pil = ((s[10] & 0x0f) << 8) | s[11];
		const uint8_t *p = s + 12 + pil;
		sv->nes = 0;
		sv->has_video = sv->has_audio = 0;
		while (p + 5 <= end && sv->nes < 32) {
			int type = p[0];
			int epid = ((p[1] & 0x1f) << 8) | p[2];
			int eil = ((p[3] & 0x0f) << 8) | p[4];
			const uint8_t *d = p + 5, *de = p + 5 + eil;
			if (de > end) break;
			if (type == 0x01 || type == 0x02 || type == 0x1b || type == 0x24) sv->has_video = 1;
			if (type == 0x03 || type == 0x04 || type == 0x0f || type == 0x11 || type == 0x81 || type == 0x87) sv->has_audio = 1;
			while (d + 2 <= de) {
				int tag = d[0], dl = d[1];
				if (d + 2 + dl > de) break;
				if (tag == 0x6a || tag == 0x7a || tag == 0x7c) sv->has_audio = 1;
				d += 2 + dl;
			}
			sv->es_video[sv->nes] = (type == 0x01 || type == 0x02 || type == 0x1b || type == 0x24);
			sv->es_pid[sv->nes++] = (uint16_t)epid;
			p = de;
		}
		sv->have_pmt = 1;
		if (c->sel_sid == ext) update_fwd(c);
	} else if (pid == 0x11 && tid == 0x46) {
		sdt_to_net(c, s, end, (uint16_t)ext);                /* SDT other: another multiplex */
	} else if (pid == 0x10 && tid == 0x41) {
		nit_to_net(c, s, end);                               /* NIT other network */
	} else if (pid == 0x11 && tid == 0x42) {
		sdt_to_net(c, s, end, (uint16_t)ext);
		c->mux.onid = (s[8] << 8) | s[9];
		for (const uint8_t *p = s + 11; p + 5 <= end;) {
			int sid = (p[0] << 8) | p[1];
			int free_ca = (p[3] >> 4) & 1;
			int dll = ((p[3] & 0x0f) << 8) | p[4];
			const uint8_t *d = p + 5, *de = p + 5 + dll;
			if (de > end) break;
			svc_t *sv = svc_get(c, (uint16_t)sid, 1);
			if (sv) sv->scrambled = free_ca;
			while (sv && d + 2 <= de) {
				int tag = d[0], dl = d[1];
				if (d + 2 + dl > de) break;
				if (tag == 0x48 && dl >= 3) {
					int pl = d[3];
					if (4 + pl < 2 + dl) {
						int nl = d[4 + pl];
						sv->type = d[2];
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
		if (secnum < 32) c->mux.sdt_seen |= 1u << secnum;
		uint32_t want = lastsec >= 31 ? 0xffffffffu : ((1u << (lastsec + 1)) - 1);
		if ((c->mux.sdt_seen & want) == want) c->mux.sdt_done = 1;
	} else if (pid == 0x10 && tid == 0x40) {
		nit_to_net(c, s, end);
		int ndl = ((s[8] & 0x0f) << 8) | s[9];
		const uint8_t *p = s + 10 + ndl;
		if (p + 2 > end) return;
		int tsl = ((p[0] & 0x0f) << 8) | p[1];
		p += 2;
		const uint8_t *tend = p + tsl;
		if (tend > end) tend = end;
		while (p + 6 <= tend) {
			int tsid = (p[0] << 8) | p[1];
			int tdl = ((p[4] & 0x0f) << 8) | p[5];
			const uint8_t *d = p + 6, *de = p + 6 + tdl;
			if (de > tend) break;
			while (d + 2 <= de) {
				int tag = d[0], dl = d[1];
				if (d + 2 + dl > de) break;
				if (tag == 0x83 && tsid == c->mux.tsid) {
					for (int k = 0; k + 4 <= dl; k += 4) {
						const uint8_t *q = d + 2 + k;
						int sid = (q[0] << 8) | q[1];
						int lcn = ((q[2] & 0x03) << 8) | q[3];
						svc_t *sv = svc_get(c, (uint16_t)sid, 0);
						if (sv && lcn > 0) sv->lcn = lcn;
					}
				}
				d += 2 + dl;
			}
			p = de;
		}
	} else if (pid == 0x12 && tid >= 0x4e && tid <= 0x6f) {
		parse_eit(c, s, len);
	}
}

static void on_tdt(dvb_ctx *c, const uint8_t *s, int len)
{
	if (len >= 8 && (s[0] == 0x70 || s[0] == 0x73)) {
		int64_t t = dvb_time(s + 3);
		if (t) c->tdt = t;
	}
}

static void sect_push(dvb_ctx *c, uint16_t pid, sect_t *s, const uint8_t *d, int n)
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
			if (pid == 0x14) on_tdt(c, s->buf, s->len);
			else on_section(c, pid, s->buf, s->len);
			s->len = 0;
		}
	}
}

static void on_packet(dvb_ctx *c, const uint8_t *p)
{
	if (c->raw && !c->discard) fwrite(p, 1, 188, c->raw);
	int pid = ((p[1] & 0x1f) << 8) | p[2];
	c->pkt_total++;
	if (p[1] & 0x80) {
		/* uncorrectable packet: still hand it to the player (it conceals errors) instead of
		   dropping it, so weak channels show a damaged picture/sound rather than nothing */
		c->pkt_err++;
		/* video only: damaged audio headers crash/crackle the audio chain */
		if (c->sel_sid >= 0 && c->fwd[pid] == 2) out_put(c, p);
		return;
	}
	if (pid == 0x1fff) return;

	int afc = (p[3] >> 4) & 3;
	int cc = p[3] & 0x0f;
	int cc_ok = 1;
	if (afc & 1) {
		uint8_t lc = c->last_cc[pid];
		if (lc != 0xff && ((lc + 1) & 0x0f) != cc && lc != cc) { c->pkt_err++; cc_ok = 0; }
		c->last_cc[pid] = (uint8_t)cc;
	}

	if (pid == 0 || pid == 0x10 || pid == 0x11 || pid == 0x12 || pid == 0x14 || c->is_pmt[pid]) {
		if (!c->sect[pid]) c->sect[pid] = calloc(1, sizeof(sect_t));
		sect_t *s = c->sect[pid];
		if (s) {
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
							if (s->active && s->len > 0) sect_push(c, (uint16_t)pid, s, d, ptr);
							s->active = 1; s->len = 0;
							sect_push(c, (uint16_t)pid, s, d + ptr, n - ptr);
						}
					} else {
						sect_push(c, (uint16_t)pid, s, d, n);
					}
				}
			}
		}
	}

	if (c->sel_sid >= 0) {
		if (pid == 0) {
			if (p[1] & 0x40) emit_pat(c);
		} else if (c->fwd[pid]) {
			out_put(c, p);
		}
	}
}

static void ts_input(dvb_ctx *c, const uint8_t *b, size_t n)
{
	size_t i = 0;
	if (c->carry_n) {
		size_t need = 188 - (size_t)c->carry_n;
		if (n >= need) {
			memcpy(c->carry + c->carry_n, b, need);
			if (c->carry[0] == 0x47 && (n == need || b[need] == 0x47)) {
				on_packet(c, c->carry);
				i = need;
			}
			c->carry_n = 0;
		} else {
			memcpy(c->carry + c->carry_n, b, n);
			c->carry_n += (int)n;
			return;
		}
	}
	while (i + 188 <= n) {
		if (b[i] == 0x47 && (i + 188 == n || b[i + 188] == 0x47)) {
			on_packet(c, b + i);
			i += 188;
		} else {
			i++;
		}
	}
	if (i < n && b[i] == 0x47) {
		c->carry_n = (int)(n - i);
		memcpy(c->carry, b + i, (size_t)c->carry_n);
	}
}

static void mux_reset(dvb_ctx *c)
{
	memset(&c->mux, 0, sizeof c->mux);
	for (int i = 0; i < 8192; i++) {
		if (c->sect[i]) c->sect[i]->active = 0;
		c->is_pmt[i] = 0;
		c->last_cc[i] = 0xff;
	}
	c->carry_n = 0;
}

static void rx_cb(unsigned char *buf, uint32_t len, void *ctx)
{
	dvb_ctx *c = ctx;
	pthread_mutex_lock(&c->out_lk);
	pthread_mutex_lock(&c->rx_lk);
	c->obuf_n = 0;
	if (c->iq_on) {
		uint32_t o = 0;
		if (c->iq_skip) { o = c->iq_skip < len ? (uint32_t)c->iq_skip : len; c->iq_skip -= o; }
		size_t n = len - o;
		if (n > c->iq_need - c->iq_got) n = c->iq_need - c->iq_got;
		memcpy(c->iq_buf + c->iq_got, buf + o, n);
		c->iq_got += n;
		if (c->iq_got >= c->iq_need) c->iq_on = 0;
	} else if (!c->discard) ts_input(c, buf, len);
	dvb_ts_cb cb = c->cb;
	void *user = c->cb_user;
	pthread_mutex_unlock(&c->rx_lk);
	if (c->obuf_n) {
		if (cb) cb(c->obuf, c->obuf_n, user);
		if (c->rec && fwrite(c->obuf, 1, c->obuf_n, c->rec) != c->obuf_n) {
			fclose(c->rec);
			c->rec = NULL;
		}
	}
	pthread_mutex_unlock(&c->out_lk);
}

static void *rx_main(void *a)
{
	dvb_ctx *c = a;
	rtlsdr_read_async(c->dev, rx_cb, c, 12, 16 * 16384);
	c->running = 0;
	return NULL;
}

/* ---- public API ---- */

static void apply_gain(dvb_ctx *c, int gain);

int dvb_list_devices(dvb_devinfo *out, int max)
{
	int n = (int)rtlsdr_get_device_count();
	if (n > max) n = max;
	for (int i = 0; i < n; i++) {
		memset(&out[i], 0, sizeof out[i]);
		out[i].index = i;
		snprintf(out[i].name, sizeof out[i].name, "%s", rtlsdr_get_device_name((uint32_t)i));
		rtlsdr_get_device_usb_strings((uint32_t)i, out[i].manufacturer, out[i].product, out[i].serial);
	}
	return n;
}

extern int rtlsdr_wrap_fd;

dvb_ctx *dvb_open_fd(int fd, int gain, int bias, char *err, size_t errlen)
{
	rtlsdr_wrap_fd = fd;
	dvb_ctx *c = dvb_open(0, gain, bias, err, errlen);
	rtlsdr_wrap_fd = -1;
	return c;
}

dvb_ctx *dvb_open(int index, int gain, int bias, char *err, size_t errlen)
{
	pthread_once(&crc_once, crc_init);
	if (err && errlen) err[0] = 0;
	if (rtlsdr_wrap_fd < 0 && (int)rtlsdr_get_device_count() <= index) {
		if (err) snprintf(err, errlen, "no-device");
		return NULL;
	}
	dvb_ctx *c = calloc(1, sizeof *c);
	if (!c) return NULL;
	if (rtlsdr_open(&c->dev, (uint32_t)index) < 0) {
		if (err) snprintf(err, errlen, "busy");
		free(c);
		return NULL;
	}
	enum rtlsdr_tuner t = rtlsdr_get_tuner_type(c->dev);
	if (t != RTLSDR_TUNER_R820T && t != RTLSDR_TUNER_R828D) {
		if (err) snprintf(err, errlen, "unsupported-tuner");
		rtlsdr_close(c->dev);
		free(c);
		return NULL;
	}
	pthread_mutex_init(&c->usb_lk, NULL);
	pthread_mutex_init(&c->rx_lk, NULL);
	pthread_mutex_init(&c->out_lk, NULL);
	pthread_mutex_init(&c->net_lk, NULL);
	c->known_mode_gi = -1;
	c->sel_sid = -1;
	c->discard = 1;
	memset(c->last_cc, 0xff, sizeof c->last_cc);

	if (bias) rtlsdr_set_bias_tee(c->dev, 1);
	c->user_gain = gain;
	c->auto_gain = 297;
	apply_gain(c, gain);
	demod_init(c);
	rtlsdr_set_tuner_bandwidth(c->dev, 8000000);
	c->cur_bw = 8000000;
	c->def0a = rtlsdr_tuner_reg(c->dev, 0x0a, -1, 0);
	rtlsdr_reset_buffer(c->dev);
	c->running = 1;
	if (pthread_create(&c->thr, NULL, rx_main, c) != 0) {
		rtlsdr_close(c->dev);
		free(c);
		if (err) snprintf(err, errlen, "thread");
		return NULL;
	}
	return c;
}

void dvb_close(dvb_ctx *c)
{
	if (!c) return;
	dvb_record_stop(c);
	dvb_select_service(c, -1, NULL, NULL);
	rtlsdr_cancel_async(c->dev);
	pthread_join(c->thr, NULL);
	rtlsdr_close(c->dev);
	for (int i = 0; i < 8192; i++) free(c->sect[i]);
	for (int i = 0; i < c->nev; i++) { free(c->ev[i].e.title); free(c->ev[i].e.text); }
	free(c->ev);
	free(c->obuf);
	free(c);
}

int dvb_is_alive(dvb_ctx *c) { return c && c->running; }

extern int rtlsdr_use_usbdk;
void dvb_set_usbdk(int on) { rtlsdr_use_usbdk = on; }

extern int r82xx_vga_code;

/* gain in tenths of dB; above 49.6 dB the tuner IF VGA is raised from 16.3 dB in ~3.5 dB steps */
static void apply_gain(dvb_ctx *c, int gain)
{
	if (gain >= 0) {
		int extra = gain > 496 ? gain - 496 : 0;
		int code = 8 + (extra + 17) / 35;
		r82xx_vga_code = extra > 0 ? (code > 15 ? 15 : code) : -1;
		rtlsdr_set_tuner_gain_mode(c->dev, 1);
		rtlsdr_set_tuner_gain(c->dev, gain > 496 ? 496 : gain);
	} else {
		/* "automatic": our own choice per multiplex (auto_gain_search), never the R828D AGC.
		   The tuner AGC drives the gain to the top on a strong signal and the 8-bit ADC overloads:
		   measured with a directional antenna, no lock on 474/658 MHz and PER 0.5 on 570 MHz,
		   while a fixed 29.7 dB gave CNR 24-25 dB and PER 0. */
		r82xx_vga_code = -1;
		rtlsdr_set_tuner_gain_mode(c->dev, 1);
		rtlsdr_set_tuner_gain(c->dev, c->auto_gain > 0 ? c->auto_gain : 297);
	}
}

/* ---- own automatic gain: the gain with the best CNR of the multiplex just tuned ---- */
/* above 49.6 dB the IF VGA is raised (apply_gain), up to 56.6 dB here: only a weak multiplex climbs that far */
static const int ag_steps[] = {77, 125, 166, 207, 254, 297, 338, 372, 402, 445, 496, 531, 566};
#define AG_N ((int)(sizeof ag_steps / sizeof ag_steps[0]))

static int ag_cached(dvb_ctx *c, uint32_t f)
{
	for (int i = 0; i < 16; i++) if (c->ag_cache[i].f == f) return c->ag_cache[i].g;
	return 0;
}

static void ag_store(dvb_ctx *c, uint32_t f, int g)
{
	for (int i = 0; i < 16; i++) if (c->ag_cache[i].f == f) { c->ag_cache[i].g = g; return; }
	c->ag_cache[c->ag_next].f = f; c->ag_cache[c->ag_next].g = g;
	c->ag_next = (c->ag_next + 1) % 16;
}

static void ag_set(dvb_ctx *c, int g)
{
	pthread_mutex_lock(&c->usb_lk);
	c->auto_gain = g;
	apply_gain(c, -1);
	rtlsdr_set_i2c_repeater(c->dev, 0);
	pthread_mutex_unlock(&c->usb_lk);
}

/* CNR (dB) at the gain in use; settles in ~200 ms after a gain change. Heavy bit errors = overload. */
static double ag_score(dvb_ctx *c)
{
	double sum = 0; int n = 0, ber = 0;
	usleep(200000);
	for (int k = 0; k < 3; k++) {
		usleep(80000);
		pthread_mutex_lock(&c->usb_lk);
		int st = (int)frd(c, FSM_STAGE);
		if (st >= 10) {
			uint8_t t0 = drd(c, 0x33c);
			int con = (t0 >> 2) & 3, hie = (t0 >> 4) & 7;
			uint16_t raw = (uint16_t)((drd(c, 0x40c) << 8) | drd(c, 0x40d));
			static const double cst[3][4] = {
				{85387325, 85387325, 85387325, 85387325},
				{86676178, 86676178, 87167949, 87795660},
				{87659938, 87659938, 87885178, 88241743},
			};
			if (con < 3 && hie < 4 && raw) { sum += (cst[con][hie] / 16777216.0 - log10(raw)) * 10.0; n++; }
			int b = (drd(c, 0x34e) << 8) | drd(c, 0x34f);
			if (b > ber) ber = b;
		}
		pthread_mutex_unlock(&c->usb_lk);
	}
	if (!n) return -100;
	return sum / n - (ber > 10000 ? 3.0 : 0.0);
}

/* hill climb over ag_steps from the gain in use; only when the multiplex shows an OFDM signal */
static int auto_gain_search(dvb_ctx *c, uint32_t freq)
{
	pthread_mutex_lock(&c->usb_lk);
	int st = (int)frd(c, FSM_STAGE);
	pthread_mutex_unlock(&c->usb_lk);
	if (st < 10) return 0;                     /* no OFDM here: keep the scan fast */
	int i = 0;
	for (int k = 0; k < AG_N; k++) if (ag_steps[k] <= c->auto_gain) i = k;
	double best = ag_score(c);
	if (best <= -100) return 0;
	int moved = 0;
	for (int dir = 1; dir >= -1; dir -= 2) {
		while (i + dir >= 0 && i + dir < AG_N) {
			ag_set(c, ag_steps[i + dir]);
			double s = ag_score(c);
			if (s > best + 0.3) { best = s; i += dir; moved = 1; }
			else { ag_set(c, ag_steps[i]); break; }
		}
		if (moved) break;
	}
	ag_store(c, freq, ag_steps[i]);
	return 1;
}

void dvb_set_gain(dvb_ctx *c, int gain)
{
	pthread_mutex_lock(&c->usb_lk);
	c->user_gain = gain;
	if (c->tun.valid) { pthread_mutex_unlock(&c->usb_lk); return; }   /* boost profile owns the gain */
	apply_gain(c, gain);
	rtlsdr_set_i2c_repeater(c->dev, 0);
	pthread_mutex_unlock(&c->usb_lk);
}

int rtlsdr_set_lna_mix(rtlsdr_dev_t *dev, int lna, int mix);
void dvb_set_lna_mix(dvb_ctx *c, int lna, int mix)
{
	pthread_mutex_lock(&c->usb_lk);
	rtlsdr_set_lna_mix(c->dev, lna, mix);
	pthread_mutex_unlock(&c->usb_lk);
}

void dvb_set_bias_tee(dvb_ctx *c, int on)
{
	pthread_mutex_lock(&c->usb_lk);
	rtlsdr_set_bias_tee(c->dev, on);
	pthread_mutex_unlock(&c->usb_lk);
}

static int fsm(dvb_ctx *c)
{
	pthread_mutex_lock(&c->usb_lk);
	int st = (int)frd(c, FSM_STAGE);
	pthread_mutex_unlock(&c->usb_lk);
	return st;
}

static void tun_apply_locked(dvb_ctx *c);
static int drd_ok_mode(int m) { return m >= 0 && m <= 7; }
/* is the mode preset active (then the read-back mode is ours, not detected) */
static int drd_preset(dvb_ctx *c) { pthread_mutex_lock(&c->usb_lk); int v = drd(c, 0x15f) & 1; pthread_mutex_unlock(&c->usb_lk); return v; }

int dvb_tune(dvb_ctx *c, uint32_t freq, uint32_t bw, int timeout_ms)
{
	return dvb_tune_offset(c, freq, bw, c->tun.valid ? c->tun.lo : 0, timeout_ms);
}

/* tuner LO moved by lo_off Hz; the demodulator IF follows (LO is above RF, so IF = 4.57 MHz + lo_off) */
int dvb_tune_offset(dvb_ctx *c, uint32_t freq, uint32_t bw, int32_t lo_off, int timeout_ms)
{
	pthread_mutex_lock(&c->rx_lk);
	c->discard = 1;
	mux_reset(c);
	pthread_mutex_unlock(&c->rx_lk);

	pthread_mutex_lock(&c->usb_lk);
	if (bw != c->cur_bw) {
		rtlsdr_set_tuner_bandwidth(c->dev, bw);
		c->cur_bw = bw;
	}
	int own_agc = c->user_gain < 0 && !c->tun.valid;   /* own automatic gain, see auto_gain_search */
	if (own_agc) {
		int g = ag_cached(c, freq);
		c->auto_gain = g ? g : 297;
		apply_gain(c, -1);
	}
	dwr(c, 0x15f, (uint8_t)(drd(c, 0x15f) & ~1));   /* automatic mode detection first */
	int r = rtlsdr_set_center_freq(c->dev, (uint32_t)((int64_t)freq + lo_off));
	rtlsdr_set_i2c_repeater(c->dev, 0);
	demod_set_frontend(c, bw, lo_off);
	if (c->tun.valid) tun_apply_locked(c);   /* tuning resets image rejection etc. */
	pthread_mutex_unlock(&c->usb_lk);
	c->cur_freq = freq;

	int locked = 0, st = 0;
	if (r >= 0) {
		for (int t = 0; t < timeout_ms; t += 50) {
			usleep(50000);
			st = fsm(c);
			if (st == 11) { locked = 1; break; }
		}
		/* Weak signal: the automatic FFT-mode / guard-interval detection is usually what fails.
		   All multiplexes of a network use the same mode, so preset the one seen on a strong multiplex
		   (datasheet: dis_auto_scan page 1 0x5F bit 0, pset_mode_gi bits 3:1) and try again. */
		if (!locked && c->known_mode_gi >= 0 && timeout_ms >= 1000) {
			pthread_mutex_lock(&c->usb_lk);
			dwr(c, 0x15f, (uint8_t)(((c->known_mode_gi & 7) << 1) | 1));
			fwr(c, SOFT_RST, 1);
			fwr(c, SOFT_RST, 0);
			pthread_mutex_unlock(&c->usb_lk);
			for (int t = 0; t < timeout_ms; t += 50) {
				usleep(50000);
				if (fsm(c) == 11) { locked = 1; break; }
			}
			if (!locked) {
				/* back to automatic detection (maybe this multiplex uses another mode) */
				pthread_mutex_lock(&c->usb_lk);
				dwr(c, 0x15f, (uint8_t)(drd(c, 0x15f) & ~1));
				pthread_mutex_unlock(&c->usb_lk);
			}
		}
		if (locked) {
			pthread_mutex_lock(&c->usb_lk);
			int m = drd(c, 0x351) & 7;     /* mode_gi_idx: bit 2 = 8K, bits 1:0 = guard interval */
			pthread_mutex_unlock(&c->usb_lk);
			if ((drd_ok_mode(m)) && !(drd_preset(c))) c->known_mode_gi = m;
		}
		/* no OFDM at the start gain: maybe a weak multiplex, look again with more gain */
		if (own_agc && !locked && timeout_ms >= 1500 && !ag_cached(c, freq) && c->auto_gain < 445) {
			static const int up[] = {445, 531};
			for (int k = 0; k < 2; k++) {
				ag_set(c, up[k]);
				pthread_mutex_lock(&c->usb_lk);
				fwr(c, SOFT_RST, 1);
				fwr(c, SOFT_RST, 0);
				pthread_mutex_unlock(&c->usb_lk);
				int st = 0;
				for (int t = 0; t < 900 && st < 10; t += 50) { usleep(50000); st = fsm(c); }
				if (st >= 10) break;
			}
			pthread_mutex_lock(&c->usb_lk);
			int st = (int)frd(c, FSM_STAGE);
			pthread_mutex_unlock(&c->usb_lk);
			if (st < 10) ag_set(c, 297);
		}
		/* search once per multiplex; later tunes reuse the stored gain (zapping stays fast) */
		if (own_agc && timeout_ms >= 1000 && !ag_cached(c, freq) && auto_gain_search(c, freq)) {
			if (!locked) for (int t = 0; t < 2000; t += 50) { usleep(50000); if (fsm(c) == 11) { locked = 1; break; } }
		}
	}
	pthread_mutex_lock(&c->rx_lk);
	mux_reset(c);
	c->per_total0 = c->pkt_total;
	c->per_err0 = c->pkt_err;
	c->discard = 0;
	pthread_mutex_unlock(&c->rx_lk);
	return locked;
}

/* ---- channel energy (SDR mode): how far a multiplex is above the receiver noise, also when DVB-T cannot lock ---- */

#include <complex.h>
int rtlsdr_set_fir(rtlsdr_dev_t *dev);
#define EN_N 1024
static void en_fft(double complex *x, int n)
{
	for (int i = 1, j = 0; i < n; i++) { int b = n >> 1; for (; j & b; b >>= 1) j ^= b; j ^= b; if (i < j) { double complex t = x[i]; x[i] = x[j]; x[j] = t; } }
	for (int len = 2; len <= n; len <<= 1) {
		double complex w = cexp(-2 * M_PI * I / len);
		for (int i = 0; i < n; i += len) { double complex u = 1; for (int k = 0; k < len / 2; k++) { double complex a = x[i + k], b = x[i + k + len / 2] * u; x[i + k] = a + b; x[i + k + len / 2] = a - b; u *= w; } }
	}
}
/* averaged power per FFT bin of one 2.4 MS/s capture centred on f; fills the central 80 % of the bins (DC removed).
   The bytes come from the running USB stream (rx_cb), so the transfers are never stopped or restarted. */
#define EN_BYTES 131072
static int en_capture(dvb_ctx *c, uint32_t f, double *bins, int *nb)
{
	static uint8_t buf[EN_BYTES];
	if (rtlsdr_set_center_freq(c->dev, f) < 0) return -1;
	pthread_mutex_lock(&c->rx_lk);
	c->iq_buf = buf; c->iq_need = EN_BYTES; c->iq_got = 0; c->iq_skip = 98304;   /* ~20 ms settling after the retune */
	c->iq_on = 1;
	pthread_mutex_unlock(&c->rx_lk);
	int done = 0;
	for (int t = 0; t < 100 && !done; t++) {                 /* up to 1 s */
		usleep(10000);
		pthread_mutex_lock(&c->rx_lk);
		done = !c->iq_on;
		pthread_mutex_unlock(&c->rx_lk);
	}
	pthread_mutex_lock(&c->rx_lk);
	c->iq_on = 0;
	size_t got = c->iq_got;
	pthread_mutex_unlock(&c->rx_lk);
	if (got < EN_BYTES) return -1;
	static double p[EN_N]; memset(p, 0, sizeof p);
	double complex x[EN_N]; int frames = 0;
	for (size_t o = 0; o + EN_N * 2 <= got; o += EN_N * 2, frames++) {
		for (int i = 0; i < EN_N; i++) {
			double w = 0.5 - 0.5 * cos(2 * M_PI * i / EN_N);
			x[i] = ((buf[o + 2 * i] - 127.4) + I * (buf[o + 2 * i + 1] - 127.4)) * w;
		}
		en_fft(x, EN_N);
		for (int i = 0; i < EN_N; i++) p[i] += creal(x[i] * conj(x[i]));
	}
	*nb = 0;
	for (int i = EN_N / 10; i < EN_N - EN_N / 10; i++) {
		if (abs(i - EN_N / 2) < 4) continue;
		bins[(*nb)++] = p[(i + EN_N / 2) % EN_N] / frames;
	}
	return 0;
}
static int en_cmp(const void *a, const void *b) { double x = *(const double *)a, y = *(const double *)b; return x < y ? -1 : x > y; }

int dvb_channel_energy(dvb_ctx *c, uint32_t freq, uint32_t bw, double *above_db)
{
	if (!c || !above_db || !c->running) return -1;
	pthread_mutex_lock(&c->rx_lk);
	c->discard = 1;
	mux_reset(c);
	pthread_mutex_unlock(&c->rx_lk);

	pthread_mutex_lock(&c->usb_lk);
	/* demodulator to SDR (raw I/Q) mode - the demodulator part of rtlsdr_init_baseband() only: the USB endpoint is
	   left alone because the stream keeps running */
	dwr(c, 0x101, 0x14); dwr(c, 0x101, 0x10);
	dwr(c, 0x115, 0x00);
	for (int i = 0; i < 6; i++) dwr(c, 0x116 + i, 0x00);
	rtlsdr_set_fir(c->dev);
	dwr(c, 0x019, 0x05);
	dwr(c, 0x193, 0xf0); dwr(c, 0x194, 0x0f);
	dwr(c, 0x111, 0x00);
	dwr(c, 0x104, 0x00);
	dwr(c, 0x061, 0x60);
	dwr(c, 0x006, 0x80);
	dwr(c, 0x1b1, 0x1b);
	dwr(c, 0x00d, 0x83);
	rtlsdr_set_tuner_bandwidth(c->dev, 8000000);
	rtlsdr_set_sample_rate(c->dev, 2400000);
	rtlsdr_set_tuner_gain_mode(c->dev, 1);        /* fixed gain: all captures comparable */
	rtlsdr_set_tuner_gain(c->dev, 402);
	/* channel: three captures across the occupied band; reference: both sides of the channel */
	static double chb[3 * EN_N], refb[6 * EN_N];
	int nch = 0, nref = 0, nb, ok = 1;
	double half = bw * 0.38;                       /* DVB-T occupies ~0.95 of the channel */
	int32_t cs[3] = {(int32_t)(-half + 1.2e6), 0, (int32_t)(half - 1.2e6)};
	for (int k = 0; k < 3 && ok; k++) {
		if (en_capture(c, (uint32_t)((int64_t)freq + cs[k]), chb + nch, &nb) < 0) ok = 0; else nch += nb;
	}
	int32_t rs[4] = {-(int32_t)bw - 1200000, -(int32_t)bw / 2 - 1000000, (int32_t)bw / 2 + 1000000, (int32_t)bw + 1200000};
	for (int k = 0; k < 4 && ok; k++) {
		if (en_capture(c, (uint32_t)((int64_t)freq + rs[k]), refb + nref, &nb) < 0) ok = 0; else nref += nb;
	}
	double result = NAN;
	if (ok && nch > 0 && nref > 0) {
		/* channel: mean power; noise: 20th percentile of the surroundings (robust against neighbouring transmitters);
		   the 20th percentile of bins averaged over ~64 FFT frames sits ~0.84 sigma (1/sqrt(64)) below the mean noise */
		double m = 0; for (int i = 0; i < nch; i++) m += chb[i]; m /= nch;
		qsort(refb, (size_t)nref, sizeof(double), en_cmp);
		double floor_ = refb[nref / 5] / (1 - 0.84 / sqrt((double)(EN_BYTES / (2 * EN_N))));
		result = 10 * log10(m / (floor_ + 1e-12));
		if (result < 0) result = 0;
	}

	/* back to DVB-T on the same frequency (demodulator only, the USB stream was never touched) */
	demod_init_usb(c, 0);
	rtlsdr_set_tuner_bandwidth(c->dev, c->cur_bw);
	pthread_mutex_unlock(&c->usb_lk);
	apply_gain(c, c->user_gain);
	pthread_mutex_lock(&c->usb_lk);
	if (c->tun.valid) tun_apply_locked(c);
	pthread_mutex_unlock(&c->usb_lk);
	dvb_tune(c, c->cur_freq ? c->cur_freq : freq, c->cur_bw, 200);
	*above_db = result;
	return isnan(result) ? -1 : 0;
}

/* ---- frequency (crystal) correction ---- */

int dvb_get_ppm(dvb_ctx *c) { return c ? c->ppm : 0; }

void dvb_set_ppm(dvb_ctx *c, int ppm)
{
	if (!c) return;
	if (ppm < -200) ppm = -200;
	if (ppm > 200) ppm = 200;
	pthread_mutex_lock(&c->usb_lk);
	rtlsdr_set_freq_correction(c->dev, ppm);
	rtlsdr_set_i2c_repeater(c->dev, 0);
	c->ppm = ppm;
	pthread_mutex_unlock(&c->usb_lk);
	/* re-apply on the current channel so a running picture benefits immediately */
	if (c->cur_freq) dvb_tune_offset(c, c->cur_freq, c->cur_bw, c->tun.valid ? c->tun.lo : 0, 1500);
}

/* CNR on the current settings after a short settle; <0 if no lock */
static double cnr_now(dvb_ctx *c, int settle_ms)
{
	dvb_signal s;
	for (int t = 0; t < settle_ms; t += 100) {
		usleep(100000);
		dvb_get_signal(c, &s);
		if (s.locked && s.cnr > 0) break;
	}
	dvb_get_signal(c, &s);
	return s.locked ? s.cnr : -1.0;
}

/* Measure the tuner's crystal error from a strong multiplex and apply it as a ppm correction.
 * The signal is searched for over a range of LO offsets; the offset that gives the best carrier-to-noise
 * is the frequency error, converted to ppm (it scales with frequency, so one measurement corrects every
 * channel). On a TCXO unit (e.g. RTL-SDR Blog V4) the result is usually within a couple of ppm of zero. */
int dvb_calibrate_ppm(dvb_ctx *c, uint32_t freq, uint32_t bw, int *ppm_out,
                      volatile int *cancel, dvb_boost_cb cb, void *user)
{
	if (!c || !c->running || !freq) return -1;
	int saved = c->ppm;
	pthread_mutex_lock(&c->usb_lk);
	rtlsdr_set_freq_correction(c->dev, 0);     /* measure against an uncorrected clock */
	rtlsdr_set_i2c_repeater(c->dev, 0);
	pthread_mutex_unlock(&c->usb_lk);
	c->ppm = 0;

	/* coarse sweep +/-50 kHz, then a fine sweep around the best offset */
	int best_off = 0; double best_cnr = -1; int found = 0;
	int steps_coarse = 21, done = 0, total = steps_coarse + 13;
	for (int i = 0; i < steps_coarse; i++) {
		if (cancel && *cancel) goto cancelled;
		int off = -50000 + i * 5000;
		dvb_tune_offset(c, freq, bw, off, 1200);
		double cn = cnr_now(c, 600);
		if (cn > best_cnr) { best_cnr = cn; best_off = off; found = cn > 0; }
		if (cb) cb(user, (++done) * 100 / total);
	}
	if (found) {
		int c0 = best_off;
		for (int i = -6; i <= 6; i++) {
			if (cancel && *cancel) goto cancelled;
			int off = c0 + i * 1000;
			dvb_tune_offset(c, freq, bw, off, 1200);
			double cn = cnr_now(c, 600);
			if (cn > best_cnr) { best_cnr = cn; best_off = off; }
			if (cb) cb(user, (++done) * 100 / total);
		}
	}
	if (!found) {                               /* no lock anywhere: restore and report failure */
		dvb_set_ppm(c, saved);
		return -1;
	}

	int ppm = (int)lround((double)best_off * 1e6 / (double)freq);
	/* verify the sign: apply the correction, retune on-channel, and keep it only if it is not worse
	 * than the opposite sign (set_freq_correction's sign convention is thus self-checked, not assumed) */
	dvb_set_ppm(c, ppm);
	double cn_pos = cnr_now(c, 800);
	dvb_set_ppm(c, -ppm);
	double cn_neg = cnr_now(c, 800);
	if (cn_pos >= cn_neg) { dvb_set_ppm(c, ppm); }
	else { ppm = -ppm; }
	if (ppm_out) *ppm_out = ppm;
	if (cb) cb(user, 100);
	return 1;

cancelled:
	dvb_set_ppm(c, saved);
	return -1;
}

/* ---- signal boost ---- */

typedef struct { const char *name; int kind; int reg, a, b; int vals[24]; int n; } bknob_t;
enum { BK_LNA, BK_MIX, BK_TUNER, BK_DEMOD, BK_LO };
/* tuner: reg, mask, shift;  demod: addr, msb, lsb.  Order = order of the fields in dvb_tuning after 'valid'. */
static const bknob_t bknobs[DVB_TUNING_NKNOBS] = {
	{"lna", BK_LNA, 0, 0, 0, {15, 14, 13, 12, 11, 10, 9, 8, 7, 6}, 10},
	{"mix", BK_MIX, 0, 0, 0, {15, 14, 13, 12, 11, 10, 9, 8, 7, 6}, 10},
	{"vga", BK_TUNER, 0x0c, 0x0f, 0, {5, 6, 7, 8, 9, 10, 11, 12}, 8},
	{"lo", BK_LO, 0, 0, 0, {-300000, -200000, -100000, 0, 100000, 200000, 300000}, 7},
	{"lpf", BK_TUNER, 0x0b, 0xe0, 5, {0, 1, 2}, 3},
	{"filtcal", BK_TUNER, 0x0a, 0x0f, 0, {0, 2, 4, 6, 8, 10, 12, 15}, 8},
	{"hpf", BK_TUNER, 0x0b, 0x0f, 0, {6, 8, 10, 11, 12, 13, 15}, 7},
	{"filtgain", BK_TUNER, 0x0a, 0x10, 4, {0, 1}, 2},
	{"imrph", BK_TUNER, 0x08, 0x3f, 0, {0, 4, 8, 12, 16, 24, 32, 36, 40, 44, 48, 56}, 12},
	{"imrgn", BK_TUNER, 0x09, 0x3f, 0, {0, 4, 8, 12, 16, 24, 32, 36, 40, 44, 48, 56}, 12},
	{"dagc", BK_DEMOD, 0x112, 7, 0, {0x20, 0x30, 0x39, 0x48, 0x58}, 5},
	{"trkp", BK_DEMOD, 0x16f, 2, 0, {2, 3, 4, 5, 6}, 5},
	{"trki", BK_DEMOD, 0x170, 5, 3, {4, 5, 6, 7}, 4},
	{"crthd", BK_DEMOD, 0x176, 7, 6, {0, 1, 2}, 3},
	/* RTL2832U datasheet: en_inc (page 1 0x5D bit 0), en_cci (page 1 0x40 bit 1), en_aci (page 1 0x15 bit 1),
	   loop_gain3 (AAGC loop gain used "for existing interference") */
	{"inc", BK_DEMOD, 0x15d, 0, 0, {1, 0}, 2},
	{"cci", BK_DEMOD, 0x140, 1, 1, {1, 0}, 2},
	{"aci", BK_DEMOD, 0x115, 1, 1, {1, 0}, 2},
	{"lg3", BK_DEMOD, 0x1c8, 4, 0, {0x10, 0x14, 0x18, 0x1c}, 4},
};

static int *tun_field(dvb_tuning *t, int i) { return &t->lna + i; }

/* apply one knob; usb_lk held */
static void bk_apply_locked(dvb_ctx *c, int i, int v)
{
	const bknob_t *k = &bknobs[i];
	switch (k->kind) {
	case BK_LNA: rtlsdr_set_lna_mix(c->dev, v, c->tun.mix); break;
	case BK_MIX: rtlsdr_set_lna_mix(c->dev, c->tun.lna, v); break;
	case BK_TUNER: rtlsdr_tuner_reg(c->dev, k->reg, v << k->b, k->a); break;
	case BK_DEMOD: { field_t f = {(uint16_t)k->reg, (uint8_t)k->a, (uint8_t)k->b}; fwr(c, f, (uint32_t)v); break; }
	default: break;
	}
}

static void tun_apply_locked(dvb_ctx *c)
{
	r82xx_vga_code = -1;
	rtlsdr_set_tuner_gain_mode(c->dev, 1);
	for (int i = 0; i < DVB_TUNING_NKNOBS; i++) bk_apply_locked(c, i, *tun_field(&c->tun, i));
	rtlsdr_set_i2c_repeater(c->dev, 0);
	fwr(c, SOFT_RST, 1);
	fwr(c, SOFT_RST, 0);
}

void dvb_set_tuning(dvb_ctx *c, const dvb_tuning *t)
{
	pthread_mutex_lock(&c->usb_lk);
	int was = c->tun.valid;
	if (t && t->valid) c->tun = *t;
	else {
		memset(&c->tun, 0, sizeof c->tun);
		if (was) {
			/* back to normal: default filter / IMR / demod values, user gain. The next dvb_tune()
			   rewrites the tuner PLL/IMR; filter and demod fields are restored here. */
			dvb_tuning d = {0};
			d.dagc = 0x39; d.trkp = 4; d.trki = 7; d.crthd = 1; d.inc = 1; d.cci = 1; d.aci = 1; d.lg3 = 0x18;
			rtlsdr_tuner_reg(c->dev, 0x0b, c->cur_bw > 7000000 ? 0x0b : 0x2a, 0xef);
			if (c->def0a >= 0) rtlsdr_tuner_reg(c->dev, 0x0a, c->def0a, 0x1f);
			for (int i = 10; i < DVB_TUNING_NKNOBS; i++) {
				const bknob_t *k = &bknobs[i];
				field_t f = {(uint16_t)k->reg, (uint8_t)k->a, (uint8_t)k->b};
				fwr(c, f, (uint32_t)*tun_field(&d, i));
			}
			apply_gain(c, c->user_gain);
			rtlsdr_set_i2c_repeater(c->dev, 0);
		}
	}
	pthread_mutex_unlock(&c->usb_lk);
}

typedef struct { double per, ber, cnr, lock; } bmeas_t;

/* measures with its own packet counters (the UI keeps polling dvb_get_signal meanwhile) */
static bmeas_t bk_measure(dvb_ctx *c, int ms, volatile int *cancel)
{
	bmeas_t m = {0};
	for (int t = 0; t < 2500 && !(cancel && *cancel); t += 100) { if (fsm(c) == 11) break; usleep(100000); }
	usleep(500000);
	pthread_mutex_lock(&c->rx_lk);
	uint64_t t0 = c->pkt_total, e0 = c->pkt_err;
	pthread_mutex_unlock(&c->rx_lk);
	int n = 0, nc = 0;
	for (int t = 0; t < ms && !(cancel && *cancel); t += 250, n++) {
		usleep(250000);
		pthread_mutex_lock(&c->usb_lk);
		int st = (int)frd(c, FSM_STAGE);
		if (st >= 10) {
			uint8_t t0r = drd(c, 0x33c);
			int con = (t0r >> 2) & 3, hie = (t0r >> 4) & 7;
			static const double cst[3][4] = {
				{85387325, 85387325, 85387325, 85387325},
				{86676178, 86676178, 87167949, 87795660},
				{87659938, 87659938, 87885178, 88241743},
			};
			uint16_t raw = (uint16_t)((drd(c, 0x40c) << 8) | drd(c, 0x40d));
			if (con < 3 && hie < 4 && raw) { m.cnr += (cst[con][hie] / 16777216.0 - log10(raw)) * 10.0; nc++; }
		}
		m.ber += (drd(c, 0x34e) << 8) | drd(c, 0x34f);
		m.lock += st == 11;
		pthread_mutex_unlock(&c->usb_lk);
	}
	pthread_mutex_lock(&c->rx_lk);
	uint64_t dt = c->pkt_total - t0, de = c->pkt_err - e0;
	pthread_mutex_unlock(&c->rx_lk);
	if (n) { m.ber /= n; m.lock /= n; }
	m.cnr = nc ? m.cnr / nc : 0;
	m.per = dt ? (double)de / (double)dt : 1.0;
	if (m.per > 1) m.per = 1;
	return m;
}

static int bk_better(bmeas_t a, bmeas_t b)
{
	if (a.lock < b.lock - 0.2) return 0;
	if (a.lock > b.lock + 0.2) return 1;
	if (a.per < b.per - 0.04) return 1;
	if (a.per > b.per + 0.04) return 0;
	if (b.ber > 0 && a.ber < b.ber * 0.85) return 1;
	if (a.ber > b.ber * 1.15) return 0;
	return a.cnr > b.cnr + 0.4;
}

int dvb_boost(dvb_ctx *c, uint32_t freq, uint32_t bw, dvb_tuning *out, volatile int *cancel, dvb_boost_cb cb, void *user)
{
	/* start from the normal settings, read back from the tuner */
	dvb_set_tuning(c, NULL);
	dvb_tune_offset(c, freq, bw, 0, 3000);
	dvb_tuning t = {0};
	pthread_mutex_lock(&c->usb_lk);
	int r5 = rtlsdr_tuner_reg(c->dev, 0x05, -1, 0), r7 = rtlsdr_tuner_reg(c->dev, 0x07, -1, 0);
	int r0c = rtlsdr_tuner_reg(c->dev, 0x0c, -1, 0), r0a = rtlsdr_tuner_reg(c->dev, 0x0a, -1, 0), r0b = rtlsdr_tuner_reg(c->dev, 0x0b, -1, 0);
	t.lna = r5 & 0x0f; t.mix = r7 & 0x0f; t.vga = r0c & 0x0f;
	if (c->user_gain < 0) { t.lna = 12; t.mix = 10; t.vga = 8; }     /* tuner AGC was on: start from a sane manual point */
	t.lo = 0; t.lpf = (r0b & 0xe0) >> 5; t.filtcal = r0a & 0x0f; t.hpf = r0b & 0x0f; t.filtgain = (r0a & 0x10) >> 4;
	t.imrph = 0; t.imrgn = 0;
	for (int i = 10; i < DVB_TUNING_NKNOBS; i++) {
		const bknob_t *k = &bknobs[i];
		field_t f = {(uint16_t)k->reg, (uint8_t)k->a, (uint8_t)k->b};
		*tun_field(&t, i) = (int)frd(c, f);
	}
	pthread_mutex_unlock(&c->usb_lk);

	/* baseline with the normal settings */
	bmeas_t base = bk_measure(c, 4000, cancel);
	if (cancel && *cancel) return -1;
	if (base.cnr <= 0 && base.lock == 0) {
		/* no OFDM found at all – try a few gain points before giving up */
		if (cb) cb(user, 100);
		return -1;
	}

	t.valid = 1;
	pthread_mutex_lock(&c->usb_lk);
	c->tun = t;
	tun_apply_locked(c);
	pthread_mutex_unlock(&c->usb_lk);
	bmeas_t best = bk_measure(c, 4000, cancel);
	int total = 0, done = 0;
	for (int i = 0; i < DVB_TUNING_NKNOBS; i++) total += bknobs[i].n;

	for (int i = 0; i < DVB_TUNING_NKNOBS && !(cancel && *cancel); i++) {
		const bknob_t *k = &bknobs[i];
		int keep = *tun_field(&c->tun, i);
		for (int j = 0; j < k->n && !(cancel && *cancel); j++, done++) {
			if (cb) cb(user, done * 100 / total);
			int v = k->vals[j];
			if (v == keep) continue;
			*tun_field(&c->tun, i) = v;
			if (k->kind == BK_LO) dvb_tune_offset(c, freq, bw, v, 2500);
			else {
				pthread_mutex_lock(&c->usb_lk);
				bk_apply_locked(c, i, v);
				rtlsdr_set_i2c_repeater(c->dev, 0);
				if (k->kind == BK_DEMOD) { fwr(c, SOFT_RST, 1); fwr(c, SOFT_RST, 0); }
				pthread_mutex_unlock(&c->usb_lk);
			}
			bmeas_t m = bk_measure(c, 1500, cancel);
			if (bk_better(m, best)) {
				bmeas_t m2 = bk_measure(c, 3000, cancel);
				if (bk_better(m2, best)) { best = m2; keep = v; }
			}
		}
		*tun_field(&c->tun, i) = keep;
		if (k->kind == BK_LO) dvb_tune_offset(c, freq, bw, keep, 2500);
		else {
			pthread_mutex_lock(&c->usb_lk);
			bk_apply_locked(c, i, keep);
			rtlsdr_set_i2c_repeater(c->dev, 0);
			if (k->kind == BK_DEMOD) { fwr(c, SOFT_RST, 1); fwr(c, SOFT_RST, 0); }
			pthread_mutex_unlock(&c->usb_lk);
		}
	}
	if (cancel && *cancel) { dvb_set_tuning(c, NULL); dvb_tune(c, freq, bw, 3000); return -1; }

	/* final check against the normal settings */
	dvb_tuning found = c->tun;
	dvb_tune_offset(c, freq, bw, found.lo, 3000);
	bmeas_t fb = bk_measure(c, 5000, cancel);
	if (cb) cb(user, 100);
	found.cnr_before = base.cnr; found.per_before = base.per;
	found.cnr_after = fb.cnr; found.per_after = fb.per;
	if (bk_better(fb, base)) {
		if (out) *out = found;
		return 1;
	}
	dvb_set_tuning(c, NULL);
	dvb_tune(c, freq, bw, 3000);
	if (out) { *out = found; out->valid = 0; out->cnr_after = base.cnr; out->per_after = base.per; }
	return 0;
}

int dvb_tuner_reg(dvb_ctx *c, int reg, int val, int mask)
{
	pthread_mutex_lock(&c->usb_lk);
	int r = rtlsdr_tuner_reg(c->dev, reg, val, mask);
	pthread_mutex_unlock(&c->usb_lk);
	return r;
}

int dvb_demod_field(dvb_ctx *c, int addr, int msb, int lsb, int val)
{
	field_t f = {(uint16_t)addr, (uint8_t)msb, (uint8_t)lsb};
	pthread_mutex_lock(&c->usb_lk);
	if (val >= 0) fwr(c, f, (uint32_t)val);
	int r = (int)frd(c, f);
	pthread_mutex_unlock(&c->usb_lk);
	return r;
}

int dvb_raw_dump(dvb_ctx *c, const char *path)
{
	pthread_mutex_lock(&c->rx_lk);
	if (c->raw) { fclose(c->raw); c->raw = NULL; }
	if (path) c->raw = fopen(path, "wb");
	int ok = !path || c->raw != NULL;
	pthread_mutex_unlock(&c->rx_lk);
	return ok ? 0 : -1;
}

void dvb_restart_acquisition(dvb_ctx *c)
{
	pthread_mutex_lock(&c->usb_lk);
	fwr(c, SOFT_RST, 1);
	fwr(c, SOFT_RST, 0);
	pthread_mutex_unlock(&c->usb_lk);
}

void dvb_get_signal(dvb_ctx *c, dvb_signal *s)
{
	static const char *mod[] = {"QPSK", "16QAM", "64QAM", "?"};
	static const char *cr[] = {"1/2", "2/3", "3/4", "5/6", "7/8", "?", "?", "?"};
	static const char *gi[] = {"1/32", "1/16", "1/8", "1/4"};
	static const double cst[3][4] = {
		{85387325, 85387325, 85387325, 85387325},
		{86676178, 86676178, 87167949, 87795660},
		{87659938, 87659938, 87885178, 88241743},
	};
	memset(s, 0, sizeof *s);
	s->freq = c->cur_freq;
	s->bw = c->cur_bw;
	pthread_mutex_lock(&c->usb_lk);
	int st = (int)frd(c, FSM_STAGE);
	s->locked = st == 11;
	s->has_signal = st >= 10;
	if (s->has_signal) {
		uint8_t dagc = drd(c, 0x305);
		s->strength = (int)((uint8_t)~dagc) * 100 / 255;
		uint8_t t0 = drd(c, 0x33c), t1 = drd(c, 0x33d), t2 = drd(c, 0x351);
		int con = (t0 >> 2) & 3, hie = (t0 >> 4) & 7;
		uint16_t raw = (uint16_t)((drd(c, 0x40c) << 8) | drd(c, 0x40d));
		if (con < 3 && hie < 4 && raw)
			s->cnr = (cst[con][hie] / 16777216.0 - log10(raw)) * 10.0;
		s->ber = (drd(c, 0x34e) << 8) | drd(c, 0x34f);
		snprintf(s->modulation, sizeof s->modulation, "%s", mod[con & 3]);
		snprintf(s->code_rate, sizeof s->code_rate, "%s", cr[(t1 >> 3) & 7]);
		snprintf(s->guard, sizeof s->guard, "%s", gi[t2 & 3]);
		snprintf(s->fft, sizeof s->fft, "%s", (t2 & 4) ? "8K" : "2K");
	}
	pthread_mutex_unlock(&c->usb_lk);
	pthread_mutex_lock(&c->rx_lk);
	uint64_t dt = c->pkt_total - c->per_total0, de = c->pkt_err - c->per_err0;
	c->per_total0 = c->pkt_total;
	c->per_err0 = c->pkt_err;
	s->packets = c->pkt_total;
	pthread_mutex_unlock(&c->rx_lk);
	s->per = dt ? (double)de / (double)dt : (s->locked ? 0.0 : 1.0);
	if (s->per > 1) s->per = 1;
}

int dvb_wait_services(dvb_ctx *c, int timeout_ms)
{
	int n = 0;
	for (int t = 0; t < timeout_ms; t += 100) {
		usleep(100000);
		pthread_mutex_lock(&c->rx_lk);
		int done = c->mux.have_pat && c->mux.sdt_done;
		int pmts = 1;
		n = 0;
		for (int i = 0; i < c->mux.nsvc; i++) {
			if (c->mux.svc[i].pmt_pid && !c->mux.svc[i].have_pmt) pmts = 0;
			n++;
		}
		pthread_mutex_unlock(&c->rx_lk);
		/* NIT (LCN) comes up to every 10 s; give it a little time after SDT */
		if (done && pmts && t >= 1500) break;
	}
	return n;
}

int dvb_get_services(dvb_ctx *c, dvb_service *out, int max)
{
	int n = 0;
	pthread_mutex_lock(&c->rx_lk);
	for (int i = 0; i < c->mux.nsvc && n < max; i++) {
		svc_t *s = &c->mux.svc[i];
		if (!s->pmt_pid && !s->have_sdt) continue;
		dvb_service *o = &out[n++];
		memset(o, 0, sizeof *o);
		o->sid = s->sid;
		o->onid = (uint16_t)c->mux.onid;
		o->tsid = (uint16_t)c->mux.tsid;
		o->lcn = s->lcn;
		o->type = s->type;
		o->scrambled = s->scrambled;
		o->has_video = s->has_video;
		o->has_audio = s->has_audio;
		snprintf(o->name, sizeof o->name, "%s", s->name);
		snprintf(o->provider, sizeof o->provider, "%s", s->provider);
	}
	pthread_mutex_unlock(&c->rx_lk);
	return n;
}

void dvb_select_service(dvb_ctx *c, int sid, dvb_ts_cb cb, void *user)
{
	pthread_mutex_lock(&c->out_lk);
	pthread_mutex_lock(&c->rx_lk);
	c->sel_sid = sid;
	c->cb = sid >= 0 ? cb : NULL;
	c->cb_user = user;
	c->pat_cc = 0;
	update_fwd(c);
	if (sid >= 0) emit_pat(c);
	pthread_mutex_unlock(&c->rx_lk);
	pthread_mutex_unlock(&c->out_lk);
}

int dvb_record_start(dvb_ctx *c, const char *path)
{
#ifdef _WIN32
	wchar_t wpath[1024];
	if (MultiByteToWideChar(CP_UTF8, 0, path, -1, wpath, 1024) <= 0) return -1;
	FILE *f = _wfopen(wpath, L"wb");
#else
	FILE *f = fopen(path, "wb");
#endif
	if (!f) return -1;
	pthread_mutex_lock(&c->out_lk);
	if (c->rec) fclose(c->rec);
	c->rec = f;
	pthread_mutex_unlock(&c->out_lk);
	return 0;
}

void dvb_record_stop(dvb_ctx *c)
{
	pthread_mutex_lock(&c->out_lk);
	if (c->rec) { fclose(c->rec); c->rec = NULL; }
	pthread_mutex_unlock(&c->out_lk);
}

int dvb_is_recording(dvb_ctx *c)
{
	pthread_mutex_lock(&c->out_lk);
	int r = c->rec != NULL;
	pthread_mutex_unlock(&c->out_lk);
	return r;
}

unsigned dvb_epg_version(dvb_ctx *c)
{
	pthread_mutex_lock(&c->rx_lk);
	unsigned v = c->epg_ver;
	pthread_mutex_unlock(&c->rx_lk);
	return v;
}

unsigned dvb_epg_sections(dvb_ctx *c)
{
	pthread_mutex_lock(&c->rx_lk);
	unsigned v = c->epg_sections;
	pthread_mutex_unlock(&c->rx_lk);
	return v;
}

int dvb_epg_snapshot(dvb_ctx *c, dvb_event **out)
{
	pthread_mutex_lock(&c->rx_lk);
	int n = 0;
	dvb_event *a = c->nev ? malloc(sizeof(dvb_event) * (size_t)c->nev) : NULL;
	for (int i = 0; a && i < c->nev; i++) {
		if (!c->ev[i].used) continue;
		a[n] = c->ev[i].e;
		a[n].title = strdup(c->ev[i].e.title ? c->ev[i].e.title : "");
		a[n].text = strdup(c->ev[i].e.text ? c->ev[i].e.text : "");
		n++;
	}
	pthread_mutex_unlock(&c->rx_lk);
	*out = a;
	return n;
}

void dvb_epg_free(dvb_event *ev, int n)
{
	if (!ev) return;
	for (int i = 0; i < n; i++) { free(ev[i].title); free(ev[i].text); }
	free(ev);
}

int64_t dvb_stream_time(dvb_ctx *c)
{
	pthread_mutex_lock(&c->rx_lk);
	int64_t t = c->tdt;
	pthread_mutex_unlock(&c->rx_lk);
	return t;
}
