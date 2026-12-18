#!/bin/bash
# Runs INSIDE the x86 test container (docker/Dockerfile.test-x86), see plugin/test.sh.
# Tests the ES injection (inject.c): a stand-in sink (fakesink/filesink, through
# TRUEHDMAT_INJECT_FACTORY) gets the caps lgaudiodec sets for MAT. As a stand-in for
# den lgaudiodec-Eingang dient ein identity-Element (TRUEHDMAT_INJECT_DECODER=identity),
# which sees the MAT frames ~0.7 s before they are played (as measured on the TV); a 15 s queue
# before the packer lets it run far ahead, as on the TV.
set -uo pipefail
TOP=/work/plugin
MKV=/tmp/truehd-test.mkv
W=/tmp/inj
rm -rf $W; mkdir -p $W/plugin
FAIL=0
pass() { echo "  PASS  $*"; }
fail() { echo "  FAIL  $*"; FAIL=1; }

echo "== Build"
gcc -std=gnu99 -O2 -fPIC -shared -Wall -Wextra -Wno-unused-parameter -Werror \
    $(pkg-config --cflags gstreamer-1.0) -o $W/plugin/libgsttruehdmat.so \
    $TOP/src/gsttruehdmat.c $TOP/src/matpack.c $TOP/src/inject.c $(pkg-config --libs gstreamer-1.0) || exit 1
gcc -std=c99 -O2 -o $W/test_matpack $TOP/test/test_matpack.c $TOP/src/matpack.c || exit 1
gcc -std=gnu99 -O2 -fPIC -shared -Wall $(pkg-config --cflags gstreamer-base-1.0) -o $W/plugin/libgstlgtestslowsink.so \
    $TOP/test/slowsink.c $(pkg-config --libs gstreamer-base-1.0) || exit 1
export GST_PLUGIN_PATH=$W/plugin GST_REGISTRY=$W/registry.bin
# about 60 s of TrueHD from the sample (the sample repeated, as mkvmerge appends it)
set -- /samples/truehd.thd; for i in 1 2 3 4 5 6; do set -- "$@" + /samples/truehd.thd; done
mkvmerge -q -o $MKV "$@" || exit 1
mkvextract -q $MKV tracks 0:$W/a.thd || exit 1
$W/test_matpack $W/a.thd $W/ref_C.bin 1 0 none > /dev/null || exit 1     # IEC 61937, big-endian

# caps as set by lgaudiodec for MAT (decoded caps), 10 ms PCM buffers
CAPS_MAT='audio/x-raw,format=S32LE,rate=48000,channels=10,layout=interleaved,channel-mask=(bitmask)0,es=(boolean)true,codec-str=(string)mat,data-rate=(int)192000,data-channels=(int)8,sample-number=(int)-1,au-length=(int)-1,data-bps=(int)16'
CAPS_EAC3=${CAPS_MAT/codec-str=(string)mat/codec-str=(string)eac3}
# as seen on the TV (a race in lgaudiodec): codec=22, but no codec-str
CAPS_NOSTR=${CAPS_MAT/codec-str=(string)mat,/codec=(uint)22,}

# run NAME MODE TARGET(fakesink|filesink) CAPS SECONDS [extra conf lines] [PCM buffer size]
run() {
    local name=$1 mode=$2 target=$3 caps=$4 secs=$5 extra=${6:-} spb=${7:-480}
    local nbuf=$(((secs + 10) * 48000 / spb))     # the stand-in sink runs longer than the test
    printf 'iec61937=0\nbyte-swap=0\noutput-name=audio/x-truehd\nlog=%s\ninject=%s\n%b' \
        "$W/$name.log" "$mode" "$extra" > $W/$name.conf
    local sinkdesc packsink
    if [ "$target" = lgtestslowsink ]; then
        sinkdesc="lgtestslowsink name=asink"
        packsink="filesink location=/dev/null sync=true"
    elif [ "$target" = filesink ]; then
        sinkdesc="filesink name=asink location=$W/$name.bin sync=true"
        packsink="fakesink sync=true"
    else
        sinkdesc="fakesink name=asink sync=true silent=false ${SINKPROPS:-}"
        packsink="filesink location=/dev/null sync=true"
    fi
    local Q='max-size-bytes=0 max-size-buffers=0'
    # SIGINT after SECONDS s: gst-launch stops the pipeline (PAUSED->READY), packer and
    # injection write "stats (stop)"
    TRUEHDMAT_CONF=$W/$name.conf TRUEHDMAT_INJECT_FACTORY=$target TRUEHDMAT_INJECT_DECODER=identity \
    timeout -s INT $secs gst-launch-1.0 -v \
        filesrc location=$MKV ! matroskademux name=d d.audio_0 ! queue $Q max-size-time=15000000000 \
        ! truehdmatpack ! identity name=dec ! queue $Q max-size-time=700000000 ! $packsink \
        audiotestsrc wave=silence samplesperbuffer=$spb num-buffers=$nbuf ! "$caps" ! ${PRESINK:-} $sinkdesc \
        > $W/$name.out 2>&1
    echo "   ($name: exit $?)"
}

echo "== 1. inject=mat, target fakesink (caps, timestamps, flag)"
run mat mat fakesink "$CAPS_MAT" 12
grep -q 'inject: attached to sink asink' $W/mat.log && pass "sink found" || fail "sink not found"
grep -q 'inject: attached to decoder dec' $W/mat.log && grep -q 'input caps (raw MAT big-endian, frames usable)' $W/mat.log \
    && pass "decoder input found, raw MAT frames recognised" || fail "decoder input not found"
grep -qE 'caps rewritten(: sample-number -1 -> 960, au-length -1 -> 240| \(sent from)' $W/mat.log && pass "caps rewritten (log)" || fail "caps not rewritten"
grep -q 'asink.GstPad:sink: caps = .*sample-number=(int)960, au-length=(int)240' $W/mat.out && pass "sink has caps with 960/240" || fail "sink without 960/240"
grep -q 'first injection: 61440 bytes.*first bytes f8 72 4e 1f 00 16 ef f0' $W/mat.log && pass "first burst: preamble BE F8 72 4E 1F 00 16 EF F0" || fail "first burst wrong"
python3 - $W/mat.out <<'EOF'
import re, sys
t = open(sys.argv[1], errors='replace').read()
ch = re.findall(r'chain   \*+ \(asink:sink\) \((\d+) bytes, dts: [^,]*, pts: (\d+):(\d+):([\d.]+), duration: ([^,]*),.*?flags: ([0-9a-f]+)', t)
inj = [(int(a)*3600+int(b)*60+float(c), d, f) for n, a, b, c, d, f in ch if n == '61440']
pcm = [1 for n, *_ in ch if n == '19200']
print('   injected bursts: %d, PCM buffers: %d' % (len(inj), len(pcm)))
ok = len(inj) > 400
steps = [round((y[0] - x[0]) * 1000, 3) for x, y in zip(inj, inj[1:])]
bad = [s for s in steps if abs(s - 20.0) > 0.01]
flags_ok = all(int(f, 16) & 0x200000 for _, _, f in inj)
dur_ok = all(d == '0:00:00.020000000' for _, d, _ in inj)
print('   steps: %s, flag 0x200000 everywhere: %s, duration 20 ms everywhere: %s' % ('all 20 ms' if not bad else '%d differ' % len(bad), flags_ok, dur_ok))
sys.exit(0 if ok and not bad and flags_ok and dur_ok else 1)
EOF
[ $? = 0 ] && pass "bursts with 20 ms PTS, ES flag, duration" || fail "bursts/PTS/flag wrong"
grep -E 'inject: (start|stats \(stop\))' $W/mat.log | sed 's/^.*inject: /     /' | cut -c1-260
grep -q 'stats (stop):.* runaway=0 overflow=0 .*chain_errors=0 ' $W/mat.log && pass "no overflow, nothing dropped, no error when stopping (packer 15 s ahead)" || fail "overflow, drops or errors"
N=$(sed -n 's/.*stats (stop):.* injected=\([0-9]*\) .*/\1/p' $W/mat.log)
sed 's/^/     state: /' $W/mat.state 2>/dev/null | tr '\n' ' '; echo
grep -qx 'ended=1' $W/mat.state && grep -qx "seconds=$((${N:-0} / 50))" $W/mat.state && grep -qx 'lost=0' $W/mat.state \
    && grep -qE '^start=[0-9]{4}-.*Z$' $W/mat.state && grep -qE '^updated=[0-9]{10}$' $W/mat.state \
    && grep -qE '^atmos=[01]$' $W/mat.state && [ "${N:-0}" -gt 400 ] \
    && pass "state file for the app (ended=1, seconds=$((${N:-0} / 50)))" || fail "state file missing or wrong"

echo "== 2. inject=mat, target filesink (bytes against the reference)"
run bytes mat filesink "$CAPS_MAT" 12
python3 - $W/bytes.bin $W/ref_C.bin <<'EOF'
import sys
d = open(sys.argv[1], 'rb').read(); ref = open(sys.argv[2], 'rb').read()
P = 61440
pre = b'\xf8\x72\x4e\x1f\x00\x16\xef\xf0'
refb = [ref[i:i+P] for i in range(0, len(ref) - P + 1, P)]
idx = {b: i for i, b in enumerate(refb)}
pos = []; i = d.find(pre)
while i >= 0:
    pos.append(i); i = d.find(pre, i + P)
got = [idx.get(d[p:p+P], -1) for p in pos]
print('   bursts in the output: %d, identical with the reference: %d' % (len(got), sum(g >= 0 for g in got)))
seq = all(b == a + 1 for a, b in zip(got, got[1:]))
print('   consecutive without gaps: %s (reference index %d..%d)' % (seq, got[0] if got else -1, got[-1] if got else -1))
sys.exit(0 if got and all(g >= 0 for g in got) and seq else 1)
EOF
[ $? = 0 ] && pass "payload byte-identical with packing C (ffmpeg -spdif_flags be)" || fail "payload differs"

echo "== 3. inject=zero"
run zero zero fakesink "$CAPS_MAT" 6
grep -q 'first injection: 61440 bytes.*first bytes 00 00 00 00 00 00 00 00 00 00' $W/zero.log && pass "zero bursts injected" || fail "no zero bursts"

echo "== 4. inject=off (observe only)"
run off off fakesink "$CAPS_MAT" 4
grep -q 'sink caps (MAT ES 8ch/192k' $W/off.log && pass "caps recognised" || fail "caps not recognised"
! grep -q 'caps rewritten\|first injection' $W/off.log && pass "nothing changed or injected" || fail "off interfered"
grep -q 'asink.GstPad:sink: caps = .*sample-number=(int)-1' $W/off.out && pass "sink keeps -1" || fail "sink caps changed"

echo "== 5. caps not MAT (codec-str=eac3)"
run eac3 mat fakesink "$CAPS_EAC3" 6
grep -q 'not MAT ES 8ch/192k, no injection' $W/eac3.log && ! grep -q 'first injection' $W/eac3.log \
    && pass "no injection without MAT caps" || fail "injection despite wrong caps"
[ ! -e $W/eac3.state ] && pass "no state file without injection" || fail "state file without injection"

echo "== 6. inject-max-seconds=3"
run max mat fakesink "$CAPS_MAT" 8 'inject-max-seconds=3\n'
grep -q 'inject-max-seconds (3 s) reached' $W/max.log && pass "stopped after 3 s" || fail "time limit has no effect"

echo "== 7. stop file /tmp/truehdmat-stop"
rm -f /tmp/truehdmat-stop
( sleep 4; touch /tmp/truehdmat-stop ) &
run stop mat fakesink "$CAPS_MAT" 8
wait; rm -f /tmp/truehdmat-stop
grep -q 'truehdmat-stop exists: injection stopped' $W/stop.log && pass "stop file works" || fail "stop file has no effect"

echo "== 9. sink buffers only every 200 ms (like the stalls on the TV)"
run stall mat fakesink "$CAPS_MAT" 10 '' 9600
python3 - $W/stall.out $W/stall.log <<'EOF2'
import re, sys
t = open(sys.argv[1], errors='replace').read(); log = open(sys.argv[2]).read()
pts = [int(a)*3600+int(b)*60+float(c) for n, a, b, c in re.findall(r'chain   \*+ \(asink:sink\) \((\d+) bytes, dts: [^,]*, pts: (\d+):(\d+):([\d.]+)', t) if n == '61440']
steps = [round((y - x) * 1000, 3) for x, y in zip(pts, pts[1:])]
bad = [s for s in steps if abs(s - 20.0) > 0.01]
m = re.search(r'stats \(stop\):.*?injected=(\d+) runaway=(\d+).*?lag=([-\d.]+)\.\.([-\d.]+) ms.*?catchup_calls=(\d+)', log)
print('   bursts %d, gaps in the PTS grid: %d, log: %s' % (len(pts), len(bad), m.group(0)[:160] if m else '-'))
sys.exit(0 if len(pts) > 400 and not bad and m and m.group(2) == '0' else 1)
EOF2
[ $? = 0 ] && pass "caught up without gaps, nothing dropped" || fail "gaps/drops with a stalling sink"

echo "== 10. decoder gets no raw MAT (iec61937=1)"
run iec mat fakesink "$CAPS_MAT" 4 'iec61937=1\n'
grep -q 'not raw MAT, frames not used' $W/iec.log && ! grep -q 'first injection' $W/iec.log \
    && pass "no injection without raw MAT frames" || fail "injection despite wrong format"

echo "== 11. eARC output type fits (ct 6, mo 0)"
TRUEHDMAT_EARC_FAKE="2 6 0 0 0" run earc6 mat fakesink "$CAPS_MAT" 6
grep -q 'eARC output type st(2) ct(6) cn(0) sr(0) mo(0): bypass to eARC, injection allowed' $W/earc6.log \
    && grep -q 'first injection' $W/earc6.log && pass "injected at ct 6/mo 0" || fail "ct 6/mo 0 not recognised"
grep -qx 'problem=' $W/earc6.state && pass "no problem in the state file" || fail "problem reported although the output fits"

echo "== 12. eARC output type does not fit (ct 1, mo 1 = mixed PCM)"
TRUEHDMAT_EARC_FAKE="2 1 0 0 1" run earc1 mat fakesink "$CAPS_MAT" 9
grep -q 'no bypass to eARC (needs ct 6/7 and mo 0), bursts are dropped' $W/earc1.log && ! grep -q 'first injection' $W/earc1.log \
    && grep -qE 'stats \(stop\):.* gated=[1-9]' $W/earc1.log && pass "nothing injected, due bursts dropped" || fail "injection despite ct 1/mo 1"
sed 's/^/     state: /' $W/earc1.state 2>/dev/null | tr '\n' ' '; echo
grep -q 'no injection for 5 s of playback: the sound output is mixed' $W/earc1.log \
    && grep -qx 'problem=decoded' $W/earc1.state && grep -qx 'start=' $W/earc1.state && grep -qx 'seconds=0' $W/earc1.state \
    && pass "after 5 s: problem=decoded in the state file for the app" || fail "playback without passthrough not reported"

echo "== 13. eARC output type not readable (a PC has no LG device)"
run earcna mat fakesink "$CAPS_MAT" 4
grep -q 'eARC output type not readable.*injecting anyway, only the watchdog protects' $W/earcna.log \
    && grep -q 'first injection' $W/earcna.log && pass "auto: injection with a note" || fail "auto without device wrong"
run earcyes mat fakesink "$CAPS_MAT" 4 'inject-earc-check=yes\n'
grep -q 'no injection (inject-earc-check=yes)' $W/earcyes.log && ! grep -q 'first injection' $W/earcyes.log \
    && pass "yes: no injection without a readable output type" || fail "yes without device wrong"

echo "== 14. watchdog: the sink hangs 300 ms on every ES buffer, limit 200 ms"
run wd mat lgtestslowsink "$CAPS_MAT" 6 'inject-watchdog-ms=200\n'
grep -q 'watchdog: handing a burst to the sink took .* injection stopped for this playback' $W/wd.log \
    && grep -qE 'stats \(stop\):.* watchdog=1 ' $W/wd.log && pass "the watchdog stops the injection" || fail "watchdog has no effect"
grep -qx 'problem=watchdog' $W/wd.state && pass "problem=watchdog in the state file" || fail "watchdog not reported to the app"

echo "== 15. permanent switch-off: inject.disabled next to the plugin"
touch $W/plugin/inject.disabled
run dis mat fakesink "$CAPS_MAT" 4
rm -f $W/plugin/inject.disabled
grep -q 'inject.disabled exists: injection disabled' $W/dis.log && ! grep -q 'first injection' $W/dis.log \
    && pass "no injection" || fail "inject.disabled has no effect"

echo "== 16. log: UTC timestamps, log-level normal/debug"
head -1 $W/mat.log | grep -qE '^[0-9]{4}-[0-9]{2}-[0-9]{2}T[0-9]{2}:[0-9]{2}:[0-9]{2}\.[0-9]{3}Z \[pid' \
    && pass "timestamps in UTC (…Z)" || fail "timestamps not UTC: $(head -c 40 $W/mat.log)"
[ "$(grep -c 'stats (periodic)' $W/mat.log)" = 0 ] && pass "normal: no stats line in 12 s (every 60 s)" || fail "normal: too many stats lines"
run dbg mat fakesink "$CAPS_MAT" 12 'log-level=debug\n'
[ "$(grep -c 'inject: stats (periodic)' $W/dbg.log)" -ge 1 ] && pass "debug: stats every 5 s" || fail "debug: no stats"

echo "== 17. caps without codec-str, but codec=22 (a race in lgaudiodec)"
run nostr mat fakesink "$CAPS_NOSTR" 6
grep -qE 'caps rewritten(: codec-str \(missing\) -> mat, sample-number -1 -> 960| \(sent from)' $W/nostr.log \
    && grep 'asink.GstPad:sink: caps = ' $W/nostr.out | grep 'codec-str=(string)mat' | grep -q 'sample-number=(int)960' \
    && grep -q 'first injection' $W/nostr.log && pass "codec-str added, injected" || fail "caps without codec-str not handled"

echo "== 18. decoder gets MAT, the sink does not (eac3 caps): a clear warning"
grep -q 'WARNING: the decoder gets raw MAT for 3 s, but the audio sink has es=1 codec=0 codec-str=eac3' $W/eac3.log \
    && pass "warning with the reason in the log" || fail "no warning when MAT caps are missing"

echo "== 19. placeholder caps (DUMMY) before the MAT caps: injection pauses, the queue stays"
PRESINK="lgtestdummycaps !" run dummy mat fakesink "$CAPS_MAT" 6
grep -q 'asink.GstPad:sink: caps = .*DUMMY=(int)1' $W/dummy.out \
    && grep -q 'asink.GstPad:sink: caps = .*format=(string)S8, .*channels=(int)8' $W/dummy.out \
    && ! grep -q 'queued bursts dropped' $W/dummy.log \
    && grep -q 'first injection: 61440 bytes, pts 0:00:00.000000000' $W/dummy.log \
    && pass "DUMMY caps first, first injection pts 0, nothing dropped" \
    || { fail "DUMMY caps: bursts lost or not injected"; grep -E 'caps|first injection|dropped' $W/dummy.log | cut -c1-200; }

echo "== 20. TrueHD track not selected (packer output not linked): no error"
printf 'iec61937=0\nbyte-swap=0\noutput-name=audio/x-truehd\nlog=%s\ninject=off\n' "$W/nl.log" > $W/nl.conf
TRUEHDMAT_CONF=$W/nl.conf timeout -s INT 4 gst-launch-1.0 filesrc location=$MKV ! matroskademux name=d \
    d.audio_0 ! queue ! truehdmatpack > $W/nl.out 2>&1
grep -q 'output not linked (TrueHD track not selected), packing continues' $W/nl.log \
    && grep -qE 'stats \(stop\): .* errors=0 not_linked=[1-9]' $W/nl.log \
    && pass "not-linked counted, errors=0" || { fail "not-linked counted as an error"; grep -E 'linked|stats' $W/nl.log | cut -c1-200; }

echo "== 21. the player pauses (buffering/pause) while a burst is handed over: the watchdog stays quiet"
gcc -std=gnu99 -O2 -Wall $(pkg-config --cflags gstreamer-1.0) -o $W/pausetest $TOP/test/pausetest.c \
    $(pkg-config --libs gstreamer-1.0) || exit 1
printf 'iec61937=0\nbyte-swap=0\noutput-name=audio/x-truehd\nlog=%s\ninject=mat\ninject-watchdog-ms=200\n' "$W/pause.log" > $W/pause.conf
QQ='max-size-bytes=0 max-size-buffers=0'
TRUEHDMAT_CONF=$W/pause.conf TRUEHDMAT_INJECT_FACTORY=fakesink TRUEHDMAT_INJECT_DECODER=identity timeout 60 $W/pausetest \
    "filesrc location=$MKV ! matroskademux name=d d.audio_0 ! queue $QQ max-size-time=15000000000 ! truehdmatpack ! identity name=dec ! queue $QQ max-size-time=700000000 ! filesink location=/dev/null sync=true audiotestsrc wave=silence samplesperbuffer=480 ! $CAPS_MAT ! fakesink name=asink sync=true" \
    12 400 700 > $W/pause.out 2>&1
grep -E 'running time|watchdog:|stats \(stop\)' $W/pause.log | sed 's/^.*inject: /     /' | cut -c1-170
N=$(sed -n 's/.*inject: stats (stop):.* injected=\([0-9]*\).*/\1/p' $W/pause.log)
grep -q 'playback was paused .* injection continues' $W/pause.log && ! grep -q 'injection stopped' $W/pause.log \
    && grep -qE 'stats \(stop\):.* runaway=0 overflow=0 .*watchdog=0 ' $W/pause.log && [ "${N:-0}" -ge 380 ] \
    && pass "12 pauses of 400 ms, injection goes on ($N bursts)" || fail "a pause stops the injection (injected=${N:-?})"

echo "== 22. after a seek: PCM timestamp 0 lies before the segment (10 s)"
for m in on off; do
    PRESINK="lgtestzeropts !" run clip$m mat fakesink "$CAPS_MAT" 5 "inject-pcm-clip=$m\ninject-lead-ms=1\n"
    eval "C$m=\$(grep -c '(19200 bytes.*pts: 0:00:10.000000000' $W/clip$m.out)"
done
echo "     rendered PCM buffers: clip=on $Con, clip=off $Coff"
[ "$Con" -ge 300 ] && [ "$Coff" -eq 0 ] && grep -q 'are lifted to the segment start' $W/clipon.log \
    && grep -q 'first injection: 61440 bytes, pts 0:00:10.0' $W/clipon.log \
    && pass "PCM is no longer dropped after a seek" || { fail "PCM timestamps after a seek"; grep -m3 'chain' $W/clipon.out | cut -c1-250; }

echo "== 8. invalid configuration -> off"
run bad mat-typo fakesink "$CAPS_MAT" 3
grep -q 'invalid inject=mat-typo' $W/bad.log && ! grep -q 'first injection' $W/bad.log \
    && pass "typo -> off" || fail "typo not caught"

echo
[ $FAIL = 0 ] && echo "ALL PASSED" || echo "FAILED"
exit $FAIL
