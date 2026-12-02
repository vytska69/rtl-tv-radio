cmake_minimum_required(VERSION 3.22.1)
project(rtltv C)

set(ROOT ${CMAKE_CURRENT_SOURCE_DIR}/../../../../..)
set(LIBUSB ${ROOT}/android/deps/libusb-1.0.30)
set(RTL ${ROOT}/vendor/rtlsdr)
set(CORE ${ROOT}/app/Core)

add_library(usb1 STATIC
  ${LIBUSB}/libusb/core.c ${LIBUSB}/libusb/descriptor.c ${LIBUSB}/libusb/hotplug.c ${LIBUSB}/libusb/io.c
  ${LIBUSB}/libusb/sync.c ${LIBUSB}/libusb/strerror.c
  ${LIBUSB}/libusb/os/linux_usbfs.c ${LIBUSB}/libusb/os/linux_netlink.c
  ${LIBUSB}/libusb/os/events_posix.c ${LIBUSB}/libusb/os/threads_posix.c)
target_include_directories(usb1 PUBLIC ${LIBUSB}/libusb PRIVATE ${LIBUSB}/android ${LIBUSB}/libusb/os)
target_compile_options(usb1 PRIVATE -w -fvisibility=hidden)

add_library(rtltv SHARED
  jni_bridge.c
  ${CORE}/dvbcore.c ${CORE}/devreport.c ${CORE}/charsets.c
  ${RTL}/librtlsdr.c ${RTL}/tuner_e4k.c ${RTL}/tuner_fc0012.c ${RTL}/tuner_fc0013.c ${RTL}/tuner_fc2580.c ${RTL}/tuner_r82xx.c)
target_include_directories(rtltv PRIVATE ${RTL} ${CORE} ${LIBUSB}/libusb)
target_compile_definitions(rtltv PRIVATE rtlsdr_STATIC=1)
target_compile_options(rtltv PRIVATE -O2 -Wno-unused-function -Wno-sign-compare)
target_link_libraries(rtltv usb1 log m)
