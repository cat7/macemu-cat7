#!/bin/bash
#
#  build_universal_app.sh - Build a self-contained, universal SheepShaver.app
#  and "SheepShaver Settings.app"
#
#  Produces SheepShaver.app with an arm64 slice (macOS 11.0 and later,
#  interpreter) and an x86_64 slice (macOS 10.13 and later, JIT), and with
#  SDL3 and libusb built from source and bundled in Contents/Frameworks, so it
#  runs on Macs without Homebrew. The app is ad-hoc signed, not notarized.
#
#  Usage: build_universal_app.sh [work dir]     (default: ./build-universal)
#  The results are in <work dir>/out.
#
#  Needs Xcode (or its command line tools), cmake, autoconf, automake,
#  pkg-config and Rosetta 2 on an Apple Silicon Mac. Homebrew's own SDL3 and
#  libusb are not used: they are built for the host's macOS version only.
#  Set CLEAN=1 to rebuild everything, including the libraries.
#

set -euo pipefail

SDL_VERSION=3.4.16
LIBUSB_VERSION=1.0.30
MIN_ARM64=11.0          # first macOS for Apple Silicon
MIN_X86_64=10.13        # SDL3's lowest supported macOS

REPO=$(cd "$(dirname "$0")/../../.." && pwd)
WORK=$(mkdir -p "${1:-build-universal}" && cd "${1:-build-universal}" && pwd)
JOBS=$(sysctl -n hw.ncpu)
DEPS=$WORK/deps

log() { printf '\n=== %s\n' "$*"; }
die() { printf 'ERROR: %s\n' "$*" >&2; exit 1; }

for tool in cmake autoconf automake pkg-config lipo install_name_tool codesign; do
	command -v $tool >/dev/null || die "$tool not found"
done
arch -x86_64 /usr/bin/true 2>/dev/null || die "Rosetta 2 is needed to configure the x86_64 slice"
[ "${CLEAN:-0}" = 1 ] && rm -rf "$WORK"/{src,deps,deps-*,b-*,tree-*,out}
mkdir -p "$WORK/src"

min_for() { [ "$1" = arm64 ] && echo $MIN_ARM64 || echo $MIN_X86_64; }

# ---- Libraries (built once, kept in $WORK/deps) ----

if [ ! -f "$DEPS/lib/libSDL3.0.dylib" ]; then
	log "SDL $SDL_VERSION (universal, macOS $MIN_X86_64+)"
	cd "$WORK/src"
	[ -d SDL3-$SDL_VERSION ] || curl -fsSL "https://github.com/libsdl-org/SDL/releases/download/release-$SDL_VERSION/SDL3-$SDL_VERSION.tar.gz" | tar xz
	rm -rf "$WORK/b-sdl" && mkdir -p "$WORK/b-sdl" && cd "$WORK/b-sdl"
	cmake "$WORK/src/SDL3-$SDL_VERSION" -DCMAKE_BUILD_TYPE=Release \
		"-DCMAKE_OSX_ARCHITECTURES=arm64;x86_64" -DCMAKE_OSX_DEPLOYMENT_TARGET=$MIN_X86_64 \
		-DCMAKE_INSTALL_PREFIX="$DEPS" -DSDL_TESTS=OFF -DSDL_EXAMPLES=OFF -DSDL_STATIC=OFF >cmake.log
	cmake --build . -j $JOBS >build.log
	cmake --install . >install.log
fi

if [ ! -f "$DEPS/lib/libusb-1.0.0.dylib" ]; then
	log "libusb $LIBUSB_VERSION (one build per architecture, then merged)"
	cd "$WORK/src"
	[ -d libusb-$LIBUSB_VERSION ] || curl -fsSL "https://github.com/libusb/libusb/releases/download/v$LIBUSB_VERSION/libusb-$LIBUSB_VERSION.tar.bz2" | tar xj
	for a in arm64 x86_64; do
		rm -rf "$WORK/b-usb-$a" && mkdir -p "$WORK/b-usb-$a" && cd "$WORK/b-usb-$a"
		host=$([ $a = arm64 ] && echo aarch64 || echo x86_64)-apple-darwin
		"$WORK/src/libusb-$LIBUSB_VERSION/configure" --prefix="$WORK/deps-usb-$a" --host=$host --disable-static \
			CFLAGS="-arch $a -O2 -mmacosx-version-min=$(min_for $a)" LDFLAGS="-arch $a -mmacosx-version-min=$(min_for $a)" >configure.log
		make -j $JOBS >build.log && make install >install.log
	done
	mkdir -p "$DEPS/include" "$DEPS/lib/pkgconfig"
	cp -R "$WORK/deps-usb-arm64/include/"* "$DEPS/include/"
	sed "s#$WORK/deps-usb-arm64#$DEPS#" "$WORK/deps-usb-arm64/lib/pkgconfig/libusb-1.0.pc" >"$DEPS/lib/pkgconfig/libusb-1.0.pc"
	lipo -create "$WORK"/deps-usb-{arm64,x86_64}/lib/libusb-1.0.0.dylib -output "$DEPS/lib/libusb-1.0.0.dylib"
	install_name_tool -id @rpath/libusb-1.0.0.dylib "$DEPS/lib/libusb-1.0.0.dylib"
	ln -sf libusb-1.0.0.dylib "$DEPS/lib/libusb-1.0.dylib"
fi

# ---- SheepShaver, one build tree per architecture ----

export PKG_CONFIG_PATH=$DEPS/lib/pkgconfig PKG_CONFIG_LIBDIR=$DEPS/lib/pkgconfig

for a in arm64 x86_64; do
	min=$(min_for $a)
	log "SheepShaver $a (macOS $min+)"
	tree=$WORK/tree-$a
	mkdir -p "$tree"
	# A copy of the sources: the configure scripts build in place
	rsync -a --delete --exclude .git --exclude obj/ --exclude '*.o' --exclude '*.app' \
		--exclude build-universal "$REPO/BasiliskII" "$REPO/SheepShaver" "$tree/"
	cd "$tree/SheepShaver/src/Unix"
	[ -x configure ] || NO_CONFIGURE=1 ./autogen.sh >autogen.log 2>&1
	if [ $a = arm64 ]; then jit=--disable-jit; run=; else jit=--enable-jit; run="arch -x86_64"; fi
	cc="-arch $a -mmacosx-version-min=$min"
	export MACOSX_DEPLOYMENT_TARGET=$min
	rm -f config.cache
	$run ./configure ac_cv_prog_cc_c23=no --enable-sdl-video --enable-sdl-audio --with-sdl3 \
		--with-bincue --disable-vosf --with-libusb $jit \
		CC="clang $cc" CXX="clang++ $cc" OBJC="clang $cc" OBJCXX="clang++ $cc" >configure.log 2>&1 \
		|| die "configure failed, see $PWD/configure.log"
	mkdir -p obj
	$run make -j $JOBS SheepShaver_app >build.log 2>&1 || die "build failed, see $PWD/build.log"

	log "SheepShaver Settings $a (macOS $min+)"
	cd "$tree/BasiliskII/src/imgui_prefs"
	make EMU=sheepshaver clean >/dev/null
	$run make -j $JOBS EMU=sheepshaver CXX="clang++ $cc" >build.log 2>&1 || die "build failed, see $PWD/build.log"
done

# ---- Universal app ----

log "Assembling the universal app"
OUT=$WORK/out
APP=$OUT/SheepShaver.app
BIN=$APP/Contents/MacOS/SheepShaver
rm -rf "$OUT" && mkdir -p "$OUT"
cp -R "$WORK/tree-arm64/SheepShaver/src/Unix/SheepShaver.app" "$APP"
rm -rf "$APP/Contents/_CodeSignature"
lipo -create "$WORK"/tree-{arm64,x86_64}/SheepShaver/src/Unix/SheepShaver -output "$BIN"

mkdir -p "$APP/Contents/Frameworks"
cp "$DEPS/lib/libSDL3.0.dylib" "$DEPS/lib/libusb-1.0.0.dylib" "$APP/Contents/Frameworks/"
chmod u+w "$APP/Contents/Frameworks/"*
for old in $(otool -L "$BIN" | awk '/libusb-1\.0\.0\.dylib/ {print $1}' | sort -u); do
	[ "$old" = @rpath/libusb-1.0.0.dylib ] || install_name_tool -change "$old" @rpath/libusb-1.0.0.dylib "$BIN"
done
for rp in $(otool -l "$BIN" | awk '/cmd LC_RPATH/ {getline; getline; print $2}' | sort -u); do
	install_name_tool -delete_rpath "$rp" "$BIN"
done
install_name_tool -add_rpath @executable_path/../Frameworks "$BIN"

PLIST=$APP/Contents/Info.plist
/usr/libexec/PlistBuddy -c "Set :LSMinimumSystemVersion $MIN_X86_64" "$PLIST"
/usr/libexec/PlistBuddy -c "Delete :LSArchitecturePriority" "$PLIST" 2>/dev/null || true
/usr/libexec/PlistBuddy -c "Add :LSArchitecturePriority array" \
	-c "Add :LSArchitecturePriority:0 string arm64" -c "Add :LSArchitecturePriority:1 string x86_64" "$PLIST"

codesign --force --sign - "$APP/Contents/Frameworks/"*.dylib
codesign --force --sign - "$APP"
codesign --verify --strict "$APP"

# Nothing may still point outside the bundle or the system
if otool -L "$BIN" "$APP/Contents/Frameworks/"*.dylib | grep -E '^\s' | grep -vE '@rpath/|/usr/lib/|/System/Library/'; then
	die "the app still links to the libraries listed above"
fi

# ---- Universal settings app ----

log "Assembling the universal settings app"
SAPP="$OUT/SheepShaver Settings.app"
SBIN=$SAPP/Contents/MacOS/SheepShaverPrefs
mkdir -p "$SAPP/Contents/MacOS" "$SAPP/Contents/Resources" "$SAPP/Contents/Frameworks"
sed -e "s/BasiliskIIPrefs/SheepShaverPrefs/; s/Basilisk II Settings/SheepShaver Settings/; s/net.cebix.basiliskii.settings/net.cebix.sheepshaver.settings/; s/BasiliskII.icns/SheepShaver.icns/" \
	"$REPO/BasiliskII/src/imgui_prefs/Info.plist" >"$SAPP/Contents/Info.plist"
cp "$REPO/SheepShaver/src/MacOSX/SheepShaver.icns" "$SAPP/Contents/Resources/"
lipo -create "$WORK"/tree-{arm64,x86_64}/BasiliskII/src/imgui_prefs/SheepShaverPrefs -output "$SBIN"
strip -x "$SBIN"
cp "$DEPS/lib/libSDL3.0.dylib" "$SAPP/Contents/Frameworks/"
chmod u+w "$SAPP/Contents/Frameworks/"*
for old in $(otool -L "$SBIN" | awk '/libSDL3\.0\.dylib/ {print $1}' | sort -u); do
	[ "$old" = @rpath/libSDL3.0.dylib ] || install_name_tool -change "$old" @rpath/libSDL3.0.dylib "$SBIN"
done
for rp in $(otool -l "$SBIN" | awk '/cmd LC_RPATH/ {getline; getline; print $2}' | sort -u); do
	install_name_tool -delete_rpath "$rp" "$SBIN"
done
install_name_tool -add_rpath @executable_path/../Frameworks "$SBIN"
SPLIST=$SAPP/Contents/Info.plist
/usr/libexec/PlistBuddy -c "Set :LSMinimumSystemVersion $MIN_X86_64" "$SPLIST" 2>/dev/null \
	|| /usr/libexec/PlistBuddy -c "Add :LSMinimumSystemVersion string $MIN_X86_64" "$SPLIST"
/usr/libexec/PlistBuddy -c "Delete :LSArchitecturePriority" "$SPLIST" 2>/dev/null || true
/usr/libexec/PlistBuddy -c "Add :LSArchitecturePriority array" \
	-c "Add :LSArchitecturePriority:0 string arm64" -c "Add :LSArchitecturePriority:1 string x86_64" "$SPLIST"
codesign --force --sign - "$SAPP/Contents/Frameworks/"*.dylib
codesign --force --sign - "$SAPP"
codesign --verify --strict "$SAPP"
if otool -L "$SBIN" "$SAPP/Contents/Frameworks/"*.dylib | grep -E '^\s' | grep -vE '@rpath/|/usr/lib/|/System/Library/'; then
	die "the settings app still links to the libraries listed above"
fi

log "Done: $APP and $SAPP"
lipo -info "$BIN" "$SBIN"
