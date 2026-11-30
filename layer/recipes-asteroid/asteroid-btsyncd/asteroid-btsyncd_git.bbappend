FILESEXTRAPATHS:prepend := "${THISDIR}/../../../watch/settings:"
SRC_URI += "file://0001-Add-a-settings-service.patch"

# The patch has the texts in English and Polish. In other languages they are English
# until somebody translates them; without this they would be their identifiers.
python ssh_texts() {
    import glob, os, re
    i18n = os.path.join(d.getVar('S'), 'i18n')
    with open(os.path.join(i18n, '%s.en_GB.ts' % d.getVar('BPN')), encoding='utf-8') as f:
        messages = re.findall(r' *<message id="id-ssh-[a-z-]+">.*?</message>\n', f.read(), re.S)
    for ts in glob.glob(os.path.join(i18n, '*.ts')):
        with open(ts, encoding='utf-8') as f:
            text = f.read()
        new = ''.join(m for m in messages if re.search('"id-ssh-[a-z-]+"', m).group(0) not in text)
        if new:
            with open(ts, 'w', encoding='utf-8') as f:
                f.write(text.replace('</context>', new + '</context>', 1))
}
do_patch[postfuncs] += "ssh_texts"

# The settings for a computer; watch-bridge has the units
PACKAGES =+ "watch-settings"
SUMMARY:watch-settings = "Settings of the watch for a computer"
FILES:watch-settings = "${libexecdir}/watch-settings"
