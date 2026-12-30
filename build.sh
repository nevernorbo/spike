#!/usr/bin/env bash
# Builds dist/spike for this computer, or for another system: ./build.sh windows-x64
set -euo pipefail
cd "$(dirname "$0")"

case "${1:-$(uname -sm)}" in
  "Linux x86_64" | linux-x64) target=linux-x64 rust=x86_64-unknown-linux-gnu lib=libtinyasr.a out=spike ;;
  "Linux aarch64" | linux-arm64) target=linux-arm64 rust=aarch64-unknown-linux-gnu lib=libtinyasr.a out=spike ;;
  "Darwin arm64" | macos-arm64) target=macos-arm64 rust=aarch64-apple-darwin lib=libtinyasr.a out=spike ;;
  MINGW* | MSYS* | windows-x64) target=windows-x64 rust=x86_64-pc-windows-msvc lib=tinyasr.lib out=spike.exe ;;
  *) echo "Spike doesn't build for ${1:-$(uname -sm)}." >&2; exit 1 ;;
esac

# Rust is only needed for tinyasr. It stays in .tools, unless you have your own.
if ! command -v cargo >/dev/null; then
  export RUSTUP_HOME=$PWD/.tools/rustup CARGO_HOME=$PWD/.tools/cargo
  PATH=$CARGO_HOME/bin:$PATH
  command -v cargo >/dev/null || curl -fsSL https://sh.rustup.rs | sh -s -- -y -q --no-modify-path --profile minimal
fi

# tinyasr's source, without the models: Spike downloads those when it needs them.
commit=c2e03f26442ab2e4b9e14c3919a85eede2f86d84 src=.tools/tinyasr
if [ "$(git -C $src rev-parse HEAD 2>/dev/null)" != $commit ] || [ ! -e $src/.git ]; then
  rm -rf $src
  git init -q $src
  git -C $src remote add origin https://github.com/dkaraush/tinyasr
  git -C $src config extensions.partialClone origin
  # Through a pipe, because Git Bash on Windows would turn /src/ into a Windows path.
  printf '%s\n' /src/ /include/ /Cargo.toml /LICENSE | git -C $src sparse-checkout set --no-cone --stdin
  git -C $src fetch -q --depth 1 --filter=blob:none origin $commit
  git -C $src -c advice.detachedHead=false checkout -q FETCH_HEAD
fi
if [ ! -e .build/$rust/$commit ]; then
  command -v rustup >/dev/null && rustup -q target add $rust
  (cd $src && cargo rustc -q --release --lib --features c-api --crate-type staticlib --target $rust --target-dir ../target)
  mkdir -p .build/$rust
  cp .tools/target/$rust/release/$lib .build/$rust/
  touch .build/$rust/$commit
fi
mkdir -p .build/lib dist
cp .build/$rust/$lib .build/lib/

# Building for Windows inside WSL: use the libraries of the Visual Studio on the Windows side.
if [ $target = windows-x64 ] && [ -d /mnt/c/Windows ]; then
  newest() { ls -d "$@" 2>/dev/null | sort -V | tail -1; }
  vc=$(newest /mnt/c/Program\ Files*/Microsoft\ Visual\ Studio/*/*/VC/Tools/MSVC/*)
  kit="/mnt/c/Program Files (x86)/Windows Kits/10" sdk=$(newest "/mnt/c/Program Files (x86)/Windows Kits/10/Lib"/*)
  [ -n "$vc" ] && [ -n "$sdk" ] || { echo "Add 'Desktop development with C++' in the Visual Studio Installer." >&2; exit 1; }
  v=${sdk##*/}
  export LIB="$vc/lib/x64;$sdk/ucrt/x64;$sdk/um/x64"
  export INCLUDE="$vc/include;$kit/Include/$v/ucrt;$kit/Include/$v/shared;$kit/Include/$v/um"
fi

# For every processor, not only the newer ones that Blood picks by itself.
export BLOOD_CPU=generic
blood build spike.main --target $target --opt 2 -o dist/$out
# macOS gives the microphone and the keyboard only to an app that says what it wants them for.
if [ $target = macos-arm64 ]; then
  app=dist/Spike.app
  rm -rf $app
  mkdir -p $app/Contents/MacOS $app/Contents/Resources
  mv dist/spike $app/Contents/MacOS/spike
  cp sys/Info.plist $app/Contents/
  cp sys/spike.icns LICENSES.txt $app/Contents/Resources/
  codesign --force -s - $app
  # The window people drag Spike to Applications in.
  rm -rf .build/dmg dist/Spike.dmg
  mkdir -p .build/dmg
  cp -R $app .build/dmg/
  ln -s /Applications .build/dmg/Applications
  # Now and then macOS is still busy with the files.
  for try in 1 2 3; do hdiutil create -quiet -volname Spike -srcfolder .build/dmg -format UDZO -ov dist/Spike.dmg && break; [ $try != 3 ]; sleep 5; done
  out=Spike.dmg
fi
# Under this name the same program installs itself.
if [ $target = windows-x64 ]; then cp dist/spike.exe dist/spike-setup.exe; fi
echo "dist/$out"
