// SPDX-License-Identifier: GPL-3.0-or-later
#include "store.h"
#include <algorithm>
#include <cerrno>
#include <fcntl.h>
#include <sys/random.h>
#include <sys/stat.h>
#include <unistd.h>

Store::Store(std::string d, uint64_t now) : dir(std::move(d)), lastUse(now)
{
    Record meta;
    uint64_t n = 0;
    if (!readRecord(dir + "/meta", meta) || !parseNumber(meta["size"], n, UINT32_MAX) || !n ||
        !unhex(meta["sha256"], sha.data(), sha.size())) {
        remove();
        return;
    }
    size = n;
    type = meta["kind"] == "wallpaper" ? Wallpaper : Package;
    if (!openData()) {
        remove();
        return;
    }
    // What was whole before a restart does not have to be whole after a power loss
    done = meta["done"] == "1" && have == size && Sha256(hash).finish() == sha;
    if (meta["done"] == "1" && !done)
        remove();
    if (present())
        newTransfer();
}

void Store::newTransfer()
{
    uint32_t old = id;
    while (id == old || id == 0)
        if (getrandom(&id, sizeof(id), 0) != sizeof(id))
            id = old + 1;
}

bool Store::saveMeta()
{
    return writeRecord(dir + "/meta", {{"kind", type == Wallpaper ? "wallpaper" : "package"}, {"size", std::to_string(size)},
                                       {"sha256", hex(sha.data(), sha.size())}, {"done", done ? "1" : "0"}});
}

// Goes on at the end of what is there
bool Store::openData()
{
    file = Fd(open(path().c_str(), O_RDWR | O_CREAT | O_CLOEXEC | O_NOFOLLOW, 0600));
    hash.reset();
    have = 0;
    struct stat s;
    if (file < 0 || fstat(file, &s) < 0 || !S_ISREG(s.st_mode) || s.st_size > int64_t(size))
        return false;
    char buffer[65536];
    ssize_t n;
    while ((n = read(file, buffer, sizeof(buffer))) > 0) {
        hash.update(buffer, n);
        have += n;
    }
    return n == 0;
}

Error Store::begin(Kind kind, const std::string &, uint32_t total, const Digest &digest, uint64_t now, uint32_t &transfer)
{
    bool same = present() && kind == type && total == size && digest == sha;
    if (!same && running(now))
        return Error("busy", "another file is being sent");
    uint32_t missing = same ? total - have : total;
    // What another file takes is free after it
    int64_t free = freeSpace(dir), taken = same || !present() ? 0 : have;
    if (free >= 0 && missing && free + taken < int64_t(missing) + spaceReserve) {
        Error error("no_space");
        error.numbers = {{"need", int64_t(missing) + spaceReserve}, {"free", free}};
        return error;
    }
    if (!same) {
        remove();
        type = kind;
        sha = digest;
        size = total;
        if (!saveMeta() || !openData()) {
            Error error = ioError("cannot create the file");
            remove();
            return error;
        }
    } else if (broken) {
        broken = {};
        if (!openData()) {
            remove();
            return Error("io", "cannot read the file");
        }
    }
    newTransfer();
    lastData = 0;
    lastUse = now;
    transfer = id;
    return {};
}

bool Store::data(uint32_t at, const uint8_t *bytes, size_t n, uint64_t now)
{
    if (!present() || done || broken || at != have || n > size - have)
        return false;
    for (size_t written = 0; written < n;) {
        ssize_t w = pwrite(file, bytes + written, n - written, off_t(at) + written);
        if (w < 0 && errno == EINTR)
            continue;
        if (w <= 0) {
            broken = ioError("cannot write the file");
            // The hash knows only whole pieces
            if (ftruncate(file, at) < 0)
                broken.code = "io";
            return false;
        }
        written += w;
    }
    hash.update(bytes, n);
    have += n;
    lastData = lastUse = now;
    return true;
}

Error Store::end(uint64_t now)
{
    lastUse = now;
    if (broken)
        return broken;
    if (done)
        return {};
    if (have < size) {
        Error error("incomplete");
        error.numbers = {{"offset", have}};
        return error;
    }
    if (Sha256(hash).finish() != sha) {
        remove();
        return Error("bad_checksum");
    }
    done = true;
    // A power loss before it is on the disk is found when the file is taken over
    if (!saveMeta()) {
        done = false;
        return ioError("cannot save the file");
    }
    return {};
}

void Store::remove()
{
    file.reset();
    unlink(path().c_str());
    unlink((dir + "/meta").c_str());
    unlink((dir + "/meta.new").c_str());
    size = have = 0;
    done = used = false;
    lastData = 0;
    broken = {};
    hash.reset();
}

Error Store::moveTo(const std::string &target)
{
    if (rename(path().c_str(), target.c_str()) < 0)
        return ioError("cannot move the file");
    remove();
    return {};
}

Error Store::moveBack(const std::string &source, const Digest &digest, uint32_t total, uint64_t now)
{
    remove();
    type = Package;
    sha = digest;
    size = total;
    done = true;
    lastUse = now;
    if (rename(source.c_str(), path().c_str()) < 0 || !openData() || have != size || !saveMeta()) {
        Error error = ioError("cannot move the file");
        remove();
        return error;
    }
    newTransfer();
    return {};
}
