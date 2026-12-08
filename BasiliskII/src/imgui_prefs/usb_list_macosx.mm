/*
 *  usb_list_macosx.mm - Host USB devices for the settings editor (macOS)
 *
 *  As in SheepShaver's Cocoa settings (MacOSX/Launcher/VMSettingsController.mm):
 *  devices are listed from ioreg, without opening them. The emulator takes a
 *  device from macOS only when it runs as root, and as root it can take
 *  anything, so devices that must stay with the host get a reason they can't
 *  be chosen: keyboards and mice, devices holding a mounted volume that is
 *  not optical media, and devices made only of HID interfaces. Hubs are left
 *  out.
 *
 *  This program is free software; you can redistribute it and/or modify
 *  it under the terms of the GNU General Public License as published by
 *  the Free Software Foundation; either version 2 of the License, or
 *  (at your option) any later version.
 */

#import <Foundation/Foundation.h>

#include "usb_list.h"

static NSData *run_tool(NSString *path, NSArray *args)
{
	NSTask *task = [[NSTask alloc] init];
	NSPipe *pipe = [NSPipe pipe];
	[task setLaunchPath:path];
	[task setArguments:args];
	[task setStandardOutput:pipe];
	[task setStandardError:[NSFileHandle fileHandleWithNullDevice]];
	@try {
		[task launch];
	} @catch (NSException *e) {
		return nil;
	}
	NSData *data = [[pipe fileHandleForReading] readDataToEndOfFile];
	[task waitUntilExit];
	return [task terminationStatus] == 0 ? data : nil;
}

static BOOL is_hid_input(NSDictionary *node)
{
	// Generic Desktop pointer, mouse, keyboard, keypad
	static const int usages[] = {1, 2, 6, 7};
	NSNumber *cls = [node objectForKey:@"bInterfaceClass"];
	NSNumber *proto = [node objectForKey:@"bInterfaceProtocol"];
	if (cls && [cls intValue] == 3 && proto && ([proto intValue] == 1 || [proto intValue] == 2))
		return YES;
	NSMutableArray *pairs = [NSMutableArray array];
	if ([node objectForKey:@"PrimaryUsagePage"] && [node objectForKey:@"PrimaryUsage"])
		[pairs addObject:@[[node objectForKey:@"PrimaryUsagePage"], [node objectForKey:@"PrimaryUsage"]]];
	id list = [node objectForKey:@"DeviceUsagePairs"];
	if ([list isKindOfClass:[NSArray class]])
		for (id p in list)
			if ([p isKindOfClass:[NSDictionary class]] && [p objectForKey:@"DeviceUsagePage"] && [p objectForKey:@"DeviceUsage"])
				[pairs addObject:@[[p objectForKey:@"DeviceUsagePage"], [p objectForKey:@"DeviceUsage"]]];
	for (NSArray *p in pairs) {
		if (![p[0] isKindOfClass:[NSNumber class]] || ![p[1] isKindOfClass:[NSNumber class]] || [p[0] intValue] != 1)
			continue;
		for (int i = 0; i < 4; i++)
			if ([p[1] intValue] == usages[i])
				return YES;
	}
	return NO;
}

// Walk ioreg's service plane: each device with its interfaces and the disks below it
static void walk(id node, NSMutableDictionary *dev, BOOL optical, NSMutableDictionary *found, NSMutableArray *order)
{
	if (![node isKindOfClass:[NSDictionary class]])
		return;
	NSString *cls = [node objectForKey:@"IOObjectClass"];
	NSNumber *vid = [node objectForKey:@"idVendor"], *pid = [node objectForKey:@"idProduct"];
	if ([cls isEqual:@"IOUSBHostDevice"] && [vid isKindOfClass:[NSNumber class]] && [pid isKindOfClass:[NSNumber class]]) {
		NSNumber *dev_class = [node objectForKey:@"bDeviceClass"];
		if (dev_class && [dev_class intValue] == 9)
			dev = nil;		// a hub: its devices are handled on their own
		else {
			NSNumber *loc = [node objectForKey:@"locationID"];
			if (!loc)
				loc = @0;
			if ([found objectForKey:loc])
				return;
			NSString *name = [node objectForKey:@"USB Product Name"];
			if (![name isKindOfClass:[NSString class]])
				name = [node objectForKey:@"kUSBProductString"];
			if (![name isKindOfClass:[NSString class]])
				name = @"";
			dev = [@{
				@"id": [NSString stringWithFormat:@"%04x:%04x", [vid intValue] & 0xffff, [pid intValue] & 0xffff],
				@"name": [name stringByTrimmingCharactersInSet:[NSCharacterSet whitespaceCharacterSet]],
				@"ifaces": [NSMutableArray array],
				@"media": [NSMutableArray array],
			} mutableCopy];
			[found setObject:dev forKey:loc];
			[order addObject:loc];
		}
		optical = NO;
	} else if (dev) {
		NSNumber *if_class = [node objectForKey:@"bInterfaceClass"];
		if ([cls isEqual:@"IOUSBHostInterface"] && [if_class isKindOfClass:[NSNumber class]])
			[[dev objectForKey:@"ifaces"] addObject:if_class];
		if (is_hid_input(node))
			[dev setObject:@YES forKey:@"hidInput"];
		if ([cls isEqual:@"IOCDMedia"] || [cls isEqual:@"IODVDMedia"] || [cls isEqual:@"IOBDMedia"])
			optical = YES;
		NSString *bsd = [node objectForKey:@"BSD Name"];
		if ([bsd isKindOfClass:[NSString class]] && [node objectForKey:@"Whole"] && [node objectForKey:@"Content"])
			[[dev objectForKey:@"media"] addObject:@[bsd, @(optical)]];
	}
	id children = [node objectForKey:@"IORegistryEntryChildren"];
	if ([children isKindOfClass:[NSArray class]])
		for (id child in children)
			walk(child, dev, optical, found, order);
}

std::vector<UsbHostDevice> usb_host_devices(void)
{
	std::vector<UsbHostDevice> out;
	@autoreleasepool {
		NSData *tree = run_tool(@"/usr/sbin/ioreg", @[@"-a", @"-r", @"-c", @"IOUSBHostDevice", @"-l", @"-w0"]);
		if (tree == nil)
			return out;
		id roots = [NSPropertyListSerialization propertyListWithData:tree options:0 format:NULL error:NULL];
		NSMutableDictionary *found = [NSMutableDictionary dictionary];
		NSMutableArray *order = [NSMutableArray array];
		for (id root in ([roots isKindOfClass:[NSArray class]] ? roots : (roots ? @[roots] : @[])))
			walk(root, nil, NO, found, order);

		// Mounted /dev/ volumes
		NSMutableSet *mounted = [NSMutableSet set];
		NSData *mounts = run_tool(@"/sbin/mount", @[]);
		NSString *text = mounts ? [[NSString alloc] initWithData:mounts encoding:NSUTF8StringEncoding] : @"";
		for (NSString *line in [text componentsSeparatedByString:@"\n"])
			if ([line hasPrefix:@"/dev/"]) {
				NSRange sp = [line rangeOfString:@" "];
				if (sp.location != NSNotFound)
					[mounted addObject:[line substringWithRange:NSMakeRange(5, sp.location - 5)]];
			}

		for (NSNumber *loc in order) {
			NSDictionary *d = [found objectForKey:loc];
			BOOL mounted_disk = NO;
			for (NSArray *m in [d objectForKey:@"media"])
				if (![m[1] boolValue] && [mounted containsObject:m[0]])
					mounted_disk = YES;
			NSArray *ifaces = [d objectForKey:@"ifaces"];
			BOOL hid_only = [ifaces count] > 0;
			for (NSNumber *c in ifaces)
				if ([c intValue] != 3)
					hid_only = NO;
			UsbHostDevice dev;
			dev.id = [[d objectForKey:@"id"] UTF8String];
			dev.name = [[d objectForKey:@"name"] UTF8String];
			if ([[d objectForKey:@"hidInput"] boolValue])
				dev.reason = "keyboard or mouse";
			else if (mounted_disk)
				dev.reason = "mounted disk";
			else if (hid_only)
				dev.reason = "HID only";
			out.push_back(dev);
		}
	}
	return out;
}
