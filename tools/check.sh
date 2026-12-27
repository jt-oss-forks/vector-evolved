#!/bin/bash
# check.sh [work folder]: quick checks that need no game files and no build of the program. GitHub runs them on every push.
# Our changes must fit the pinned SDK, gpu/shaders.h and gpu/shaders_d3d12.h must match gpu/shaders/, and the scripts must be valid.
# Needs Git, Python 3.10, CMake and a C++ compiler. The work folder (default: a new one) keeps the shader compiler.
set -euo pipefail
root=$(cd "$(dirname "$0")/.." && pwd); cd "$root"
work=${1:-$(mktemp -d)}; mkdir -p "$work"; work=$(cd "$work" && pwd)
fail() { echo "ERROR: $*" >&2; exit 1; }

echo "== Scripts"
for f in tools/*.sh packaging/linux/AppRun; do bash -n "$f" || fail "$f is not valid"; done
for f in gpu/*.py; do python3 -c 'import ast, sys; ast.parse(open(sys.argv[1], encoding="utf-8").read())' "$f"; done
python3 -m json.tool recomplauncher.json > /dev/null
python3 -m json.tool CMakePresets.json > /dev/null

echo "== Files that do not belong here"
# Names only: what is inside must never reach a log.
if git ls-files | grep -iE '\.(xex|gw2r|key|dmp|log)$|(^|/)\.env$'; then fail "These files must not be in the repository"; fi
if git grep -lIE '\b[0-9a-z]{1,8}:[0-9a-f]{64}\b'; then fail "These files hold something like a release key"; fi

echo "== SDK changes"
version=$(sed -n 's/^version=\(v[0-9.]*\) commit=.*/\1/p' tools/build-linux.sh)
commit=$(sed -n 's/^version=v[0-9.]* commit=\([0-9a-f]\{40\}\)$/\1/p' tools/build-linux.sh)
[ -n "$version" ] && [ -n "$commit" ] || fail "tools/build-linux.sh names no SDK"
grep -qF "\$version = '$version'" tools/build-sdk.ps1 && grep -qF "\$commit = '$commit'" tools/build-sdk.ps1 ||
  fail "tools/build-sdk.ps1 and tools/build-linux.sh name different SDKs"
sdk=$work/sdk; rm -rf "$sdk"
git clone -q -c advice.detachedHead=false --depth 1 --branch "$version" https://github.com/rexglue/rexglue-sdk "$sdk"
[ "$(git -C "$sdk" rev-parse HEAD)" = "$commit" ] || fail "$version of the SDK is not $commit"
git -C "$sdk" submodule --quiet update --init --depth 1 thirdparty/sdl3 thirdparty/glslang
for f in gpu/sdk-changes/*.patch; do
  tr -d '\r' < "$f" | git -C "$sdk" apply --ignore-whitespace - || fail "$f does not fit the SDK $version"
  echo "$f fits"
done

echo "== Shaders"
python3 gpu/compile_d3d12.py --check
# Another version of the shader compiler writes other code, so it is the one of the SDK.
compiler=$work/glslang-$(git -C "$sdk/thirdparty/glslang" rev-parse HEAD)
if [ ! -x "$compiler" ]; then
  cmake -S "$sdk/thirdparty/glslang" -B "$work/build" -DCMAKE_BUILD_TYPE=Release -DENABLE_CTEST=OFF -DBUILD_TESTING=OFF > "$work/cmake.log" 2>&1 &&
    cmake --build "$work/build" --target glslangValidator --parallel >> "$work/cmake.log" 2>&1 || { tail -40 "$work/cmake.log"; fail "The shader compiler could not be built"; }
  cp "$work/build/StandAlone/glslangValidator" "$compiler"; rm -rf "$work/build"
fi
rm -rf "$work/gpu"; mkdir "$work/gpu"; cp -r gpu/compile.py gpu/shaders "$work/gpu/"
python3 "$work/gpu/compile.py" "$compiler"
cmp <(tr -d '\r' < gpu/shaders.h) "$work/gpu/shaders.h" || fail "gpu/shaders.h is old: run gpu/compile.py with glslang $("$compiler" --version | head -1)"
echo "All good"
