# Droidmony for iPhone

HUAWEI's own HarmonyOS 7 (the firmware of the Pura 70 Pro+) inside an ordinary, unsigned iPhone app for sideloading. A port of
[Droidmony](https://github.com/NarYuki/Droidmony) (HarmonyOS as an Android app) onto [Harbor](https://github.com/Uriy79jd/Harbor-)'s
kernel stand-in for iOS. **Private: the IPA contains HUAWEI firmware, which may not be redistributed.**

## How it works

iOS gives an app one process, no `fork`/`exec`, no seccomp, and runs only code that was signed into the app. So everything happens at build time:

1. `firmware/fetch.py` fetches the update package from HUAWEI's server as Droidmony's `Firmware.kt` does (only HUAWEI's hosts, many range
   requests side by side, every image checked against the SHA-256 in the package) and streams out the images `system`, `vendor`,
   `chip_prod`, `sys_prod`, `cust`. The package itself is never written to disk.
2. `firmware/image.cc` (Droidmony's `native/image.cc`) takes the files out of the EROFS/ext4 images without mounting them.
3. `firmware/layout.py` lays Droidmony's overlay over them: the machine "msh" (`vendor/etc/init.msh.cfg`, the real machine's driver services
   set aside), masked services, the kernel command line a HUAWEI boot loader gives (`devmodel`, `certifiedModel`, `vendorcountry`, `oemSn`,
   `ohos.boot.sn`, see Droidmony's `Identity.cmdline`) and `/proc/dsmm/dsl`.
4. `convert/pack_hmos.py` rewraps every ARM64 program and library, also those inside app packages, with Harbor's `convert/image.py`
   (elf2dylib): the machine code stays HUAWEI's, system calls and uses of the thread register become jumps into the kernel stand-in, and the
   code goes into a few large frameworks that are signed with the app.
5. `app/` is the iPhone app; `kernel/` is Harbor's kernel stand-in (processes as threads, binder, epoll, futexes, /proc, devices, a Metal
   screen, touch as Linux input events), which starts HarmonyOS' own `init`.

`codemagic.yaml` does all of it on a Mac mini M2 and leaves `Droidmony.ipa` (firmware inside) as the build's artifact.

## Copy Report

A **Copy Report** button is on the start screen, comes back when HarmonyOS has shown nothing for a while, and is the first entry of the
menu that holding three fingers on the screen opens (shaking the phone opens the settings). The report is plain text under 1 MB: build number,
iOS version and device model, boot progress (services started, the last one, `bootevent` milestones), crashed services with their signal,
system calls the kernel does not have, the GPU's state, memory, programs that could not be rewrapped, and the end of init's and the kernel's log.

## State (2026-12-29)

Checked on the real firmware (7.0.0.107 SP8) on a Linux ARM64 machine: the package's tables and images are read and verified; 5,542 of the 5,548
programs and libraries of the system partition and all 1,102 ARM64 ones of vendor and chip_prod are rewrapped. Left as plain files: two eBPF
objects, ArkCompiler's ahead-of-time code (`*.an`, which cannot run on iOS) and `libqoe_wifi.so`.

On a Linux ARM64 machine, Harbor's kernel boots HarmonyOS 7's own init with this tree: 64 HarmonyOS processes run after 75 s (samgr,
appspawn, audio, telephony, input, wallpaper, bootanimation and more); render_service crashes for want of a display driver
(`docs/linux-boot-test.md`, `tools/linux-boot.sh`). 2026-12-30, with SceneBoard, fonts and resources in the tree: no reboot, 88
processes, 14 of init's 19 boot events, render_service up and the display driver showing (black) frames. Not tried on an iPhone yet.

Not there yet, in the order they are needed for the first screen:

- **Display, allocator and input drivers for HarmonyOS 7.** Droidmony's `drivers/display`, `drivers/allocator` talk to its Android side
  through `protocol/`; Harbor's kernel has to answer that protocol (`/dev/msh/*`) with its Metal screen. Until then render_service has no
  composer and nothing is drawn.
- **Vulkan.** HarmonyOS draws with Vulkan. The plan: MoltenVK as the driver behind Droidmony's `drivers/vulkan/icd.cc` front (blur with
  descriptor set 5/3, order of overlapping triangles, blit width fix, Impeller's double wait), zink over it for GLES. Not built yet.
- Sound (AVAudioEngine/AudioUnit behind Droidmony's `protocol/pcm.h`), camera (AVFoundation), video (VideoToolbox), Wi-Fi and SIM stand-ins,
  the software security chip (`chip/`): sources are in `upstream/droidmony/`, not ported yet.

## Folders

| Folder | What |
|---|---|
| `firmware/` | fetch, image reader, overlay, settings for the iPhone |
| `convert/` | elf2dylib (`image.py`, `x18.py`), packing (`pack.py` for OpenHarmony, `pack_hmos.py` for HarmonyOS 7) |
| `kernel/` | Harbor's kernel stand-in |
| `app/` | the iPhone app |
| `upstream/droidmony/` | Droidmony at commit 5f2040af, unchanged, AGPL-3.0 |
| `gpu/`, `system/`, `addons/`, `apps/`, `ui/`, `test/` | from Harbor; for OpenHarmony 7.0, not used for the HarmonyOS build |

## Licence

AGPL-3.0 (`LICENSE`). Other people's work: `THIRD_PARTY.md`.
