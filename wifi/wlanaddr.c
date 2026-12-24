/*
 * SPDX-FileCopyrightText: The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */

/*
 * Set a network interface's address as soon as the interface exists. wlan0
 * only appears once the modem's Wi-Fi firmware is up.
 *
 * Usage: wlanaddr <interface> <address>
 */

#include <errno.h>
#include <linux/netlink.h>
#include <linux/rtnetlink.h>
#include <net/ethernet.h>
#include <net/if.h>
#include <net/if_arp.h>
#include <netinet/ether.h>
#include <stdio.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/socket.h>

int main(int argc, char** argv) {
    const struct ether_addr* address;
    struct sockaddr_nl changes = {.nl_family = AF_NETLINK, .nl_groups = RTMGRP_LINK};
    struct ifreq request = {0};
    char message[4096];
    int netlink, control;

    if (argc != 3 || strlen(argv[1]) >= IFNAMSIZ || !(address = ether_aton(argv[2]))) {
        fprintf(stderr, "usage: wlanaddr <interface> <address>\n");
        return 2;
    }

    /* Listen before looking, so that an interface added in between is seen */
    netlink = socket(AF_NETLINK, SOCK_RAW | SOCK_CLOEXEC, NETLINK_ROUTE);
    if (netlink < 0 || bind(netlink, (struct sockaddr*)&changes, sizeof(changes))) {
        perror("netlink");
        return 1;
    }
    /* Any change to any interface is a reason to look again */
    while (!if_nametoindex(argv[1])) {
        if (recv(netlink, message, sizeof(message), 0) < 0 && errno != ENOBUFS) {
            perror("netlink");
            return 1;
        }
    }

    strcpy(request.ifr_name, argv[1]);
    request.ifr_hwaddr.sa_family = ARPHRD_ETHER;
    memcpy(request.ifr_hwaddr.sa_data, address, ETH_ALEN);
    control = socket(AF_INET, SOCK_DGRAM | SOCK_CLOEXEC, 0);
    if (control < 0 || ioctl(control, SIOCSIFHWADDR, &request)) {
        perror(argv[1]);
        return 1;
    }
    return 0;
}
