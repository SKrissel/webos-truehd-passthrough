#!/bin/bash
# Tests init/truehd-ctl.sh on a PC: real bind mounts inside private namespaces, busybox tools as on the TV,
# the TV's original files from tv-files/ (see README.md). Needs no root and changes nothing on the PC.
if [ "$1" != inside ]; then exec unshare -rmpf --mount-proc bash "$(readlink -f "$0")" inside; fi
HERE=$(dirname "$(dirname "$(readlink -f "$0")")"); TV=${TV_FILES:-$HERE/tv-files}
W=$(mktemp -d); trap 'cd /; umount -l "$W/tv" 2>/dev/null; rm -rf "$W"' EXIT
mkdir -p "$W/bin" "$W/tv"; mount -t tmpfs tmpfs "$W/tv"; export TRUEHD_ROOT=$W/tv TRUEHD_BOOT_OK_AFTER=1
BB=$(command -v busybox); for a in $($BB --list); do ln -s "$BB" "$W/bin/$a"; done
# busybox builds differ: what this one lacks (the TV has it) comes from the PC
for a in flock setsid pkill pidof run-parts readlink stat od dd; do [ -e "$W/bin/$a" ] || { ln -s "$(command -v $a)" "$W/bin/$a"; echo "  note: $a from the PC"; }; done
T=$W/tv; G=$T/usr/lib/gstreamer-1.0; REG=$T/mnt/lg/flash/data/gst_1_0_registry.arm.bin
mkdir -p "$G" "$(dirname "$REG")" "$T/tmp" "$T/var/lib/webosbrew/init.d" "$T/home/root" "$T/apps"; cp -r "$HERE/app" "$T/apps/truehd"
for n in lgaudiodec decproxy fakedec playback; do cp -p "$TV/libgst$n.so" "$G/"; done; cp -p "$TV/gst_1_0_registry.arm.bin" "$REG"
all() { sha256sum "$G"/*.so "$REG" | cut -d' ' -f1; }; ORIG=$(all); D=$T/home/root/truehd; L=$T/var/lib/webosbrew/init.d/truehd
ctl() { PATH=$W/bin "$BB" sh "$T/apps/truehd/init/truehd-ctl.sh" "$@" 2>&1; }
val() { ctl status | sed -n "s/^$1=//p"; }
mounts() { grep -c " $T/.*gst" /proc/mounts; }
F=0; ok() { if (eval "$2"); then echo "  PASS  $1"; else echo "  FAIL  $1"; F=1; echo "$O" | tail -n 6 | sed 's/^/        /'; fi; }

ok "before: off, supported" '[ "$(val state)/$(val supported)/$(val autostart)" = off/yes/off ]'
O=$(ctl on); R=$?; ok "on" '[ $R = 0 ] && [ "$(val state)" = on ] && [ $(mounts) = 5 ]'
ok "patched registry: the original plus exactly our plugin" 'python3 - "$TV/gst_1_0_registry.arm.bin" "$REG" "$HERE/tools" <<X
import sys; sys.path.insert(0, sys.argv[3]); import gstreg
a, b = (gstreg.parse(open(p, "rb").read()) for p in sys.argv[1:3])
assert b["end"] == b["size"] and len(b["plugins"]) == len(a["plugins"]) + 1
p = b["plugins"][-1]
assert p["name"] == "truehdmat" and p["filename"] == "/home/root/truehd/libgsttruehdmat.so", p
assert [f["name"] for f in p["features"]] == ["truehdmatpack"] and p["features"][0]["rank"] == 257
caps = lambda r: {f["name"]: [t["caps"] for t in f["templates"]] for q in r["plugins"] for f in q["features"]}
ca, cb = caps(a), caps(b)
diff = sorted(n for n in ca if ca[n] != cb[n])
assert diff == ["decproxy", "dts_audiodec", "fakeadec"], diff
X'
ok "file times match the originals, plugin time matches the registry" '[ "$(stat -c %Y "$G/libgstplayback.so")" = "$(stat -c %Y "$TV/libgstplayback.so")" ] && [ "$(stat -c %Y $D/libgsttruehdmat.so)" = "$(sed -n "s/^PLUGIN .* //p" "$HERE"/app/files/recipes/*.conf)" ]'
ctl on > /dev/null; ok "on again: still exactly one mount per file" '[ "$(val state)" = on ] && [ $(mounts) = 5 ]'
cp /bin/sleep "$W/starfish-media-pipeline"; "$W/starfish-media-pipeline" 100 & sleep 0.2
O=$(ctl off); ok "off: player stopped, originals back, stop file gone" '[ "$(val state)" = off ] && [ "$(all)" = "$ORIG" ] && [ $(mounts) = 0 ] && ! pidof starfish-media-pipeline && [ ! -e $T/tmp/truehdmat-stop ]'

printf X >> "$D/patched/libgstplayback.so"; ctl on > /dev/null; ok "damaged patched copy is rebuilt" '[ "$(val state)" = on ]'; ctl off > /dev/null
cp "$G/libgstplayback.so" "$W/keep"; printf X | dd of="$G/libgstplayback.so" bs=1 seek=900 conv=notrunc 2> /dev/null; U=$(all)
O=$(ctl on); R=$?; ok "unknown firmware: refused, nothing mounted or changed" '[ $R != 0 ] && [[ $O == *unsupported* ]] && [ $(mounts) = 0 ] && [ "$(all)" = "$U" ] && [ "$(val supported)" = no ]'
ctl autostart-on > /dev/null; ok "unknown firmware: no autostart" '[ ! -L $L ]'
cat "$W/keep" > "$G/libgstplayback.so"; touch -r "$TV/libgstplayback.so" "$G/libgstplayback.so"
cp "$T/apps/truehd/files/libgsttruehdmat.so" "$W/so"; echo x >> "$T/apps/truehd/files/libgsttruehdmat.so"; rm "$D/libgsttruehdmat.so"; O=$(ctl on)
ok "damaged plugin: refused" '[[ $O == *damaged* ]] && [ $(mounts) = 0 ]'; cp "$W/so" "$T/apps/truehd/files/libgsttruehdmat.so"
rm "$W/bin/mount"; printf '#!/bin/sh\ncase "$*" in *playback*) exit 1;; esac\nexec %s mount "$@"\n' "$BB" > "$W/bin/mount"; chmod +x "$W/bin/mount"
# dash instead of busybox sh, which would prefer its built-in mount over this broken one
O=$(PATH=$W/bin /bin/dash "$T/apps/truehd/init/truehd-ctl.sh" on 2>&1)
ok "mount fails halfway: everything undone" '[[ $O == *undone* ]] && [ $(mounts) = 0 ] && [ "$(all)" = "$ORIG" ]'; rm "$W/bin/mount"; ln -s "$BB" "$W/bin/mount"
mount -o bind "$W/so" "$G/libgstfakedec.so"; ok "foreign mount is reported" '[ "$(val state)" = partial ]'; ctl on > /dev/null
ok "foreign mount is replaced" '[ "$(val state)" = on ] && [ $(mounts) = 5 ]'; ctl off > /dev/null

ctl autostart-on > /dev/null; ok "autostart on: executable link" '[ "$(val autostart)" = on ] && [ -x $L ] && [ "$(PATH=$W/bin run-parts --test $T/var/lib/webosbrew/init.d | wc -l)" = 1 ]'
PATH=$W/bin run-parts "$T/var/lib/webosbrew/init.d"; ok "boot switches on and sets the guard" '[ "$(val state)" = on ] && [ -e $D/boot-pending ]'
for i in $(seq 40); do [ -e "$D/boot-pending" ] || break; sleep 0.1; done; ok "guard is removed once the boot survived" '[ ! -e $D/boot-pending ]'
ctl off > /dev/null; touch "$D/boot-pending"; PATH=$W/bin "$BB" sh "$L"; ok "interrupted boot: stays off" '[ "$(val state)/$(val autostart)" = off/blocked ]'
PATH=$W/bin "$BB" sh "$L"; ok "and stays off on the next boot" '[ "$(val state)" = off ]'
ctl autostart-on > /dev/null; PATH=$W/bin "$BB" sh "$L"; ok "allowed again: boots on" '[ "$(val state)/$(val autostart)" = on/on ]'
ctl autostart-off > /dev/null; ok "autostart off" '[ "$(val autostart)" = off ] && [ ! -e $L ]'
printf 'pid=1\ninstance=1\nstart=2026-12-18T18:03:01.653Z\nseconds=5640\natmos=1\nlost=2\nproblem=\nupdated=1797617460\nended=1\n' > "$T/tmp/truehdmat.state"
ok "last film is read from the plugin state file" '[ "$(val last_start)/$(val last_seconds)/$(val last_atmos)/$(val last_lost)" = 2026-12-18T18:03:01.653Z/5640/1/2 ]'

# notice: a fake luna-send records the toasts
printf '#!/bin/sh\ncase "$*" in *getSystemSettings*) echo "{ \\"localeInfo\\": { \\"locales\\": { \\"UI\\": \\"$LANG_UI\\" } } }";; *createToast*) echo "$*" >> %s;; esac\n' "$W/toasts" > "$W/bin/luna-send"; chmod +x "$W/bin/luna-send"
loops() { pgrep -f "truehd-ctl.sh notice-loop" | wc -l; }
started() { sed -i "s/^start=.*/start=$1/; s/^atmos=.*/atmos=$2/" "$T/tmp/truehdmat.state"; }
toasts() { for i in $(seq 40); do [ "$(cat "$W/toasts" 2> /dev/null | wc -l)" -ge "$1" ] && break; sleep 0.1; done; cat "$W/toasts" 2> /dev/null | wc -l; }
ok "notice is on by default" '[ "$(val notice)" = on ]'
export LANG_UI=de-DE; O=$(ctl on); ok "on starts the notice loop and logs every step" '[ $(loops) = 1 ] && [[ $O == *"TV recognised"* ]] && [[ $O == *"checksum ok"* ]] && [[ $O == *"now the copy"* ]] && [[ $O == *"notice when playing: on"* ]]'
ok "the loop does not hold the lock" 'O=$(ctl notice-on); [[ $O != *"still running"* ]] && [ $(loops) = 1 ]'
sleep 2.5; ok "no toast for the film that played before" '[ ! -e "$W/toasts" ]'
started A 1; ok "toast when a film starts injecting (TrueHD Atmos, German TV)" '[ $(toasts 1) = 1 ] && grep -q "TrueHD Atmos wird an die Soundanlage durchgereicht" "$W/toasts" && grep -q "sourceId.*de.skrworks.truehd" "$W/toasts"'
ctl notice-off > /dev/null; LANG_UI=en-GB ctl notice-on > /dev/null; sleep 0.3   # the new loop first notes the current film
started B 0; ok "next film: toast again (TrueHD, English TV)" '[ $(toasts 2) = 2 ] && tail -n 1 "$W/toasts" | grep -q "\"TrueHD is passed through to the sound system"'
# a playback the TV decodes itself (TV speakers): one notice, not a second one for the same playback
sed -i 's/^pid=.*/pid=2/; s/^start=.*/start=/; s/^problem=.*/problem=decoded/; s/^atmos=.*/atmos=1/' "$T/tmp/truehdmat.state"
ok "decoded by the TV: notice" '[ $(toasts 3) = 3 ] && tail -n 1 "$W/toasts" | grep -q "TrueHD Atmos is decoded by the TV, not passed through"'
ok "status names it" '[ "$(val last_problem)/$(val last_start)" = decoded/ ]'
sed -i 's/^updated=.*/updated=2/' "$T/tmp/truehdmat.state"; sleep 2.5; ok "no second notice for the same playback" '[ $(toasts 4) = 3 ]'
sed -i 's/^problem=.*/problem=watchdog/' "$T/tmp/truehdmat.state"; ok "watchdog: its own warning" '[ $(toasts 4) = 4 ] && tail -n 1 "$W/toasts" | grep -q "TrueHD went silent"'
ctl notice-off > /dev/null; ok "notice off: loop ends" '[ $(loops) = 0 ] && [ "$(val notice)" = off ]'
started C 1; sleep 2.5; ok "notice off: no toast" '[ $(toasts 5) = 4 ]'
ctl notice-on > /dev/null; ok "notice on: loop again" '[ $(loops) = 1 ]'
ctl off > /dev/null; ok "off ends the loop" '[ $(loops) = 0 ]'
ctl notice-on > /dev/null; ok "notice on while off: no loop" '[ $(loops) = 0 ]'
ctl notice-off > /dev/null; ctl on > /dev/null; ok "on with notice off: no loop" '[ $(loops) = 0 ]'; ctl notice-on > /dev/null; ctl off > /dev/null
# option "tracks": libgstplayback only
P=$G/libgstplayback.so; PO=$(sha256sum "$P" | cut -d' ' -f1)
ok "tracks on by default" '[ "$(val tracks)" = on ]'
ctl on > /dev/null; O=$(ctl tracks-off); ok "tracks off while on: playback original, the rest stays" '[ $(mounts) = 4 ] && ! grep -q " $P " /proc/mounts && [ "$(sha256sum "$P" | cut -d" " -f1)" = "$PO" ] && [ "$(val state)/$(val tracks)" = on/off ] && [[ $O == *"original again"* ]]'
O=$(ctl off; ctl on); ok "on with tracks off: 4 mounts, logged" '[ $(mounts) = 4 ] && [ "$(val state)" = on ] && [[ $O == *"stays original (option \"tracks\" is off)"* ]]'
ctl tracks-on > /dev/null; ok "tracks on while on: playback patched again" '[ $(mounts) = 5 ] && grep -q " $P " /proc/mounts && [ "$(val state)/$(val tracks)" = on/on ]'
ctl tracks-off > /dev/null; ctl off > /dev/null; ok "off with tracks off: everything original" '[ $(mounts) = 0 ] && [ "$(all)" = "$ORIG" ] && [ "$(val state)" = off ]'
O=$(ctl tracks-on); ok "tracks on while off: only remembered" '[ $(mounts) = 0 ] && [ "$(val tracks)" = on ] && [[ $O == *"takes effect"* ]]'
mount -o bind "$D/patched/libgstplayback.so" "$P"; O=$(ctl on); ok "on: a lone playback mount is replaced cleanly" '[ $(mounts) = 5 ] && [ "$(val state)" = on ]'
ctl off > /dev/null; ok "off removes it as well" '[ $(mounts) = 0 ] && [ "$(all)" = "$ORIG" ]'

# right after a TV start: autostart on, but the Homebrew Channel has not run it yet
ctl autostart-on > /dev/null; rm -f "$T/tmp/truehd-boot-done"
ok "TV just started, autostart pending: waiting" '[ "$(TRUEHD_UPTIME=20 val waiting)" = 1 ]'
ok "but not after 5 minutes" '[ -z "$(TRUEHD_UPTIME=400 val waiting)" ]'
PATH=$W/bin "$BB" sh "$L"; ok "once the autostart ran: on, no longer waiting" '[ "$(val state)" = on ] && [ -z "$(TRUEHD_UPTIME=20 val waiting)" ]'
ctl off > /dev/null; rm -f "$T/tmp/truehd-boot-done"; touch "$D/blocked"; ok "blocked autostart: not waiting" '[ -z "$(TRUEHD_UPTIME=20 val waiting)" ]'
ctl autostart-off > /dev/null; ok "autostart off: not waiting" '[ -z "$(TRUEHD_UPTIME=20 val waiting)" ]'
for i in $(seq 40); do [ -e "$D/boot-pending" ] || break; sleep 0.1; done

exec 8> "$T/tmp/truehd.lock"; flock 8; O=$(ctl off); ok "two changes at once are refused" '[[ $O == *"still running"* ]]'; exec 8>&-
[ $F = 0 ] && echo "ALL PASSED"; exit $F
