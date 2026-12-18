#!/bin/sh
# Linked as /var/lib/webosbrew/init.d/truehd, run once per boot by the Homebrew Channel.
exec sh "$(dirname "$(readlink -f "$0")")/truehd-ctl.sh" boot > /dev/null 2>&1
