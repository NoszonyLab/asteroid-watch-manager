// SPDX-License-Identifier: GPL-3.0-or-later
#include "ipk.h"
#include <archive.h>
#include <archive_entry.h>
#include <memory>

namespace {
struct Closer {
    void operator()(archive *a) const { archive_read_free(a); }
};
using Archive = std::unique_ptr<archive, Closer>;

const uint64_t block = 4096;
const size_t maxEntries = 100000;

struct Inner {
    archive *outer;
    char buffer[16384];
};

la_ssize_t readOuter(archive *a, void *data, const void **buffer)
{
    auto inner = static_cast<Inner *>(data);
    la_ssize_t n = archive_read_data(inner->outer, inner->buffer, sizeof(inner->buffer));
    if (n < 0)
        archive_set_error(a, ARCHIVE_FATAL, "%s", archive_error_string(inner->outer));
    *buffer = inner->buffer;
    return n < 0 ? ARCHIVE_FATAL : n;
}

Error bad(const std::string &what, archive *a = nullptr)
{
    const char *reason = a ? archive_error_string(a) : nullptr;
    return Error("bad_file", cleanText(what + (reason ? std::string(": ") + reason : ""), 256));
}

// Opens the tar whose name starts with prefix in the ar
Error openTar(const std::string &path, const std::string &prefix, Archive &outer, Archive &tar, Inner &inner)
{
    outer.reset(archive_read_new());
    tar.reset(archive_read_new());
    if (!outer || !tar)
        return Error("internal", "out of memory");
    archive_read_support_format_ar(outer.get());
    if (archive_read_open_filename(outer.get(), path.c_str(), sizeof(inner.buffer)) != ARCHIVE_OK)
        return bad("not an ar archive", outer.get());
    archive_entry *entry;
    int r;
    while ((r = archive_read_next_header(outer.get(), &entry)) == ARCHIVE_OK || r == ARCHIVE_WARN) {
        const char *name = archive_entry_pathname(entry);
        if (!name || std::string(name).compare(0, prefix.size(), prefix))
            continue;
        archive_read_support_format_tar(tar.get());
        archive_read_support_format_empty(tar.get());
        archive_read_support_filter_gzip(tar.get());
        archive_read_support_filter_xz(tar.get());
        archive_read_support_filter_zstd(tar.get());
        archive_read_support_filter_bzip2(tar.get());
        inner.outer = outer.get();
        if (archive_read_open(tar.get(), &inner, nullptr, readOuter, nullptr) != ARCHIVE_OK)
            return bad(prefix, tar.get());
        return {};
    }
    return r == ARCHIVE_EOF ? bad("no " + prefix) : bad("ar", outer.get());
}

std::string normal(const char *name)
{
    std::string path = name ? name : "";
    while (path.compare(0, 2, "./") == 0)
        path.erase(0, 2);
    return path[0] == '/' ? path : "/" + path;
}
}

Error readControl(const std::string &path, Package &out)
{
    Archive outer, tar;
    Inner inner;
    if (auto error = openTar(path, "control.tar", outer, tar, inner))
        return error;
    archive_entry *entry;
    int r, entries = 0;
    while ((r = archive_read_next_header(tar.get(), &entry)) == ARCHIVE_OK || r == ARCHIVE_WARN) {
        if (++entries > 1000)
            return bad("control.tar");
        if (normal(archive_entry_pathname(entry)) != "/control")
            continue;
        std::string text;
        char buffer[4096];
        la_ssize_t n;
        while ((n = archive_read_data(tar.get(), buffer, sizeof(buffer))) > 0) {
            text.append(buffer, n);
            if (text.size() > 65536)
                return bad("control is too long");
        }
        if (n < 0)
            return bad("control", tar.get());
        auto packages = OpkgDb::parse(text);
        if (packages.size() != 1)
            return bad("control does not name one package");
        out = packages.begin()->second;
        if (out.version.empty() || out.architecture.empty())
            return bad("control has no version or architecture");
        return {};
    }
    return r == ARCHIVE_EOF ? bad("no control") : bad("control.tar", tar.get());
}

Error readSize(const std::string &path, uint64_t &size, uint64_t limit)
{
    Archive outer, tar;
    Inner inner;
    if (auto error = openTar(path, "data.tar", outer, tar, inner))
        return error;
    archive_entry *entry;
    int r;
    size_t entries = 0;
    size = 0;
    while ((r = archive_read_next_header(tar.get(), &entry)) == ARCHIVE_OK || r == ARCHIVE_WARN) {
        if (++entries > maxEntries)
            return bad("too many files");
        int64_t file = archive_entry_size(entry);
        if (file < 0)
            return bad("size of a file");
        size += block;
        if (archive_entry_filetype(entry) == AE_IFREG && !archive_entry_hardlink(entry))
            size += (uint64_t(file) + block - 1) / block * block;
        if (size > limit) {
            Error error("no_space");
            error.numbers = {{"need", int64_t(size)}, {"free", int64_t(limit)}};
            return error;
        }
        if ((r = archive_read_data_skip(tar.get())) != ARCHIVE_OK)
            return bad("data.tar", tar.get());
    }
    if (r != ARCHIVE_EOF)
        return bad("data.tar", tar.get());
    return {};
}
