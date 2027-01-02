#!/bin/bash
# The app: build.sh PACKS OUT [iphoneos|iphonesimulator] makes OUT/Harbor.app from what convert/pack.py made. Needs Xcode. The app is not signed.
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd); packs=$1; out=$2; sdk=${3:-iphoneos}
app=$out/Harbor.app; rm -rf "$app"; mkdir -p "$app/Frameworks" "$app/system"
target=arm64-apple-ios16.0; [ "$sdk" = iphonesimulator ] && target+=-simulator
# the installer (C++): firmware download, image unpacker, layout, converter (docs/on-device-install.md)
obj=$out/obj; rm -rf "$obj"; mkdir -p "$obj"
for f in "$here"/install.mm "$here"/../install/installer.cc "$here"/../firmware/fetch.cc "$here"/../firmware/layout.cc "$here"/../firmware/image.cc "$here"/../convert/native/image.cc "$here"/../convert/native/hmos.cc; do
    o="$obj/$(basename "$(dirname "$f")")_$(basename "$f").o"
    xcrun -sdk "$sdk" clang++ -target "$target" -std=c++17 -fobjc-arc -O2 -g -DIMAGE_LIB -Wno-unused-result -c "$f" -o "$o" &
done
wait
ls "$obj"/*.o | wc -l | grep -q '^ *7$' || { echo "the installer did not compile" >&2; exit 1; }
xcrun -sdk "$sdk" clang -target "$target" -std=gnu11 -fobjc-arc -fno-strict-aliasing -O2 -g -Wall -Wno-unused-value -Wno-format-truncation \
    "-DBUILD=\"${BUILD:-local}\"" "$here"/main.m "$here"/early.c "$here"/setup.c "$here"/start.m "$here"/film.m "$here"/radio.m "$here"/sound.m "$here"/movie.m "$here"/air.m "$here"/metrics.m "$here"/../kernel/*.c "$here"/../kernel/*.S "$here"/../kernel/gpu_apple.m "$obj"/*.o \
    -framework UIKit -framework QuartzCore -framework Metal -framework CoreGraphics -framework Foundation -framework IOSurface -framework OpenGLES -framework AVFoundation -framework CoreMedia -framework CoreVideo -framework CoreBluetooth -framework CoreText -framework AudioToolbox -framework CoreHaptics -framework VideoToolbox -framework Security -framework Network -framework CoreTelephony -framework MetricKit -lz -lsqlite3 -lc++ -Wl,-headerpad,0x4000 -o "$app/Harbor"
rm -rf "$out/Harbor.dSYM"; [ -d "$app/Harbor.dSYM" ] && mv "$app/Harbor.dSYM" "$out/"
strip -x "$app/Harbor"
sed "s/@NUMBER@/${NUMBER:-1}/" "$here/Info.plist" > "$app/Info.plist"; plutil -convert binary1 "$app/Info.plist"
[ -s "$packs/index" ] && python3 "$here/bundle.py" "$packs" "$app"; true
