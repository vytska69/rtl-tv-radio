CC ?= cc
USB_CFLAGS := $(shell pkg-config --cflags libusb-1.0)
USB_LIBS := $(shell pkg-config --libs libusb-1.0)
CFLAGS ?= -O2 -Wall -Wno-unused-function
SRC := rtltv.c vendor/rtlsdr/librtlsdr.c vendor/rtlsdr/tuner_e4k.c vendor/rtlsdr/tuner_fc0012.c \
       vendor/rtlsdr/tuner_fc0013.c vendor/rtlsdr/tuner_fc2580.c vendor/rtlsdr/tuner_r82xx.c

rtltv: $(SRC)
	$(CC) $(CFLAGS) -Ivendor/rtlsdr $(USB_CFLAGS) -Drtlsdr_STATIC -o $@ $(SRC) $(USB_LIBS) -liconv -lm -lpthread

clean:
	rm -f rtltv
