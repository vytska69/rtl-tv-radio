#include "probe.h"
#include <IOKit/IOKitLib.h>
#include <CoreFoundation/CoreFoundation.h>
#include <mach/mach.h>
#include <stdio.h>
#include <string.h>
#include <stdarg.h>
#include <stdlib.h>

static int pos;
static void say(char *out, int len, const char *fmt, ...)
{
	if (pos >= len - 1) return;
	va_list ap; va_start(ap, fmt);
	int n = vsnprintf(out + pos, (size_t)(len - pos), fmt, ap);
	va_end(ap);
	if (n > 0) pos += n;
	if (pos > len - 1) pos = len - 1;
}

static long num_prop(io_service_t s, const char *key)
{
	CFStringRef k = CFStringCreateWithCString(NULL, key, kCFStringEncodingUTF8);
	CFTypeRef v = IORegistryEntryCreateCFProperty(s, k, kCFAllocatorDefault, 0);
	CFRelease(k);
	long r = -1;
	if (v && CFGetTypeID(v) == CFNumberGetTypeID()) CFNumberGetValue(v, kCFNumberLongType, &r);
	if (v) CFRelease(v);
	return r;
}

static void str_prop(io_service_t s, const char *key, char *buf, int len)
{
	buf[0] = 0;
	CFStringRef k = CFStringCreateWithCString(NULL, key, kCFStringEncodingUTF8);
	CFTypeRef v = IORegistryEntryCreateCFProperty(s, k, kCFAllocatorDefault, 0);
	CFRelease(k);
	if (v && CFGetTypeID(v) == CFStringGetTypeID()) CFStringGetCString(v, buf, len, kCFStringEncodingUTF8);
	if (v) CFRelease(v);
}

static int count_class(const char *cls)
{
	io_iterator_t it = 0;
	if (IOServiceGetMatchingServices(MACH_PORT_NULL, IOServiceMatching(cls), &it) != KERN_SUCCESS) return -1;
	int n = 0; io_service_t s;
	while ((s = IOIteratorNext(it))) { n++; IOObjectRelease(s); }
	IOObjectRelease(it);
	return n;
}

int usb_probe(char *out, int len)
{
	pos = 0; out[0] = 0;
	int result = 0;
	/* control: can this app read the I/O registry at all? */
	int pe = count_class("IOPlatformExpertDevice");
	say(out, len, "Registry readable: %s\n", pe > 0 ? "yes" : "no");
	const char *classes[] = { "IOUSBHostDevice", "IOUSBDevice", "IOUSBHostInterface" };
	for (int ci = 0; ci < 3; ci++) {
		io_iterator_t it = 0;
		kern_return_t kr = IOServiceGetMatchingServices(MACH_PORT_NULL, IOServiceMatching(classes[ci]), &it);
		if (kr != KERN_SUCCESS) { say(out, len, "%s: lookup refused (0x%x)\n", classes[ci], kr); continue; }
		int n = 0; io_service_t s;
		while ((s = IOIteratorNext(it))) {
			n++;
			long vid = num_prop(s, "idVendor"), pid = num_prop(s, "idProduct");
			char name[128], rname[128] = "", cname[128] = "";
			str_prop(s, "USB Product Name", name, sizeof name);
			if (!name[0]) str_prop(s, "kUSBProductString", name, sizeof name);
			IORegistryEntryGetName(s, rname);
			IOObjectGetClass(s, cname);
			CFMutableDictionaryRef all = NULL;
			kern_return_t pk = IORegistryEntryCreateCFProperties(s, &all, kCFAllocatorDefault, 0);
			long np = all ? CFDictionaryGetCount(all) : -1;
			int rtl = vid == 0x0bda && (pid == 0x2838 || pid == 0x2832);
			say(out, len, "%s: %04lx:%04lx %s%s\n   name \"%s\", class %s, properties %ld (0x%x)\n", classes[ci], vid & 0xffff, pid & 0xffff,
			    name[0] ? name : "(no name)", rtl ? "  <- RTL-SDR" : "", rname, cname, np, pk);
			if (all) {
				/* list visible property keys (short) */
				CFIndex cnt = CFDictionaryGetCount(all);
				const void **keys = malloc(sizeof(void *) * (size_t)(cnt > 0 ? cnt : 1));
				CFDictionaryGetKeysAndValues(all, keys, NULL);
				for (CFIndex k = 0; k < cnt && k < 40; k++) {
					char kb[64] = "";
					CFStringGetCString(keys[k], kb, sizeof kb, kCFStringEncodingUTF8);
					say(out, len, "     %s\n", kb);
				}
				free(keys);
				CFRelease(all);
			}
			if (rtl && result < 1) result = 1;
			/* try to open every USB object: this is what a driver in the app would need */
			for (uint32_t type = 0; type < 3; type++) {
				io_connect_t conn = 0;
				kern_return_t o = IOServiceOpen(s, mach_task_self(), type, &conn);
				say(out, len, "   open (type %u): %s (0x%x)\n", type, o == KERN_SUCCESS ? "OPENED" : "refused", o);
				if (o == KERN_SUCCESS) { result = 2; IOServiceClose(conn); }
			}
			IOObjectRelease(s);
		}
		IOObjectRelease(it);
		say(out, len, "%s: %d found\n", classes[ci], n);
	}
	(void)count_class;
	return result;
}
