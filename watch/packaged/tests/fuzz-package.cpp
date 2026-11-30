// SPDX-License-Identifier: GPL-3.0-or-later
// Packages, lists of packages and records of any content
#include "ipk.h"
#include <sys/mman.h>
#include <unistd.h>

extern "C" int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    std::string text(reinterpret_cast<const char *>(data), size);
    for (auto &[name, package] : OpkgDb::parse(text))
        if (!validPackageName(name) || name != package.name)
            abort();
    Record r = recordFrom(text);
    if (recordFrom(recordText(r)) != r)
        abort();
    cleanText(text, 100);
    int fd = memfd_create("ipk", MFD_CLOEXEC);
    if (!writeAll(fd, data, size))
        abort();
    std::string path = "/proc/self/fd/" + std::to_string(fd);
    Package package;
    uint64_t contents;
    if (!readControl(path, package) && package.version.empty())
        abort();
    readSize(path, contents, 1 << 20);
    close(fd);
    return 0;
}
