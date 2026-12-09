/*
 *  print_host.h - Host printer for the "Host Printer" Chooser driver
 *
 *  Basilisk II (C) Christian Bauer
 *
 *  This program is free software; you can redistribute it and/or modify
 *  it under the terms of the GNU General Public License as published by
 *  the Free Software Foundation; either version 2 of the License, or
 *  (at your option) any later version.
 */

#ifndef PRINT_HOST_H
#define PRINT_HOST_H

// The Mac driver the printer driver talks to (as on classicvirtio's card)
const uint16 PrintDriverFlags = 0x4c00;	// dNeedLock, dStatEnable, dCtlEnable

extern void PrintHostInit(void);
extern void PrintHostExit(void);
extern bool PrintHostEnabled(void);		// "printer" pref set: install the driver
extern int16 PrintHostOpen(uint32 pb, uint32 dce);
extern int16 PrintHostControl(uint32 pb, uint32 dce);

#endif
