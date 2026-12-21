/* tetravoice - TETRA TCH/S full-slot speech channel decoder. GPL-3.0-or-later */
#ifndef TETRAVOICE_H
#define TETRAVOICE_H
#include <stdint.h>
/* 432 descrambled type-4 soft bits (positive = 1) -> two 137-bit speech frames (0/1).
 * Returns 1 if the class-2 CRC passes. */
int tetra_tchs_decode(const float *type4, uint8_t *frameA, uint8_t *frameB);
#endif
