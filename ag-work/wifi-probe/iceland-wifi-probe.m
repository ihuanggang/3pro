// SPDX-License-Identifier: BSD-2-Clause-Patent
// OPD2513 WCN7860 Wi-Fi 2.4/5/6 GHz & BSD Interface Diagnostic CLI (privacy-preserving by default).
#import <CoreWLAN/CoreWLAN.h>
#import <Foundation/Foundation.h>
#include <arpa/inet.h>
#include <ifaddrs.h>
#include <net/if.h>
#include <netinet/in.h>
#include <stdio.h>
#include <string.h>

#include "WifiProbePolicy.h"

static void printBsdInterface(const char *ifname) {
    struct ifaddrs *list = NULL;
    if (getifaddrs(&list) != 0 || !list) {
        printf("  bsd %s: getifaddrs failed\n", ifname);
        return;
    }
    bool found = false;
    unsigned flags = 0;
    char ip4[INET_ADDRSTRLEN] = "none";
    char ip6[INET6_ADDRSTRLEN] = "none";
    for (struct ifaddrs *p = list; p; p = p->ifa_next) {
        if (!p->ifa_name || strcmp(p->ifa_name, ifname) != 0) continue;
        found = true;
        flags = p->ifa_flags;
        if (!p->ifa_addr) continue;
        if (p->ifa_addr->sa_family == AF_INET) {
            inet_ntop(AF_INET, &((struct sockaddr_in *)p->ifa_addr)->sin_addr, ip4, sizeof(ip4));
        } else if (p->ifa_addr->sa_family == AF_INET6 && strcmp(ip6, "none") == 0) {
            inet_ntop(AF_INET6, &((struct sockaddr_in6 *)p->ifa_addr)->sin6_addr, ip6, sizeof(ip6));
        }
    }
    freeifaddrs(list);
    if (!found) {
        printf("  bsd %s: ABSENT\n", ifname);
        return;
    }
    printf("  bsd %s: up=%d running=%d ipv4=%s ipv6=%s\n",
           ifname, (flags & IFF_UP) ? 1 : 0, (flags & IFF_RUNNING) ? 1 : 0, ip4, ip6);
}

static int cmdStatus(const char *ifname) {
    printf("=== OPD2513 WCN7860 Wi-Fi Status ===\n");
    printBsdInterface(ifname);
    CWInterface *iface = [[CWWiFiClient sharedWiFiClient] interfaceWithName:@(ifname)];
    if (!iface) iface = [[CWWiFiClient sharedWiFiClient] interface];
    if (!iface) {
        printf("  corewlan: NO INTERFACE\n");
        return 1;
    }
    CWChannel *ch = iface.wlanChannel;
    const enum iceland_wifi_band band = iceland_wifi_band_from_cw(
        ch ? (int)ch.channelBand : 0, ch ? (int)ch.channelNumber : 0);
    const int rssi = (int)iface.rssiValue;
    printf("  corewlan iface=%s power=%d band=%s ch=%ld rssi=%ddBm(%s) noise=%ddBm tx_mbps=%.1f active_phy=%ld\n",
           (iface.interfaceName ?: @"?").UTF8String,
           iface.powerOn ? 1 : 0,
           iceland_wifi_band_name(band),
           (long)(ch ? ch.channelNumber : 0),
           rssi, iceland_wifi_rssi_tier(rssi),
           (int)iface.noiseMeasurement,
           iface.transmitRate,
           (long)iface.activePHYMode);
    return iface.powerOn ? 0 : 1;
}

static int cmdScan(const char *ifname) {
    printf("=== OPD2513 WCN7860 Wi-Fi Band Scan (privacy-safe counts only) ===\n");
    CWInterface *iface = [[CWWiFiClient sharedWiFiClient] interfaceWithName:@(ifname)];
    if (!iface) iface = [[CWWiFiClient sharedWiFiClient] interface];
    if (!iface) { printf("RESULT wifi-scan: FAIL (no interface)\n"); return 1; }
    NSError *err = nil;
    NSSet<CWNetwork *> *nets = [iface scanForNetworksWithName:nil error:&err];
    if (err || !nets) {
        printf("RESULT wifi-scan: FAIL (%s)\n", err ? err.localizedDescription.UTF8String : "null");
        return 1;
    }
    unsigned c2 = 0, c5 = 0, c6 = 0, cUnk = 0;
    for (CWNetwork *n in nets) {
        CWChannel *ch = n.wlanChannel;
        switch (iceland_wifi_band_from_cw(ch ? (int)ch.channelBand : 0, ch ? (int)ch.channelNumber : 0)) {
            case ICELAND_WIFI_BAND_2GHZ: ++c2; break;
            case ICELAND_WIFI_BAND_5GHZ: ++c5; break;
            case ICELAND_WIFI_BAND_6GHZ: ++c6; break;
            default: ++cUnk; break;
        }
    }
    printf("RESULT wifi-scan: total=%lu band_2g=%u band_5g=%u band_6g=%u other=%u\n",
           (unsigned long)nets.count, c2, c5, c6, cUnk);
    return nets.count > 0 ? 0 : 1;
}

int main(int argc, char **argv) {
    @autoreleasepool {
        const char *cmd = (argc >= 2) ? argv[1] : "status";
        const char *ifname = (argc >= 3) ? argv[2] : "en0";
        if (strcmp(cmd, "status") == 0) return cmdStatus(ifname);
        if (strcmp(cmd, "scan") == 0) return cmdScan(ifname);
        fprintf(stderr, "usage: iceland-wifi-probe [status|scan] [IFNAME]\n");
        return 2;
    }
}
