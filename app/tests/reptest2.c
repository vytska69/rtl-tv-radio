#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>
#include "../Core/dvbcore.h"
#include "../Core/devreport.h"
int main(void) {
	char err[64]; dvb_ctx *c = dvb_open(0, -1, 0, err, sizeof err);
	if (c) { dvb_tune(c, 658000000, 8000000, 3000); sleep(2); dvb_close(c); }   /* like the app: TV first, then the report */
	static char b[400000]; int n = dvb_device_report(b, sizeof b); fwrite(b, 1, n > 0 ? n : 0, stdout); return 0; }
