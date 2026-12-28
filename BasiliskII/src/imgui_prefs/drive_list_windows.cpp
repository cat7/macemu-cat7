/*
 *  drive_list_windows.cpp - Host CD/DVD drives for the settings editor (Windows)
 *
 *  The CD/DVD drive letters the emulator's "scsipass" can open, each with
 *  the USB device it is on (found by walking up the device tree from the
 *  drive's CD-ROM device).
 *
 *  This program is free software; you can redistribute it and/or modify
 *  it under the terms of the GNU General Public License as published by
 *  the Free Software Foundation; either version 2 of the License, or
 *  (at your option) any later version.
 */

#include <windows.h>
#include <winioctl.h>
#include <setupapi.h>
#include <cfgmgr32.h>
#include <initguid.h>
#include <devguid.h>
#include <ctype.h>
#include <string.h>

#include "drive_list.h"

#ifndef GUID_DEVINTERFACE_CDROM
DEFINE_GUID(GUID_DEVINTERFACE_CDROM, 0x53f56308L, 0xb6bf, 0x11d0, 0x94, 0xf2, 0x00, 0xa0, 0xc9, 0x1e, 0xfb, 0x8b);
#endif

// Storage device number of an opened drive or device interface, -1 if none
static long device_number(const char *path)
{
	HANDLE h = CreateFileA(path, 0, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL);
	if (h == INVALID_HANDLE_VALUE)
		return -1;
	STORAGE_DEVICE_NUMBER sdn;
	DWORD ret;
	long n = DeviceIoControl(h, IOCTL_STORAGE_GET_DEVICE_NUMBER, NULL, 0, &sdn, sizeof(sdn), &ret, NULL) ? (long)sdn.DeviceNumber : -1;
	CloseHandle(h);
	return n;
}

// "vvvv:pppp" from the first "USB\VID_vvvv&PID_pppp" above the device
static std::string usb_id_above(DEVINST inst)
{
	for (int depth = 0; depth < 8; depth++) {
		char id[MAX_DEVICE_ID_LEN];
		if (CM_Get_Device_IDA(inst, id, sizeof(id), 0) != CR_SUCCESS)
			break;
		if (_strnicmp(id, "USB\\VID_", 8) == 0 && strlen(id) >= 21 && _strnicmp(id + 12, "&PID_", 5) == 0) {
			std::string out = std::string(id + 8, 4) + ":" + std::string(id + 17, 4);
			for (auto &c : out)
				c = tolower((unsigned char)c);
			return out;
		}
		DEVINST parent;
		if (CM_Get_Parent(&parent, inst, 0) != CR_SUCCESS)
			break;
		inst = parent;
	}
	return "";
}

// USB ID of the CD-ROM device with the given storage device number
static std::string usb_id_of_cdrom(long number)
{
	std::string out;
	HDEVINFO set = SetupDiGetClassDevsA(&GUID_DEVINTERFACE_CDROM, NULL, NULL, DIGCF_PRESENT | DIGCF_DEVICEINTERFACE);
	if (set == INVALID_HANDLE_VALUE)
		return out;
	SP_DEVICE_INTERFACE_DATA ifd;
	ifd.cbSize = sizeof(ifd);
	for (DWORD i = 0; out.empty() && SetupDiEnumDeviceInterfaces(set, NULL, &GUID_DEVINTERFACE_CDROM, i, &ifd); i++) {
		DWORD need = 0;
		SetupDiGetDeviceInterfaceDetailA(set, &ifd, NULL, 0, &need, NULL);
		if (need == 0)
			continue;
		std::string buf(need, 0);
		SP_DEVICE_INTERFACE_DETAIL_DATA_A *detail = (SP_DEVICE_INTERFACE_DETAIL_DATA_A *)&buf[0];
		detail->cbSize = sizeof(*detail);
		SP_DEVINFO_DATA dev;
		dev.cbSize = sizeof(dev);
		if (!SetupDiGetDeviceInterfaceDetailA(set, &ifd, detail, need, NULL, &dev))
			continue;
		if (device_number(detail->DevicePath) == number)
			out = usb_id_above(dev.DevInst);
	}
	SetupDiDestroyDeviceInfoList(set);
	return out;
}

std::vector<HostDrive> host_pass_drives(void)
{
	std::vector<HostDrive> list;
	for (char c = 'C'; c <= 'Z'; c++) {
		char root[4] = {c, ':', '\\', 0};
		if (GetDriveTypeA(root) != DRIVE_CDROM)
			continue;
		char path[8] = {'\\', '\\', '.', '\\', c, ':', 0};
		long number = device_number(path);
		list.push_back({std::string(1, c), std::string(root, 2), number >= 0 ? usb_id_of_cdrom(number) : ""});
	}
	return list;
}
