#!/bin/bash
# "Skip Setup" in the menu (build 33, app/setup.c): HarmonyOS' two settings are set in both copies of its settings' file, twice does no harm, and
# what stood there before comes back with "Show Setup Again"; no file there yet, one of another kind, or one that is no database changes nothing.
#   test/setup-test.sh RUN HMOS WORKDIR [ZIG]   (only WORKDIR is used; cc with sqlite3.h, python3)
set -uo pipefail
here=$(cd "$(dirname "$0")/.." && pwd); t=$3; rm -rf "$t"; mkdir -p "$t"
cc -Wall -O1 -o "$t/setup" "$here/test/setup/main.c" "$here/app/setup.c" -lsqlite3 || exit 9
cat > "$t/db.py" <<'P'
import os, sqlite3, sys
root, what = sys.argv[1], sys.argv[2]
d = root + '/data/app/el1/0/database/com.ohos.settingsdata/entry/rdb'; os.makedirs(d, exist_ok=True)
files = ['settingsdata.db', 'settingsdata_slave.db']; names = ['SETTINGSDATA', 'USER_SETTINGSDATA_100', 'USER_SETTINGSDATA_SECURE_100']
if what.startswith('make'):
    for f in files:
        c = sqlite3.connect(d + '/' + f); c.execute('pragma journal_mode=wal')
        for n in names: c.execute(f'create table {n} (ID INTEGER PRIMARY KEY AUTOINCREMENT, KEYWORD TEXT, VALUE CHARACTER)'); c.execute(f"insert into {n} (KEYWORD, VALUE) values ('other', '7')")
        c.execute('create table odd (A, B)')
        if what == 'make': c.execute("insert into SETTINGSDATA (KEYWORD, VALUE) values ('device_provisioned', '0')")
        c.commit(); c.close()
else:
    for f in files:
        c = sqlite3.connect(d + '/' + f)
        print(' '.join(f"{n[-10:]}:{k}={v}" for n in names for k, v in c.execute(f'select KEYWORD, VALUE from {n} order by ID')))
P
fails=0; bad() { echo "FAIL: $*"; fails=$((fails + 1)); }
for kind in make make-empty; do
    r="$t/$kind"; mkdir -p "$r"
    "$t/setup" "$r" on | grep -q "not there yet" || bad "$kind: no file, and no word of it"
    python3 "$t/db.py" "$r" $kind; was=$(python3 "$t/db.py" "$r" show)
    for k in 1 2; do "$t/setup" "$r" on; now=$(python3 "$t/db.py" "$r" show)
        [ "$(echo "$now" | grep -c 'device_provisioned=1.*user_setup_complete=1')" = 2 ] && [ "$(echo "$now" | grep -o 'device_provisioned\|user_setup_complete' | wc -l)" = 4 ] || bad "$kind: not set in both, once each: $now"; done
    "$t/setup" "$r" off; [ "$(python3 "$t/db.py" "$r" show)" = "$was" ] || bad "$kind: not as before: $(python3 "$t/db.py" "$r" show)"
    [ ! -e "$r/.setup-before" ] && [ ! -e "$r/.setup-skipped" ] || bad "$kind: files left"
done
f="$t/make/data/app/el1/0/database/com.ohos.settingsdata/entry/rdb/settingsdata.db"; rm -f "$f" "$f-wal" "$f-shm"; head -c 9000 /dev/urandom > "$f"; sum=$(md5sum < "$f")
"$t/setup" "$t/make" on; [ "$(md5sum < "$f")" = "$sum" ] || bad "a file that is no database was changed"
[ $fails = 0 ] && echo "SETUP TEST OK"
echo "fails: $fails"; exit $fails
