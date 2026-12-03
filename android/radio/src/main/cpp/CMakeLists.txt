cmake_minimum_required(VERSION 3.22.1)
project(rtlradio C)

set(ROOT ${CMAKE_CURRENT_SOURCE_DIR}/../../../../..)
set(LIBUSB ${ROOT}/android/deps/libusb-1.0.30)
set(RTL ${ROOT}/vendor/rtlsdr)
set(CORE ${ROOT}/radio/Core)

add_library(usb1 STATIC
  ${LIBUSB}/libusb/core.c ${LIBUSB}/libusb/descriptor.c ${LIBUSB}/libusb/hotplug.c ${LIBUSB}/libusb/io.c
  ${LIBUSB}/libusb/sync.c ${LIBUSB}/libusb/strerror.c
  ${LIBUSB}/libusb/os/linux_usbfs.c ${LIBUSB}/libusb/os/linux_netlink.c
  ${LIBUSB}/libusb/os/events_posix.c ${LIBUSB}/libusb/os/threads_posix.c)
target_include_directories(usb1 PUBLIC ${LIBUSB}/libusb PRIVATE ${LIBUSB}/android ${LIBUSB}/libusb/os)
target_compile_options(usb1 PRIVATE -w -fvisibility=hidden)

add_library(rtlradio SHARED
  jni_radio.c
  ${CORE}/sdrcore.c ${CORE}/rdstables.c
  ${RTL}/librtlsdr.c ${RTL}/tuner_e4k.c ${RTL}/tuner_fc0012.c ${RTL}/tuner_fc0013.c ${RTL}/tuner_fc2580.c ${RTL}/tuner_r82xx.c)
target_include_directories(rtlradio PRIVATE ${RTL} ${CORE} ${LIBUSB}/libusb)
target_compile_definitions(rtlradio PRIVATE rtlsdr_STATIC=1)
target_compile_options(rtlradio PRIVATE -O3 -ffast-math -Wno-unused-function -Wno-sign-compare)
target_link_libraries(rtlradio usb1 aaudio log m)
