#!/bin/sh
# Builds rakarrack-vitruvian_<version>_amd64.deb (run make -f Makefile.vitruvian first).
# The folder it assembles the package in is left in /tmp.
set -e
cd "$(dirname "$0")"
ver=$(tr -d 'v \r\n' < VERSION)
name=rakarrack-vitruvian   # Debian has a "rakarrack" of its own: none of its names or folders are used
work=$(mktemp -d)
root="$work/root"
share="$root/usr/share/$name"
doc="$root/usr/share/doc/$name"
mkdir -p "$root/DEBIAN" "$root/system/apps" "$root/system/data/deskbar/menu/Applications" "$share" "$doc" "$work/deps/debian"
chmod 755 "$root"
install -m 755 out-vitruvian/Rakarrack "$root/system/apps/Rakarrack"
strip "$root/system/apps/Rakarrack"
xres -o "$root/system/apps/Rakarrack" out-vitruvian/rakarrack.rsrc   # strip drops the resources
ln -s ../../../../apps/Rakarrack "$root/system/data/deskbar/menu/Applications/Rakarrack"
for f in data/*.rvb data/*.dly data/*.rkrb data/*.wav; do install -m 644 "$f" "$share/"; done
mkdir "$doc/html"
tar -C doc/help --exclude='Makefile*' -cf - . | tar -C "$doc/html" -xf -
cp AUTHORS ChangeLog NEWS "$doc/"
cp COPYING "$doc/copyright"
find "$root/usr" -type f -exec chmod 644 {} +
# regular V\OS only: the stateless one runs no maintainer scripts, vos-bundle sets a /system program's attributes itself
cat > "$root/DEBIAN/postinst" <<'END'
#!/bin/sh
resattr -O -o /system/apps/Rakarrack /system/apps/Rakarrack 2>/dev/null || true
mimeset -f /system/apps/Rakarrack 2>/dev/null || true
END
chmod 755 "$root/DEBIAN/postinst"
# the libraries the program is linked with, under the names of the packages that hold them
: > "$work/deps/debian/control"
libs=$(cd "$work/deps" && dpkg-shlibdeps --ignore-missing-info -O "$root/system/apps/Rakarrack" 2>/dev/null |
	sed -n 's/^shlibs:Depends=//p' | tr ',' '\n' | sed 's/^ *//' | grep -v -E '^vos( |-|$)' | paste -sd, - | sed 's/,/, /g')
[ -n "$libs" ] || { echo "no library dependencies found" >&2; exit 1; }
cat > "$root/DEBIAN/control" <<EOC
Package: $name
Version: $ver
Architecture: amd64
Maintainer: ablyssx74 <noreply@users.noreply.github.com>
Depends: vos (>= 0.7.0+git250), vos (<< 0.8~), pipewire, $libs
Installed-Size: $(du -sk "$root" | cut -f1)
Section: sound
Priority: optional
Homepage: https://github.com/ablyssx74/rakarrack-haiku-2011
Description: Rakarrack, a guitar multi-effects processor, for V\\OS
 The Haiku port of Rakarrack 0.6.2: a rack of effects for a guitar or other instrument, with its sound through
 PipeWire and MIDI through the ALSA sequencer.
EOC
dpkg-deb --root-owner-group --build "$root" "${name}_${ver}_amd64.deb"
