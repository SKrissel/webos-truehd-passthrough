#!/usr/bin/env python3
"""Copy an ipk to the TV over telnet (base64), install it and switch the new version on if it was on before."""
import base64, hashlib, pathlib, subprocess, sys
ipk = pathlib.Path(sys.argv[1]).read_bytes()
md5 = hashlib.md5(ipk).hexdigest()
b64 = base64.encodebytes(ipk).decode()
ctl = "/media/developer/apps/usr/palm/applications/de.skrworks.truehd/init/truehd-ctl.sh"
script = f"""F=/tmp/truehd-install.ipk; L=/tmp/truehd-install.log
WAS=$(sh {ctl} status 2>/dev/null | sed -n 's/^state=//p')
base64 -d > $F <<'B64EOF'
{b64}B64EOF
[ "$(md5sum < $F | cut -d' ' -f1)" = {md5} ] || {{ echo 'md5 mismatch'; false; }} && {{
: > $L
luna-send -i luna://com.webos.appInstallService/dev/install '{{"id":"de.skrworks.truehd","ipkUrl":"/tmp/truehd-install.ipk","subscribe":true}}' > $L 2>&1 &
P=$!; n=0; r=1
while [ $n -lt 300 ]; do
  if grep -qiE '"state": *"installed"' $L; then r=0; break; fi
  if grep -qiE 'failed|"returnValue": *false|errorText' $L; then break; fi
  kill -0 $P 2>/dev/null || break
  n=$((n+1)); sleep 0.2
done
kill $P 2>/dev/null; rm -f $F $L
[ $r = 0 ] && echo installed && {{ [ "$WAS" != on ] || sh {ctl} on | tail -n 1; }}; }}"""
tv = str(pathlib.Path(__file__).with_name("tv.py"))
sys.exit(subprocess.run([sys.executable, tv, script, "120"]).returncode)
