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
SecCodeSigner calls (copy, sign, rename), then `dlopen`. The packs are written into the app's own bundle, `Droidmony.app/Frameworks/packN.framework/packN`,
the place guest frameworks normally load from. Fallbacks, in order, shown by the install screen with the reason:

1. In-process signing fails (no certificate: LiveContainer set up without JIT-less mode, a .p12 SecPKCS12Import cannot read): "Open
   LiveContainer -> Droidmony -> settings -> Force Sign, then start Droidmony again" (LiveContainer signs every Mach-O in the bundle,
   which now includes the packs).
2. JIT: when the process is being debugged (`csops` says `CS_DEBUGGED`: StikDebug/SideStore "Enable JIT" for LiveContainer), signing is
   skipped and the unsigned packs are `dlopen`ed (LiveContainer's JIT mode runs unsigned guests the same way). On devices with TXM
   (iOS 26 on A15 and newer, so the iPhone 16) LiveContainer's own JIT script is needed for that; the in-process signature is tried first
   anyway, so JIT only matters when there is no certificate.

## What the IPA carries (~30-60 MB)

- Harbor (app + kernel), as now.
- The converter (`convert/native/`, C++): ELF -> Harbor image (`image.py`), x18 rewrite for ArkCompiler's `stub.an` (`x18.py`), packs as Mach-O
  dylibs (`pack.py dylib`), libraries inside .hap/.hsp (`pack.py inside`), dedupe, index/data.bin/files (`pack_hmos.py`).
- The firmware fetcher (`firmware/fetch.c`, from `fetch.py`) and image unpacker (`firmware/image.cc`, already C++), layout (`layout.py` -> C++).
- `install/`: what we build ourselves, made on the build Mac: the drivers (`drivers/build.sh`: display composer, allocator, GLES/EGL, audio,
  Wi-Fi, RIL) and the software security chip (`chip/build.sh`), as aarch64-linux ELFs in their HarmonyOS paths, Droidmony's overlay
  (`upstream/droidmony/overlay`), `firmware/droidmony.para`. No HUAWEI bytes: the repo and the IPA stay public-safe.

## First start: Install HarmonyOS

1. **Download** (`firmware/fetch.c`): HUAWEI's `update_full_base.zip` for the Pura 70 Pro+ 7.0.0.107 (7,050,120,690 bytes) over HTTPS ranges,
   16 x 2 MB parts at once (the CDN gives ~4 MB/s per connection), handed on in order to raw inflate; the wanted images (system, chip_prod,
   sys_prod, vendor, cust: 7.88 GB plain) are written sparse and checked against the SHA-256 in update.bin. The zip itself is never stored.
   Resumable per image (see Resume below); the ETag must stay the same.
2. **Unpack** each image (`image.cc`, EROFS lz4 / ext4) into `Library/Droidmony/stock`, then delete the image; the 4.7 GB language model
   (`/sys_prod/variant/region_comm/china/ai_model/llm`) and `/anco_hmos` are skipped as now.
3. **Lay out** (`layout.py` port) + our `install/` files (drivers, chip, overlay, para).
4. **Convert** every ARM64 ELF (also inside .hap/.hsp) into packs of at most 240 MB (`Frameworks/packN.framework`), `data.bin`, `index`;
   plain files are **moved** (not copied) from `stock/` into `system/files/`.
5. **Sign** the packs (above), write `system/.installed` with the firmware version and converter version.
6. Boot as now (`harbor_init(Library/Droidmony/system)`, programs from `HARBOR_FRAMEWORKS` = the bundle's Frameworks).

Copy Report works throughout: the install writes its steps, speeds, errors and free space into the same log ring the report reads.

### Resume
Simplest reliable form: each finished image is kept (checked). The deflate stream of update.bin cannot be entered in the middle without the
32 KB window, so an interrupted download restarts the stream at the beginning of update.bin, skipping (not writing) bytes of images already
present. Skipping still downloads them: the parts table is at update.bin's head and system (4 GB) comes first. Better (later): save the inflate
state (window + bit position) at each image boundary, which lets a resume start at the next image's zip offset.

## Sizes, disk, time (iPhone 16, measured proxies from the Linux test machine)

| step | disk in use (peak) | time estimate |
|---|---|---|
| download + write images | 7.9 GB images | 7.05 GB at 15-60 MB/s: 2-8 min (Wi-Fi) |
| unpack images (one at a time, image deleted after) | ~13 GB (tree 10.2 GB + largest image 4 GB at the start) | 1-2 min |
| convert | tree 10.2 GB + packs ~3 GB (plain files moved, not copied) | Python took 1794 s for 6,646 programs on 2 slow cores; C++ on 6 A18 cores: est. 1-4 min |
| sign 12-15 packs | +0 (copy-sign-rename one at a time, +240 MB) | seconds (SHA-256 of ~3 GB) |
| done | ~10.5 GB (packs ~3 GB + files ~7 GB + data.bin ~0.3 GB) | |

So the phone needs about **14 GB free** to install, about 10.5 GB stays. The install screen checks free space first and says how much is missing.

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
