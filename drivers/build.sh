#!/bin/bash
# HarmonyOS 7's own side of the iPhone's screen and GPU, built for HarmonyOS (aarch64, musl) and laid into the firmware tree before it is rewrapped:
#   drivers/build.sh STOCK
# - libdisplay_composer_vdi_impl.z.so, libdisplay_buffer_vdi_impl.z.so: Droidmony's display composer and allocator (drivers/*.cc), which talk to
#   the kernel's screen (kernel/msh.c) instead of the phone's
# - libEGL_impl.so, libGLESv{1,2,3}_impl.so: Harbor's graphics driver (gpu/), every OpenGL ES call goes to the iPhone's GPU (kernel/gpu_apple.m;
#   on the Linux test machine kernel/gpu_linux.c)
# Needs only Python's ziglang (pip install ziglang) and curl for the EGL headers. Nothing of HUAWEI's goes into what is built: the names of its
# libraries are enough for the linker.
set -euo pipefail
here=$(cd "$(dirname "$0")/.." && pwd); stock=$(cd "${1:?firmware tree}" && pwd)
o=${BUILD_DIR:-$(mktemp -d)}; mkdir -p "$o/stub" "$o/inc/EGL" "$o/inc/KHR" "$o/inc/GLES2" "$o/inc/GLES3"
zig="${PYTHON:-python3} -m ziglang"
T="-target aarch64-linux-musl -mcpu=generic -fPIC -O2 -ffixed-x18 -mno-outline-atomics -fno-stack-protector -fno-sanitize=all -U_FORTIFY_SOURCE"
X="$T -nostdinc++ -fno-exceptions -fno-rtti -fno-threadsafe-statics -fvisibility=hidden -std=c++20 -Wall -Wno-unused -Wno-missing-field-initializers -Wno-parentheses -Wno-unused-function"
L="-target aarch64-linux-musl -shared -nostdlib -Wl,-Bsymbolic -Wl,--eh-frame-hdr -Wl,-z,max-page-size=16384 -Wl,--hash-style=both"

# The Khronos headers of EGL and OpenGL ES (MIT/Apache-2.0), fetched rather than kept.
EGLH=https://raw.githubusercontent.com/KhronosGroup/EGL-Registry/main/api; GLH=https://raw.githubusercontent.com/KhronosGroup/OpenGL-Registry/main/api
for f in EGL/egl.h EGL/eglext.h EGL/eglplatform.h KHR/khrplatform.h; do [ -s "$o/inc/$f" ] || curl -fsSL "$EGLH/$f" -o "$o/inc/$f"; done
for f in GLES2/gl2.h GLES2/gl2ext.h GLES2/gl2platform.h GLES3/gl3.h GLES3/gl3platform.h; do [ -s "$o/inc/$f" ] || curl -fsSL "$GLH/$f" -o "$o/inc/$f"; done

# libraries with HarmonyOS' names and the few functions used, for the linker only
stub() { local name=$1; shift; { printf '.text\n'; for y in "$@"; do printf '.globl %s\n.type %s,%%function\n%s: ret\n' $y $y $y; done; } > "$o/stub/$name.s"
  $zig cc -target aarch64-linux-musl -c "$o/stub/$name.s" -o "$o/stub/$name.o"; $zig cc -target aarch64-linux-musl $L -Wl,-soname,$name "$o/stub/$name.o" -o "$o/stub/$name"; }
stub libc.so malloc calloc free memset memcpy strcmp strlen strcpy snprintf ioctl fcntl close open lseek mmap munmap fstat socket connect sendmsg recvmsg usleep sched_yield clock_gettime pthread_mutex_lock pthread_mutex_unlock pthread_cond_wait pthread_cond_broadcast pthread_create __errno_location dlopen dlsym dup pthread_key_create pthread_getspecific pthread_setspecific pthread_once getenv
stub libhilog.so HiLogPrint
stub libc++.so _Znwm _ZdlPv
stub libsurface.z.so NativeWindowRequestBuffer NativeWindowFlushBuffer NativeWindowCancelBuffer NativeWindowHandleOpt GetBufferHandleFromNative NativeObjectReference NativeObjectUnreference

lib="$stock/vendor/lib64"
mkdir -p "$lib/passthrough/indirect"
$zig c++ $X -DSYSTEM_NEW -fno-sized-deallocation -I"$here/drivers" -c "$here/drivers/gralloc.cc" -o "$o/gralloc.o"
$zig c++ $X -DSYSTEM_NEW -fno-sized-deallocation -I"$here/drivers" -c "$here/drivers/composer.cc" -o "$o/composer.o"
$zig cc $L -Wl,-soname,libdisplay_buffer_vdi_impl.z.so "$o/gralloc.o" "$o/stub/libhilog.so" "$o/stub/libc++.so" "$o/stub/libc.so" -o "$o/libdisplay_buffer_vdi_impl.z.so"
$zig cc $L -Wl,-soname,libdisplay_composer_vdi_impl.z.so "$o/composer.o" "$o/stub/libhilog.so" "$o/stub/libc++.so" "$o/stub/libc.so" -o "$o/libdisplay_composer_vdi_impl.z.so"
# sound: Droidmony's audio driver (OpenHarmony's audio VDI) in place of the vendor's, which wants the Kirin sound chip; it talks protocol/pcm.h
# (drivers/pcm.h) to the kernel (kernel/msh_sound.c), whose ring the iPhone's audio unit plays and the microphone fills
$zig c++ $X -DSYSTEM_NEW -fno-sized-deallocation -I"$here/drivers" -I"$here/upstream/droidmony/drivers/audio" -c "$here/upstream/droidmony/drivers/audio/audio.cc" -o "$o/audio.o"
$zig cc $L -Wl,-soname,libaudio_primary_impl.z.so "$o/audio.o" "$o/stub/libhilog.so" "$o/stub/libc++.so" "$o/stub/libc.so" -o "$o/libaudio_primary_impl.z.so"
# Wi-Fi and the SIM: Droidmony's drivers in place of the vendor's radio, telling what the iPhone says (app/air.m -> harbor_network -> /dev/msh/wifi, /dev/msh/sim)
stub libwpa_hdi_client.z.so WpaEventReport
for x in hal:libwifi_hal_hw wpa:libwpa; do s=${x%%:*}; d=${x#*:}.z.so
  $zig c++ $X -DSYSTEM_NEW -fno-sized-deallocation -I"$here/drivers" -c "$here/upstream/droidmony/drivers/wifi/$s.cc" -o "$o/wifi_$s.o"
  $zig cc $L -Wl,-soname,$d "$o/wifi_$s.o" "$o/stub/libhilog.so" "$o/stub/libc++.so" "$o/stub/libwpa_hdi_client.z.so" "$o/stub/libc.so" -o "$o/$d"; done
$zig c++ $X -DSYSTEM_NEW -fno-sized-deallocation -I"$here/drivers" -c "$here/upstream/droidmony/drivers/sim/ril.cc" -o "$o/ril.o"
$zig cc $L -Wl,-soname,libmsh_ril.z.so "$o/ril.o" "$o/stub/libhilog.so" "$o/stub/libc.so" -o "$o/libmsh_ril.z.so"

# OpenGL ES: Harbor's driver in the place of the phone's (libhvgr_v200.so, which links named it)
G="$T -I$o/inc -DEGL_EGLEXT_PROTOTYPES -DEGL_NO_PLATFORM_SPECIFIC_TYPES -Wall -Wno-unused-function"
$zig cc $G -c "$here/gpu/driver.S" -o "$o/gles.o"
$zig cc $G -c "$here/gpu/driver.c" -o "$o/egl.o"
$zig cc $L -Wl,-soname,libGLESv2_impl.so "$o/gles.o" -o "$o/libGLESv2_impl.so"
$zig cc $L -Wl,-soname,libGLESv3_impl.so "$o/gles.o" -o "$o/libGLESv3_impl.so"
echo 'int harbor_no_gles1;' > "$o/gles1.c"; $zig cc $G -c "$o/gles1.c" -o "$o/gles1.o"; $zig cc $L -Wl,-soname,libGLESv1_impl.so "$o/gles1.o" -o "$o/libGLESv1_impl.so"
$zig cc $L -Wl,-soname,libEGL_impl.so "$o/egl.o" "$o/libGLESv2_impl.so" "$o/stub/libsurface.z.so" "$o/stub/libc.so" -o "$o/libEGL_impl.so"

# into the tree: the links that named the phone's GPU driver for these go
install -m 0644 "$o/libdisplay_composer_vdi_impl.z.so" "$lib/libdisplay_composer_vdi_impl.z.so"
install -m 0644 "$o/libdisplay_buffer_vdi_impl.z.so" "$lib/passthrough/indirect/libdisplay_buffer_vdi_impl.z.so"
install -m 0644 "$o/libaudio_primary_impl.z.so" "$lib/libaudio_primary_impl.z.so"
for n in libwifi_hal_hw.z.so libwpa.z.so libmsh_ril.z.so; do install -m 0644 "$o/$n" "$lib/$n"; done
for n in libEGL_impl.so libGLESv1_impl.so libGLESv2_impl.so libGLESv3_impl.so; do
  rm -f "$lib/passthrough/$n"; install -m 0644 "$o/$n" "$lib/passthrough/$n"
  sed -i.old "\|^/vendor/lib64/passthrough/$n |d" "$stock/links.txt" && rm -f "$stock/links.txt.old"
done
echo "drivers: display composer, allocator and OpenGL ES driver for HarmonyOS built into $lib"
