#!/bin/sh
# play.sh: builds the game when needed and starts it in this terminal
#
#   ./play.sh                                            play
#   ./play.sh "<expansion folder>" "<Generals folder>"   play with your own copy of the game's data
#
# Needs only a C++ compiler: Xcode command line tools (macOS), g++ or clang++ (Linux),
# w64devkit (Windows, through play.bat). Everything stays in this folder: the program,
# saves, replays and settings are in user/.

cd "$(dirname "$0")" || exit 1
B=user/build
mkdir -p "$B/obj" || exit 1
export LC_ALL=C

# ---------------------------------------------------------------- compiler and system
# a compiler that knows C++20
for c in "$CXX" c++ g++ clang++ g++-15 g++-14 g++-13 g++-12 g++-11 g++-10 clang++-20 clang++-19 clang++-18 clang++-17 clang++-16; do
	[ -n "$c" ] || continue
	command -v "$c" >/dev/null 2>&1 || continue
	if echo 'int main(){}' | "$c" -std=c++20 -x c++ - -o "$B/cxxtest" >/dev/null 2>&1; then CXX=$c; break; fi
	CXX=
done
if [ -z "$CXX" ]; then
	echo "A C++20 compiler is needed."
	echo "  macOS:   xcode-select --install"
	echo "  Linux:   install g++ (version 10 or newer) or clang++"
	echo "  Windows: use play.bat (it uses w64devkit)"
	exit 1
fi
EXE=
case $(uname -s) in
	Darwin) LIBS="-framework AudioToolbox -framework CoreFoundation"
		HARD="-fstack-protector-strong -U_FORTIFY_SOURCE -D_FORTIFY_SOURCE=2 -D_LIBCPP_HARDENING_MODE=_LIBCPP_HARDENING_MODE_FAST" ;;
	MINGW* | MSYS* | CYGWIN* | Windows*) LIBS="-static -lws2_32 -liphlpapi -lole32 -lshell32 -lwinmm -lbcrypt -ladvapi32" EXE=.exe
		HARD="-fstack-protector-strong -D_GLIBCXX_ASSERTIONS" ;;
	*) LIBS="-ldl -lpthread -Wl,-z,relro,-z,now"
		HARD="-fstack-protector-strong -U_FORTIFY_SOURCE -D_FORTIFY_SOURCE=2 -D_GLIBCXX_ASSERTIONS -fstack-clash-protection" ;;
esac
GAME=$B/game$EXE

# ---------------------------------------------------------------- update
# A new version, downloaded and its signature checked by the game when it last closed
# (game/update.cpp): install it, then start again with the new play.sh.
U=user/update
if [ -f "$U/ready" ] && [ -x "$GAME" ]; then
	"$GAME" --install-update && exec sh ./play.sh "$@"
fi
# the new version does not build on this computer: go back to the previous one
undo() {
	[ -f "$U/installed" ] && [ -d "$U/old/game" ] || return 0
	echo "The new version could not be built on this computer; going back to the previous version."
	mv "$U/installed" "$U/skip"
	rm -rf game "$B/obj" && mv "$U/old/game" game && exec sh ./play.sh "$@"
}
# parallel compiles: one per CPU, and no more than the memory allows (about 700 MB each;
# containers often report the host's CPUs and memory, so their limits count)
JOBS=${JOBS:-$(nproc 2>/dev/null || getconf _NPROCESSORS_ONLN 2>/dev/null || echo 4)}
MEM=$(cat /sys/fs/cgroup/memory.max /sys/fs/cgroup/memory/memory.limit_in_bytes 2>/dev/null | head -n 1)
[ -r /proc/meminfo ] && AVAIL=$(($(sed -n 's/^MemAvailable: *\([0-9]*\).*/\1/p' /proc/meminfo) * 1024))
case $MEM in '' | max) MEM=${AVAIL:-0} ;; esac
[ "$MEM" -gt 0 ] || [ "$JOBS" -le 8 ] || JOBS=8	# memory unknown (Windows): at most 8
[ -n "$AVAIL" ] && [ "$AVAIL" -lt "$MEM" ] && MEM=$AVAIL
[ "$MEM" -gt 0 ] && [ $((MEM / 700000000)) -lt "$JOBS" ] && JOBS=$((MEM / 700000000))
[ "$JOBS" -ge 1 ] || JOBS=1

# ---------------------------------------------------------------- build (only what changed)
# the bundled libraries' headers (game/vendor)
VINC="-Ivendor/mbedtls-config -Ivendor/mbedtls/include -Ivendor/secp256k1/include -Ivendor/monocypher"
VHARD="-fstack-protector-strong"
# (HARD: the compiler's protections against memory attacks, ONLINEPLAN section 10)
FLAGS="$HARD -std=c++20 -O2 -DNDEBUG -D_RELEASE -DZ_PREFIX -DIG_DEBUG_STACKTRACE -fno-fast-math -ffp-contract=off -fno-finite-math-only -fno-strict-aliasing -fno-delete-null-pointer-checks -Wno-narrowing -w"
# another compiler or other options: build everything again
if [ "$(cat "$B/options" 2>/dev/null)" != "$CXX $FLAGS" ]; then
	rm -f "$B"/obj/*.o "$GAME"
	echo "$CXX $FLAGS" > "$B/options"
fi
# the build ID: players can play together when their game code is the same
ID=$(cat game/*.cpp game/*.h | tr -d '\r' | cksum | cut -d ' ' -f 1)
NEW="#define PORT_BUILD_ID \"$ID\""
[ "$(cat "$B/port_build_id.h" 2>/dev/null)" = "$NEW" ] || echo "$NEW" > "$B/port_build_id.h"

if [ ! -f "$GAME" ] || [ -n "$(find game "$B/port_build_id.h" -newer "$GAME" 2>/dev/null | head -n 1)" ]; then
	STALE=
	for src in game/*.cpp; do
		n=${src#game/}; n=${n%.cpp}
		o=$B/obj/$n.o
		if [ ! -f "$o" ] || [ ! -f "$B/obj/$n.d" ]; then STALE="$STALE $n"; continue; fi
		for dep in $(sed -e 's/^[^:]*://' -e 's/\\$//' "$B/obj/$n.d"); do
			case $dep in /*) f=$dep ;; *) f=game/$dep ;; esac
			# (a header that was deleted counts as changed)
			if [ "$f" -nt "$o" ] || [ ! -e "$f" ]; then STALE="$STALE $n"; break; fi
		done
	done
	if [ -n "$STALE" ]; then
		TOTAL=$(echo $STALE | wc -w)
		: > "$B/progress"
		rm -f "$B/failed"
		export CXX B FLAGS VINC
		# compile in parallel; each finished file adds a line to the progress file
		( cd game && for n in $STALE; do echo "$n"; done | xargs -P "$JOBS" -n 1 sh -c '
			if $CXX $FLAGS -I"../$B" $VINC -MMD -MF "../$B/obj/$0.d" -c "$0.cpp" -o "../$B/obj/$0.o" 2> "../$B/obj/$0.err"; then
				echo "$0" >> "../$B/progress"
			else
				echo "$0" >> "../$B/failed"; echo "$0" >> "../$B/progress"
			fi' ) &
		PID=$!
		while kill -0 $PID 2>/dev/null; do
			DONE=$(wc -l < "$B/progress")
			printf '\rBuilding the game... %d%% ' $((DONE * 100 / TOTAL))
			sleep 1
		done
		wait $PID
		printf '\r\033[K'
		if [ -s "$B/failed" ]; then
			echo "The game could not be built:"
			for n in $(head -n 3 "$B/failed"); do head -n 20 "$B/obj/$n.err"; done
			rm -f "$B/failed"
			undo "$@"
			exit 1
		fi
	fi
	# the bundled libraries (game/vendor, unmodified upstream code): sources.txt lists their C
	# files, one per line, with the compiler options each needs
	VOBJS=
	if [ -f game/vendor/sources.txt ]; then
		mkdir -p "$B/obj/vendor"
		while read -r src opts; do
			case $src in '' | '#'*) continue ;; esac
			o=vendor/$(echo "$src" | tr '/.' '__').o
			if [ ! -f "$B/obj/$o" ] || [ -n "$(find game/vendor -type f -newer "$B/obj/$o" | head -n 1)" ]; then
				printf '\rBuilding the libraries... %s\033[K' "${src##*/}"
				( cd game/vendor && $CXX -x c -std=c11 -O2 $VHARD -w $opts -c "$src" -o "../../$B/obj/$o" ) 2> "$B/obj/vendor.err" || {
					printf '\r\033[K'; echo "The game could not be built:"; head -n 20 "$B/obj/vendor.err"; undo "$@"; exit 1; }
			fi
			VOBJS="$VOBJS $o"
		done < game/vendor/sources.txt
		printf '\r\033[K'
	fi
	rm -f "$B/game.a" "$GAME"
	OBJS=
	for src in game/*.cpp; do
		n=${src#game/}
		case $n in termmain.cpp | contentpack.cpp) ;; *) OBJS="$OBJS ${n%.cpp}.o" ;; esac
	done
	( cd "$B/obj" && ar rcs ../game.a $OBJS $VOBJS ) &&
		$CXX -o "$GAME" "$B/obj/termmain.o" "$B/game.a" $LIBS 2> "$B/link.err" &&
		$CXX -o "$B/contentpack$EXE" "$B/obj/contentpack.o" $LIBS 2>> "$B/link.err" || {
		echo "The game could not be built:"; head -n 20 "$B/link.err"; undo "$@"; exit 1; }
fi
rm -f "$U/installed"
# the game's content: built from the text sources in game/ (content_*) and game/content.big
if [ ! -f "$B/content.big" ] || [ -n "$(find game/content.big game/content_* "$B/contentpack$EXE" -newer "$B/content.big" 2>/dev/null | head -n 1)" ]; then
	"$B/contentpack$EXE" game "$B/content.big" || { echo "The game's content could not be built."; exit 1; }
fi

# ---------------------------------------------------------------- run
if [ -n "$1" ]; then
	[ -d "$1" ] || { echo "Folder not found: $1"; exit 1; }
	if [ -n "$2" ]; then
		# the expansion also loads the original Generals files
		[ -d "$2" ] || { echo "Folder not found: $2"; exit 1; }
		BASE=$(cd "$2" && pwd)
		SET="user/Generals"
		mkdir -p "$SET"
		printf '[SOFTWARE\\Electronic Arts\\EA Games\\Generals]\n"InstallPath"=s:%s/\n' "$BASE" > "$SET/settings.reg.new"
		[ -f "$SET/settings.reg" ] && grep -v -e '^\[SOFTWARE\\Electronic Arts\\EA Games\\Generals\]$' -e '^"InstallPath"=' "$SET/settings.reg" >> "$SET/settings.reg.new"
		mv "$SET/settings.reg.new" "$SET/settings.reg"
	fi
	GAME=$(pwd)/$GAME
	cd "$1" || exit 1
	exec "$GAME"
fi
cd game && exec "../$GAME"
