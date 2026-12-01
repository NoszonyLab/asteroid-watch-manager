SUMMARY = "Settings, files and packages of the watch for a computer, over SSH"
DESCRIPTION = "The command that sshd runs for the user watchman, with that user, its \
sshd configuration and the sockets of the services."
HOMEPAGE = "https://github.com/NoszonyLab/asteroid-watch-manager"
LICENSE = "GPL-3.0-or-later"
LIC_FILES_CHKSUM = "file://COPYING;md5=1ebbd3e34237af26da5dc08a4e440464"

SRC_URI = "${WATCH_MANAGER_SRC_URI}"
SRCREV = "${AUTOREV}"
PV = "0.2.0+git"

RDEPENDS:${PN} = "openssh-sshd watch-packaged (>= 0.2.0) watch-settings"

inherit useradd

# The user stays when the package goes. Without this shell sshd lets nobody in as it.
USERADD_PACKAGES = "${PN}"
GROUPADD_PARAM:${PN} = "-r watchman"
USERADD_PARAM:${PN} = "-r -M -d ${localstatedir}/lib/watchman -s ${libexecdir}/watch-bridge -p '*' -g watchman watchman"

EXTRA_OEMAKE = "-C ${S}/watch/bridge BUILD=${B}/out"

do_compile() {
    oe_runmake CC="${CC}" CFLAGS="${CFLAGS}" LDFLAGS="${LDFLAGS}" all
}

do_install() {
    oe_runmake CC="${CC}" CFLAGS="${CFLAGS}" LDFLAGS="${LDFLAGS}" DESTDIR=${D} install
    install -d ${D}${localstatedir}/lib/watchman
}

FILES:${PN} += "${systemd_system_unitdir} ${systemd_user_unitdir} ${nonarch_libdir}/tmpfiles.d ${localstatedir}/lib/watchman"

# Not by systemd.bbclass: it would restart the socket under the running watch-packaged, and it would be gone
pkg_postinst:${PN}() {
    if [ -z "$D" ]; then
        sh ${libexecdir}/watch-bridge-setup start
    fi
}

pkg_prerm:${PN}() {
    if [ -z "$D" ]; then
        sh ${libexecdir}/watch-bridge-setup stop
    fi
}

# After an upgrade the new postinst does it
pkg_postrm:${PN}() {
    if [ -z "$D" ] && [ -d /run/systemd/system ] && [ "$1" = remove ]; then
        systemctl daemon-reload
        systemctl --no-block start watch-packaged.service
    fi
}
