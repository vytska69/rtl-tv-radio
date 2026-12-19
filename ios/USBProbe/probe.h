#pragma once
/* Writes a plain-text report of what this iPhone exposes about USB devices to a sandboxed app.
   Returns 1 if an RTL2832U dongle was seen in the registry, 2 if it could also be opened, 0 otherwise. */
int usb_probe(char *out, int len);
