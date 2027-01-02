/* app/install.mm: HarmonyOS downloaded from HUAWEI and installed on the phone after the app (docs/on-device-install.md). */
#import <Foundation/Foundation.h>
#ifdef __cplusplus
extern "C" {
#endif
/* The app's own folder (Droidmony.app): found from where this program was loaded, so it is right also under LiveContainer, where the
 * process belongs to LiveContainer; NSBundle.mainBundle is only used when that fails. */
NSString *droidmony_bundle_path(void);
NSString *droidmony_host(void);                      /* "on its own" or "inside LiveContainer (...)", for the report */
/* Whether the app that really runs (LiveContainer itself, under LiveContainer) says in its Info.plist why it uses something: iOS ends a
 * process that uses the camera, microphone or Bluetooth without saying why in *its own* Info.plist. */
bool droidmony_host_says(NSString *key);
NSString *droidmony_system_folder(void);            /* Library/Application Support/Droidmony/system: index, data.bin, files/ */
bool droidmony_is_installed(void);
NSString *droidmony_install_note(void);              /* why droidmony_is_installed() decided to install again, once, or nil */
/* Runs on the calling thread (not the main one) for many minutes; progress may come from any thread. share is 0..1 or -1.
 * A progress call with the title "log" is a line for the log only (memory per stage). */
bool droidmony_install(void (^progress)(NSString *title, double share, NSString *detail), NSString **why);
/* Before harbor_init: the folder the packs load from (signed now if they need it), or nil and why. */
NSString *droidmony_ready_programs(void (^say)(NSString *), NSString **why);
bool droidmony_jit(void);              // is the app debugged (JIT)?
NSString *droidmony_install_status(void);            /* how the install stands, for the report and the screen (any thread) */
void droidmony_set_install_state(NSString *s);
#ifdef __cplusplus
}
#endif
