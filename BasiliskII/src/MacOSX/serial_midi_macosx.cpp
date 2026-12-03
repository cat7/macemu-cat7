/*
 *  serial_midi_macosx.cpp - MIDI serial port backed by CoreMIDI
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

#include "sysdeps.h"

#include <pthread.h>
#include <sys/time.h>
#include <errno.h>
#include <string.h>
#include <strings.h>
#include <stdlib.h>
#include <stdio.h>

#include <CoreMIDI/CoreMIDI.h>
#include <AudioToolbox/AudioToolbox.h>

#include "serial_midi_macosx.h"

#define DEBUG 0
#include "debug.h"

// The MIDIPacketList and AUGraph calls used here are deprecated in favour of
// newer APIs, but still work on every macOS this builds for
#pragma clang diagnostic ignored "-Wdeprecated-declarations"


/*
 *  Port state
 */

enum OutTarget { OUT_SYNTH, OUT_VIRTUAL, OUT_DEVICE };
enum InSource { IN_NONE, IN_VIRTUAL, IN_DEVICE };

class MIDIHostPort {
public:
	int index;					// 0 = modem port, 1 = printer port

	// Output
	OutTarget out_target;
	MIDIPortRef out_port;		// to a destination
	MIDIEndpointRef out_dest;
	MIDIEndpointRef out_virtual;	// our source, for OUT_VIRTUAL
	AUGraph synth_graph;		// OUT_SYNTH
	AudioUnit synth;

	// Output parser: the Mac's byte stream -> MIDI messages
	uint8 status;				// running status (0 = none)
	uint8 data[2];
	int data_count, data_needed;
	bool in_sysex;
	uint8 sysex_buf[65536];
	uint32 sysex_len;

	// Input
	InSource in_source;
	MIDIPortRef in_port;
	MIDIEndpointRef in_src;
	MIDIEndpointRef in_virtual;	// our destination, for IN_VIRTUAL
	pthread_mutex_t lock;
	pthread_cond_t cond;
	enum { RING_SIZE = 65536 };
	uint8 ring[RING_SIZE];
	uint32 head, count;
	uint32 overflow;			// bytes dropped because the Mac was not reading
	bool woken;

	MIDIHostPort(int i);
	~MIDIHostPort();
	void push(const uint8 *buf, uint32 length);
	void send(const uint8 *msg, uint32 length);
	void send_sysex(void);
};

MIDIHostPort::MIDIHostPort(int i)
{
	index = i;
	out_target = OUT_SYNTH;
	out_port = 0; out_dest = 0; out_virtual = 0;
	synth_graph = NULL; synth = NULL;
	in_source = IN_NONE;
	in_port = 0; in_src = 0; in_virtual = 0;
	head = count = overflow = 0;
	woken = false;
	pthread_mutex_init(&lock, NULL);
	pthread_cond_init(&cond, NULL);
	status = 0; data_count = data_needed = 0; in_sysex = false; sysex_len = 0;
}

MIDIHostPort::~MIDIHostPort()
{
	pthread_cond_destroy(&cond);
	pthread_mutex_destroy(&lock);
}


/*
 *  CoreMIDI client (one for both ports)
 */

static MIDIClientRef client = 0;

static bool get_client(void)
{
	if (client)
		return true;
	OSStatus err = MIDIClientCreate(CFSTR("SheepShaver"), NULL, NULL, &client);
	if (err != noErr) {
		printf("MIDI: cannot create a CoreMIDI client (error %d)\n", (int)err);
		client = 0;
		return false;
	}
	return true;
}

static std::string endpoint_name(MIDIEndpointRef ep)
{
	CFStringRef s = NULL;
	if (MIDIObjectGetStringProperty(ep, kMIDIPropertyDisplayName, &s) != noErr || !s)
		if (MIDIObjectGetStringProperty(ep, kMIDIPropertyName, &s) != noErr || !s)
			return "";
	char buf[256];
	std::string out;
	if (CFStringGetCString(s, buf, sizeof(buf), kCFStringEncodingUTF8))
		out = buf;
	CFRelease(s);
	return out;
}

std::vector<std::string> MIDIHostDestinationNames(void)
{
	std::vector<std::string> v;
	for (ItemCount i = 0; i < MIDIGetNumberOfDestinations(); i++)
		v.push_back(endpoint_name(MIDIGetDestination(i)));
	return v;
}

std::vector<std::string> MIDIHostSourceNames(void)
{
	std::vector<std::string> v;
	for (ItemCount i = 0; i < MIDIGetNumberOfSources(); i++)
		v.push_back(endpoint_name(MIDIGetSource(i)));
	return v;
}

// A device number, or a case-insensitive part of its name; 0 if none matches
static MIDIEndpointRef find_endpoint(const char *spec, bool destination)
{
	ItemCount n = destination ? MIDIGetNumberOfDestinations() : MIDIGetNumberOfSources();
	char *end;
	long i = strtol(spec, &end, 10);
	if (*spec && *end == 0)
		return (i >= 0 && (ItemCount)i < n) ? (destination ? MIDIGetDestination(i) : MIDIGetSource(i)) : 0;
	for (ItemCount k = 0; k < n; k++) {
		MIDIEndpointRef ep = destination ? MIDIGetDestination(k) : MIDIGetSource(k);
		std::string name = endpoint_name(ep);
		for (size_t a = 0; a + strlen(spec) <= name.size(); a++)
			if (strncasecmp(name.c_str() + a, spec, strlen(spec)) == 0)
				return ep;
	}
	return 0;
}

static CFStringRef virtual_name(int index)
{
	return index == 0 ? CFSTR("SheepShaver Modem Port") : CFSTR("SheepShaver Printer Port");
}


/*
 *  Built-in synthesizer: Apple's DLS synth into the default output
 */

static bool open_synth(MIDIHostPort *p)
{
	AudioComponentDescription synth_desc = { kAudioUnitType_MusicDevice, kAudioUnitSubType_DLSSynth, kAudioUnitManufacturer_Apple, 0, 0 };
	AudioComponentDescription out_desc = { kAudioUnitType_Output, kAudioUnitSubType_DefaultOutput, kAudioUnitManufacturer_Apple, 0, 0 };
	AUNode synth_node, out_node;
	if (NewAUGraph(&p->synth_graph) != noErr)
		return false;
	if (AUGraphAddNode(p->synth_graph, &synth_desc, &synth_node) != noErr ||
	    AUGraphAddNode(p->synth_graph, &out_desc, &out_node) != noErr ||
	    AUGraphOpen(p->synth_graph) != noErr ||
	    AUGraphConnectNodeInput(p->synth_graph, synth_node, 0, out_node, 0) != noErr ||
	    AUGraphNodeInfo(p->synth_graph, synth_node, NULL, &p->synth) != noErr ||
	    AUGraphInitialize(p->synth_graph) != noErr ||
	    AUGraphStart(p->synth_graph) != noErr) {
		DisposeAUGraph(p->synth_graph);
		p->synth_graph = NULL;
		p->synth = NULL;
		return false;
	}
	return true;
}

static void close_synth(MIDIHostPort *p)
{
	if (p->synth_graph) {
		AUGraphStop(p->synth_graph);
		DisposeAUGraph(p->synth_graph);
		p->synth_graph = NULL;
		p->synth = NULL;
	}
}


/*
 *  Input: CoreMIDI calls this on its own thread
 */

static void read_proc(const MIDIPacketList *list, void *ref_con, void *src_ref)
{
	MIDIHostPort *p = (MIDIHostPort *)ref_con;
	const MIDIPacket *pkt = &list->packet[0];
	for (UInt32 i = 0; i < list->numPackets; i++) {
		p->push(pkt->data, pkt->length);
		pkt = MIDIPacketNext(pkt);
	}
}

void MIDIHostPort::push(const uint8 *buf, uint32 length)
{
	pthread_mutex_lock(&lock);
	for (uint32 i = 0; i < length; i++) {
		if (count == RING_SIZE) {
			overflow += length - i;
			break;
		}
		ring[(head + count) % RING_SIZE] = buf[i];
		count++;
	}
	pthread_cond_broadcast(&cond);
	pthread_mutex_unlock(&lock);
}

uint32 MIDIHostPortAvailable(MIDIHostPort *p)
{
	pthread_mutex_lock(&p->lock);
	uint32 n = p->count;
	pthread_mutex_unlock(&p->lock);
	return n;
}

uint32 MIDIHostPortRead(MIDIHostPort *p, uint8 *buf, uint32 length)
{
	pthread_mutex_lock(&p->lock);
	uint32 n = length < p->count ? length : p->count;
	for (uint32 i = 0; i < n; i++) {
		buf[i] = p->ring[p->head];
		p->head = (p->head + 1) % MIDIHostPort::RING_SIZE;
	}
	p->count -= n;
	pthread_mutex_unlock(&p->lock);
	return n;
}

void MIDIHostPortWaitInput(MIDIHostPort *p, int timeout_ms)
{
	struct timeval now;
	gettimeofday(&now, NULL);
	struct timespec until;
	long ns = now.tv_usec * 1000L + (timeout_ms % 1000) * 1000000L;
	until.tv_sec = now.tv_sec + timeout_ms / 1000 + ns / 1000000000L;
	until.tv_nsec = ns % 1000000000L;
	pthread_mutex_lock(&p->lock);
	uint32 before = p->count;
	while (!p->woken && p->count == before)
		if (pthread_cond_timedwait(&p->cond, &p->lock, &until) == ETIMEDOUT)
			break;
	p->woken = false;
	pthread_mutex_unlock(&p->lock);
}

void MIDIHostPortWake(MIDIHostPort *p)
{
	pthread_mutex_lock(&p->lock);
	p->woken = true;
	pthread_cond_broadcast(&p->cond);
	pthread_mutex_unlock(&p->lock);
}

void MIDIHostPortPurge(MIDIHostPort *p)
{
	pthread_mutex_lock(&p->lock);
	p->head = p->count = 0;
	pthread_mutex_unlock(&p->lock);
}


/*
 *  Output
 */

// One complete message (or a piece of SysEx) to wherever the port sends
void MIDIHostPort::send(const uint8 *msg, uint32 length)
{
	if (out_target == OUT_SYNTH) {
		if (!synth)
			return;
		if (msg[0] == 0xf0)
			MusicDeviceSysEx(synth, msg, length);
		else
			MusicDeviceMIDIEvent(synth, msg[0], length > 1 ? msg[1] : 0, length > 2 ? msg[2] : 0, 0);
		return;
	}
	// CoreMIDI packets: SysEx is split into pieces CoreMIDI reassembles
	Byte buf[1024];
	for (uint32 done = 0; done < length; ) {
		uint32 n = length - done;
		if (n > 512)
			n = 512;
		MIDIPacketList *list = (MIDIPacketList *)buf;
		MIDIPacket *pkt = MIDIPacketListInit(list);
		pkt = MIDIPacketListAdd(list, sizeof(buf), pkt, 0, n, msg + done);
		if (!pkt)
			return;
		if (out_target == OUT_VIRTUAL)
			MIDIReceived(out_virtual, list);
		else
			MIDISend(out_port, out_dest, list);
		done += n;
	}
}

void MIDIHostPort::send_sysex(void)
{
	if (sysex_len)
		send(sysex_buf, sysex_len);
	sysex_len = 0;
}

void MIDIHostPortResetOutput(MIDIHostPort *p)
{
	p->status = 0;
	p->data_count = p->data_needed = 0;
	p->in_sysex = false;
	p->sysex_len = 0;
}

// Number of data bytes after a status byte (-1: not a message to send)
static int data_length(uint8 status)
{
	if (status < 0xf0)
		return ((status & 0xe0) == 0xc0) ? 1 : 2;	// Cn/Dn: 1, others: 2
	switch (status) {
		case 0xf1: case 0xf3: return 1;
		case 0xf2: return 2;
		case 0xf6: return 0;
		default: return -1;
	}
}

// The same parser as the Windows MIDI port (serial_windows.cpp)
void MIDIHostPortWrite(MIDIHostPort *p, const uint8 *buf, uint32 length)
{
	for (uint32 i = 0; i < length; i++) {
		uint8 b = buf[i];

		if (b >= 0xf8) {				// real-time: anywhere, even inside SysEx
			p->send(&b, 1);
			continue;
		}

		if (b == 0xf0) {
			if (p->in_sysex)
				p->send_sysex();
			p->in_sysex = true;
			p->status = 0;
			p->sysex_len = 0;
			p->sysex_buf[p->sysex_len++] = b;
			continue;
		}

		if (p->in_sysex) {
			if (b < 0x80) {
				if (p->sysex_len < sizeof(p->sysex_buf) - 1)
					p->sysex_buf[p->sysex_len++] = b;
				continue;
			}
			// F7 ends SysEx, any other status byte ends it implicitly.
			// Data stops one short of the buffer end, so F7 always fits.
			p->sysex_buf[p->sysex_len++] = 0xf7;
			p->send_sysex();
			p->in_sysex = false;
			if (b == 0xf7)
				continue;
		}

		if (b >= 0x80) {
			int n = data_length(b);
			if (n < 0) {				// F4, F5, stray F7: undefined, ignore
				p->status = 0;
				continue;
			}
			p->status = b;
			p->data_count = 0;
			p->data_needed = n;
			if (n == 0) {				// F6 Tune Request
				p->send(&b, 1);
				p->status = 0;
			}
			continue;
		}

		// Data byte
		if (p->status == 0)
			continue;					// no running status: drop
		p->data[p->data_count++] = b;
		if (p->data_count == p->data_needed) {
			uint8 msg[3] = { p->status, p->data[0], p->data[1] };
			p->send(msg, 1 + p->data_needed);
			p->data_count = 0;
			if (p->status >= 0xf0)		// system common cancels running status
				p->status = 0;
		}
	}
}


/*
 *  Open and close
 */

MIDIHostPort *MIDIHostPortNew(int index)
{
	return new MIDIHostPort(index);
}

void MIDIHostPortDelete(MIDIHostPort *p)
{
	if (p) {
		MIDIHostPortClose(p);
		delete p;
	}
}

bool MIDIHostPortOpen(MIDIHostPort *p, const char *out_spec, const char *in_spec)
{
	MIDIHostPortResetOutput(p);
	MIDIHostPortPurge(p);
	p->overflow = 0;
	const char *port_name = p->index == 0 ? "modem" : "printer";

	// Output
	if (out_spec == NULL || *out_spec == 0 || strcasecmp(out_spec, "synth") == 0) {
		p->out_target = OUT_SYNTH;
		if (!open_synth(p)) {
			printf("MIDI: %s port: cannot start the built-in synthesizer\n", port_name);
			return false;
		}
	} else {
		if (!get_client())
			return false;
		if (strcasecmp(out_spec, "virtual") == 0) {
			p->out_target = OUT_VIRTUAL;
			if (MIDISourceCreate(client, virtual_name(p->index), &p->out_virtual) != noErr) {
				printf("MIDI: %s port: cannot create the virtual source\n", port_name);
				p->out_virtual = 0;
				MIDIHostPortClose(p);
				return false;
			}
		} else {
			p->out_target = OUT_DEVICE;
			p->out_dest = find_endpoint(out_spec, true);
			if (!p->out_dest) {
				printf("MIDI: %s port: no MIDI output \"%s\"\n", port_name, out_spec);
				MIDIHostPortClose(p);
				return false;
			}
			if (MIDIOutputPortCreate(client, CFSTR("SheepShaver out"), &p->out_port) != noErr) {
				p->out_port = 0;
				MIDIHostPortClose(p);
				return false;
			}
		}
	}

	// Input
	if (in_spec && strcasecmp(in_spec, "none") == 0) {
		p->in_source = IN_NONE;
	} else if (in_spec && strcasecmp(in_spec, "virtual") == 0) {
		if (!get_client() || MIDIDestinationCreate(client, virtual_name(p->index), read_proc, p, &p->in_virtual) != noErr) {
			printf("MIDI: %s port: cannot create the virtual destination\n", port_name);
			p->in_virtual = 0;
			MIDIHostPortClose(p);
			return false;
		}
		p->in_source = IN_VIRTUAL;
	} else {
		MIDIEndpointRef src = 0;
		if (in_spec && *in_spec) {
			src = find_endpoint(in_spec, false);
			if (!src) {
				printf("MIDI: %s port: no MIDI input \"%s\"\n", port_name, in_spec);
				MIDIHostPortClose(p);
				return false;
			}
		} else if (MIDIGetNumberOfSources() > 0) {
			src = MIDIGetSource(0);
		}
		p->in_source = IN_NONE;
		if (src) {
			if (!get_client() || MIDIInputPortCreate(client, CFSTR("SheepShaver in"), read_proc, p, &p->in_port) != noErr) {
				p->in_port = 0;
				MIDIHostPortClose(p);
				return false;
			}
			MIDIPortConnectSource(p->in_port, src, NULL);
			p->in_src = src;
			p->in_source = IN_DEVICE;
		}
	}

	D(bug("MIDI %s port open: out %d, in %d\n", port_name, p->out_target, p->in_source));
	return true;
}

void MIDIHostPortClose(MIDIHostPort *p)
{
	if (p->in_port) {
		if (p->in_src)
			MIDIPortDisconnectSource(p->in_port, p->in_src);
		MIDIPortDispose(p->in_port);
		p->in_port = 0;
	}
	p->in_src = 0;
	if (p->in_virtual) {
		MIDIEndpointDispose(p->in_virtual);
		p->in_virtual = 0;
	}
	p->in_source = IN_NONE;

	// All notes off on every channel before the output goes away
	if (p->synth || p->out_virtual || (p->out_port && p->out_dest))
		for (int ch = 0; ch < 16; ch++) {
			uint8 msg[3] = { (uint8)(0xb0 | ch), 123, 0 };
			p->send(msg, 3);
		}
	close_synth(p);
	if (p->out_port) {
		MIDIPortDispose(p->out_port);
		p->out_port = 0;
	}
	p->out_dest = 0;
	if (p->out_virtual) {
		MIDIEndpointDispose(p->out_virtual);
		p->out_virtual = 0;
	}
	if (p->overflow)
		printf("MIDI: %lu bytes of input dropped (Mac not reading)\n", (unsigned long)p->overflow);
	p->overflow = 0;
	MIDIHostPortWake(p);
}
