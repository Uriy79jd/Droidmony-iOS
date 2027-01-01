#!/bin/bash
# Build 23: on Apple a thread's thread-locals are one block per image, made by dyld at the thread's first use with calloc, unchecked: when the
# host refuses the memory, every thread-local of that thread is at address 0 (builds 20-22 on the iPhone: host_main's k_grade read its __thread
# `grade`, offset 0, with the register 0). Harbor's block was 2 MB, asked for by every host thread, because the installer's two 1 MB buffers
# were thread_local. Linux makes TLS at pthread_create, so the phone's failure cannot happen here; this test measures what a thread asks for.
#   test/tlv-test.sh KERNEL INSTALLER [OLD_KERNEL OLD_INSTALLER]   (Linux ELF builds; with /tmp/iosck.sh also the iOS objects of the sources)
cd "$(dirname "$0")/.."; T=test/tlv; MOST=16384; bad=0
one() { python3 $T/tls.py "$@" | awk '{ s += $2 } END { print s }'; }
n=$(one "$1" "$2"); echo "thread-locals of each host thread (kernel + installer, one image on the phone): $n bytes"
[ "$n" -le $MOST ] || { echo "FAIL: more than $MOST bytes"; bad=1; }
if [ -n "$3" ]; then o=$(one "$3" "$4"); echo "the same of the old build: $o bytes"; [ "$o" -gt $MOST ] && echo "(the old build fails this test, as it should)" || echo "note: the old build passes too"; fi
grep -nE '^\s*(static\s+)?(__thread|_Thread_local|thread_local)\b' kernel/host.c | grep -v locals_probe && { echo "FAIL: kernel/host.c has a thread-local besides its probe"; bad=1; }
if [ -x /tmp/iosck.sh ]; then
    for f in firmware/image.cc convert/native/hmos.cc; do
        d=""; case $f in firmware/*) d="-DIMAGE_LIB";; esac
        if bash /tmp/iosck.sh $f $d -Iconvert/native -I/tmp/zl/zlib-1.3.1 >/tmp/tlv-ios.log 2>&1; then
            b=$(python3 $T/tls.py /tmp/iosck.o | awk '{print $2}'); echo "iOS object of $f: $b bytes of thread-locals"; [ "$b" -le $MOST ] || { echo "FAIL: $f"; bad=1; }
        else echo "(iOS object of $f not made: $(head -c 300 /tmp/tlv-ios.log))"; fi
    done
fi
[ $bad = 0 ] && echo PASS || echo FAIL; exit $bad
