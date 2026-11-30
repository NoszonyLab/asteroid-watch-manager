SUMMARY = "Files and packages from the phone"
DESCRIPTION = "GATT service over which a paired phone installs and removes packages \
and sends wallpapers."
HOMEPAGE = "https://github.com/NoszonyLab/asteroid-watch-manager"
LICENSE = "GPL-2.0-or-later"
LIC_FILES_CHKSUM = "file://${COMMON_LICENSE_DIR}/GPL-2.0-or-later;md5=fed54355545ffd980b814dab4a3b312c"

SRC_URI = "${WATCH_MANAGER_SRC_URI}"
SRCREV = "${AUTOREV}"
PV = "0.1.0+git"

DEPENDS = "systemd libarchive"
RDEPENDS:${PN} = "opkg"

inherit pkgconfig systemd

EXTRA_OEMAKE = "-C ${S}/watch/packaged BUILD=${B}/out"

do_compile() {
    oe_runmake CC="${CC}" CXX="${CXX}" CFLAGS="${CFLAGS}" CXXFLAGS="${CXXFLAGS}" LDFLAGS="${LDFLAGS}" all
}

do_install() {
    oe_runmake CC="${CC}" CXX="${CXX}" CFLAGS="${CFLAGS}" CXXFLAGS="${CXXFLAGS}" LDFLAGS="${LDFLAGS}" DESTDIR=${D} install
}

# The other two units are started by it
SYSTEMD_SERVICE:${PN} = "watch-packaged.service"
FILES:${PN} += "${systemd_system_unitdir}/watch-package-job.service ${systemd_system_unitdir}/watch-wallpaper.service"
