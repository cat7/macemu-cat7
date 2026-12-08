/*
 *  ether_vmnet_macosx.h - Ethernet through macOS vmnet.framework
 *
 *  SheepShaver (C) Christian Bauer and Marc Hellwig
 *
 *  This program is free software; you can redistribute it and/or modify
 *  it under the terms of the GNU General Public License as published by
 *  the Free Software Foundation; either version 2 of the License, or
 *  (at your option) any later version.
 *
 *  This program is distributed in the hope that it will be useful,
 *  but WITHOUT ANY WARRANTY; without even the implied warranty of
 *  MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 *  GNU General Public License for more details.
 *
 *  You should have received a copy of the GNU General Public License
 *  along with this program; if not, write to the Free Software
 *  Foundation, Inc., 59 Temple Place, Suite 330, Boston, MA  02111-1307  USA
 */

#ifndef ETHER_VMNET_MACOSX_H
#define ETHER_VMNET_MACOSX_H

#include <stddef.h>
#include <stdint.h>

// Is this "ether" pref a vmnet mode ("vmnet", "vmnet-shared", "vmnet-host",
// "vmnet-bridged[:<interface>]")?
extern bool VmnetIsVmnetPref(const char *ether);

// Start the vmnet interface for the "ether" pref with the given Ethernet
// address. Returns a file descriptor that becomes readable when frames have
// arrived; each read() returns one frame. -1 on failure (message in err).
extern int VmnetOpen(const char *ether, const uint8_t mac[6], char *err, size_t err_size);

// Send one frame; false if it was dropped
extern bool VmnetSend(const uint8_t *frame, int len);

// Stop the interface (the caller closes the descriptor VmnetOpen returned)
extern void VmnetClose(void);

#endif
