/*
 * devreport - full diagnostic report of connected USB / RTL-SDR devices, so support for
 * unknown dongles can be added. GPL-2.0-or-later
 */
#include "devreport.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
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
	if (rtlsdr_open(&d, (uint32_t)idx) < 0 || !d) { sb_printf(s, "open failed (busy or no permission)\n"); return; }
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
	rtlsdr_close(d);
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
