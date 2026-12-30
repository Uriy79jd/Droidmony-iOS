/* app/install.mm: HarmonyOS downloaded from HUAWEI and installed on the phone after the app (docs/on-device-install.md). */
#import <Foundation/Foundation.h>
#ifdef __cplusplus
extern "C" {
#endif
NSString *droidmony_system_folder(void);            /* Library/Application Support/Droidmony/system: index, data.bin, files/ */
bool droidmony_is_installed(void);
/* Runs on the calling thread (not the main one) for many minutes; progress may come from any thread. share is 0..1 or -1. */
bool droidmony_install(void (^progress)(NSString *title, double share, NSString *detail), NSString **why);
/* Before harbor_init: the folder the packs load from (signed now if they need it), or nil and why. */
NSString *droidmony_ready_programs(void (^say)(NSString *), NSString **why);
extern NSString *droidmony_install_state;           /* for the report */
#ifdef __cplusplus
}
#endif
