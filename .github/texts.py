# texts.py <directory of the translations> <name>: the texts of the patch that a language lacks, in English, as
# the recipe in layer/ does. Without it they would be their identifiers.
import glob
import os
import re
import sys

directory, name = sys.argv[1:]
with open(os.path.join(directory, name + ".en_GB.ts"), encoding="utf-8") as f:
    messages = re.findall(r' *<message id="id-ssh-[a-z-]+">.*?</message>\n', f.read(), re.S)
assert messages
for ts in glob.glob(os.path.join(directory, "*.ts")):
    with open(ts, encoding="utf-8") as f:
        text = f.read()
    new = "".join(m for m in messages if re.search('"id-ssh-[a-z-]+"', m).group(0) not in text)
    if new:
        with open(ts, "w", encoding="utf-8") as f:
            f.write(text.replace("</context>", new + "</context>", 1))
