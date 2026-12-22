set -euo pipefail
git config --global --add safe.directory '*'; root=$PWD; t=$(mktemp -d)
git clone -q --depth 1 --filter=blob:none --sparse https://github.com/darlinghq/darling.git "$t/darling"
git -C "$t/darling" sparse-checkout set tools/debian tools/rpm src/buildtools
git clone -q --depth 1 https://github.com/darlinghq/cctools-port.git "$t/cctools"
mkdir -p "$t/w/debbuild/src/buildtools" "$t/w/tools" "$t/w/debian/tmp/gui" "$t/cm"
clang -w -I"$t/cctools/cctools/include" "$t/darling/src/buildtools/elfdep.c" -o "$t/w/debbuild/src/buildtools/elfdep"
# the CMake part of the change, unmodified, against this release's LLVM
{ echo 'cmake_minimum_required(VERSION 3.13)'; echo 'project(p C CXX)'; echo 'find_package(LLVM REQUIRED CONFIG)'; echo 'set(DARLING ON)'; echo 'file(WRITE ${CMAKE_BINARY_DIR}/x.cpp "")'; echo 'add_library(iridium STATIC ${CMAKE_BINARY_DIR}/x.cpp)'
  sed -n '/^# Use an llvm-config of the same major/,/^# Darling.s packages take/p' CMakeLists.txt; sed -n '/^# Darling.s packages take/,/^endif()/p' CMakeLists.txt
  echo 'get_target_property(d iridium COMPILE_DEFINITIONS)'; echo 'file(WRITE ${CMAKE_BINARY_DIR}/defs "${d}")'; } > "$t/cm/CMakeLists.txt"
cmake -S "$t/cm" -B "$t/cm/b" >/dev/null; echo "definitions: $(cat "$t/cm/b/defs")"
soname=$(sed -n 's/.*HOST_LLVM_SONAME="\([^"]*\)".*/\1/p' "$t/cm/b/defs"); [ -n "$soname" ]
i=0; for f in src/iridium/dynamic-llvm.cpp src/indium/dynamic-vk.cpp; do
  i=$((i+1)); { echo "#define HOST_LLVM_SONAME \"$soname\""; grep -E '__TEXT,__elfoptional' "$f"; } > "$t/m$i.cpp"
  clang -target arm64-apple-macos11 -ffreestanding -c "$t/m$i.cpp" -o "$t/w/debian/tmp/gui/m$i.o"
  "$t/w/debbuild/src/buildtools/elfdep" --classify "$t/w/debian/tmp/gui/m$i.o"
done
if command -v dpkg-shlibdeps; then
  ln -s "$t/darling/tools/debian" "$t/w/tools/debian"; cd "$t/w"
  printf 'Source: x\n\nPackage: darling-gui\nArchitecture: any\nDescription: x\n' > debian/control
  tools/debian/make-shlibdeps gui; echo "RESULT $(. /etc/os-release; echo "$PRETTY_NAME"): $(cat debian/darling-gui.substvars)"
  grep -q '^machoOptional:Depends=.*libllvm' debian/darling-gui.substvars; grep -q 'libvulkan1' debian/darling-gui.substvars
else
  for m in "$t"/w/debian/tmp/gui/*.o; do r=$(echo "$m" | sh "$t/darling/tools/rpm/darling-deps.req" 64 "$t/w/debbuild/src/buildtools/elfdep"); echo "RESULT $(. /etc/os-release; echo "$PRETTY_NAME"): $r -> $(rpm -q --whatprovides "$r")"; done
fi
