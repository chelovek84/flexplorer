#!/bin/sh
# gui_test.sh SELFTEST_BINARY - runs the GUI self-test against the fake S3
# server. Everything the app writes (settings, Trash, cache, the fake bucket)
# goes to a temporary folder that is removed afterwards.
set -u
bin=${1:-./flexplorer-selftest}
here=$(cd "$(dirname "$0")" && pwd)
work=$(mktemp -d /tmp/flexplorer-gui-XXXXXX)
port=$((20000 + $$ % 20000))

FAKE_S3_SEED=1 FAKE_S3_PAGE=5 python3 "$here/fake_s3.py" "$port" "$work/s3" >"$work/fake_s3.log" 2>&1 &
server=$!
i=0
while ! grep -q "fake S3 on" "$work/fake_s3.log" 2>/dev/null; do
	i=$((i + 1))
	[ $i -gt 50 ] && { echo "fake S3 server didn't start:"; cat "$work/fake_s3.log"; kill $server; exit 1; }
	sleep 0.1
done

: >"$work/xdg-open.log"
PATH="$here/fakebin:$PATH" \
	XDG_CONFIG_HOME="$work/config" XDG_DATA_HOME="$work/data" XDG_CACHE_HOME="$work/cache" \
	FLEX_XDG_LOG="$work/xdg-open.log" FLEX_SELFTEST_S3="http://127.0.0.1:$port" \
	timeout 240 "$bin"
status=$?

kill $server 2>/dev/null
wait $server 2>/dev/null
if grep -q Traceback "$work/fake_s3.log"; then
	echo "fake S3 server errors:"
	grep -v BrokenPipe "$work/fake_s3.log" | tail -20
fi
case "$work" in /tmp/flexplorer-gui-*) rm -r "$work" ;; esac
exit $status
