#!/bin/bash
#
#  build_universal_app.sh - Build a self-contained, universal BasiliskII.app
#  and "Basilisk II Settings.app"
#
#  Like SheepShaver/src/MacOSX/build_universal_app.sh: an arm64 slice (macOS
#  11.0 and later, interpreter, MPFR FPU core) and an x86_64 slice (macOS 10.13
#  and later, JIT, IEEE FPU core), with SDL3 built from source and bundled in
#  Contents/Frameworks, so the apps run on Macs without Homebrew. GMP and MPFR
#  (arm64 only) are built from source and linked statically. The apps are
#  ad-hoc signed, not notarized.
#
#  Usage: build_universal_app.sh [work dir]     (default: ./build-universal)
#  The results are in <work dir>/out.
#
#  Needs Xcode (or its command line tools), cmake, autoconf, automake,
#  pkg-config and Rosetta 2 on an Apple Silicon Mac. Homebrew's own SDL3,
#  GMP and MPFR are not used: they are built for the host's macOS version only.
#  Set CLEAN=1 to rebuild everything, including the libraries.
#

set -euo pipefail

SDL_VERSION=3.4.16
GMP_VERSION=6.3.0
MPFR_VERSION=4.2.2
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
[ "${CLEAN:-0}" = 1 ] && rm -rf "$WORK"/{src,deps,deps-*,b-*,b2tree-*,out}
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

# GMP and MPFR for the arm64 FPU core, static, in their own prefix
ARMLIBS=$WORK/deps-mpfr-arm64
if [ ! -f "$ARMLIBS/lib/libmpfr.a" ]; then
	log "GMP $GMP_VERSION and MPFR $MPFR_VERSION (arm64, static, macOS $MIN_ARM64+)"
	cd "$WORK/src"
	[ -d gmp-$GMP_VERSION ] || curl -fsSL "https://ftp.gnu.org/gnu/gmp/gmp-$GMP_VERSION.tar.xz" | tar xJ
	[ -d mpfr-$MPFR_VERSION ] || curl -fsSL "https://ftp.gnu.org/gnu/mpfr/mpfr-$MPFR_VERSION.tar.xz" | tar xJ
	flags="-arch arm64 -O2 -mmacosx-version-min=$MIN_ARM64"
	rm -rf "$WORK/b-gmp" && mkdir -p "$WORK/b-gmp" && cd "$WORK/b-gmp"
	"$WORK/src/gmp-$GMP_VERSION/configure" --prefix="$ARMLIBS" --host=aarch64-apple-darwin \
		--disable-shared --enable-static CC=clang CFLAGS="$flags" LDFLAGS="$flags" >configure.log
	make -j $JOBS >build.log && make install >install.log
	rm -rf "$WORK/b-mpfr" && mkdir -p "$WORK/b-mpfr" && cd "$WORK/b-mpfr"
	"$WORK/src/mpfr-$MPFR_VERSION/configure" --prefix="$ARMLIBS" --host=aarch64-apple-darwin \
		--disable-shared --enable-static --with-gmp="$ARMLIBS" CC=clang CFLAGS="$flags" LDFLAGS="$flags" >configure.log
	make -j $JOBS >build.log && make install >install.log
fi

# ---- BasiliskII and the settings editor, one build tree per architecture ----

export PKG_CONFIG_PATH=$DEPS/lib/pkgconfig PKG_CONFIG_LIBDIR=$DEPS/lib/pkgconfig

for a in arm64 x86_64; do
	min=$(min_for $a)
	log "BasiliskII $a (macOS $min+)"
	tree=$WORK/b2tree-$a
	mkdir -p "$tree"
	# A copy of the sources: the configure scripts build in place
	rsync -a --delete --exclude .git --exclude obj/ --exclude '*.o' --exclude '*.app' \
		--exclude build-universal "$REPO/BasiliskII" "$tree/"
	cd "$tree/BasiliskII/src/Unix"
	[ -x configure ] || NO_CONFIGURE=1 ./autogen.sh >autogen.log 2>&1
	cc="-arch $a -mmacosx-version-min=$min"
	if [ $a = arm64 ]; then
		jit=--disable-jit-compiler; run=
		extra=(CPPFLAGS="-I$ARMLIBS/include" LDFLAGS="-L$ARMLIBS/lib")
	else
		jit=--enable-jit-compiler; run="arch -x86_64"
		extra=()
	fi
	export MACOSX_DEPLOYMENT_TARGET=$min
	rm -f config.cache
	$run ./configure ac_cv_prog_cc_c23=no --enable-sdl-video --enable-sdl-audio --with-sdl3 \
		--with-bincue --disable-vosf $jit ${extra[@]+"${extra[@]}"} \
		CC="clang $cc" CXX="clang++ $cc" OBJC="clang $cc" OBJCXX="clang++ $cc" >configure.log 2>&1 \
		|| die "configure failed, see $PWD/configure.log"
	mkdir -p obj
	$run make -j $JOBS BasiliskII_app >build.log 2>&1 || die "build failed, see $PWD/build.log"

	log "Basilisk II Settings $a (macOS $min+)"
	cd "$tree/BasiliskII/src/imgui_prefs"
	make clean >/dev/null
	$run make -j $JOBS CXX="clang++ $cc" >build.log 2>&1 || die "build failed, see $PWD/build.log"
done

# ---- Universal apps ----

# Bundle SDL3 into an app and point the executable at it
bundle_sdl() {
	local app=$1 bin=$2
	mkdir -p "$app/Contents/Frameworks"
	cp "$DEPS/lib/libSDL3.0.dylib" "$app/Contents/Frameworks/"
	chmod u+w "$app/Contents/Frameworks/"*
	for old in $(otool -L "$bin" | awk '/libSDL3\.0\.dylib/ {print $1}' | sort -u); do
		[ "$old" = @rpath/libSDL3.0.dylib ] || install_name_tool -change "$old" @rpath/libSDL3.0.dylib "$bin"
	done
	for rp in $(otool -l "$bin" | awk '/cmd LC_RPATH/ {getline; getline; print $2}' | sort -u); do
		install_name_tool -delete_rpath "$rp" "$bin"
	done
	install_name_tool -add_rpath @executable_path/../Frameworks "$bin"
	codesign --force --sign - "$app/Contents/Frameworks/"*.dylib
	codesign --force --sign - "$app"
	codesign --verify --strict "$app"
	# Nothing may still point outside the bundle or the system
	if otool -L "$bin" "$app/Contents/Frameworks/"*.dylib | grep -E '^\s' | grep -vE '@rpath/|/usr/lib/|/System/Library/'; then
		die "$app still links to the libraries listed above"
	fi
}

set_min_and_arch() {
	local plist=$1
	/usr/libexec/PlistBuddy -c "Set :LSMinimumSystemVersion $MIN_X86_64" "$plist" 2>/dev/null \
		|| /usr/libexec/PlistBuddy -c "Add :LSMinimumSystemVersion string $MIN_X86_64" "$plist"
	/usr/libexec/PlistBuddy -c "Delete :LSArchitecturePriority" "$plist" 2>/dev/null || true
	/usr/libexec/PlistBuddy -c "Add :LSArchitecturePriority array" \
		-c "Add :LSArchitecturePriority:0 string arm64" -c "Add :LSArchitecturePriority:1 string x86_64" "$plist"
}

log "Assembling the universal apps"
OUT=$WORK/out
rm -rf "$OUT" && mkdir -p "$OUT"

APP=$OUT/BasiliskII.app
BIN=$APP/Contents/MacOS/BasiliskII
cp -R "$WORK/b2tree-arm64/BasiliskII/src/Unix/BasiliskII.app" "$APP"
rm -rf "$APP/Contents/_CodeSignature"
lipo -create "$WORK"/b2tree-{arm64,x86_64}/BasiliskII/src/Unix/BasiliskII -output "$BIN"
strip -x "$BIN"
set_min_and_arch "$APP/Contents/Info.plist"
bundle_sdl "$APP" "$BIN"

SAPP="$OUT/Basilisk II Settings.app"
SBIN=$SAPP/Contents/MacOS/BasiliskIIPrefs
mkdir -p "$SAPP/Contents/MacOS" "$SAPP/Contents/Resources"
cp "$REPO/BasiliskII/src/imgui_prefs/Info.plist" "$SAPP/Contents/"
cp "$REPO/BasiliskII/src/MacOSX/BasiliskII.icns" "$SAPP/Contents/Resources/"
lipo -create "$WORK"/b2tree-{arm64,x86_64}/BasiliskII/src/imgui_prefs/BasiliskIIPrefs -output "$SBIN"
strip -x "$SBIN"
set_min_and_arch "$SAPP/Contents/Info.plist"
bundle_sdl "$SAPP" "$SBIN"

log "Done: $APP and $SAPP"
lipo -info "$BIN" "$SBIN"
