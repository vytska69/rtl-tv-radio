#ifndef DEVREPORT_H
#define DEVREPORT_H
#include <stddef.h>
#ifdef __cplusplus
extern "C" {
#endif
/* Writes a text report about connected USB / RTL2832 devices; the device must not be open. */
int dvb_device_report(char *out, size_t cap);
/* Android: report for a dongle opened via a file descriptor */
int dvb_device_report_fd(int fd, char *out, size_t cap);
#ifdef __cplusplus
}
#endif
#endif
