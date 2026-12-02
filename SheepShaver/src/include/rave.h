/*
 *  rave.h - Host RAVE engine (Apple's QuickDraw 3D RAVE rasterizer interface)
 *
 *  Based on SheepForce by Bill Cavalieri (billcavalieri/macemu)
 *  Part of SheepShaver (C) 1997-2008 Christian Bauer and Marc Hellwig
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

#ifndef RAVE_H
#define RAVE_H

// Set up the method stubs; returns the guest TVECT of the engine's getMethod
// routine for XLM_RAVE_GETMETHOD, or 0 when the engine is off (pref "rave")
extern uint32 RaveInit(void);

// Forget all draw contexts, textures and colour tables (Mac OS restarts)
extern void RaveReset(void);
extern void RaveExit(void);

// One guest call of an engine or draw method, in PowerPC ABI order
struct RaveGuestCall {
	uint32 r[8];			// r3..r10
	double f[13];			// f1..f13
	uint32 sp;			// r1: further integer arguments are in the caller's frame
};
struct RaveGuestResult {
	uint32 r3;
	double f1;
	bool is_float;
};

// NATIVE_RAVE_METHOD: the method stubs put their slot number in r11
extern void RaveMethod(uint32 slot, const RaveGuestCall *call, RaveGuestResult *res);

// Draw through the guest's RAVE manager once and print the result (native op
// NATIVE_RAVE_SELFTEST: it calls PowerPC code, so it must not run in an EMUL_OP)
extern void RaveSelfTest(void);

// Called from SynchIdleTime() (an application waiting for events): runs RaveSelfTest()
// once, a while after startup, when pref "ravetest" is set
extern void RaveIdle(void);

#endif
