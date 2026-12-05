/*
 * devreport - full diagnostic report of connected USB / RTL-SDR devices, so support for
 * unknown dongles can be added. GPL-2.0-or-later
 */
#include "devreport.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <stdarg.h>
#include <time.h>
#include <libusb.h>
#include "rtl-sdr.h"

int rtlsdr_write_array(rtlsdr_dev_t *dev, uint8_t block, uint16_t addr, uint8_t *array, uint8_t len);
int rtlsdr_read_array(rtlsdr_dev_t *dev, uint8_t block, uint16_t addr, uint8_t *array, uint8_t len);
uint16_t rtlsdr_demod_read_reg(rtlsdr_dev_t *dev, uint8_t page, uint16_t addr, uint8_t len);
void rtlsdr_set_i2c_repeater(rtlsdr_dev_t *dev, int on);
#define IICB 6

typedef struct { char *buf; size_t len, cap; } sb_t;
static void sb_printf(sb_t *s, const char *fmt, ...);

extern int rtlsdr_use_usbdk;

/* USB IDs of RTL2832U dongles (same list as librtlsdr) */
static const uint16_t rtl_ids[][2] = {
	{0x0bda, 0x2832},
	{0x0bda, 0x2838},
	{0x0413, 0x6680},
	{0x0413, 0x6f0f},
	{0x0458, 0x707f},
	{0x0ccd, 0x00a9},
	{0x0ccd, 0x00b3},
	{0x0ccd, 0x00b4},
	{0x0ccd, 0x00b5},
	{0x0ccd, 0x00b7},
	{0x0ccd, 0x00b8},
	{0x0ccd, 0x00b9},
	{0x0ccd, 0x00c0},
	{0x0ccd, 0x00c6},
	{0x0ccd, 0x00d3},
	{0x0ccd, 0x00d7},
	{0x0ccd, 0x00e0},
	{0x1554, 0x5020},
	{0x15f4, 0x0131},
	{0x15f4, 0x0133},
	{0x185b, 0x0620},
	{0x185b, 0x0650},
	{0x185b, 0x0680},
	{0x1b80, 0xd393},
	{0x1b80, 0xd394},
	{0x1b80, 0xd395},
	{0x1b80, 0xd397},
	{0x1b80, 0xd398},
	{0x1b80, 0xd39d},
	{0x1b80, 0xd3a4},
	{0x1b80, 0xd3a8},
	{0x1b80, 0xd3af},
	{0x1b80, 0xd3b0},
	{0x1d19, 0x1101},
	{0x1d19, 0x1102},
	{0x1d19, 0x1103},
	{0x1d19, 0x1104},
	{0x1f4d, 0xa803},
	{0x1f4d, 0xb803},
	{0x1f4d, 0xc803},
	{0x1f4d, 0xd286},
	{0x1f4d, 0xd803}
};

static int is_rtl(uint16_t v, uint16_t p)
{
	for (size_t i = 0; i < sizeof rtl_ids / sizeof rtl_ids[0]; i++)
		if (rtl_ids[i][0] == v && rtl_ids[i][1] == p) return 1;
	return 0;
}

static libusb_context *report_ctx(void)
{
	libusb_context *ctx = NULL;
	if (libusb_init(&ctx) != 0) return NULL;
#ifdef _WIN32
	if (rtlsdr_use_usbdk) libusb_set_option(ctx, LIBUSB_OPTION_USE_USBDK);
#endif
	return ctx;
}

/* Step by step open test with libusb error names, to see exactly where access fails. */
static void open_probe(void *sbp)
{
	sb_t *s = sbp;
	libusb_context *ctx = report_ctx();
	libusb_device **list = NULL;
	if (!ctx) return;
	ssize_t n = libusb_get_device_list(ctx, &list);
	for (ssize_t i = 0; i < n; i++) {
		struct libusb_device_descriptor dd;
		if (libusb_get_device_descriptor(list[i], &dd) != 0 || !is_rtl(dd.idVendor, dd.idProduct)) continue;
		libusb_device_handle *h = NULL;
		int r = libusb_open(list[i], &h);
		sb_printf(s, "open probe %04x:%04x: libusb_open = %s", dd.idVendor, dd.idProduct, libusb_error_name(r));
		if (r == 0) {
			int k = libusb_kernel_driver_active(h, 0);
			int c = libusb_claim_interface(h, 0);
			sb_printf(s, ", kernel_driver_active = %d, claim_interface(0) = %s", k, libusb_error_name(c));
			if (c == 0) {
				unsigned char v = 0x09;
				int t = libusb_control_transfer(h, 0x40, 0, 0x2000, (1 << 8) | 0x10, &v, 1, 300);
				sb_printf(s, ", control write = %s", t >= 0 ? "ok" : libusb_error_name(t));
				libusb_release_interface(h, 0);
			}
			libusb_close(h);
		}
		sb_printf(s, "\n");
	}
	if (list) libusb_free_device_list(list, 1);
	libusb_exit(ctx);
}

static void sb_printf(sb_t *s, const char *fmt, ...)
{
	va_list ap;
	if (s->len >= s->cap) return;
	va_start(ap, fmt);
	int n = vsnprintf(s->buf + s->len, s->cap - s->len, fmt, ap);
	va_end(ap);
	if (n > 0) s->len += (size_t)n < s->cap - s->len ? (size_t)n : s->cap - s->len - 1;
}

static const char *tuner_name(enum rtlsdr_tuner t)
{
	switch (t) {
	case RTLSDR_TUNER_E4000: return "Elonics E4000";
	case RTLSDR_TUNER_FC0012: return "Fitipower FC0012";
	case RTLSDR_TUNER_FC0013: return "Fitipower FC0013";
	case RTLSDR_TUNER_FC2580: return "FCI FC2580";
	case RTLSDR_TUNER_R820T: return "Rafael Micro R820T/R820T2/R860";
	case RTLSDR_TUNER_R828D: return "Rafael Micro R828D";
	default: return "unknown";
	}
}

static void usb_list(sb_t *s)
{
	libusb_context *ctx = NULL;
	libusb_device **list = NULL;
	if (libusb_init(&ctx) != 0) { sb_printf(s, "libusb_init failed\n"); return; }
	ssize_t n = libusb_get_device_list(ctx, &list);
	sb_printf(s, "\n== USB devices (%zd) ==\n", n);
	for (ssize_t i = 0; i < n; i++) {
		libusb_device *d = list[i];
		struct libusb_device_descriptor dd;
		if (libusb_get_device_descriptor(d, &dd) != 0) continue;
		if (dd.bDeviceClass == LIBUSB_CLASS_HUB) continue;
		char man[128] = "", prod[128] = "", ser[128] = "";
		libusb_device_handle *h = NULL;
		int oe = libusb_open(d, &h);
		if (oe == 0 && h) {
			if (dd.iManufacturer) libusb_get_string_descriptor_ascii(h, dd.iManufacturer, (unsigned char *)man, sizeof man);
			if (dd.iProduct) libusb_get_string_descriptor_ascii(h, dd.iProduct, (unsigned char *)prod, sizeof prod);
			if (dd.iSerialNumber) libusb_get_string_descriptor_ascii(h, dd.iSerialNumber, (unsigned char *)ser, sizeof ser);
			libusb_close(h);
		}
		sb_printf(s, "%04x:%04x bus %d addr %d speed %d class %02x/%02x/%02x bcdDevice %04x \"%s\" \"%s\" \"%s\"%s\n",
			dd.idVendor, dd.idProduct, libusb_get_bus_number(d), libusb_get_device_address(d), libusb_get_device_speed(d),
			dd.bDeviceClass, dd.bDeviceSubClass, dd.bDeviceProtocol, dd.bcdDevice, man, prod, ser,
			oe == 0 ? "" : " (cannot open)");
		struct libusb_config_descriptor *cfg = NULL;
		if (libusb_get_active_config_descriptor(d, &cfg) == 0 && cfg) {
			for (int k = 0; k < cfg->bNumInterfaces; k++) {
				const struct libusb_interface *itf = &cfg->interface[k];
				for (int a = 0; a < itf->num_altsetting; a++) {
					const struct libusb_interface_descriptor *id = &itf->altsetting[a];
					sb_printf(s, "    if %d alt %d class %02x/%02x/%02x eps:", id->bInterfaceNumber, id->bAlternateSetting,
						id->bInterfaceClass, id->bInterfaceSubClass, id->bInterfaceProtocol);
					for (int e = 0; e < id->bNumEndpoints; e++)
						sb_printf(s, " %02x/%d/%d", id->endpoint[e].bEndpointAddress, id->endpoint[e].bmAttributes & 3,
							id->endpoint[e].wMaxPacketSize);
					sb_printf(s, "\n");
				}
			}
			libusb_free_config_descriptor(cfg);
		}
	}
	if (list) libusb_free_device_list(list, 1);
	libusb_exit(ctx);
}

static void rtl_detail(sb_t *s, int idx)
{
	char man[256] = "", prod[256] = "", ser[256] = "";
	rtlsdr_get_device_usb_strings((uint32_t)idx, man, prod, ser);
	sb_printf(s, "\n== RTL2832 device %d: %s ==\n", idx, rtlsdr_get_device_name((uint32_t)idx));
	sb_printf(s, "strings: \"%s\" \"%s\" \"%s\"\n", man, prod, ser);
	rtlsdr_dev_t *d = NULL;
	if (rtlsdr_open(&d, (uint32_t)idx) < 0 || !d) {
		sb_printf(s, "open failed (busy or no permission)\n");
		open_probe(s);
		return;
	}
	enum rtlsdr_tuner t = rtlsdr_get_tuner_type(d);
	sb_printf(s, "tuner: %s (%d)\n", tuner_name(t), (int)t);
	uint32_t rx = 0, tx = 0;
	rtlsdr_get_xtal_freq(d, &rx, &tx);
	sb_printf(s, "xtal: rtl %u Hz, tuner %u Hz\n", rx, tx);
	int gains[64];
	int ng = rtlsdr_get_tuner_gains(d, NULL);
	if (ng > 0 && ng <= 64) {
		rtlsdr_get_tuner_gains(d, gains);
		sb_printf(s, "gains (%d):", ng);
		for (int i = 0; i < ng; i++) sb_printf(s, " %.1f", gains[i] / 10.0);
		sb_printf(s, "\n");
	}
	uint8_t ee[256];
	memset(ee, 0, sizeof ee);
	if (rtlsdr_read_eeprom(d, ee, 0, 256) >= 0) {
		sb_printf(s, "eeprom:\n");
		for (int i = 0; i < 256; i += 16) {
			sb_printf(s, "  %02x:", i);
			for (int j = 0; j < 16; j++) sb_printf(s, " %02x", ee[i + j]);
			sb_printf(s, "\n");
		}
	} else {
		sb_printf(s, "eeprom: not readable\n");
	}
	/* I2C bus scan behind the demodulator repeater (tuners and second demodulators, e.g. DVB-T2) */
	static const uint8_t addrs[] = {0x18, 0x1a, 0x1c, 0x1e, 0x20, 0x34, 0x38, 0x60, 0x62, 0x64, 0x74, 0xa0, 0xac,
	                                0xc0, 0xc2, 0xc4, 0xc6, 0xc8, 0xca, 0xcc, 0xce, 0xd0, 0xd2, 0xd8, 0xda};
	rtlsdr_set_i2c_repeater(d, 1);
	sb_printf(s, "i2c probe (addr: reg00..07):\n");
	for (size_t i = 0; i < sizeof addrs; i++) {
		uint8_t reg = 0, v[8];
		if (rtlsdr_write_array(d, IICB, addrs[i], &reg, 1) < 0) continue;
		if (rtlsdr_read_array(d, IICB, addrs[i], v, 8) < 0) continue;
		sb_printf(s, "  0x%02x:", addrs[i]);
		for (int j = 0; j < 8; j++) sb_printf(s, " %02x", v[j]);
		sb_printf(s, "\n");
	}
	rtlsdr_set_i2c_repeater(d, 0);
	sb_printf(s, "demod page0 0x00..0x0f:");
	for (int i = 0; i < 16; i++) sb_printf(s, " %02x", rtlsdr_demod_read_reg(d, 0, (uint16_t)i, 1) & 0xff);
	sb_printf(s, "\n");
	/* helper below: power of the IQ stream at one frequency (dB of variance), raw byte statistics */
	/* Raw RF energy on the TV channels (SDR mode, independent of DVB-T): a TV transmitter shows as a band
	   clearly above the median. Energy but no DVB-T lock = DVB-T2 (or another system); flat = no antenna/signal. */
	{
		int ok = rtlsdr_set_sample_rate(d, 2400000) == 0;
		rtlsdr_set_tuner_gain_mode(d, 1);
		rtlsdr_set_tuner_gain(d, 297);
		rtlsdr_set_agc_mode(d, 0);
		static uint8_t buf[262144];
		double pw[60]; uint32_t fr[60]; int n = 0;
		if (ok) {
			for (int ch = 21; ch <= 69 && n < 60; ch++) {
				uint32_t f = 474000000u + (uint32_t)(ch - 21) * 8000000u;
				if (rtlsdr_set_center_freq(d, f) < 0) continue;
				rtlsdr_reset_buffer(d);
				int got = 0;
				rtlsdr_read_sync(d, buf, sizeof buf, &got);   /* discard: settling */
				rtlsdr_read_sync(d, buf, sizeof buf, &got);
				if (got < 4096) continue;
				double acc = 0, mi = 0, mq = 0;
				int m = got / 2;
				for (int k = 0; k < m; k++) { mi += buf[2 * k]; mq += buf[2 * k + 1]; }
				mi /= m; mq /= m;
				for (int k = 0; k < m; k++) { double a = buf[2 * k] - mi, b = buf[2 * k + 1] - mq; acc += a * a + b * b; }
				pw[n] = 10 * log10(acc / m + 1e-9); fr[n] = f; n++;
			}
		}
		/* raw sample statistics on the first channel and FM band check (strong stations everywhere) */
		if (ok) {
			int got = 0, mn = 255, mx = 0; double mean = 0;
			rtlsdr_set_center_freq(d, 474000000u);
			rtlsdr_reset_buffer(d);
			rtlsdr_read_sync(d, buf, sizeof buf, &got);
			rtlsdr_read_sync(d, buf, sizeof buf, &got);
			for (int k = 0; k < got; k++) { if (buf[k] < mn) mn = buf[k]; if (buf[k] > mx) mx = buf[k]; mean += buf[k]; }
			if (got > 0) mean /= got;
			int hist[4] = {0};
			for (int k = 0; k < got; k++) hist[buf[k] >> 6]++;
			sb_printf(s, "raw IQ bytes at 474 MHz: %d read, min %d max %d mean %.1f, quarters %d/%d/%d/%d (normal: mean ~127, most bytes in the middle two quarters)\n",
				got, mn, mx, mean, hist[0], hist[1], hist[2], hist[3]);
			double fm[12]; int nf = 0;
			for (uint32_t f = 88000000u; f <= 108000000u && nf < 12; f += 2000000u) {
				rtlsdr_set_center_freq(d, f);
				rtlsdr_reset_buffer(d);
				rtlsdr_read_sync(d, buf, sizeof buf, &got);
				rtlsdr_read_sync(d, buf, sizeof buf, &got);
				if (got < 4096) continue;
				double acc = 0, mi = 0, mq = 0; int m = got / 2;
				for (int k = 0; k < m; k++) { mi += buf[2 * k]; mq += buf[2 * k + 1]; }
				mi /= m; mq /= m;
				for (int k = 0; k < m; k++) { double x = buf[2 * k] - mi, y = buf[2 * k + 1] - mq; acc += x * x + y * y; }
				fm[nf++] = 10 * log10(acc / m + 1e-9);
			}
			if (nf > 1) {
				double lo = fm[0], hi = fm[0];
				for (int k = 1; k < nf; k++) { if (fm[k] < lo) lo = fm[k]; if (fm[k] > hi) hi = fm[k]; }
				sb_printf(s, "FM band 88-108 MHz power: %.1f .. %.1f dB (spread %.1f dB; a working dongle with any antenna shows several dB)\n", lo, hi, hi - lo);
			}
		}
		if (n > 0) {
			double sorted[60];
			memcpy(sorted, pw, sizeof(double) * (size_t)n);
			for (int a = 0; a < n; a++) for (int b = a + 1; b < n; b++) if (sorted[b] < sorted[a]) { double t = sorted[a]; sorted[a] = sorted[b]; sorted[b] = t; }
			double med = sorted[n / 2];
			sb_printf(s, "RF energy per UHF channel (SDR mode, gain 29.7 dB, dB above the median %.1f):\n", med);
			int strong = 0;
			for (int k = 0; k < n; k++) {
				double d0 = pw[k] - med;
				if (d0 > 3) strong++;
				int mobile = fr[k] >= 758000000u;   /* 758-788 MHz 5G/LTE 700, 791-821 MHz LTE 800 downlink (Europe) */
				if (d0 > 3 && mobile) strong--;
				sb_printf(s, "  %5.1f MHz %+5.1f dB%s\n", fr[k] / 1e6, d0,
					d0 <= 3 ? "" : mobile ? "  <- mobile network (5G/LTE), not TV" : d0 > 6 ? "  <- TV transmitter" : "  <- weak TV transmitter");
			}
			sb_printf(s, "TV channels with energy: %d (energy but no DVB-T lock in the scan = DVB-T2 or another system; none = no antenna / no signal)\n", strong);
		} else {
			sb_printf(s, "RF energy scan: no samples (USB read failed)\n");
		}
	}
	rtlsdr_close(d);
}

int dvb_find_rtl_usb(unsigned short *vid, unsigned short *pid, int max)
{
	libusb_context *ctx = report_ctx();
	libusb_device **list = NULL;
	int found = 0;
	if (!ctx) return 0;
	ssize_t n = libusb_get_device_list(ctx, &list);
	for (ssize_t i = 0; i < n && found < max; i++) {
		struct libusb_device_descriptor dd;
		if (libusb_get_device_descriptor(list[i], &dd) == 0 && is_rtl(dd.idVendor, dd.idProduct)) {
			vid[found] = dd.idVendor;
			pid[found] = dd.idProduct;
			found++;
		}
	}
	if (list) libusb_free_device_list(list, 1);
	libusb_exit(ctx);
	return found;
}

int dvb_device_report(char *out, size_t cap)
{
	sb_t s = {out, 0, cap};
	if (!out || cap < 2) return 0;
	out[0] = 0;
	time_t now = time(NULL);
	char ts[64];
	strftime(ts, sizeof ts, "%Y-%m-%d %H:%M:%S %z", localtime(&now));
	sb_printf(&s, "RTL TV device report\ncreated: %s\n", ts);
	const struct libusb_version *v = libusb_get_version();
	sb_printf(&s, "libusb: %d.%d.%d.%d\n", v->major, v->minor, v->micro, v->nano);
	int n = (int)rtlsdr_get_device_count();
	sb_printf(&s, "RTL2832 devices recognised: %d\n", n);
	for (int i = 0; i < n; i++) rtl_detail(&s, i);
	usb_list(&s);
	return (int)s.len;
}

extern int rtlsdr_wrap_fd;

/* Android: report for a dongle opened through a UsbDeviceConnection file descriptor (no USB enumeration) */
int dvb_device_report_fd(int fd, char *out, size_t cap)
{
	sb_t s = {out, 0, cap};
	if (!out || cap < 2) return 0;
	out[0] = 0;
	time_t now = time(NULL);
	char ts[64];
	strftime(ts, sizeof ts, "%Y-%m-%d %H:%M:%S %z", localtime(&now));
	sb_printf(&s, "RTL TV device report (Android)\ncreated: %s\n", ts);
	const struct libusb_version *v = libusb_get_version();
	sb_printf(&s, "libusb: %d.%d.%d.%d\n", v->major, v->minor, v->micro, v->nano);
	rtlsdr_wrap_fd = fd;
	rtl_detail(&s, 0);
	rtlsdr_wrap_fd = -1;
	return (int)s.len;
}
