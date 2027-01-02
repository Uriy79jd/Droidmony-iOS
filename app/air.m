/* Wi-Fi and the SIM for HarmonyOS (Droidmony's drivers/wifi and drivers/sim read what is written here, kernel: harbor_network). iOS tells an app
 * whether it is on Wi-Fi or a cellular network and which kind of network that is, but not the Wi-Fi's name (that needs an entitlement a sideloaded
 * app does not have) nor the card's numbers; HarmonyOS sees a network named "iPhone Wi-Fi", which is enough for it to go online through iOS.
 * security: Android's numbers (drivers/wifi hal.cc): 0 open. It was 3 until build 30, a company network that asks for a name and a password
 * nobody has; iOS is in the network already, so there is nothing to type. */
#import <CoreTelephony/CTTelephonyNetworkInfo.h>
#import <Foundation/Foundation.h>
#import <Network/Network.h>
#include "../kernel/harbor.h"

static nw_path_monitor_t monitor;
static CTTelephonyNetworkInfo *phone;

/* HarmonyOS' RadioTech: 1 GSM, 3 WCDMA, 6 LTE, 9 NR */
static int kind(NSString *t) {
    if (!t) return 0;
    if ([t isEqual:CTRadioAccessTechnologyNR] || [t isEqual:CTRadioAccessTechnologyNRNSA]) return 9;
    if ([t isEqual:CTRadioAccessTechnologyLTE]) return 6;
    if ([t isEqual:CTRadioAccessTechnologyEdge] || [t isEqual:CTRadioAccessTechnologyGPRS]) return 1;
    return 3;
}
static void cellular(bool on) {
    NSString *t = phone.serviceCurrentRadioAccessTechnology.allValues.firstObject;
    NSString *s = [NSString stringWithFormat:@"state=%d\nlevel=%d\ntype=%d\nroam=0\noperator=%@\n", t ? 1 : 0, t ? (on ? 4 : 3) : 0, kind(t), t ? @"iPhone" : @""];
    harbor_network("sim", s.UTF8String);
}
void air_ready(void) {
    phone = [CTTelephonyNetworkInfo new];
    monitor = nw_path_monitor_create();
    nw_path_monitor_set_queue(monitor, dispatch_get_global_queue(QOS_CLASS_UTILITY, 0));
    nw_path_monitor_set_update_handler(monitor, ^(nw_path_t path) {
        bool up = nw_path_get_status(path) == nw_path_status_satisfied;
        bool wifi = up && nw_path_uses_interface_type(path, nw_interface_type_wifi), cell = up && nw_path_uses_interface_type(path, nw_interface_type_cellular);
        harbor_network("wifi", wifi ? "ssid=iPhone Wi-Fi\nbssid=02:00:00:00:00:01\nrssi=-55\nfreq=5180\nspeed=433\nsecurity=0\nstandard=5\n" : "");
        cellular(cell);
    });
    nw_path_monitor_start(monitor);
}
