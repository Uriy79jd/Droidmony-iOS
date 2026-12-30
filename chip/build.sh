#!/bin/bash
# Droidmony's software security chip (upstream/droidmony/chip) for the iPhone build, without Docker: chip/build.sh STOCK
# Builds, with Python's ziglang only, from OpenHarmony's public sources (the commits of upstream/droidmony/chip/sources.txt, with msh.patch):
#   libhuks_ca_hdi.z.so                      HUKS' key engine as software, in place of HUAWEI's library that calls the secure world
#                                            -> vendor/lib64/passthrough/indirect/
#   libuser_auth_interface_service_4.1.z.so  user authentication     -> vendor/lib64/
#   libpin_auth_interface_service_3.0.z.so   PIN storage             -> vendor/lib64/
#   libteec.so                               the door to the chip's programs: "nobody there", but the developer-mode switch -> system/lib64/ndk/
# They are linked against empty libraries that only carry the names of HarmonyOS' own (names.txt): nothing of HUAWEI's is in what is built.
# The secrets (root key, token key, attestation chain by Droidmony's own CA) are made once per device on the device (kernel/chip.c), never here.
# OpenSSL's headers (3.5, for ML-DSA) come from Alpine's openssl-dev package, LLVM's libc++ 15 headers from LLVM's release.
set -euo pipefail
here=$(cd "$(dirname "$0")/.." && pwd); stock=$(cd "${1:?firmware tree}" && pwd)
up=$here/upstream/droidmony/chip; py=${PYTHON:-python3}; zig="$py -m ziglang"
B=${CHIP_BUILD:-$HOME/.cache/droidmony-chip}; S=$B/src; mkdir -p "$S" "$B/o" "$B/names" "$B/libcxx-inc" "$B/gen"
J=${JOBS:-$( (nproc || sysctl -n hw.ncpu) 2>/dev/null || echo 4)}

# ---- sources (kept in CHIP_BUILD between builds) ----
fetched=
for r in security_huks drivers_peripheral drivers_interface drivers_hdf_core commonlibrary_c_utils hiviewdfx_hilog third_party_bounds_checking_function; do
    [ -d "$S/$r" ] && continue
    c=$(awk -v r=$r '$1 == r { print $2 }' "$up/sources.txt")
    curl -fsSL "https://codeload.github.com/openharmony/$r/tar.gz/$c" | tar xz -C "$S" && mv "$S/$r-$c" "$S/$r"; fetched="$fetched $r"
done
for r in security_huks drivers_peripheral; do case " $fetched " in *" $r "*)
    awk -v r="$r/" '/^--- a\//{on=index($0,"--- a/" r)==1} on' "$up/msh.patch" > "$B/$r.patch"
    # the patch was made on files with Unix line ends
    grep '^+++ b/' "$B/$r.patch" | cut -c7- | while read -r f; do "$py" -c "import sys; p=sys.argv[1]; d=open(p,'rb').read(); open(p,'wb').write(d.replace(b'\r\n', b'\n'))" "$S/$f"; done
    (cd "$S" && git apply -p1 --whitespace=nowarn "$B/$r.patch");; esac; done
[ -d "$S/libcxx" ] || "$py" - "$S" <<'EOF'
import io, lzma, os, sys, tarfile, urllib.request
d = urllib.request.urlopen("https://github.com/llvm/llvm-project/releases/download/llvmorg-15.0.7/libcxx-15.0.7.src.tar.xz").read()
t = tarfile.open(fileobj=io.BytesIO(lzma.decompress(d)))
t.extractall(sys.argv[1], members=[m for m in t.getmembers() if m.name.startswith("libcxx-15.0.7.src/include")])
os.rename(os.path.join(sys.argv[1], "libcxx-15.0.7.src"), os.path.join(sys.argv[1], "libcxx"))
EOF
cp "$up/inc/__config_site" "$B/libcxx-inc/"
# libc++ 15 takes nullptr_t from the C library's stddef.h, which newer compilers (zig's) give only to C23
printf '#pragma once\ntypedef decltype(nullptr) nullptr_t;\n' > "$B/libcxx-inc/nullptr_t.h"
SSL=$B/openssl; [ -f "$SSL/usr/include/openssl/evp.h" ] || { mkdir -p "$SSL"; curl -fsSL https://dl-cdn.alpinelinux.org/alpine/v3.23/main/aarch64/openssl-dev-3.5.10-r0.apk | tar xz -C "$SSL" 2>/dev/null || true; }
[ -f "$SSL/usr/include/openssl/evp.h" ] || { echo "chip: no OpenSSL headers" >&2; exit 1; }

# ---- empty libraries with the names of HarmonyOS' own ----
L=$B/names
for l in $(grep -v '^#' "$up/names.txt" | cut -d' ' -f1 | sort -u); do
    awk -v l="$l" 'BEGIN { print ".text" } $1 == l && $2 == "f" { printf ".globl %s\n.type %s,%%function\n%s: ret\n", $3, $3, $3 } $1 == l && $2 == "o" { printf ".data\n.globl %s\n.type %s,%%object\n.size %s,64\n%s: .zero 64\n.text\n", $3, $3, $3, $3 }' "$up/names.txt" > "$L/$l.s"
    n=$l; [ "$l" != ld-musl-aarch64.so.1 ] || n=libc.so
    $zig cc -target aarch64-linux-musl -c "$L/$l.s" -o "$L/$l.o" && $zig ld.lld -shared -soname "$n" "$L/$l.o" -o "$L/$l"
done

# Code for HarmonyOS: aarch64, musl; x18 stays free (iOS keeps it), no outline atomics, no stack protector of zig's own
T="-target aarch64-linux-musl -mcpu=generic -ffixed-x18 -mno-outline-atomics -O2 -fPIC -fno-stack-protector -fno-sanitize=all -fsigned-char -ffunction-sections -fdata-sections -w"
LD="$zig ld.lld -shared --gc-sections --eh-frame-hdr --no-undefined --allow-shlib-undefined -z max-page-size=16384"
compile() { # compile OUTDIR FLAGS... -- files: each source once, side by side
    local o=$1; shift; local flags=$1; shift
    # no xargs -I: the Mac's xargs limits what -I may build to 255 bytes, and the flags are longer
    export CO="$o" CF="$flags" CZ="$zig" CXXF="${CXXF:-}"
    printf '%s\n' "$@" | xargs -P "$J" -n 1 sh -c 'f=$1; b=$(basename "$f" | tr . _); [ -s "$CO/$b.o" ] && exit 0; case "$f" in *.cpp) C="$CZ c++ $CXXF";; *) C="$CZ cc";; esac; $C $CF -c "$f" -o "$CO/$b.o" 2>"$CO/$b.err" || { echo "chip: FAIL $f"; grep -m3 error "$CO/$b.err"; exit 1; }' _
}

# ---- HUKS' key engine (build_huks.sh) ----
H=$S/security_huks; F=$H/frameworks/huks_standard/main; E=$H/services/huks_standard/huks_engine/main; O=$B/o/huks; mkdir -p "$O"
CF="$T -isystem $SSL/usr/include -DOPENSSL_SUPPRESS_DEPRECATED -DHKS_KEY_VERSION=3 -DL2_STANDARD -D_HARDWARE_ROOT_KEY_ -D_HUKS_LOG_ENABLE_ -DHKS_ENABLE_UPGRADE_KEY -DHKS_CHANGE_DERIVE_KEY_ALG_TO_HKDF -DHKS_SUPPORT_USER_AUTH_ACCESS_CONTROL -DHKS_CORE_ENABLE_HDI_DRIVER -DHKS_CONFIG_KEY_STORE_PATH=\\\"/data/service/el1/public/huks_service\\\""
INC="-I$up/inc -I$up -I$S/third_party_bounds_checking_function/include -I$S/hiviewdfx_hilog/interfaces/native/innerkits/include"
for d in $(find "$H/interfaces/inner_api" "$F" "$E" "$H/utils" "$H/services/huks_standard/huks_service/main/core" "$H/services/huks_standard/huks_service/main/hks_storage" -name '*.h' -not -path '*mbedtls*' -not -path '*test*' -not -path '*lite*' | xargs -n1 dirname | sort -u); do INC="$INC -I$d"; done
SRC="$(ls "$E"/core/src/*.c | grep -v lite) $(ls "$E"/device_cert_manager/src/*.c) $(ls "$F"/crypto_engine/openssl/src/*.c) $F/crypto_engine/crypto_common/src/hks_core_ability.c $up/root_key.c $up/useriam_types.c"
for f in ability base_check check_paramset common_check crypto_adapter error_msg param tags_type_manager errcode_adapter; do SRC="$SRC $F/common/src/hks_$f.c"; done
SRC="$SRC $(find "$F/os_dependency/posix" "$F/os_dependency/sysinfo" "$H/utils/list" "$H/utils/mutex" "$H/utils/crypto_adapter" -name '*.c' | grep -v 'test\|_lite')"
compile "$O" "$CF $INC" $SRC
echo '1.0 { global: HuksHdi*; DistributeKeyHdi*; local: *; };' > "$O/ver"
$LD -soname libhuks_ca_hdi.z.so --version-script "$O/ver" "$O"/*.o "$L/libcrypto_openssl.z.so" "$L/libsec_shared.z.so" "$L/libhilog.so" "$L/ld-musl-aarch64.so.1" -o "$B/libhuks_ca_hdi.z.so"

# ---- the two interfaces' C++ headers from their .idl (gen.sh): OpenHarmony's hdi-gen, built for this machine ----
G=$S/drivers_hdf_core/framework/tools/hdi-gen; HG=$B/hdi-gen
# for this machine; on Linux zig's guess of the processor can be wrong, so its generic one
HOST=; [ "$(uname -s)" = Linux ] && HOST="-target $(uname -m)-linux-gnu.2.36"
if [ ! -x "$HG" ]; then
    mkdir -p "$B/o/hg"
    # its reader compares a plain char with -1 at the end of a file: char has to be signed, as on x86 (ARM's is unsigned)
    compile "$B/o/hg" "$HOST -O1 -fsigned-char -w -I$S/third_party_bounds_checking_function/include" "$S"/third_party_bounds_checking_function/src/*.c
    CXXF="-std=c++17 -include cstdint -include cstring" compile "$B/o/hg" "$HOST -O1 -fsigned-char -w -I$G -I$S/third_party_bounds_checking_function/include" $(find "$G" -name '*.cpp' -not -path '*/test/*')
    $zig c++ $HOST "$B"/o/hg/*.o -o "$HG"
fi
(cd "$S/drivers_interface" && for p in user_auth/v4_1 user_auth/v4_0 pin_auth/v3_0; do for i in $p/*.idl; do "$HG" -c "$i" -d "$B/gen" -r ohos.hdi:. -m passthrough -l cpp || "$HG" -c "$i" -d "$B/gen" -r ohos.hdi:./; done; done)

# ---- PIN storage and user authentication (build_auth.sh) ----
printf 'static const char n[]="N4OHOS7RefBaseE"; extern void*_ZTVN10__cxxabiv117__class_type_infoE[]; __attribute__((visibility("hidden"))) const void*_ZTIN4OHOS7RefBaseE[2]={(void*)(_ZTVN10__cxxabiv117__class_type_infoE+2),n};\n' > "$B/o/ti.c"
$zig cc $T -c "$B/o/ti.c" -o "$B/o/ti.o"   # the system's libutils has no type information
for which in user_auth pin_auth; do
    P=$S/drivers_peripheral/$which/hdi_service; O=$B/o/$which; mkdir -p "$O"
    AF="$T -Wno-c++11-narrowing -include $up/inc/hdf_types.h -DOPENSSL_SUPPRESS_DEPRECATED -isystem $SSL/usr/include"
    AI="-I$up/inc -I$up -I$S/third_party_bounds_checking_function/include -I$S/hiviewdfx_hilog/interfaces/native/innerkits/include -I$S/commonlibrary_c_utils/base/include -I$S/drivers_hdf_core/interfaces/inner_api/hdi -I$S/drivers_hdf_core/interfaces/inner_api/utils -I$S/drivers_hdf_core/interfaces/inner_api/osal/shared -I$B/gen -I$B/gen/$which"
    for d in $(find "$P" "$S/drivers_peripheral/$which/common" -name '*.h' 2>/dev/null | xargs -n1 dirname | sort -u); do AI="$AI -I$d"; done
    SRC="$(find "$P" -name '*.c' -o -name '*.cpp' | grep -v 'driver.cpp\|token_key.c') $(ls "$up"/${which}_*.c 2>/dev/null || true)"
    CXXF="-nostdinc++ -include $B/libcxx-inc/nullptr_t.h -I$B/libcxx-inc -I$S/libcxx/include -std=c++17 -D_LIBCPP_HAS_NO_VENDOR_AVAILABILITY_ANNOTATIONS -D_LIBCPP_DISABLE_AVAILABILITY" compile "$O" "$AF $AI" $SRC
    case $which in user_auth) N=libuser_auth_interface_service_4.1.z.so; Y=UserAuthInterfaceImplGetInstance;; *) N=libpin_auth_interface_service_3.0.z.so; Y=PinAuthInterfaceImplGetInstance;; esac
    echo "{ global: $Y; local: *; };" > "$O/ver"
    $LD -soname $N --version-script "$O/ver" "$O"/*.o "$B/o/ti.o" "$L/libcrypto_openssl.z.so" "$L/libsec_shared.z.so" "$L/libutils.z.so" "$L/libc++.so" "$L/libbegetutil.z.so" "$L/libhilog.so" "$L/ld-musl-aarch64.so.1" -o "$B/$N"
done

# ---- libteec.so (teec.c) ----
$zig cc $T -c "$up/teec.c" -o "$B/o/teec.o" && $zig ld.lld -shared --eh-frame-hdr -z max-page-size=16384 -soname libteec.so "$B/o/teec.o" "$L/ld-musl-aarch64.so.1" -o "$B/libteec.so"  # the C library functions it calls are found at load time

# ---- into the tree, in place of HUAWEI's ----
install -m 644 "$B/libhuks_ca_hdi.z.so" "$stock/vendor/lib64/passthrough/indirect/libhuks_ca_hdi.z.so"
install -m 644 "$B/libuser_auth_interface_service_4.1.z.so" "$B/libpin_auth_interface_service_3.0.z.so" "$stock/vendor/lib64/"
mkdir -p "$stock/system/lib64/ndk"; install -m 644 "$B/libteec.so" "$stock/system/lib64/ndk/libteec.so"
echo "chip: the software security chip is in the tree"
