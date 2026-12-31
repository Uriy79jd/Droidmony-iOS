# First boot of HarmonyOS 7 on Harbor's kernel (Linux ARM64, 2026-12-29)

What was run: the Pura 70 Pro+ firmware 7.0.0.107 SP8, fetched and unpacked by `firmware/`, laid over by `firmware/layout.py`, rewrapped by
`convert/pack_hmos.py --linux`, and started by `test/run.c` (`tools/linux-boot.sh`) for 75 s on a Linux ARM64 machine with 2 cores. To save
room the test tree left out `system/app`, `system/resource`, `system/fonts`, `sys_prod` and the camera/graphics/audio data of vendor and
chip_prod, so no app could start; the iPhone build carries everything.

## What works
* All of HarmonyOS 7's ARM64 programs and libraries but three are rewrapped (6,427 of 6,430 in the test tree, 84 s on 2 cores).
* HUAWEI's dynamic linker, jemalloc and CFI shadow work after three kernel changes (below). `toybox uname -a` prints
  `Linux localhost 6.6.101 #1 SMP PREEMPT aarch64 Toybox`.
* HarmonyOS' own init reads Droidmony's command line (`ohos.boot.hardware=msh`, serial number, model), loads every parameter file, imports
  `vendor/etc/init.msh.cfg`, and starts its services: after 75 s, **64 HarmonyOS processes run** — samgr, accesstoken, param_watcher,
  storage_daemon/manager, huks, audio_server, multimodalinput, telephony, netmanager, netsysnative, powermgr, wallpaper, theme, time,
  camera_service, media_service, bootanimation, appspawn, softbus, distributeddata, security_guard and others.
* Milestones reached: `bootevent.samgr.ready`, `param_watcher.started`, `netmanager.ready`, `concurrentTaskService.ready`, `appspawn.started`.

## What fails (in order of importance)
1. **render_service** ends by signal 11 in its RSUniRenderThread (a null pointer handed to the C library from `librender_service_base`)
   and is started again and again. It has no display composer/allocator: Droidmony's `drivers/display` and `drivers/allocator` (HDI
   drivers talking `protocol/disp.h`) are the next work, answered by Harbor's Metal screen. `bootevent.renderservice.ready=false`.
2. **hilogd** ends by signal 7 (BUS_ADRERR) in an FFRT thread; every program then logs to the console ("HiLogBase: Can't connect to server").
3. hdf_devhost hosts of init.msh.cfg (audio, sensor, camera) end: their drivers (Droidmony's) are not built for this yet.
4. Calls the kernel does not have: `ptrace` (117, by processdump, the crash dumper) and `bpf` (280, by netsysnative).
5. SAMGR refuses some system abilities ("selinux permission denied"): the SELinux answers of Droidmony's `runtime/dev.cc` are still to be
   brought over.

## Kernel changes this needed
* `AT_PAGESZ` is 4096: HUAWEI's jemalloc stops with "Unsupported system page size" when told of 16 KiB pages (`kernel/proc.c`).
* `mremap` onto 4 KiB-aligned places inside memory already held: how the C library fills its CFI shadow (`kernel/mem.c`).
* The highest address on 48-bit Linux hosts (`kernel/port_linux.c`; test only).
* HarmonyOS' own C library already has a 1 MB default stack: `convert/pack.py` accepts it.

## 2026-12-30: the screen's drivers, and a regression to find first

Added: kernel/msh.c answers Droidmony's display protocol (composer and allocator in drivers/, built by drivers/build.sh with zig and laid into
vendor/ by firmware/prepare.sh); render_service is set to OpenGL ES (persist.sys.graphic.GpuApitype=0) through Harbor's gpu/ driver, on Linux
through Mesa (kernel/gpu_linux.c, GL=... in tools/linux-boot.sh). ptrace and bpf answer EPERM.

### The "init crash" after /proc/cmdline (solved 2026-12-30)
It was not the firmware. The larger test tree was laid out on the sandbox's JuiceFS, and its root folder (WORK/root) with it: JuiceFS keeps no
extended attributes, and Harbor's kernel keeps every owner, mode and SELinux label of the root in `user.harbor`. Every chmod failed
(EOPNOTSUPP), init's parameter service could not make `/dev/unix/socket/paramservice` public ("Failed to chmod ... err 95", "[startup_failed]
Init param service failed"), and init rebooted at once; the kernel of bf8ddf6 did the same, which made the tree look guilty. The smaller tree of
2026-12-29 had its root on a filesystem with attributes. `tools/linux-boot.sh` now checks for them (ROOT= or a folder in /tmp).
Linux also refuses `user.*` attributes on sockets and fifos (EPERM): chmod of a socket is now taken as done (`kernel/vfs.c`).

### What came next, in the order it stopped the boot
1. **hdf_devmgr ended 4 times, init panicked** ("critical service crashed hdf_devmgr"): samgr refused its system ability 5100 ("AddSystemAbilityInner
   selinux permission denied, callSid:" empty). HarmonyOS asks SELinux, as Droidmony answers it: on, and nothing refused. Now in the kernel:
   selinuxfs answers (`/sys/fs/selinux/*`, every access question yes), each process's context (`/proc/<pid>/attr/current`, set by init through
   `attr/exec` before a service starts, kept across exec), `SO_PEERSEC` for the parameter service, binder's security context for the objects that
   ask for it (`FLAT_BINDER_FLAG_TXN_SECURITY_CTX`, `BR_TRANSACTION_SEC_CTX`, samgr), and `security.selinux` on HUAWEI's own files.
2. **foundation ended 4 times (signal 9), init panicked**: init kills foundation whenever render_service ends, and render_service ended by signal
   11 in `HgmRenderContext::NotifyRpHgmFrameRate` with a null context: `RSMainThread::Init` returns early when the render engine has no
   `Drawing::GPUContext`. Skia made none because the Linux GPU path claimed Mesa's OpenGL ES 3.2 and all of its extensions (KHR_debug,
   tessellation ...), for which Skia looks for functions Harbor's driver does not have. The Linux path now answers what the iPhone answers
   (`gpu_apple.m`): OpenGL ES 3.0, GLSL ES 3.00, a short list of extensions, also through `glGetStringi`.
3. HarmonyOS 7 sends most log lines as numbers of format strings; `persist.sys.hilog.binary.on = false` (firmware/droidmony.para) asks for text,
   and `HARBOR_VERBOSE=1` shows what reaches hilogd with the sender (HarmonyOS 7's 32-byte header is read too).

### Where it stands (sandbox, 150 s, test tree with system/app/SceneBoard, fonts, resources, sys_prod/etc; no sys_prod apps or variant)
No reboot. 88 processes run after 150 s. Of the 19 boot events init waits for, 14 arrive: samgr, param_watcher, hdf_devmgr, appspawn,
concurrentTaskService, netmanager, netsysnative, powermgr, avsessionservice, renderservice, bootanimation.started/finished, bms.main.bundles,
appfwk; also composer_host and bootanimation.ready. Missing: account, huksService, wms, launcher, lockscreen. render_service runs and the
display driver shows frames (2 frames of 1080x2340, black: nothing visible drawn yet). Still ending: rgm_engine (the Android container's,
signal 11 in /system/bin/sh), several short-lived children killed by init (signal 9).

## 2026-12-31: build 15, apps' data folders (the phone's black screen of builds 12-14)
On the phone every app appspawn started (ohos.sceneboard 2513 times in one run, settingsdata, location, ...) wrote 0x0D000008 to appspawn's
pipe and ended ~50-120 ms after the fork. 0x0D000008 is APPSPAWN_SANDBOX_MOUNT_FAIL (startup_appspawn util/include/appspawn_utils.h:
APPSPAWN_SYSTEM_ERROR 0xD000000 + 8). Its calls: /data/app/el2/USER/log/BUNDLE not there, the bind of it ENOENT, /data/app/el1/USER/database/BUNDLE
not there (that one is "check-action-status": "true" in /system/etc/sandbox/appdata-sandbox.json, as el1 base), give up. The bundle manager
makes these folders (installd CreateBundleDataDir) at install and when a user is added; on a Linux reboot it makes missing ones again, on the
phone it did not (its first starts, builds 8-11, were ended by iOS while it installed the system's apps).
Reproduced on Linux (16 KiB pages, no JIT, HARBOR_COPY_WHOLE=1): the folders of four bundles kept away during the boot (work/fw/deleter.sh)
give the phone's calls exactly, 0x0D000008, 73-118 ms lives. kernel/vfs.c now makes a bundle's folders when a fresh copy of appspawn looks for
one that is not there (el1..el5 x base/database, el2 log, only where /data/app/elN/USER/KIND is there), owned by the app once it takes its uid.
They show in the report's "not there" list ("app folder the bundle manager had not made"). Linux tests: HARBOR_PICTURES=DIR (screen every 5 s)
and HARBOR_WINDOW_PICTURES=DIR (what programs drew into windows). The screen on Linux is still black: render_service puts 2-3 pictures on it
in a whole boot, all black, and SceneBoard's window pictures are empty - the next thing to find.
