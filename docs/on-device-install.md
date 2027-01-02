# Installing HarmonyOS on the iPhone, after the app is installed

Status: design (2026-12-30). Replaces "firmware baked into the IPA" (Codemagic build of 2026-12-30: 7.16 GB IPA that LiveContainer could not install).

## Why the baked 7 GB IPA failed in LiveContainer ("Failed to map .../Unknown.app/(null): Bad file descriptor")

LiveContainer (github.com/LiveContainer/LiveContainer, read at 527ea7e, 2026-12-27) imports an IPA like this:

1. `LiveContainerSwiftUI/Utilities/unarchive.m` `extract()`: iOS's own libarchive (libarchive.tbd). Pass 1 reads every header to add up the
   sizes; pass 2 writes the files. In pass 2 any error worse than a warning (`r < ARCHIVE_WARN`) only `break`s the loop, and `extract()`
   **returns 0 (success) anyway**.
2. `LCAppListOperations.swift` `installIpaFile`: finds `Payload/*.app`, then `LCAppInfo(bundlePath:)`. `LCAppInfo.m initWithBundlePath:` reads
   `Info.plist` with `dictionaryWithContentsOfFile:`; when that fails it silently uses an **empty dictionary**, so `bundleIdentifier` is
   `@"Unknown"` and `CFBundleExecutable` is nil. The app is moved to `Documents/Applications/Unknown.app`.
3. `patchExecAndSignIfNeed` builds `execPath = appPath + "/" + nil` = `.../Unknown.app/(null)` and calls `LCParseMachO`
   (`LiveContainer/LCMachOUtils.m:242`), which does not check `open()`'s result: `open` fails, `fstat(-1)`, `mmap(fd = -1)` fails with
   **EBADF** -> "Failed to map .../Unknown.app/(null): Bad file descriptor".

So the message means: Info.plist and the executable were not in the unpacked bundle. Pass 1 got through every header of the 7.16 GB zip64
archive (otherwise the import stops with "not an IPA"), so zip64 and the entry count were read fine; pass 2 stopped part way and the error
was swallowed. The likely reason is space: the IPA (7.16 GB) sits in LiveContainer's Inbox/tmp while it unpacks to ~8.5 GB in tmp, and the
copy in Files is a third; on a phone with less than ~17 GB free the write fails (ENOSPC) part way. `zip -r` stores entries in directory
order, and `Info.plist`/`Harbor` were written into the bundle before `Frameworks/` and `system/` existed, so on APFS they could be anywhere in
the archive; whatever came after the failing entry, including possibly Info.plist, is simply missing. Whatever the exact error, the cure is
the same: a small IPA (this design), and Info.plist + executable first in the zip (`app/ipa.py`).

## How code gets signed under LiveContainer

Findings in LiveContainer's source:

- Signing is **not** ZSign any more. `LiveContainerSwiftUI/codesign/CodeSigner.m` (`SecuritySigner`) uses Security.framework's SPI:
  `SecCodeSignerCreate({kSecCodeSignerIdentity: <SecIdentity from the user's .p12>, kSecCodeSignerIdentifier: ...})`,
  `SecStaticCodeCreateWithPathAndAttributes`, `SecCodeSignerAddSignatureWithErrors`, on a copy that is then `rename`d over the original
  (a new inode, so the kernel drops its cached signature). It fixes `LC_CODE_SIGNATURE` sizes first and retries after adding Apple's WWDR G3
  intermediate on `errSecInternalComponent`.
- The certificate is LiveContainer's: `LCCertificateData` (PKCS#12 bytes) in the app group's user defaults
  (`[[NSUserDefaults alloc] initWithSuiteName:LCSharedUtils.appGroupID]`, `LCUtils.m certificateData`) and `LCCertificatePassword`
  (`LCSharedUtils.m certificatePassword`, the lcShared defaults).
- When LiveContainer signs a guest: at install (`installIpaFile` -> `patchExecAndSignIfNeed(forceSign: false)`), and before each launch
  (`LCAppModel.signApp(force: false)`) — but then only if `checkCodeSignature(main executable)` fails; new files in the bundle are not looked
  at. "Force Sign" in the app's settings (`signApp(force: true)`) signs every Mach-O in the bundle (`nestedMachOFiles`). Tweak folders are signed
  before each launch (`LCUtils.signTweaks`), and every dylib in them is loaded into the guest by TweakLoader.
- No URL scheme or API lets a guest ask LiveContainer to sign something.
- The guest runs **inside LiveContainer's process**, with its entitlements and app group. Its files (`Documents/Applications/<id>.app`) are
  writable by it.

Chosen path (most reliable, automatic): **Droidmony signs its own packs in-process, exactly as LiveContainer does**: read `LCCertificateData`
and `LCCertificatePassword` from LiveContainer's app-group defaults, `SecPKCS12Import` the identity, sign each `packN.dylib` with the same
SecCodeSigner calls (copy, sign, rename), then `dlopen`.

Where the packs live (build 9): the packs are kept beside the system's data, `Library/Application Support/Droidmony/system/packN.dylib`,
because LiveContainer replaces the whole app folder when an update is installed over it (`LCAppListOperations.swift`: `removeItem(outputFolder)`).
But they do not load from there: on the iPhone 16 (iOS 27.3, LC 3.8.18, build 8) every pack beside the data failed with "code signature
invalid in <UUID> ... (errno=1)", also after signing again (copy + sign + rename, a new inode, so not a cached verdict of the kernel; the UUID
in the message is only the Mach-O's LC_UUID). The same packs, moved into `Droidmony.app/Frameworks/packN.framework/packN` and signed there the
same way, loaded and HarmonyOS booted. Why the place matters was not found (same container, same certificate, same signer; LiveContainer's
own dyld hooks are not path-dependent). So each start (`droidmony_ready_programs`) makes sure every pack has a clone in Frameworks
(`copyfile(COPYFILE_CLONE)`: APFS shares the blocks, so it costs only the new signature), signed there; a `source` file beside it holds the
size and mtime of the pack beside the data, and a missing or stale copy is made again. After an app update that takes about a minute, with no
download. The kernel (`kernel/port_apple.c`) takes `HARBOR_FRAMEWORKS` first. JIT changes nothing here (since build 31).
Since build 10 each pack is **one file with two names**: `system/packN.dylib` and a hard link `Frameworks/packN.framework/packN` (same inode).
Build 9's clones did not share blocks after signing (the signer writes a new file: Ren's free storage fell from 7.0 GB to 2.6 GB) and each
update signed all packs again. Now: a pack missing from Frameworks (after an update) is linked there, the framework's `Info.plist` and
`_CodeSignature/CodeResources` are put back from `system/pack-bundles/` (kept from when it was signed), and it is signed only if it has no
signature or one for another Info.plist; a pack signed in Frameworks becomes a new inode (copy + sign + rename) and the name beside the data is
pointed at it after it loaded (`link` to `packN.dylib.link`, `rename` over). Build 9's existing copies (stamp `source` still matching) are checked
and then become the only file, which frees the duplicate. If a linked pack does not load, everything is signed again as separate files and
`system/pack-bundles/no-links` makes later starts copy as build 9 did; if `link()` is refused, likewise copies. Before a pack is loaded the first
time, every page is hashed as the kernel will (`check_signature_at`, CommonCrypto; page size, hash type, code limit read from the CodeDirectory)
and compared with the signature; a pack that differs is signed again, and refused with a message if it still differs (iOS kills the process the
moment a page that differs from its hash is read: "Namespace CODESIGNING, Code 2, invalid page"). Checked files are listed in
`system/pack-bundles/checked` (inode, size, mtime). Each pack's load is logged with its address ranges and signature (kernel and app).
`test/sigcheck-test.sh` runs the page check on Linux against zig-signed Mach-O files.

Build 8 moved its packs into Frameworks only: build 9 clones them back beside the data when it finds them there (not after an update, which
removed them), and it also takes `packN.framework` folders or `packN.dylib` files put by hand (Files app) into the system folder or the app's
`Documents`. Build 7 wrote the packs into the app's own bundle, `Droidmony.app/Frameworks/packN.framework/packN`,
the place guest frameworks normally load from. Fallbacks, in order, shown by the install screen with the reason:

1. In-process signing fails (no certificate: LiveContainer set up without JIT-less mode, a .p12 SecPKCS12Import cannot read): "Open
   LiveContainer -> Droidmony -> settings -> Force Sign, then start Droidmony again" (LiveContainer signs every Mach-O in the bundle,
   which now includes the packs).
2. JIT: when the process is being debugged (`csops` says `CS_DEBUGGED`: StikDebug/SideStore "Enable JIT" for LiveContainer), the packs are
   signed and loaded just as without it, and the kernel keeps the iPhone's rules (only the packs' code runs; `HARBOR_JIT=1` lifts them).
   On devices with TXM (iOS 26 on A15 and newer, so the iPhone 16) pages run only where the debugger's own script has prepared them. Only
   where signing fails (no certificate) are the unsigned packs tried with JIT. The report's head says whether JIT is on.

## What the IPA carries (~30-60 MB)

- Harbor (app + kernel), as now.
- The converter (`convert/native/`, C++): ELF -> Harbor image (`image.py`), x18 rewrite for ArkCompiler's `stub.an` (`x18.py`), packs as Mach-O
  dylibs (`pack.py dylib`), libraries inside .hap/.hsp (`pack.py inside`), dedupe, index/data.bin/files (`pack_hmos.py`).
- The firmware fetcher (`firmware/fetch.c`, from `fetch.py`) and image unpacker (`firmware/image.cc`, already C++), layout (`layout.py` -> C++).
- `install/`: what we build ourselves, made on the build Mac: the drivers (`drivers/build.sh`: display composer, allocator, GLES/EGL, audio,
  Wi-Fi, RIL) and the software security chip (`chip/build.sh`), as aarch64-linux ELFs in their HarmonyOS paths, Droidmony's overlay
  (`upstream/droidmony/overlay`), `firmware/droidmony.para`. No HUAWEI bytes: the repo and the IPA stay public-safe.

## First start: Install HarmonyOS

1. **Download** (`firmware/fetch.cc`): HUAWEI's `update_full_base.zip` for the Pura 70 Pro+ 7.0.0.107 (7,050,120,690 bytes) over HTTPS ranges,
   16 x 2 MB parts at once, handed on in order to raw inflate; the wanted images (system, chip_prod, sys_prod, vendor, cust: 7.88 GB plain)
   are written sparse and checked against the SHA-256 in update.bin. The zip itself is never stored.
2. **Unpack each image as soon as it is whole and its sum is right** (`image.cc`, EROFS lz4 / ext4) into `Library/Droidmony/install/stock`,
   mark `unpacked-NAME`, then delete the image, while the download waits; the 4.7 GB language model
   (`/sys_prod/variant/region_comm/china/ai_model/llm`) and `/anco_hmos` are skipped.
3. **Lay out** (`layout.cc`) + our `install/` files (drivers, chip, overlay, para).
4. **Convert** every ARM64 ELF (also inside .hap/.hsp) into packs of at most 240 MB (`Frameworks/packN.framework`), `data.bin`, `index`;
   each program is deleted from `stock/` once it is in a pack, plain files are **moved** into `system/files/`.
5. **Sign** the packs (above), write `system/.installed`.
6. Boot as now (`harbor_init(Library/Droidmony/system)`, programs from `HARBOR_FRAMEWORKS` = the bundle's Frameworks).

On screen: the "Harbor" start animation (app/start.m) with the step, a progress bar and MB / speed / time left under it. Copy Report works
throughout: "HarmonyOS on this phone:" shows the stage, MB, speed and memory (now, most, still allowed); the log gets a line with memory at
every stage change and every 15 s. The app keeps the screen awake (`idleTimerDisabled`) and asks iOS for background time
(`beginBackgroundTask`) when it goes to the background during the install.

### Memory (build 6 was ended by iOS at 5.4 GB while downloading)
Cause: `range()` in app/install.mm ran NSURLSession requests on the download's std::threads, which have no autorelease pool that is ever
drained; every request's autoreleased task/response and its 2 MB of data lived until the thread ended, i.e. the whole download grew in
memory at download speed (~34 MB/s, 5.4 GB at 160 s). Fixed: each try in its own `@autoreleasepool`, no URL cache, the answer copied piece by
piece (`enumerateByteRangesUsingBlock`) into the caller's buffer; the progress callbacks also have their own pools.
Also bounded now: at most 20 parts of 2 MB wait in the download window (was 24); the converter no longer holds every library of every
.hap/.hsp in memory from its walk (they are noted and read again by the converting thread) and limits programs in flight by bytes
(~3x size each, budget 192 MB; a larger program goes alone); file copies go in 1 MB pieces. Expected peak: ~120 MB downloading (parts in
flight + NSURLSession's own buffers), tens of MB unpacking (two 64 KB windows, one 1 MB lz4 buffer, a folder at a time), converting up to
~200 MB, or about 3x the largest program when that is bigger. Measured on Linux with test/installer-test.sh: 50 MB peak RSS for the whole
install of the test package.

### Resume
Every 64 MB of update.bin written out, at the end of a deflate block, `images/resume` is written (after the open image is fsynced): the
place in the package (packed bytes taken, and the bits of the last byte), the place in update.bin, the 32 KB inflate window, the current
image and its running SHA-256 (zlib's zran method: `inflatePrime` + `inflateSetDictionary`). The next start reads update.bin's head (saved as
`images/head`), skips images already unpacked, unpacks any image that was whole but not yet unpacked, and asks the server only for bytes from
the resume point on (HTTP Range); the image's sum is still checked at its end. The ETag is kept in `install/etag`; a different one starts
over. Marks `unpacked-NAME`, `unpacked`, `laid-out`, `converting`, `converted` keep finished steps; a conversion cut off half way (it has
deleted packed programs) starts the whole install over. Tested on Linux (test/installer-test.sh, test/mkpackage.py: a small made-up package
with EROFS images, cut at 6 points and resumed, also from a resume point inside a byte (bits 6), results identical to an uncut run).

## Sizes, disk, time (iPhone 16; sizes measured on the real package on the Linux test machine)

| step | disk in use (peak) | time estimate |
|---|---|---|
| download + unpack each image at once | ~11.2 GB: tree so far 6.6 GB + sys_prod image 2.2 GB + its 2.4 GB tree | 7.05 GB at 15-60 MB/s: 2-8 min, plus unpacking 1-2 min |
| convert | ~10.5 GB (each program deleted once packed, plain files moved) | est. 1-4 min |
| sign 12-15 packs | +240 MB (copy-sign-rename one at a time) | seconds |
| done | ~10.5 GB (packs ~3 GB + files ~7 GB + data.bin ~0.3 GB) | |

The install screen asks for 11.8 GB + 0.5 GB minus what the install already holds (was 15 GB), and says how much is missing.

## Builds
GitHub Actions (`.github/workflows/ipa.yml`, by hand): macOS, newest Xcode; builds drivers and chip libs with zig, compiles the app with the
converter, zips with `app/ipa.py` (no zip64), publishes `Droidmony.ipa` on release `latest` (replaced each time).

## Starting as a LiveContainer guest (crash at launch of build 6b35585134603811b9e84025, 2026-12-30)

The 2.2 MB IPA (main 9881c36) took LiveContainer down the moment it was opened, before any screen. What LiveContainer does with a guest
(LiveContainer/LCBootstrap.m `invokeAppMain`, read at 527ea7e): it rewrites the guest's MH_EXECUTE into a dylib at install
(`LCMachOUtils.m LCPatchExecSlice`), and at launch, inside its own process, points HOME at the guest's container, replaces
`NSBundle.mainBundle`/`CFBundleGetMainBundle` with the guest's bundle (`overwriteMainNSBundle`), `_NSGetExecutablePath` with the guest's
program, rebinds `NSSetUncaughtExceptionHandler` to do nothing, `dlopen`s the guest and jumps to its `LC_MAIN` entry. The guest's
`UIApplicationMain` then runs in LiveContainer's process.

Most likely cause: **no UIScene life cycle**. Apps built with the iOS 27 SDK must adopt scenes or UIKit stops them at launch ("UIScene life
cycle is required", Apple TN3187 and UIKit docs). Ours was built with Xcode 27.2 and had no `UIApplicationSceneManifest`; LiveContainer
itself is built with Xcode 27.2 too (`.github/workflows/build.yml`), and LiveContainer only fakes the SDK version when "Spoof SDK Version" is on
(`Tweaks/Dyld.m`), so the check fires whichever program UIKit asks, against the guest's Info.plist (mainBundle is the guest's). That is a
crash inside `UIApplicationMain`, before `didFinishLaunching`, so nothing is ever drawn and the old "run before" crash screen (which needed
`state == 1`, set only after the first view) never showed.

Fixed (and made sure the next start always tells):
- `Info.plist` has a scene manifest and `main.m` a scene delegate (`DroidmonyScene`, also handed over in
  `application:configurationForConnectingSceneSession:`); a window without a scene is made after 5 s if none connects.
- `app/early.c`: from the first line of `main()`, stages ("main entered", "UIApplicationMain", "app delegate", "scene connected", "first view
  made", "screen shown", "starting") go to `Library/Application Support/early-stage`; SIGSEGV/SIGBUS/SIGILL/SIGTRAP/SIGABRT/SIGFPE/SIGSYS
  write signal, pc/lr as `Harbor+offset` and frame-pointer frames to `early-crash`; uncaught exceptions (objc's hook, which LiveContainer does
  not take away) write name, reason and stack. Harbor's own fault handler hands host crashes on to it. The next start shows "Droidmony
  stopped unexpectedly" with Copy Report when the run before never got its screen up, and every report has "This run's first steps" and
  "How the run before began and ended".
- Objective-C classes go by `Droidmony…` names at run time (`objc_runtime_name`): plain names (App, Screen, Image, Device, Context...) can be
  taken by something else in LiveContainer's process, and then `NSClassFromString`/UIKit find the other class.
- The app's folder comes from where its program was loaded (`dladdr`), not from `NSBundle.mainBundle`; usage descriptions (camera,
  Bluetooth) are checked in the real host's Info.plist (`+[NSUserDefaults lcMainBundle]`): as a LiveProcess (LiveContainer's multitasking
  extension) there is no camera/microphone/Bluetooth description, and iOS ends a process that uses them without one.
- No code runs at load time (the one constructor, in kernel/futex.c, was not needed: the locks start as zeros).
- Harbor's thread slots on iOS are pthread keys 507-510 in the thread's TSD (`tpidrro_el0`), which belong to the process, so being a
  dylib does not move them; only another holder of those keys would. `k_port_init` now says which in the report instead of one vague line,
  and the app shows it on its "can't start" screen. (The `tpidr_el0+16` layout is the Linux port's, kernel/port_linux.c.)

## Build 7 on the iPhone: installed, then no library loaded (16 KiB host pages, fixed in build 8)

Build 7 installed everything (741 s, peak 292 MB, 8217 of 8220 programs in 17 packs, signed in-process), then every shared library failed:
`no data at 0x10527e000+0x2000: Invalid argument`, `no memory at 0x105346000+0x2000 for 1`, musl "Error loading shared library", init 127.

Cause: HUAWEI's loader also maps parts of a library with **no fixed place at a file offset that is a multiple of 4 KiB only** (the section
headers near the end of the code, reaching into the data). `kernel/mem.c` place_program() copied the code part into a 16 KiB-aligned place
the kernel chose, but then mapped the data part from `data.bin` at `place + (code_size - offset)`, an address only 4/8 KiB-aligned. Linux
(4 KiB pages) accepts that, iOS (16 KiB) answers EINVAL. The converter was never the problem: its packs already put code and data on separate
16 KiB pages (code_size rounded to 16 KiB, data starting there, `data.bin` entries 16 KiB-aligned), so the packs of build 7 stay valid.

Fix: when the file offset is not a multiple of 16 KiB, the whole mapping is a private copy (anonymous memory, code bytes read from the pack,
data from `data.bin`, rest zero, then the asked protection). Such a mapping never holds code that runs.

Test without firmware: `test/pages16-test.sh` (libraries linked with `-z max-page-size=4096`, converted by convert/native, loaded by musl's
loader on Harbor's kernel, then every 4 KiB offset of a converted library mapped anywhere and at fixed places and compared with read()).
`kernel/host_pages.c` makes the Linux host act like the iPhone with `HARBOR_HOST_PAGE=16384`: every kernel mmap/mprotect/munmap/mremap
with a place or file offset that is not a whole 16 KiB page is refused (EINVAL, logged as `host pages: ... refused`, `HARBOR_HOST_PAGE_ABORT=1`
aborts), lengths are taken up to whole pages. The kernel of build 7 fails it with the phone's messages (11 "no data at", 6 "no memory at");
build 8's passes with 16 KiB and 4 KiB pages. Use `HARBOR_HOST_PAGE=16384` for every Linux boot test from now on.

Updating over build 7: LiveContainer's "replace" deletes the old app folder, and with it build 7's packs. Build 8 sees `.installed` without
packs, deletes the system folder and the install's work folder, and installs again from the start (download ~6.7 GB, ~12 min); the programs
cannot be rebuilt from what is left, because the install deletes each program once it is packed.

Still left plain (not runnable, three of 8220): `assembled_advanced_ets_abc.an` and `etsstdlib_bootabc.an` ("data below code": ARK
ahead-of-time files whose writable part starts inside the last 4 KiB of code) and `libqoe_wifi.so` ("IndexError: out of range"). Not looked
at further: none of them is needed to boot.

Whether ArkTS needs the two `.an` files (asked after build 29): going by OpenHarmony's public source of the runtime, no. When it opens
`x.abc` it looks for `x.an` beside it (`FileManager::TryLoadAnFileForLocation`, static_core/runtime/file_manager.cpp); one that is not there
or cannot be loaded is a line in the log, and the bytecode of `x.abc` runs without it, slower. HUAWEI's own build of it was not checked.

## The first boot on the iPhone (build 8, 2026-12-31) and what the report keeps since build 9

Build 8 installed HarmonyOS (552 s) and booted it on the iPhone 16: toybox, init, ~140 programs, bootevents param_watcher, samgr, hdf_devmgr,
appspawn, huksService, netmanager, avsessionservice, concurrentTaskService, renderservice, useriam, composer_host within 8.8 s. Then the log
stops mid-boot with no crash caught by any handler and the run's state still "running": iOS ended the process from outside (SIGKILL: memory
limit, watchdog, code signing, a guarded resource, closed from the app switcher). The next start did not boot because the app then showed
"Harbor stopped unexpectedly" and waited for "Start again". The missing libraries (libwms, libhdi_audio_primary/pnp_server,
libthermal_daemon_driver), sh's SIGSEGV at sh+0x30784 and SELinux's "Unknown class parameter_service" were the same on the Linux machine that
reached 19/19; pin_auth_host's exit 253 was not: layout.cc had not taken the bare hdf_devhost services out of resource_schedule_service.cfg as
layout.py does (hdf_devhost without arguments ends at once with HDF_ERR_INVALID_PARAM, -3).

Since build 9:
- the run before ending while HarmonyOS ran no longer stops the next start (only three such ends in a row, or one before the screen came up,
  do); "Report of the last run" stays on the start screen;
- every second the log file keeps a sign of life (memory used and still allowed, programs, threads of iOS); the report's "How the run before
  ended" shows the last 20 with a verdict (memory limit when less than 400 MB was left) and the run's last 40 log lines; below 1.2 GB left the
  log gets the list of programs with their memory; iOS's memory-pressure notices are logged;
- `app/metrics.m`: MetricKit's records of ends of the process (exception type, signal, termination reason, e.g. "Namespace CODESIGNING" or
  jetsam counts) go to `ios-diagnostics.txt` and the report ("What iOS recorded");
- exit() is written down as a stage;
- since build 10, for an address in such a record: `kernel/journal.c` writes every mapping the kernel makes for programs (code from a pack,
  data from data.bin, files, fork's saved copies with where they lie, unmaps) into `journal-N.bin` (a 24 MB ring in a shared file mapping,
  so it survives SIGKILL), and `k_port_images` the loaded images with their segments into `journal-N.txt`; the last three runs are kept
  (`journalSlot`). `app/metrics.m` looks the faulting address and the blamed thread's top frames up in the journals of earlier runs and
  prints what was there (which program, pack and offset, data.bin offset, saved copy of which region); the blamed thread's stack now comes
  first, with binary names (build 9's report showed only the main thread, idle in its run loop);
- the full report leaves out repeats (same line again, hilog's "Can't connect to server", jemalloc notes, the SELinux class message) and,
  when still over 1 MB, the middle of the log instead of its end.

## Build 11's end found, and build 12: no code that is not from a pack (2026-12-31)

Build 11's journal named the page iOS ended the app over (CODESIGNING, invalid page, ~7.8 s into every boot): netmanager (frames in
libnetmanager_enhanced_service/adapter from pack8) `dlopen`ed `/system/lib64/libqoe_wifi.so`, one of the three programs the converter had
left as plain files. The kernel mapped the plain file "r-x" (as r--, with the bytes copied in), netmanager jumped to +0x71dc of it, and
iOS ends the whole process for running a page no signature covers. So "not needed to boot" was wrong: whatever loads such a file ends
everything.

Build 12:
- **Safety net** (`kernel/mem.c`, `may_run`): without JIT (`k_port_new_code`, now set at start: a Mac, Linux, or `CS_DEBUGGED`;
  `HARBOR_NO_JIT=1` forces the iPhone's rules on Linux) memory asked for to run code is only given where the code comes from a pack: a
  program's code at an offset of whole host pages, not writable. Refused with EACCES, as Linux refuses it on a noexec mount: an r-x mmap
  of a plain file, of memory (anonymous or shared), of a memory file (memfd/ashmem: JITs), of a copy of a program's code (4 KiB-only offset,
  or writable), and mprotect(PROT_EXEC) of anything that is not a program's code from its pack (code copied into memory or read from a file,
  as ARK does with AOT files); mremap of code is refused (it would be a copy). Copies of a program's code are no longer listed as code.
  Each refusal is said once ("refused to run unconverted code: …") and listed in the report under "Refused to run (unconverted code, no
  JIT)". musl's loader then fails that `dlopen` ("Permission denied") and the program goes on without the library.
- **Converter 2** (`convert/native/image.cc`, `convert/image.py`, the same bytes): exception frames are walked only to their real end (the
  smallest of the end of their section, the end of the last frame the frame header's table names, the end of the code) and a record whose
  CIE lies before the first frame ends the walk: a library linked without crtend has no zero word after its frames, and what follows was
  read as frames (`IndexError: out of range`, reproduced by test/unconverted-test.sh with the converter of build 11). DWARF 4 CIEs are read.
  Data below code (ARK's .an files) is converted when no code shares a 4 KiB page with the data: the data moves above all the code as usual,
  the code keeps its place. Output for every program that converted before is byte for byte the same.
- **On the phone, once** (`hmos_repack_skipped`, called by `droidmony_ready_programs` before signing): when `system/converter` is older than
  2 (no file: build 11 or older), the programs convert-report.txt lists as plain files are converted from those files into one more pack
  (`pack17.dylib`), data.bin is appended to, their index lines become `P` lines, the report says what was converted; the 17 packs stay as they
  are (nothing is downloaded, nothing else is signed again; the new pack is linked into Frameworks and signed like the others). Programs
  that still do not convert stay plain files, and the kernel refuses to run them.
