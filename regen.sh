#!/usr/bin/env bash
# Regenerate jump tables, configs and recompiled C++ for both Burnout CRASH!
# modules (DEFAULT.XEX and DLL/CRASH.DLL.XEX). Uses the tools that
# tools/build_tools.bat builds into build/recomp (TOOLS=<build dir> to override).
set -euo pipefail
cd "$(dirname "$0")"
TOOLS=${TOOLS:-build/recomp}
XENON=XenonRecomp
RECOMP=${RECOMP:-$TOOLS/XenonRecomp/XenonRecomp/XenonRecomp.exe}
for t in "$TOOLS/SwitchScan.exe" "$RECOMP"; do
    [ -f "$t" ] || { echo "missing $t: run tools\\build_tools.bat first"; exit 1; }
done

mkdir -p work
# No -I for xex_image.py: it would hide the cryptography package when that was installed with
# "pip install --user", which is how the installer adds it.
[ -f work/image.bin ] || python tools/xex_image.py game/DEFAULT.XEX work/image.bin
[ -f work/dll_image.bin ] || python tools/xex_image.py game/DLL/CRASH.DLL.XEX work/dll_image.bin

regen() {  # name xex
    local name=$1 xex=$2
    touch config/hints_$name.txt config/leaf_$name.txt
    "$TOOLS/SwitchScan.exe" "$xex" config/${name}_switch_tables.toml config/hints_$name.txt > work/switchscan_$name.log
    local fns
    fns=$(grep "{ address" work/switchscan_$name.log | cat - config/leaf_$name.txt | awk 'NF && !seen[$4]++')
    sed '/^# @FUNCTIONS@/,$d' config/$name.toml.in > config/$name.toml
    {
        echo "functions = ["
        echo "$fns"
        echo "]"
        sed '1,/^# @FUNCTIONS@/d' config/$name.toml.in
    } >> config/$name.toml
    rm -rf ppc/$name && mkdir -p ppc/$name
    "$RECOMP" config/$name.toml "$XENON/XenonUtils/ppc_context.h" > work/recomp_$name.log 2>&1 || {
        echo "$name: XenonRecomp failed, see work/recomp_$name.log"; tail -5 work/recomp_$name.log; return 1; }
    if [ "$name" = dll ]; then
        # Both modules generate the same helper names; give the DLL's a suffix
        # so the two can link into one program.
        sed -i -E 's/(__(save|rest)(gprlr|fpr|vmx)_[0-9]+)\b/\1_dll/g; s/_xstart\b/_xstart_dll/g; s/\bPPCFuncMappings\b/PPCFuncMappingsDll/g' ppc/dll/*.cpp ppc/dll/*.h
    fi
    echo "== $name"
    head -4 work/switchscan_$name.log
    echo "unrecognized instructions: $(grep -c Unrecognized work/recomp_$name.log || true)"
    echo "switch errors:             $(grep -c 'ERROR: Switch' work/recomp_$name.log || true)"
    echo "output files:              $(ls ppc/$name | wc -l)"

    # Functions reachable only through data pointers (vtables) that .pdata
    # misses; accumulated in config/leaf_<name>.txt. Re-run if any are found.
    local image=work/image.bin
    [ "$name" = dll ] && image=work/dll_image.bin
    python -I tools/leafscan.py $image ppc/$name/ppc_func_mapping.cpp config/${name}_switch_tables.toml $name > work/leafscan_$name.txt
    if [ -s work/leafscan_$name.txt ]; then
        echo "leafscan: $(wc -l < work/leafscan_$name.txt) new leaf functions in $name, re-run regen.sh $name"
        cat work/leafscan_$name.txt >> config/leaf_$name.txt
    fi
}

# Modules to regenerate: arguments, default both (regenerating rewrites every
# file of a module, so its whole library recompiles).
for m in ${@:-exe dll}; do
    case $m in
        exe) regen exe game/DEFAULT.XEX ;;
        dll) regen dll game/DLL/CRASH.DLL.XEX ;;
        *) echo "unknown module $m"; exit 1 ;;
    esac
done
