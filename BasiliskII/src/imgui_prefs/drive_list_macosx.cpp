/*
 *  drive_list_macosx.cpp - Host CD/DVD drives for the settings editor (macOS)
 *
 *  The authoring (MMC) devices the emulator's "scsipass" can open, listed
 *  from the IORegistry without opening them.
 *
 *  This program is free software; you can redistribute it and/or modify
 *  it under the terms of the GNU General Public License as published by
 *  the Free Software Foundation; either version 2 of the License, or
 *  (at your option) any later version.
 */

#include <stdio.h>
#include <CoreFoundation/CoreFoundation.h>
// config.h defines VERSION, a field name in the IOKit SCSI headers
#undef VERSION
#include <IOKit/IOKitLib.h>
#include <IOKit/scsi/SCSITaskLib.h>

#include "drive_list.h"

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
	while (!out.empty() && out[0] == ' ')
		out.erase(0, 1);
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

std::vector<HostDrive> host_pass_drives(void)
{
	std::vector<HostDrive> list;
	CFMutableDictionaryRef match = CFDictionaryCreateMutable(kCFAllocatorDefault, 0, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
	CFMutableDictionaryRef props = CFDictionaryCreateMutable(kCFAllocatorDefault, 0, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
	CFDictionarySetValue(props, CFSTR(kIOPropertySCSITaskDeviceCategory), CFSTR(kIOPropertySCSITaskAuthoringDevice));
	CFDictionarySetValue(match, CFSTR(kIOPropertyMatchKey), props);
	CFRelease(props);
	io_iterator_t iter;
	if (IOServiceGetMatchingServices(MACH_PORT_NULL, match, &iter) != KERN_SUCCESS)
		return list;
	io_service_t s;
	while ((s = IOIteratorNext(iter)) != 0) {
		std::string vendor = reg_string(s, CFSTR("Vendor Identification"));
		std::string product = reg_string(s, CFSTR("Product Identification"));
		std::string usb = usb_id(s);
		IOObjectRelease(s);
		if (product.empty())
			continue;
		// The emulator picks the first drive whose "vendor product" contains the spec
		list.push_back({product, vendor.empty() ? product : vendor + " " + product, usb});
	}
	IOObjectRelease(iter);
	return list;
}
