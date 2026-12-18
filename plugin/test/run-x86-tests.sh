#!/bin/bash
# Runs INSIDE the x86 test container (docker/Dockerfile.test-x86), see plugin/test.sh.
# Tests truehdmatpack with a real GStreamer 1.24 (Ubuntu): output against a reference,
# arbitrary buffer splits, config file, matroskademux timestamps, parsebin autoplugging.
set -uo pipefail
TOP=/work/plugin
SAMPLE=/samples/truehd.thd
W=/tmp/t
mkdir -p $W/plugin
FAIL=0
pass() { echo "  PASS  $*"; }
fail() { echo "  FAIL  $*"; FAIL=1; }

echo "== Build (native, against Ubuntu GStreamer $(pkg-config --modversion gstreamer-1.0))"
gcc -std=gnu99 -O2 -fPIC -shared -Wall -Wextra -Wno-unused-parameter -Werror \
    $(pkg-config --cflags gstreamer-1.0) -o $W/plugin/libgsttruehdmat.so \
    $TOP/src/gsttruehdmat.c $TOP/src/matpack.c $TOP/src/inject.c $(pkg-config --libs gstreamer-1.0) || exit 1
gcc -std=c99 -O2 -o $W/test_matpack $TOP/test/test_matpack.c $TOP/src/matpack.c || exit 1
export GST_PLUGIN_PATH=$W/plugin
export GST_REGISTRY=$W/registry.bin
gst-inspect-1.0 truehdmatpack > $W/inspect.txt 2>&1 || { cat $W/inspect.txt; exit 1; }
grep -E 'Rank|Klass|Long-name' $W/inspect.txt | sed 's/^/  /'

echo "== References (packing core, byte-identical with ffmpeg -f spdif)"
for v in 00 11 10 01; do
    $W/test_matpack $SAMPLE $W/ref_$v.bin ${v:0:1} ${v:1:1} none > /dev/null || exit 1
done
ls -l $W/ref_*.bin | awk '{print "  " $5, $9}'

echo "== 1. filesrc with split buffers, all four variants"
for bs in 3 997 4096 65536; do
    for v in 00 11 10 01; do
        rm -f $W/out.bin
        gst-launch-1.0 -q filesrc location=$SAMPLE blocksize=$bs \
            ! "audio/x-true-hd,rate=48000,channels=8" \
            ! truehdmatpack iec61937=${v:0:1} byte-swap=${v:1:1} log-file=$W/log_bs.txt \
            ! filesink location=$W/out.bin > $W/launch.txt 2>&1
        if cmp -s $W/out.bin $W/ref_$v.bin; then pass "blocksize=$bs iec61937=${v:0:1} byte-swap=${v:1:1}"
        else fail "blocksize=$bs iec61937=${v:0:1} byte-swap=${v:1:1} ($(stat -c %s $W/out.bin 2>/dev/null) bytes)"; cat $W/launch.txt; fi
    done
done

echo "== 2. Settings from truehdmat.conf next to the .so (no properties)"
cat > $W/plugin/truehdmat.conf <<EOF
# Test
iec61937=1
byte-swap=1
log=$W/log_conf.txt
EOF
rm -f $W/out.bin $W/log_conf.txt
gst-launch-1.0 -q filesrc location=$SAMPLE ! "audio/x-true-hd,rate=48000,channels=8" \
    ! truehdmatpack ! filesink location=$W/out.bin > /dev/null 2>&1
cmp -s $W/out.bin $W/ref_11.bin && pass "conf iec61937=1 byte-swap=1 takes effect" || fail "conf has no effect"
grep -q "config $W/plugin/truehdmat.conf read; iec61937=1 byte-swap=1" $W/log_conf.txt \
    && pass "log reports the configuration read" || { fail "log without configuration"; cat $W/log_conf.txt; }
sed -i 's/^iec61937=1/iec61937=0/; s/^byte-swap=1/byte-swap=0/' $W/plugin/truehdmat.conf
gst-launch-1.0 -q filesrc location=$SAMPLE ! "audio/x-true-hd,rate=48000,channels=8" \
    ! truehdmatpack ! filesink location=$W/out.bin > /dev/null 2>&1
cmp -s $W/out.bin $W/ref_00.bin && pass "a changed conf is read again by the next element" || fail "conf not read again"
echo "  -- element log (excerpt):"; sed 's/^/     /' $W/log_conf.txt | cut -c1-200 | head -12

echo "== 3. Matroska (mkvmerge) -> matroskademux -> truehdmatpack"
mkvmerge -q -o $W/sample.mkv $SAMPLE || { fail "mkvmerge"; }
rm -f $W/out.bin
gst-launch-1.0 -q filesrc location=$W/sample.mkv ! matroskademux ! truehdmatpack \
    ! filesink location=$W/out.bin > /dev/null 2>&1
cmp -s $W/out.bin $W/ref_00.bin && pass "bytes through matroskademux identical (variant A)" || fail "matroskademux output differs ($(stat -c %s $W/out.bin) bytes)"
gst-launch-1.0 -v filesrc location=$W/sample.mkv ! matroskademux ! truehdmatpack \
    ! fakesink silent=false sync=false 2>&1 | grep -E 'chain' | head -400 > $W/ts.txt
python3 - $W/ts.txt <<'EOF'
import re, sys
pts = [int(m.group(1))*3600e9+int(m.group(2))*60e9+float(m.group(3))*1e9
       for m in re.finditer(r'pts: (\d+):(\d+):([\d.]+)', open(sys.argv[1]).read())]
dur = re.findall(r'duration: (\d+:\d+:[\d.]+)', open(sys.argv[1]).read())
steps = [round(b - a) for a, b in zip(pts, pts[1:])]
print("  frames: %d, first PTS: %s ms, duration: %s, steps (ns): min %d max %d"
      % (len(pts), [round(p/1e6, 3) for p in pts[:3]], dur[0] if dur else '?', min(steps), max(steps)))
ok = len(pts) > 100 and all(abs(s - 20000000) <= 1 for s in steps)
print("  %s  PTS on the 20 ms grid" % ("PASS" if ok else "FAIL"))
sys.exit(0 if ok else 1)
EOF
[ $? -eq 0 ] || FAIL=1

echo "== 4. parsebin (autoplugging as in urisourcebin) inserts truehdmatpack"
for name in audio/x-truehd audio/x-true-hd; do
    if [ $name = audio/x-truehd ]; then
        sed -i '/^output-name=/d' $W/plugin/truehdmat.conf          # element default
    else
        echo "output-name=$name" >> $W/plugin/truehdmat.conf
    fi
    rm -f $W/log_conf.txt
    GST_DEBUG=parsebin:5 gst-launch-1.0 -v filesrc location=$W/sample.mkv ! parsebin ! fakesink \
        > $W/parsebin.txt 2>&1
    echo "  -- output name $name"
    grep -oE 'truehdmatpack[0-9]*' $W/parsebin.txt | sort -u | sed 's/^/     element: /'
    grep -q 'Skipping factory .truehdmatpack. because it was already used' $W/parsebin.txt \
        && pass "a second insertion is skipped (no loop)" || echo "     (no skip message: no further candidate for $name)"
    exposed=$(grep -E 'fakesink0.GstPad:sink: caps' $W/parsebin.txt | head -1)
    echo "$exposed" | grep -q "caps = $name, .*alignment=(string)mat" \
        && pass "parsebin exposes $name, alignment=mat" \
        || { fail "exposed caps are not $name/alignment=mat"; echo "     $exposed" | cut -c1-200; }
    grep -q "output-name=$name" $W/log_conf.txt && pass "element log reports output-name=$name" \
        || fail "element log without output-name=$name"
done

echo
[ $FAIL -eq 0 ] && echo "ALL PASSED" || echo "AT LEAST ONE TEST FAILED"
exit $FAIL
