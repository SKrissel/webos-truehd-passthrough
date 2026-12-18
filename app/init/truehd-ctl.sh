#!/bin/sh
# truehd-ctl.sh - switches the TrueHD package on and off. Run as root (Homebrew Channel "exec").
#
#   status          key=value lines for the app
#   on | off        bind-mount the patched files | remove the mounts and verify the originals
#   boot            like on, called by init/boot.sh; skipped if the previous boot did not survive it
#   autostart-on | autostart-off    link in /var/lib/webosbrew/init.d
#   notice-on | notice-off          short message on the TV when a film starts with TrueHD
#   tracks-on | tracks-off          audio tracks in file order (patched libgstplayback), see OPTION in the recipe
#   log [N]         last lines of the log
#
# No LG file is changed and none is part of this app: patched copies are made on the TV from its own
# originals (files/recipes/*.conf), checked by SHA-256 and only bind-mounted. A reboot removes the mounts.

APP=$(dirname "$(dirname "$(readlink -f "$0")")")
ROOT=${TRUEHD_ROOT:-}                     # only for tests on a PC
DATA=$ROOT/home/root/truehd               # fixed: the plugin path is part of the GStreamer registry
INITD=$ROOT/var/lib/webosbrew/init.d
LINK=$INITD/truehd
LOG=$DATA/truehd.log
PLOG=$ROOT/tmp/truehdmat.log              # written by the plugin
PSTATE=$ROOT/tmp/truehdmat.state          # written by the plugin: the playback that injected last
STOP=$ROOT/tmp/truehdmat-stop             # plugin stops injecting while this file exists
PLUGIN=libgsttruehdmat.so
BOOT_OK_AFTER=${TRUEHD_BOOT_OK_AFTER:-90} # seconds until a boot counts as survived
BOOTED=$ROOT/tmp/truehd-boot-done         # the autostart of this boot is over (tmpfs: gone after a restart)

say() { echo "$*"; [ -d "$DATA" ] && echo "$(date '+%Y-%m-%d %H:%M:%S') $*" >> "$LOG"; }
die() { say "ERROR: $*"; [ -d "$DATA" ] && echo "$*" > "$DATA/last-error"; exit 1; }
sha() { sha256sum "$1" 2> /dev/null | cut -d' ' -f1; }
mounted() { awk -v t="$1" '$2 == t { f = 1 } END { exit !f }' /proc/mounts; }
recipe_name() { sed -n 's/^NAME //p' "$1"; }
# key target original-sha patched-sha option ("-" = always mounted)
files() { awk '$1 == "OPTION" { o[$2] = $3 } $1 == "FILE" { print $2, $3, $4, $5, ($2 in o) ? o[$2] : "-" }' "$R"; }
wanted() { [ "$1" = - ] || [ ! -e "$DATA/$1-off" ]; }

# Sets R to the recipe whose originals all match (nothing may be mounted), or whose patched files are
# all in place (everything mounted).
find_recipe() {
    for R in "$APP"/files/recipes/*.conf; do
        [ -f "$R" ] || continue
        files | { ok=1; while read -r k t o p opt; do
            cur=$(sha "$ROOT$t")
            if [ "$1" = original ]; then [ "$cur" = "$o" ] || { ok=0; break; }
            elif [ "$opt" = - ]; then [ "$cur" = "$p" ] || { ok=0; break; }
            else [ "$cur" = "$p" ] || [ "$cur" = "$o" ] || { ok=0; break; }; fi   # an option may be off
        done; [ $ok = 1 ]; } && return 0
    done
    R=; return 1
}

# on: all required targets mounted, off: none, partial: some (options do not count)
state() {
    n=0; m=0
    for t in $(awk 'FNR == 1 { delete o } $1 == "OPTION" { o[$2] = 1 } $1 == "FILE" && !($2 in o) { print $3 }' \
            "$APP"/files/recipes/*.conf | sort -u); do
        n=$((n + 1)); mounted "$ROOT$t" && m=$((m + 1))
    done
    if [ $m = 0 ]; then echo off; elif [ $m = $n ]; then echo on; else echo partial; fi
}

# any target mounted, options included
any_mounted() {
    for t in $(cat "$APP"/files/recipes/*.conf | awk '$1 == "FILE" { print $3 }' | sort -u); do
        mounted "$ROOT$t" && return 0
    done
    return 1
}

stop_players() {
    pids=$(pidof starfish-media-pipeline) || { say "  no media player was running"; return 0; }
    say "  restarting the media players ($(echo $pids | wc -w) processes), the TV starts fresh ones by itself"
    touch "$STOP"                          # silence at once, the process may take a moment
    pkill -f starfish-media-pipeline
    i=0; while [ $i -lt 50 ] && pidof starfish-media-pipeline > /dev/null; do
        [ $i = 30 ] && pkill -9 -f starfish-media-pipeline
        sleep 0.1; i=$((i + 1))
    done
    rm -f "$STOP"
}

unmount_all() {
    bad=0
    for t in $(cat "$APP"/files/recipes/*.conf | awk '$1 == "FILE" { print $3 }' | sort -ru); do
        i=0
        while mounted "$ROOT$t" && [ $i -lt 10 ]; do
            # a fresh player process may have mapped the file again: then detach lazily
            umount "$ROOT$t" 2> /dev/null || { [ $i -ge 3 ] && umount -l "$ROOT$t" 2> /dev/null; } || sleep 0.2
            i=$((i + 1))
        done
        if mounted "$ROOT$t"; then say "  could not unmount $t"; bad=1; else say "  $t: original again"; fi
    done
    return $bad
}

# patch SOURCE DEST KEY: copy and replace the bytes listed in the recipe, each checked before
patch_file() {
    cp "$1" "$2" || return 1
    awk -v k="$3" '$1 == "PATCH" && $2 == k { print $3, $4, $5 }' "$R" | { while read -r off old new; do
        len=$((${#old} / 2))
        cur=$(dd if="$2" bs=1 skip="$off" count=$len 2> /dev/null | od -An -v -tx1 | tr -d ' \n')
        [ "$cur" = "$old" ] || { say "  $3: unexpected bytes at $off"; exit 1; }
        esc=$(echo "$new" | sed 's/../\\x&/g')
        printf "$esc" | dd of="$2" bs=1 seek="$off" conv=notrunc 2> /dev/null || exit 1
    done; } || return 1
    a=$(awk -v k="$3" '$1 == "APPEND" && $2 == k { print $3 }' "$R")
    if [ -n "$a" ]; then cat "$APP/files/$a" >> "$2" || return 1; fi
}

switch_on() {
    umask 022
    mkdir -p "$DATA" || { echo "ERROR: cannot create $DATA"; exit 1; }
    rm -f "$DATA/last-error"
    [ "$(readlink -f "$DATA")" = "$DATA" ] || die "$DATA is a link, the plugin would not be found"
    opts=$(awk -v p="$DATA/" 'index(p, $2 == "/" ? "/" : $2 "/") == 1 && length($2) >= best { best = length($2); o = $4 } END { print o }' /proc/mounts)
    case ",$opts," in *,noexec,*) die "$DATA is on a noexec file system";; esac
    if any_mounted; then
        say "removing existing mounts first"
        stop_players; unmount_all || die "existing mounts could not be removed, please restart the TV"
    fi
    say "switching on (app $(app_version))"
    find_recipe original || die "unsupported: the media files of this TV are unknown (different model or webOS version). Nothing was changed."
    say "  TV recognised: $(recipe_name "$R"), all $(files | wc -l) original files checked (SHA-256)"

    want=$(sed -n 's/^PLUGIN //p' "$R"); psha=${want%% *}; ptime=${want##* }
    if [ "$(sha "$DATA/$PLUGIN")" != "$psha" ]; then
        cp "$APP/files/$PLUGIN" "$DATA/$PLUGIN.new" && [ "$(sha "$DATA/$PLUGIN.new")" = "$psha" ] \
            && mv "$DATA/$PLUGIN.new" "$DATA/$PLUGIN" || die "plugin file is damaged, please reinstall the app"
        say "  TrueHD plugin copied to $DATA"
    else say "  TrueHD plugin in $DATA is up to date"; fi
    chmod 755 "$DATA/$PLUGIN"; touch -d "@$ptime" "$DATA/$PLUGIN"
    cp "$APP/files/truehdmat.conf" "$DATA/truehdmat.conf" || die "cannot write $DATA/truehdmat.conf"

    mkdir -p "$DATA/patched"
    list=$(files)
    echo "$list" | { while read -r k t o p opt; do
        f=$DATA/patched/$(basename "$t")
        n=$(awk -v k="$k" '($1 == "PATCH" || $1 == "APPEND") && $2 == k' "$R" | wc -l)
        if [ "$(sha "$f")" != "$p" ]; then
            patch_file "$ROOT$t" "$f.new" "$k" && [ "$(sha "$f.new")" = "$p" ] && mv "$f.new" "$f" \
                || { rm -f "$f.new"; say "  $k: patched copy is not as expected"; exit 1; }
            say "  $(basename "$t"): copy made with $n change(s), checksum ok"
        else say "  $(basename "$t"): copy with $n change(s) present, checksum ok"; fi
        chmod 755 "$f"; touch -r "$ROOT$t" "$f"
    done; } || die "the patched files could not be created. Nothing was changed."

    echo "$list" | { while read -r k t o p opt; do
        if ! wanted "$opt"; then say "  $t: stays original (option \"$opt\" is off)"; continue; fi
        mount -o bind "$DATA/patched/$(basename "$t")" "$ROOT$t" && [ "$(sha "$ROOT$t")" = "$p" ] \
            || { say "  $k: mount failed"; exit 1; }
        say "  $t: now the copy (bind mount, nothing written to the system)"
    done; } || { unmount_all; die "mounting failed, everything was undone"; }
    stop_players                           # waiting player processes still use the old files
    notice_start
    say "on: TrueHD is passed through. A restart of the TV undoes all of it."
}

switch_off() {
    say "switching off"
    notice_stop
    if any_mounted; then
        stop_players
        unmount_all || die "switching off failed, please restart the TV"
    else say "  nothing was mounted"; fi
    rm -f "$DATA/last-error"
    if find_recipe original; then say "off: the TV uses its original files again (all $(files | wc -l) checked)"
    else say "off; the originals are not the ones this app knows (webOS update?)"; fi
}

# A small loop (sleep 2 + one tiny file read) that shows a toast when a playback starts injecting.
# Started by on/boot, ended by off; a restart of the TV ends it as well.
notice_start() {
    notice_stop
    if [ -e "$DATA/notice-off" ]; then say "  notice when playing: off"; return 0; fi
    setsid sh "$APP/init/truehd-ctl.sh" notice-loop < /dev/null > /dev/null 2>&1 9>&- &   # 9: the lock
    say "  notice when playing: on"
}

notice_stop() { pkill -f "truehd-ctl.sh notice-loop" 2> /dev/null; return 0; }

# toast passed|decoded|watchdog, in the language of the TV
toast() {
    command -v luna-send > /dev/null || return 0
    ui=$(luna-send -n 1 luna://com.webos.settingsservice/getSystemSettings '{"keys":["localeInfo"]}' 2> /dev/null \
        | tr -d ' \n' | sed -n 's/.*"UI":"\([a-z]*\).*/\1/p')
    what=TrueHD; grep -qx 'atmos=1' "$PSTATE" 2> /dev/null && what="TrueHD Atmos"
    case "$ui:$1" in
        de:passed) msg="$what wird an die Soundanlage durchgereicht";;
        de:decoded) msg="$what wird vom TV selbst dekodiert und nicht durchgereicht, zum Beispiel bei den TV-Lautsprechern.";;
        de:watchdog) msg="TrueHD ist verstummt: Der Tonausgang hat nicht mehr reagiert. Starte den Film neu.";;
        *:passed) msg="$what is passed through to the sound system";;
        *:decoded) msg="$what is decoded by the TV, not passed through, for example with the TV speakers.";;
        *:watchdog) msg="TrueHD went silent: the sound output stopped responding. Start the film again.";;
    esac
    luna-send -n 1 -a de.skrworks.truehd luna://com.webos.notification/createToast \
        "{\"sourceId\":\"de.skrworks.truehd\",\"message\":\"$msg\"}" > /dev/null 2>&1
}

# One toast when a playback starts injecting, one when a playback reports a problem (once each)
notice_loop() {
    seen=$(sed -n 's/^start=//p' "$PSTATE" 2> /dev/null)
    seen_problem=$(awk -F= '{ v[$1] = $2 } END { if (v["problem"] != "") print v["pid"] "-" v["instance"] "-" v["problem"] }' "$PSTATE" 2> /dev/null)
    while sleep 2; do
        [ -e "$DATA/notice-off" ] && exit 0
        now=$(sed -n 's/^start=//p' "$PSTATE" 2> /dev/null)
        if [ -n "$now" ] && [ "$now" != "$seen" ]; then seen=$now; toast passed; fi
        problem=$(awk -F= '{ v[$1] = $2 } END { if (v["problem"] != "") print v["pid"] "-" v["instance"] "-" v["problem"] }' "$PSTATE" 2> /dev/null)
        if [ -n "$problem" ] && [ "$problem" != "$seen_problem" ]; then seen_problem=$problem; toast "${problem##*-}"; fi
    done
}

notice_on() {
    mkdir -p "$DATA" && rm -f "$DATA/notice-off"
    say "notice when playing: on"
    [ "$(state)" = on ] && notice_start; return 0
}

# OPTION NAME on|off: remember the choice; while switched on, mount or unmount its files right away
option() {
    mkdir -p "$DATA" || exit 1
    if [ "$2" = on ]; then rm -f "$DATA/$1-off"; else touch "$DATA/$1-off"; fi
    say "option $1: $2"
    [ "$(state)" = on ] || { say "  takes effect when TrueHD passthrough is switched on"; return 0; }
    find_recipe patched || die "the mounted files are not the ones this app knows, please switch off and on"
    todo=$(files | awk -v n="$1" '$5 == n')
    [ -n "$todo" ] || { say "  this TV has no files for it"; return 0; }
    stop_players
    echo "$todo" | { while read -r k t o p opt; do
        if [ "$2" = on ] && ! mounted "$ROOT$t"; then
            mount -o bind "$DATA/patched/$(basename "$t")" "$ROOT$t" && [ "$(sha "$ROOT$t")" = "$p" ] \
                || { mounted "$ROOT$t" && umount "$ROOT$t"; say "  $k: mount failed"; exit 1; }
            say "  $t: now the copy"
        elif [ "$2" = off ] && mounted "$ROOT$t"; then
            umount "$ROOT$t" 2> /dev/null || umount -l "$ROOT$t" || { say "  could not unmount $t"; exit 1; }
            say "  $t: original again"
        fi
    done; } || die "option $1 could not be switched, please switch off and on"
}

notice_off() { notice_stop; mkdir -p "$DATA" && touch "$DATA/notice-off"; say "notice when playing: off"; }

boot() {
    trap 'touch "$BOOTED"' EXIT
    [ -d "$DATA" ] || exit 0
    tail -n 300 "$LOG" > "$LOG.new" 2> /dev/null && mv "$LOG.new" "$LOG"
    if [ -e "$DATA/boot-pending" ]; then
        rm -f "$DATA/boot-pending"; touch "$DATA/blocked"; sync
        say "autostart: the last start was interrupted, staying off until autostart is switched on again"
        exit 0
    fi
    [ -e "$DATA/blocked" ] && { say "autostart: blocked"; exit 0; }
    touch "$DATA/boot-pending"; sync
    say "autostart: TV was switched on"
    ( switch_on ); rc=$?
    if [ $rc != 0 ]; then rm -f "$DATA/boot-pending"; sync; exit $rc; fi
    setsid sh -c 'sleep "$1"; rm -f "$2"; sync' - "$BOOT_OK_AFTER" "$DATA/boot-pending" < /dev/null > /dev/null 2>&1 &
}

autostart_on() {
    [ "$(state)" != on ] && ! find_recipe original && die "unsupported: the media files of this TV are unknown"
    mkdir -p "$INITD" "$DATA" && chmod 755 "$APP/init/boot.sh" "$APP/init/truehd-ctl.sh" 2> /dev/null
    rm -f "$DATA/blocked" "$DATA/last-error"
    ln -sfn "$APP/init/boot.sh" "$LINK" && say "autostart on: $LINK -> $APP/init/boot.sh" || die "cannot create $LINK"
    say "  from the next start of the TV on, it switches on by itself (after a webOS update it stays off)"
}

autostart_off() { rm -f "$LINK" "$DATA/blocked"; say "autostart off: $LINK removed"; }

app_version() { sed -n 's/.*"version": *"\([^"]*\)".*/\1/p' "$APP/appinfo.json"; }

status() {
    s=$(state)
    echo "version=$(app_version)"
    if [ "$s" = on ]; then
        # the registry names the plugin folder: only this app's own registry counts as "on"
        if find_recipe patched; then
            want=$(sed -n 's/^PLUGIN //p' "$R")
            [ "$(sha "$DATA/$PLUGIN")" = "${want%% *}" ] || s=foreign
        else s=foreign; fi
    fi
    [ "$s" = off ] && find_recipe original
    echo "state=$s"
    if [ "$s" = on ] || [ -n "$R" ]; then echo "supported=yes"; echo "recipe=$(recipe_name "$R")"
    elif [ "$s" = off ]; then echo "supported=no"; else echo "supported=unknown"; fi
    if [ ! -L "$LINK" ]; then echo "autostart=off"; elif [ -e "$DATA/blocked" ]; then echo "autostart=blocked"; else echo "autostart=on"; fi
    [ -s "$DATA/last-error" ] && echo "error=$(head -n 1 "$DATA/last-error")"
    if [ -e "$DATA/notice-off" ]; then echo "notice=off"; else echo "notice=on"; fi
    if [ -e "$DATA/tracks-off" ]; then echo "tracks=off"; else echo "tracks=on"; fi
    # autostart switched on, but this boot has not got to it yet (the Homebrew Channel starts it a little later)
    up=${TRUEHD_UPTIME:-$(cut -d. -f1 /proc/uptime)}
    if [ -L "$LINK" ] && [ ! -e "$DATA/blocked" ] && [ ! -e "$BOOTED" ] && [ "$up" -lt 300 ]; then echo "waiting=1"; fi
    # the plugin rewrites its state file every second while it injects, and once more at the end
    [ -s "$PSTATE" ] && awk -F= '{ v[$1] = $2 }
        END { if (v["start"] != "" || v["problem"] != "")
            printf "last_start=%s\nlast_seconds=%d\nlast_atmos=%d\nlast_lost=%d\nlast_problem=%s\n",
                v["start"], v["seconds"], v["atmos"], v["lost"], v["problem"] }' "$PSTATE"
    return 0
}

cmd=${1:-status}
case "$cmd" in
    on | off | boot | autostart-on | autostart-off | notice-on | notice-off | tracks-on | tracks-off)
        [ "$(id -u)" = 0 ] || { echo "ERROR: needs root"; exit 1; }
        exec 9> "$ROOT/tmp/truehd.lock"; flock -n 9 || { echo "ERROR: another change is still running"; exit 1; } ;;
esac
case "$cmd" in
    status) status;;
    on) switch_on;;
    off) switch_off;;
    boot) boot 9>&-;;
    autostart-on) autostart_on;;
    autostart-off) autostart_off;;
    notice-on) notice_on;;
    notice-off) notice_off;;
    notice-loop) notice_loop;;
    tracks-on) option tracks on;;
    tracks-off) option tracks off;;
    log) tail -n "${2:-40}" "$LOG" 2> /dev/null; exit 0;;
    *) echo "usage: $0 status|on|off|boot|autostart-on|autostart-off|notice-on|notice-off|tracks-on|tracks-off|log"; exit 2;;
esac
