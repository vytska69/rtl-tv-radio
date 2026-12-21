cmake_minimum_required(VERSION 3.22.1)
project(rtlradio C)

set(ROOT ${CMAKE_CURRENT_SOURCE_DIR}/../../../../..)
set(LIBUSB ${ROOT}/android/deps/libusb-1.0.30)
set(RTL ${ROOT}/vendor/rtlsdr)
set(CORE ${ROOT}/radio/Core)
set(FAAD2 ${ROOT}/vendor/faad2)
set(RTL433 ${ROOT}/vendor/rtl_433)

add_library(usb1 STATIC
  ${LIBUSB}/libusb/core.c ${LIBUSB}/libusb/descriptor.c ${LIBUSB}/libusb/hotplug.c ${LIBUSB}/libusb/io.c
  ${LIBUSB}/libusb/sync.c ${LIBUSB}/libusb/strerror.c
  ${LIBUSB}/libusb/os/linux_usbfs.c ${LIBUSB}/libusb/os/linux_netlink.c
  ${LIBUSB}/libusb/os/events_posix.c ${LIBUSB}/libusb/os/threads_posix.c)
target_include_directories(usb1 PUBLIC ${LIBUSB}/libusb PRIVATE ${LIBUSB}/android ${LIBUSB}/libusb/os)
target_compile_options(usb1 PRIVATE -w -fvisibility=hidden)

# FAAD2 2.11.4 libfaad: HE-AAC v2 with the 960-sample transform DAB+ needs
file(GLOB FAAD2_SRC ${FAAD2}/libfaad/*.c)
add_library(faad2 STATIC ${FAAD2_SRC})
target_include_directories(faad2 PUBLIC ${FAAD2}/include PRIVATE ${FAAD2}/libfaad ${FAAD2}/libfaad/codebook)
target_compile_definitions(faad2 PRIVATE HAVE_INTTYPES_H=1 HAVE_MEMCPY=1 HAVE_STRING_H=1 HAVE_STRINGS_H=1
  HAVE_SYS_STAT_H=1 HAVE_SYS_TYPES_H=1 HAVE_LRINTF=1 APPLY_DRC PACKAGE_VERSION="2.11.4")
target_compile_options(faad2 PRIVATE -w)

# rtl_433 device decoders (used by ism433.c)
file(GLOB RTL433_SRC ${RTL433}/src/*.c ${RTL433}/src/devices/*.c)
add_library(rtl433 STATIC ${RTL433_SRC})
target_include_directories(rtl433 PUBLIC ${RTL433}/include PRIVATE ${RTL433}/src)
target_compile_options(rtl433 PRIVATE -w)

# full radio core + mbelib (DMR speech)
file(GLOB CORE_SRC ${CORE}/*.c ${CORE}/mbe/*.c)
add_library(rtlradio SHARED
  jni_radio.c
  ${CORE_SRC}
  ${RTL}/librtlsdr.c ${RTL}/tuner_e4k.c ${RTL}/tuner_fc0012.c ${RTL}/tuner_fc0013.c ${RTL}/tuner_fc2580.c ${RTL}/tuner_r82xx.c)
target_include_directories(rtlradio PRIVATE ${RTL} ${CORE} ${CORE}/mbe ${FAAD2}/include ${RTL433}/include ${LIBUSB}/libusb)
target_compile_definitions(rtlradio PRIVATE rtlsdr_STATIC=1)
target_compile_options(rtlradio PRIVATE -O3 -ffast-math -Wno-unused-function -Wno-sign-compare -w)
target_link_libraries(rtlradio faad2 rtl433 usb1 aaudio log m)
