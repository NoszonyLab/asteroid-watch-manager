#!/bin/bash
# package.sh <output directory>: the packages, built with the SDK
set -euo pipefail
cd "$(dirname "$0")/.."
# shellcheck source=/dev/null
. "$ASTEROID_SDK_ENV"

# From the environment above.
: "${sdk_work:?}" "${SDKTARGETSYSROOT:?}"
out=$1
packages=.github/packages

# watch-packaged
version=$(sdk_version layer/recipes-watch-packaged/watch-packaged/watch-packaged_git.bb)
root=$sdk_work/root-packaged
# PIE is in the flags for the compiler only.
LDFLAGS="$LDFLAGS -pie" make -C watch/packaged BUILD="$sdk_work/packaged" DESTDIR="$root" install
install -d "$root/usr/lib/systemd/system-preset"
echo "enable watch-packaged.service" > "$root/usr/lib/systemd/system-preset/98-watch-packaged.preset"
sdk_text "$root" watch-packaged COPYING
sdk_ipk $packages/watch-packaged "$root" "$version" "$out"

# watch-bridge
version=$(sdk_version layer/recipes-watch-bridge/watch-bridge/watch-bridge_git.bb)
root=$sdk_work/root-bridge
LDFLAGS="$LDFLAGS -pie" make -C watch/bridge BUILD="$sdk_work/bridge" DESTDIR="$root" install
install -d "$root/var/lib/watchman"
sdk_text "$root" watch-bridge COPYING
sdk_ipk $packages/watch-bridge "$root" "$version" "$out"

# asteroid-btsyncd: the fork with the internet service and the weather, and the settings service of here.
# The fork is the upstream commit of meta-asteroid with two on top, from which the version is.
btsyncd=5a5ddff2564899cfb6934ac05a85f82d4cf1225a
sdk_git https://github.com/NoszonyLab/asteroid-btsyncd.git $btsyncd "$sdk_work/btsyncd"
git -C "$sdk_work/btsyncd" apply "$PWD/watch/settings/0001-Add-a-settings-service.patch"
/usr/bin/python3 -I .github/texts.py "$sdk_work/btsyncd/i18n" asteroid-btsyncd

# The SDK has no mlite (which wants dconf) and no amber-mpris: those of the same feed
feed=https://release.asteroidos.org/archive/2026-10-30/ipk/armv7vehf-neon
dev=$sdk_work/dev
mkdir -p "$dev"
while read -r sum file; do
    sdk_fetch "$sum" "$feed/${file//+/%2B}" "$sdk_work/$file"
    (cd "$sdk_work" && ar x "$file" && tar -xf data.tar.* -C "$dev" && rm data.tar.* control.tar.* debian-binary)
done <<L
fcdca5fa0ce10a830eff26e759e88fa0475463a3200f7cdd7db239f5ace4d35e  mlite-dev_+git0+387404e357-r1_armv7vehf-neon.ipk
0580ea4e8a6251c4c982cc2396c8aa603da35f9996feb0b4a34b181d3e7527eb  mlite_+git0+387404e357-r1_armv7vehf-neon.ipk
aee614dd1e189093a9dd04d121707e4c670a7834296c18d2f00e0bd0c8f0f744  libambermpris6-dev_+git0+0dc2c15104-r1_armv7vehf-neon.ipk
facef1f9fa7770657d827d9d67e497b19cf8f65f0db010014437ddaf4471dcf4  libambermpris6-1_+git0+0dc2c15104-r1_armv7vehf-neon.ipk
bbbf1f056a687ecb0716b89e7b2983459a9f2cce4998c5e59efe6a6056932e17  dconf_0.49.0-r0_armv7vehf-neon.ipk
L
# pkg-config puts the sysroot before the paths.
# shellcheck disable=SC2016
prefix=/$(realpath --relative-to="$SDKTARGETSYSROOT" "$dev")/usr
sed -i -e "s,^prefix=.*,prefix=$prefix," -e 's,^includedir=/usr,includedir=${prefix},' \
    "$dev"/usr/lib/pkgconfig/*.pc
root=$sdk_work/root-btsyncd
PKG_CONFIG_PATH=$dev/usr/lib/pkgconfig:$PKG_CONFIG_PATH LDFLAGS="$LDFLAGS -L$dev/usr/lib -Wl,-rpath-link,$dev/usr/lib" \
    sdk_cmake "$sdk_work/btsyncd" "$sdk_work/build-btsyncd" "$root"
# For a computer, in a package of its own
settings=$sdk_work/root-settings
install -Dm 755 -t "$settings/usr/libexec" "$root/usr/libexec/watch-settings"
rm "$root/usr/libexec/watch-settings"
rmdir "$root/usr/libexec"
install -Dm 644 -t "$root/usr/lib/systemd/user" .github/packages/asteroid-btsyncd.service
install -d "$root/usr/lib/systemd/user/default.target.wants"
ln -s ../asteroid-btsyncd.service "$root/usr/lib/systemd/user/default.target.wants/asteroid-btsyncd.service"
echo "https://github.com/NoszonyLab/asteroid-btsyncd, commit $btsyncd, with the patch in watch/settings of
https://github.com/NoszonyLab/asteroid-watch-manager, commit $(git rev-parse HEAD)" > "$sdk_work/source.txt"
sdk_text "$root" asteroid-btsyncd "$sdk_work/btsyncd/LICENSE" "$sdk_work/source.txt"
# Above the package of meta-asteroid (r1) and below its next one
revision=r1.wm$(git rev-list --count HEAD)
sdk_ipk $packages/asteroid-btsyncd "$root" "$revision" "$out"
sdk_text "$settings" watch-settings "$sdk_work/btsyncd/LICENSE" "$sdk_work/source.txt"
sdk_ipk $packages/watch-settings "$settings" "$revision" "$out"
