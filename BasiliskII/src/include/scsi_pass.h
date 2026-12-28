/*
 *  scsi_pass.h - Host SCSI/MMC devices passed through to the emulated SCSI bus
 *
 *  Basilisk II (C) Christian Bauer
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

#ifndef SCSI_PASS_H
#define SCSI_PASS_H

// Data direction of a passed-through command
enum {
	SCSI_PASS_NONE,
	SCSI_PASS_IN,		// device to host
	SCSI_PASS_OUT		// host to device
};

// ScsiPassExecute() result when the command didn't reach the device
const int SCSI_PASS_TRANSPORT_ERROR = -1;

// Open a host device for exclusive use. spec selects it: empty or "auto"
// for the first CD/DVD drive found; macOS: part of "VENDOR PRODUCT" (e.g.
// "GP57EB40"); Windows: a drive letter ("E:"). Returns NULL on failure.
extern void *ScsiPassOpen(const char *spec);

// Give the device back to the host
extern void ScsiPassClose(void *dev);

// Run one command. buf holds len bytes (IN: filled in, OUT: sent). Returns
// the SCSI status, or SCSI_PASS_TRANSPORT_ERROR. On CHECK CONDITION, sense
// (18 bytes) holds the sense data the host fetched (autosense).
extern int ScsiPassExecute(void *dev, const uint8 *cdb, int cdb_len, uint8 *buf, uint32 len,
                           int direction, uint32 timeout_ms, uint8 *sense, uint32 &transferred);

#endif
