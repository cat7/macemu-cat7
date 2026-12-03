/*
 *  serial_midi_macosx.h - MIDI serial port backed by CoreMIDI
 *
 *  Basilisk II (C) 1997-2008 Christian Bauer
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

#ifndef SERIAL_MIDI_MACOSX_H
#define SERIAL_MIDI_MACOSX_H

/*
 *  A serial port set to "midi" ("seriala midi") talks to MIDI instead of a
 *  device. The Mac side sees an ordinary serial port: bytes it writes are
 *  parsed into MIDI messages and sent on, MIDI that arrives is turned back
 *  into a byte stream for it to read. Baud rate and clock settings do not
 *  matter.
 *
 *  Prefs (N = 0 for seriala, 1 for serialb):
 *    midioutN  "synth" (default): macOS's built-in synthesizer
 *              "virtual": a CoreMIDI source other programs can listen to
 *              a number or part of a name: that CoreMIDI destination
 *    midiinN   "" (default): the first CoreMIDI source, if there is one
 *              "none": no input
 *              "virtual": a CoreMIDI destination other programs can send to
 *              a number or part of a name: that CoreMIDI source
 */

#include <string>
#include <vector>

class MIDIHostPort;

// Create a port; index 0 is the modem port (seriala), 1 the printer port (serialb)
extern MIDIHostPort *MIDIHostPortNew(int index);
extern void MIDIHostPortDelete(MIDIHostPort *p);

// Open with the given prefs values (NULL means default); false if a named
// device is not there or CoreMIDI fails
extern bool MIDIHostPortOpen(MIDIHostPort *p, const char *out_spec, const char *in_spec);
extern void MIDIHostPortClose(MIDIHostPort *p);

// Bytes from the Mac side
extern void MIDIHostPortWrite(MIDIHostPort *p, const uint8 *buf, uint32 length);

// Bytes for the Mac side
extern uint32 MIDIHostPortAvailable(MIDIHostPort *p);
extern uint32 MIDIHostPortRead(MIDIHostPort *p, uint8 *buf, uint32 length);
extern void MIDIHostPortWaitInput(MIDIHostPort *p, int timeout_ms);	// returns early on input or wake
extern void MIDIHostPortWake(MIDIHostPort *p);

// KillIO / ResetChannel
extern void MIDIHostPortPurge(MIDIHostPort *p);
extern void MIDIHostPortResetOutput(MIDIHostPort *p);

// CoreMIDI endpoint names, for the settings window
extern std::vector<std::string> MIDIHostDestinationNames(void);
extern std::vector<std::string> MIDIHostSourceNames(void);

#endif
