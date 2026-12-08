/*
 *  usb_list.h - Host USB devices for the settings editor (macOS)
 */

#ifndef USB_LIST_H
#define USB_LIST_H

#include <string>
#include <vector>

struct UsbHostDevice {
	std::string id;			// VVVV:PPPP
	std::string name;
	std::string reason;		// why it can't be passed through, empty if it can
};

// What is plugged in now
extern std::vector<UsbHostDevice> usb_host_devices(void);

#endif
