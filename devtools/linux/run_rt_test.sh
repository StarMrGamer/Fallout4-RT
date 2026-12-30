#!/bin/sh
# Run one of the ray tracing tests through Proton: run_rt_test.sh rt_test [arguments]. Own prefix, never a game's.
cd "$(dirname "$0")/../.." || exit 2
export GAMEID=umu-default WINEPREFIX="${F4_PREFIX:-$HOME/.local/share/f4rt-test-prefix}" PROTONPATH="${PROTONPATH:-GE-Proton}"
export VKD3D_SHADER_CACHE_PATH="$WINEPREFIX"
export RT_ADAPTER="${RT_ADAPTER:-Radeon}" PROTON_VERB=waitforexitandrun
mkdir -p "$WINEPREFIX" .local
n=$1; shift
exe="rt\\$n"; [ -f "rhi/out/rt/$n.exe" ] || exe=$n   # f4rhi_test.exe is one folder up
# Proton drops a console program's output, so cmd writes it to a file, shown at the end
log=".local/$n.$$.txt"; bat=".local/$n.$$.bat"
printf '@echo off\r\nrhi\\out\\%s.exe %s > .local\\%s.%s.txt 2>&1\r\nexit /b %%errorlevel%%\r\n' "$exe" "$*" "$n" "$$" > "$bat"
trap 'cat "$log" 2>/dev/null; rm -f "$bat" "$log"; exit 124' TERM INT
umu-run cmd /c ".local\\$n.$$.bat" >/dev/null 2>&1 & wait $!; code=$?
cat "$log"; rm -f "$bat" "$log"; exit $code
