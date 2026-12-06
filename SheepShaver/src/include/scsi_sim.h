/*
 *  scsi_sim.h - Emulated SCSI bus for the Mac OS SCSI Manager 4.3 (SIM)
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

#ifndef SCSI_SIM_H
#define SCSI_SIM_H

// Open the "scsidisk"/"scsicdrom" images (before PatchROM())
extern void ScsiSimInit(void);
extern void ScsiSimExit(void);

// True if the ROM's SCSI Manager 4.3 is to be started with our SIM
// (New World ROM and at least one "scsidisk" or "scsicdrom" image)
extern bool ScsiSimActive(void);

// EMUL_OP handlers
extern void ScsiSimRegister(void);				// after InitSCSIMgr: SCSIRegisterBus
extern int16 ScsiSimInitProc(uint32 info);		// SIMinit(SIMinitInfo *)
extern uint32 ScsiSimAction(uint32 pb, uint32 statics);	// SIMaction(pb, statics); returns MakeCallback or 0
extern void ScsiSimBootOrder(void);				// startup search: the boot device's drives to the front

// SCSI ID to start up from ("bootscsi" pref), -1 if none
extern int ScsiSimBootID(void);

#endif
