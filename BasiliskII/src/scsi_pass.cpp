/*
 *  scsi_pass.cpp - Host SCSI/MMC devices passed through to the emulated SCSI bus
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

/*
 *  The host side of "scsipass": raw SCSI commands to a CD/DVD drive, so Mac
 *  programs that drive the hardware themselves (disc burning) work.
 *
 *  macOS: the SCSITask user client of an authoring device (MMC), the
 *  interface disc burning applications use; it needs exclusive access, so
 *  a mounted disc is unmounted first, and macOS gets the drive back on exit.
 *  Windows: IOCTL_SCSI_PASS_THROUGH_DIRECT on the drive letter.
 */

#include <stdio.h>
#include <string.h>
#include <string>
#include "sysdeps.h"
#include "prefs.h"
#include "scsi_pass.h"

#define DEBUG 0
#include "debug.h"

// CDB length of a command by its group code
static int cdb_length(const uint8 *cdb, int len)
{
	uint8 op = cdb[0];
	int need = op < 0x20 ? 6 : op < 0x60 ? 10 : op < 0x80 ? len : op < 0xa0 ? 16 : 12;
	return need <= len ? need : len;
}

static bool spec_is_auto(const char *spec)
{
	return spec == NULL || spec[0] == 0 || strcmp(spec, "auto") == 0;
}


#if defined(__APPLE__)

#include <unistd.h>
#include <CoreFoundation/CoreFoundation.h>
// config.h defines VERSION, a field name in the IOKit SCSI headers
#undef VERSION
#include <IOKit/IOKitLib.h>
#include <IOKit/IOCFPlugIn.h>
#include <IOKit/IOBSD.h>
#include <IOKit/scsi/SCSITaskLib.h>
#include <DiskArbitration/DiskArbitration.h>

struct pass_dev {
	io_service_t service;
	IOCFPlugInInterface **plugin;
	MMCDeviceInterface **mmc;
	SCSITaskDeviceInterface **dev;
	SCSITaskInterface **task;
	bool exclusive;
};

// A string property of the device or one of its parents, trimmed
static std::string reg_string(io_service_t s, CFStringRef key)
{
	std::string out;
	CFTypeRef v = IORegistryEntrySearchCFProperty(s, kIOServicePlane, key, kCFAllocatorDefault,
	                                              kIORegistryIterateRecursively | kIORegistryIterateParents);
	if (v) {
		char buf[256];
		if (CFGetTypeID(v) == CFStringGetTypeID() && CFStringGetCString((CFStringRef)v, buf, sizeof(buf), kCFStringEncodingUTF8))
			out = buf;
		CFRelease(v);
	}
	while (!out.empty() && out[out.size() - 1] == ' ')
		out.erase(out.size() - 1);
	return out;
}

// "VVVV:PPPP" of the USB device the drive is on, empty if none
static std::string usb_id(io_service_t s)
{
	unsigned id[2] = {0, 0};
	CFStringRef keys[2] = {CFSTR("idVendor"), CFSTR("idProduct")};
	for (int i = 0; i < 2; i++) {
		CFTypeRef v = IORegistryEntrySearchCFProperty(s, kIOServicePlane, keys[i], kCFAllocatorDefault,
		                                              kIORegistryIterateRecursively | kIORegistryIterateParents);
		if (v == NULL)
			return "";
		int n = 0;
		if (CFGetTypeID(v) == CFNumberGetTypeID())
			CFNumberGetValue((CFNumberRef)v, kCFNumberIntType, &n);
		CFRelease(v);
		id[i] = n & 0xffff;
	}
	char buf[16];
	snprintf(buf, sizeof(buf), "%04x:%04x", id[0], id[1]);
	return buf;
}

// The drive is a USB device that SheepShaver's USB passthrough takes
// ("usbuim" with a matching "usbdevice"): it can't be on the SCSI bus too
static bool taken_by_usb(io_service_t s)
{
	if (!PrefsFindBool("usbuim"))
		return false;
	std::string id = usb_id(s);
	const char *str;
	for (int i = 0; !id.empty() && (str = PrefsFindString("usbdevice", i)) != NULL; i++)
		if (strcasecmp(str, id.c_str()) == 0)
			return true;
	return false;
}

static bool contains_nocase(const std::string &hay, const char *needle)
{
	size_t n = strlen(needle);
	for (size_t i = 0; i + n <= hay.size(); i++)
		if (strncasecmp(hay.c_str() + i, needle, n) == 0)
			return true;
	return false;
}

static void unmount_done(DADiskRef disk, DADissenterRef dissenter, void *context)
{
	*(int *)context = dissenter ? 1 : 0;
}

// Unmount the disc in the drive (if any); its whole-media BSD name is the
// first one below the device
static void unmount_media(io_service_t service)
{
	CFTypeRef bsd = IORegistryEntrySearchCFProperty(service, kIOServicePlane, CFSTR(kIOBSDNameKey),
	                                                kCFAllocatorDefault, kIORegistryIterateRecursively);
	if (bsd == NULL)
		return;
	char name[64];
	bool ok = CFGetTypeID(bsd) == CFStringGetTypeID() && CFStringGetCString((CFStringRef)bsd, name, sizeof(name), kCFStringEncodingUTF8);
	CFRelease(bsd);
	if (!ok)
		return;

	DASessionRef session = DASessionCreate(kCFAllocatorDefault);
	if (session == NULL)
		return;
	DADiskRef disk = DADiskCreateFromBSDName(kCFAllocatorDefault, session, name);
	if (disk) {
		CFStringRef mode = CFSTR("SCSIPassUnmount");
		DASessionScheduleWithRunLoop(session, CFRunLoopGetCurrent(), mode);
		int result = -1;
		DADiskUnmount(disk, kDADiskUnmountOptionWhole, unmount_done, &result);
		for (int i = 0; i < 30 && result < 0; i++)
			CFRunLoopRunInMode(mode, 1.0, true);
		DASessionUnscheduleFromRunLoop(session, CFRunLoopGetCurrent(), mode);
		D(bug("scsipass: unmount %s -> %d\n", name, result));
		if (result > 0)
			printf("WARNING: scsipass: cannot unmount /dev/%s\n", name);
		CFRelease(disk);
	}
	CFRelease(session);
}

static void close_dev(pass_dev *p)
{
	if (p->task)
		(*p->task)->Release(p->task);
	if (p->dev) {
		if (p->exclusive)
			(*p->dev)->ReleaseExclusiveAccess(p->dev);
		(*p->dev)->Release(p->dev);
	}
	if (p->mmc)
		(*p->mmc)->Release(p->mmc);
	if (p->plugin)
		IODestroyPlugInInterface(p->plugin);
	if (p->service)
		IOObjectRelease(p->service);
	delete p;
}

void *ScsiPassOpen(const char *spec)
{
	// All authoring (MMC) devices
	CFMutableDictionaryRef match = CFDictionaryCreateMutable(kCFAllocatorDefault, 0, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
	CFMutableDictionaryRef props = CFDictionaryCreateMutable(kCFAllocatorDefault, 0, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
	CFDictionarySetValue(props, CFSTR(kIOPropertySCSITaskDeviceCategory), CFSTR(kIOPropertySCSITaskAuthoringDevice));
	CFDictionarySetValue(match, CFSTR(kIOPropertyMatchKey), props);
	CFRelease(props);
	io_iterator_t iter;
	if (IOServiceGetMatchingServices(MACH_PORT_NULL, match, &iter) != KERN_SUCCESS)
		return NULL;

	io_service_t service = 0, s;
	bool usb_taken = false;
	while (service == 0 && (s = IOIteratorNext(iter)) != 0) {
		std::string name = reg_string(s, CFSTR("Vendor Identification")) + " " + reg_string(s, CFSTR("Product Identification"));
		D(bug("scsipass: found \"%s\"\n", name.c_str()));
		if (!spec_is_auto(spec) && !contains_nocase(name, spec))
			IOObjectRelease(s);
		else if (taken_by_usb(s)) {
			printf("WARNING: scsipass: %s is passed through as a USB device (\"usbdevice\"), not on the SCSI bus\n", name.c_str());
			IOObjectRelease(s);
			usb_taken = true;
		} else {
			service = s;
			printf("scsipass: using %s\n", name.c_str());
		}
	}
	IOObjectRelease(iter);
	if (service == 0) {
		if (!usb_taken)
			printf("WARNING: scsipass: no CD/DVD drive matches \"%s\"\n", spec ? spec : "");
		return NULL;
	}

	pass_dev *p = new pass_dev;
	memset(p, 0, sizeof(*p));
	p->service = service;
	SInt32 score;
	if (IOCreatePlugInInterfaceForService(service, kIOMMCDeviceUserClientTypeID, kIOCFPlugInInterfaceID, &p->plugin, &score) != kIOReturnSuccess
	 || (*p->plugin)->QueryInterface(p->plugin, CFUUIDGetUUIDBytes(kIOMMCDeviceInterfaceID), (LPVOID *)&p->mmc) != S_OK
	 || (p->dev = (*p->mmc)->GetSCSITaskDeviceInterface(p->mmc)) == NULL) {
		printf("WARNING: scsipass: cannot open the drive's SCSI interface\n");
		close_dev(p);
		return NULL;
	}

	// Exclusive access needs the disc unmounted
	IOReturn r = (*p->dev)->ObtainExclusiveAccess(p->dev);
	for (int i = 0; i < 10 && r == kIOReturnBusy; i++) {
		unmount_media(service);
		usleep(300000);
		r = (*p->dev)->ObtainExclusiveAccess(p->dev);
	}
	if (r != kIOReturnSuccess) {
		printf("WARNING: scsipass: no exclusive access to the drive (error %08x)%s\n", r,
		       r == kIOReturnBusy ? ", the disc is still mounted" : r == kIOReturnExclusiveAccess ? ", another program uses it" : "");
		close_dev(p);
		return NULL;
	}
	p->exclusive = true;

	p->task = (*p->dev)->CreateSCSITask(p->dev);
	if (p->task == NULL) {
		printf("WARNING: scsipass: cannot create a SCSI task\n");
		close_dev(p);
		return NULL;
	}
	return p;
}

void ScsiPassClose(void *dev)
{
	if (dev)
		close_dev((pass_dev *)dev);
}

int ScsiPassExecute(void *dev, const uint8 *cdb, int cdb_len, uint8 *buf, uint32 len,
                    int direction, uint32 timeout_ms, uint8 *sense, uint32 &transferred)
{
	pass_dev *p = (pass_dev *)dev;
	transferred = 0;
	SCSITaskInterface **task = p->task;

	SCSICommandDescriptorBlock c;
	memset(c, 0, sizeof(c));
	int n = cdb_length(cdb, cdb_len);
	memcpy(c, cdb, n);
	if ((*task)->SetCommandDescriptorBlock(task, c, n) != kIOReturnSuccess)
		return SCSI_PASS_TRANSPORT_ERROR;

	SCSITaskSGElement sg;
	sg.address = (uintptr_t)buf;
	sg.length = len;
	UInt8 dir = direction == SCSI_PASS_IN ? kSCSIDataTransfer_FromTargetToInitiator
	          : direction == SCSI_PASS_OUT ? kSCSIDataTransfer_FromInitiatorToTarget : kSCSIDataTransfer_NoDataTransfer;
	if (len == 0)
		dir = kSCSIDataTransfer_NoDataTransfer;
	if ((*task)->SetScatterGatherEntries(task, &sg, len ? 1 : 0, len, dir) != kIOReturnSuccess)
		return SCSI_PASS_TRANSPORT_ERROR;
	(*task)->SetTimeoutDuration(task, timeout_ms);

	SCSI_Sense_Data sd;
	memset(&sd, 0, sizeof(sd));
	SCSITaskStatus status = kSCSITaskStatus_No_Status;
	UInt64 count = 0;
	IOReturn r = (*task)->ExecuteTaskSync(task, &sd, &status, &count);
	transferred = uint32(count);
	if (r != kIOReturnSuccess || status > 0xff) {
		D(bug("scsipass: cmd %02x failed, IOReturn %08x status %x\n", cdb[0], r, status));
		return SCSI_PASS_TRANSPORT_ERROR;
	}
	if (status == kSCSITaskStatus_CHECK_CONDITION)
		memcpy(sense, &sd, 18);
	return status;
}


#elif defined(_WIN32)

#include <windows.h>
#include <winioctl.h>
#include <ntddscsi.h>
#include <stddef.h>

struct pass_dev {
	HANDLE h;
	bool locked;
	uint8 *bounce;		// page-aligned buffer (adapters have alignment needs)
	uint32 bounce_size;
};

struct sptd_with_sense {
	SCSI_PASS_THROUGH_DIRECT sptd;
	ULONG filler;
	UCHAR sense[32];
};

void *ScsiPassOpen(const char *spec)
{
	char letter = 0;
	if (spec_is_auto(spec)) {
		DWORD drives = GetLogicalDrives();
		for (int i = 0; i < 26 && !letter; i++) {
			char root[4] = {char('A' + i), ':', '\\', 0};
			if ((drives & (1 << i)) && GetDriveTypeA(root) == DRIVE_CDROM)
				letter = 'A' + i;
		}
	} else if (((spec[0] | 0x20) >= 'a' && (spec[0] | 0x20) <= 'z') && (spec[1] == 0 || spec[1] == ':'))
		letter = spec[0] & ~0x20;
	if (letter == 0) {
		printf("WARNING: scsipass: no CD/DVD drive matches \"%s\"\n", spec ? spec : "");
		return NULL;
	}

	char path[8] = {'\\', '\\', '.', '\\', letter, ':', 0};
	HANDLE h = CreateFileA(path, GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL);
	if (h == INVALID_HANDLE_VALUE) {
		printf("WARNING: scsipass: cannot open drive %c: (error %lu)\n", letter, GetLastError());
		return NULL;
	}
	pass_dev *p = new pass_dev;
	p->h = h;
	p->bounce = NULL;
	p->bounce_size = 0;

	// Keep Windows' file systems off the disc while the Mac owns the drive
	DWORD ret;
	p->locked = DeviceIoControl(h, FSCTL_LOCK_VOLUME, NULL, 0, NULL, 0, &ret, NULL) != 0;
	if (p->locked)
		DeviceIoControl(h, FSCTL_DISMOUNT_VOLUME, NULL, 0, NULL, 0, &ret, NULL);
	printf("scsipass: using drive %c:%s\n", letter, p->locked ? "" : " (not locked)");
	return p;
}

void ScsiPassClose(void *dev)
{
	pass_dev *p = (pass_dev *)dev;
	if (p == NULL)
		return;
	DWORD ret;
	if (p->locked)
		DeviceIoControl(p->h, FSCTL_UNLOCK_VOLUME, NULL, 0, NULL, 0, &ret, NULL);
	CloseHandle(p->h);
	if (p->bounce)
		VirtualFree(p->bounce, 0, MEM_RELEASE);
	delete p;
}

int ScsiPassExecute(void *dev, const uint8 *cdb, int cdb_len, uint8 *buf, uint32 len,
                    int direction, uint32 timeout_ms, uint8 *sense, uint32 &transferred)
{
	pass_dev *p = (pass_dev *)dev;
	transferred = 0;
	if (len > p->bounce_size) {
		if (p->bounce)
			VirtualFree(p->bounce, 0, MEM_RELEASE);
		p->bounce_size = (len + 0xffff) & ~0xffff;
		p->bounce = (uint8 *)VirtualAlloc(NULL, p->bounce_size, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
		if (p->bounce == NULL) {
			p->bounce_size = 0;
			return SCSI_PASS_TRANSPORT_ERROR;
		}
	}
	if (direction == SCSI_PASS_OUT && len)
		memcpy(p->bounce, buf, len);

	sptd_with_sense s;
	memset(&s, 0, sizeof(s));
	int n = cdb_length(cdb, cdb_len);
	if (n > 16)
		n = 16;
	s.sptd.Length = sizeof(SCSI_PASS_THROUGH_DIRECT);
	s.sptd.CdbLength = n;
	s.sptd.SenseInfoLength = sizeof(s.sense);
	s.sptd.DataIn = len == 0 ? SCSI_IOCTL_DATA_UNSPECIFIED : direction == SCSI_PASS_IN ? SCSI_IOCTL_DATA_IN : SCSI_IOCTL_DATA_OUT;
	s.sptd.DataTransferLength = len;
	s.sptd.TimeOutValue = (timeout_ms + 999) / 1000;
	s.sptd.DataBuffer = len ? p->bounce : NULL;
	s.sptd.SenseInfoOffset = offsetof(sptd_with_sense, sense);
	memcpy(s.sptd.Cdb, cdb, n);

	DWORD ret;
	if (!DeviceIoControl(p->h, IOCTL_SCSI_PASS_THROUGH_DIRECT, &s, sizeof(s), &s, sizeof(s), &ret, NULL)) {
		D(bug("scsipass: cmd %02x failed, error %lu\n", cdb[0], GetLastError()));
		return SCSI_PASS_TRANSPORT_ERROR;
	}
	transferred = s.sptd.DataTransferLength;
	if (transferred > len)
		transferred = len;
	if (direction == SCSI_PASS_IN && transferred)
		memcpy(buf, p->bounce, transferred);
	if (s.sptd.ScsiStatus == 0x02)
		memcpy(sense, s.sense, 18);
	return s.sptd.ScsiStatus;
}


#else

void *ScsiPassOpen(const char *spec)
{
	printf("WARNING: scsipass is not supported on this platform\n");
	return NULL;
}

void ScsiPassClose(void *dev)
{
}

int ScsiPassExecute(void *dev, const uint8 *cdb, int cdb_len, uint8 *buf, uint32 len,
                    int direction, uint32 timeout_ms, uint8 *sense, uint32 &transferred)
{
	transferred = 0;
	return SCSI_PASS_TRANSPORT_ERROR;
}

#endif
