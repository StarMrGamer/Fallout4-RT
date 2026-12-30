#!/bin/bash
# devtools/build_custom.ps1 on Linux: build Fallout4_custom.exe from every source change since BASE.
# usage: build_custom.sh <your plain-code 1.10.163 Fallout4.exe>
# F4RT_TOOLCHAIN: folder with vs2012/ (tools/get_vs2012.py); the Wine prefix and the scratch worktree are made in it.
# The result holds the game's code: never share it.
set -euo pipefail
image=$(realpath "$1"); root=$(realpath "$(dirname "$0")/../.."); tc=${F4RT_TOOLCHAIN:-$HOME/.local/share/f4rt-toolchain}
base=${BASE:-00cee10bb6d00c76f442f3a86f49d6588ce77835}; wt=$tc/worktree   # the scratch folder is reset every time
export F4_MSVC_ROOT=${F4_MSVC_ROOT:-$tc/vs2012} F4_MSVC_PREFIX=${F4_MSVC_PREFIX:-$tc/wineprefix}
[ -e "$wt" ] || git -C "$root" worktree add --detach "$wt" "$base"
git -C "$wt" reset -q --hard "$base"; git -C "$wt" clean -fdq
git -C "$root" diff "$base" --output="$tc/changes.patch" -- src include build
[ ! -s "$tc/changes.patch" ] || git -C "$wt" apply --whitespace=nowarn "$tc/changes.patch"
cd "$root/f4_decomp_exe-main"
python3 tools/custom_exe.py --image "$image" --source "$wt" --jobs "${JOBS:-8}"
python3 "$root/devtools/add_dpi_manifest.py" .local/Fallout4_custom.exe
ls -l .local/Fallout4_custom.exe
