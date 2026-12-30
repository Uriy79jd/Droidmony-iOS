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

Not verified: with the larger test tree of this run (system/app/SceneBoard, fonts, resources and more vendor/chip_prod data; sys_prod left out),
HarmonyOS' init takes a fault of its own right after the INIT_PRE_PARAM_LOAD hooks (just after it reads /proc/cmdline); its crash handler runs and
the boot detector reboots ("bootfail ... panic"), again and again. The kernel of bf8ddf6 does the same with this tree, so the cause is in the tree,
not in the new kernel code; the smaller test tree of 2026-12-29 booted. render_service was never reached and no frame was drawn.
Next: find what init reads there that the smaller tree did not have (HARBOR_WATCH=init shows its calls).
Also tried: SELinux announced as present (selinuxfs, SELINUX_MAGIC, Droidmony's "access" answers): the parameter service then refused
parameters ("Forbid to read parameter"); taken out again.
