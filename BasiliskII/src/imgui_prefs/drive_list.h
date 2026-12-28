/*
 *  drive_list.h - Host CD/DVD drives for the settings editor
 */

#ifndef DRIVE_LIST_H
#define DRIVE_LIST_H

#include <string>
#include <vector>

struct HostDrive {
	std::string spec;		// "scsipass" value: product name (macOS) or drive letter (Windows)
	std::string name;		// shown in the list
	std::string usb_id;		// VVVV:PPPP of the USB device it is on, empty if none
};

// CD/DVD drives that can be passed through to the emulated SCSI bus
extern std::vector<HostDrive> host_pass_drives(void);

#endif
