/* TETRA speech output is built in when the OpenACELP codec (GPL-3.0-or-later)
 * is present in vendor/openacelp. It is not shipped with this repository; see README. */
#ifndef TETRAVOICE_CFG_H
#define TETRAVOICE_CFG_H
#if !defined(TETRA_VOICE) && defined(__has_include)
# if __has_include("openacelp.h")
#  define TETRA_VOICE 1
# endif
#endif
#endif
