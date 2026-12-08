/*
 *  ether_vmnet_macosx.cpp - Ethernet through macOS vmnet.framework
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

/*
 *  vmnet gives the emulated Mac a real Ethernet segment, as QEMU's
 *  vmnet-shared/-host/-bridged network backends do:
 *    "vmnet" or "vmnet-shared"   NAT through macOS, with DHCP (and the host
 *                                can reach the Mac, other VMs on it too)
 *    "vmnet-host"                host-only network
 *    "vmnet-bridged:en0"         directly on the LAN of that interface
 *  Unlike slirp, everything Ethernet carries gets through: ICMP, incoming
 *  connections, AppleTalk.
 *
 *  vmnet needs root (or an entitlement only Apple hands out), so SheepShaver
 *  restarts itself through sudo when "ether" is a vmnet mode (see
 *  usb_elevate_macosx.mm).
 *
 *  vmnet delivers frames through a callback on a dispatch queue; they are
 *  passed on through a datagram socket pair, so the Ethernet reception thread
 *  in ether_unix.cpp waits for them like for any other device.
 */

#include <vmnet/vmnet.h>
#include <dispatch/dispatch.h>
#include <sys/socket.h>
#include <sys/uio.h>
#include <fcntl.h>
#include <unistd.h>
#include <string.h>
#include <stdio.h>
#include <errno.h>

#include "ether_vmnet_macosx.h"

static interface_ref iface = NULL;
static dispatch_queue_t queue = NULL;
static int sock[2] = { -1, -1 };			// [0]: read by ether_unix.cpp, [1]: written here
static uint64_t max_packet_size = 1514;

bool VmnetIsVmnetPref(const char *ether)
{
	return ether != NULL && strncmp(ether, "vmnet", 5) == 0;
}

static const char *status_string(vmnet_return_t r)
{
	switch (r) {
	case VMNET_SUCCESS: return "success";
	case VMNET_FAILURE: return "failure (SheepShaver must run as root for vmnet)";
	case VMNET_MEM_FAILURE: return "out of memory";
	case VMNET_INVALID_ARGUMENT: return "invalid argument";
	case VMNET_SETUP_INCOMPLETE: return "setup incomplete";
	case VMNET_INVALID_ACCESS: return "permission denied (SheepShaver must run as root for vmnet)";
	default: return "error";
	}
}

// Frames from vmnet: read them all and pass them on
static void receive_frames(void)
{
	enum { BATCH = 32 };
	static uint8_t *bufs[BATCH];
	if (bufs[0] == NULL)
		for (int i = 0; i < BATCH; i++)
			bufs[i] = new uint8_t[max_packet_size];
	for (;;) {
		struct iovec iov[BATCH];
		struct vmpktdesc pkts[BATCH];
		for (int i = 0; i < BATCH; i++) {
			iov[i].iov_base = bufs[i];
			iov[i].iov_len = max_packet_size;
			pkts[i].vm_pkt_size = max_packet_size;
			pkts[i].vm_pkt_iov = &iov[i];
			pkts[i].vm_pkt_iovcnt = 1;
			pkts[i].vm_flags = 0;
		}
		int count = BATCH;
		if (vmnet_read(iface, pkts, &count) != VMNET_SUCCESS || count <= 0)
			return;
		for (int i = 0; i < count; i++)
			send(sock[1], bufs[i], pkts[i].vm_pkt_size, 0);	// dropped if the Mac doesn't keep up
		if (count < BATCH)
			return;
	}
}

int VmnetOpen(const char *ether, const uint8_t mac[6], char *err, size_t err_size)
{
	// Mode
	uint64_t mode = VMNET_SHARED_MODE;
	const char *bridge = NULL;
	if (strcmp(ether, "vmnet") == 0 || strcmp(ether, "vmnet-shared") == 0)
		mode = VMNET_SHARED_MODE;
	else if (strcmp(ether, "vmnet-host") == 0)
		mode = VMNET_HOST_MODE;
	else if (strncmp(ether, "vmnet-bridged", 13) == 0) {
		mode = VMNET_BRIDGED_MODE;
		if (ether[13] == ':' && ether[14])
			bridge = ether + 14;
	} else {
		snprintf(err, err_size, "unknown vmnet mode \"%s\" (vmnet, vmnet-host or vmnet-bridged:<interface>)", ether);
		return -1;
	}

	xpc_object_t desc = xpc_dictionary_create(NULL, NULL, 0);
	xpc_dictionary_set_uint64(desc, vmnet_operation_mode_key, mode);
	if (mode == VMNET_BRIDGED_MODE) {
		// Without a name: the first interface vmnet can bridge to
		char first[64] = "";
		if (bridge == NULL) {
			xpc_object_t list = vmnet_copy_shared_interface_list();
			if (list && xpc_array_get_count(list) > 0)
				strlcpy(first, xpc_array_get_string(list, 0), sizeof(first));
			if (list)
				xpc_release(list);
			if (first[0] == 0) {
				snprintf(err, err_size, "no network interface to bridge to");
				xpc_release(desc);
				return -1;
			}
			bridge = first;
		}
		xpc_dictionary_set_string(desc, vmnet_shared_interface_name_key, bridge);
	}

	// Mac OS uses its own Ethernet address (stable, so DHCP leases stay)
	char mac_str[18];
	snprintf(mac_str, sizeof(mac_str), "%02x:%02x:%02x:%02x:%02x:%02x", mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
	xpc_dictionary_set_bool(desc, vmnet_allocate_mac_address_key, false);
	xpc_dictionary_set_string(desc, vmnet_mac_address_key, mac_str);

	// Frames from vmnet go through a datagram socket pair, one frame per datagram
	if (socketpair(AF_UNIX, SOCK_DGRAM, 0, sock) < 0) {
		snprintf(err, err_size, "socketpair: %s", strerror(errno));
		xpc_release(desc);
		return -1;
	}
	int size = 1 << 20;
	setsockopt(sock[1], SOL_SOCKET, SO_SNDBUF, &size, sizeof(size));
	setsockopt(sock[0], SOL_SOCKET, SO_RCVBUF, &size, sizeof(size));
	fcntl(sock[1], F_SETFL, fcntl(sock[1], F_GETFL) | O_NONBLOCK);

	queue = dispatch_queue_create("net.cebix.sheepshaver.vmnet", DISPATCH_QUEUE_SERIAL);
	dispatch_semaphore_t done = dispatch_semaphore_create(0);
	__block vmnet_return_t status = VMNET_FAILURE;
	__block uint64_t mtu_packet = 0;
	iface = vmnet_start_interface(desc, queue, ^(vmnet_return_t s, xpc_object_t params) {
		status = s;
		if (s == VMNET_SUCCESS && params)
			mtu_packet = xpc_dictionary_get_uint64(params, vmnet_max_packet_size_key);
		dispatch_semaphore_signal(done);
	});
	xpc_release(desc);
	if (iface == NULL || dispatch_semaphore_wait(done, dispatch_time(DISPATCH_TIME_NOW, 10 * NSEC_PER_SEC)) != 0 || status != VMNET_SUCCESS) {
		snprintf(err, err_size, "vmnet: %s", iface == NULL ? status_string(VMNET_FAILURE) : status_string(status));
		dispatch_release(done);
		iface = NULL;
		close(sock[0]);
		VmnetClose();
		return -1;
	}
	dispatch_release(done);
	if (mtu_packet >= 1514)
		max_packet_size = mtu_packet;

	vmnet_interface_set_event_callback(iface, VMNET_INTERFACE_PACKETS_AVAILABLE, queue, ^(interface_event_t event, xpc_object_t e) {
		receive_frames();
	});

	printf("vmnet: %s%s%s, Ethernet address %s\n", mode == VMNET_SHARED_MODE ? "shared" : mode == VMNET_HOST_MODE ? "host" : "bridged",
		bridge ? " to " : "", bridge ? bridge : "", mac_str);
	return sock[0];
}

bool VmnetSend(const uint8_t *frame, int len)
{
	if (iface == NULL)
		return false;
	struct iovec iov = { (void *)frame, (size_t)len };
	struct vmpktdesc pkt = { (size_t)len, &iov, 1, 0 };
	int count = 1;
	return vmnet_write(iface, &pkt, &count) == VMNET_SUCCESS && count == 1;
}

void VmnetClose(void)
{
	if (iface) {
		dispatch_semaphore_t done = dispatch_semaphore_create(0);
		vmnet_interface_set_event_callback(iface, VMNET_INTERFACE_PACKETS_AVAILABLE, NULL, NULL);
		if (vmnet_stop_interface(iface, queue, ^(vmnet_return_t s) { dispatch_semaphore_signal(done); }) == VMNET_SUCCESS)
			dispatch_semaphore_wait(done, dispatch_time(DISPATCH_TIME_NOW, 5 * NSEC_PER_SEC));
		dispatch_release(done);
		iface = NULL;
	}
	if (queue) {
		dispatch_release(queue);
		queue = NULL;
	}
	if (sock[1] >= 0)
		close(sock[1]);
	sock[1] = -1;
	sock[0] = -1;		// closed by the caller
}
