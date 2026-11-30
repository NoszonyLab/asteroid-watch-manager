// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "sha256.h"
#include "util.h"

// The one file that is being received, or that waits to be used
class Store {
public:
    enum Kind { Package, Wallpaper };

    // dir exists; what is left there from before a restart is taken over
    Store(std::string dir, uint64_t now);

    Error begin(Kind kind, const std::string &name, uint32_t size, const Digest &sha, uint64_t now, uint32_t &transfer);
    // True when the bytes were taken
    bool data(uint32_t offset, const uint8_t *bytes, size_t n, uint64_t now);
    // Checks the file; a bad one is deleted
    Error end(uint64_t now);
    void remove();
    // Gives the file away under another name
    Error moveTo(const std::string &path);
    Error moveBack(const std::string &path, const Digest &sha, uint32_t size, uint64_t now);

    // A wallpaper that was given to the user; stays for a repeated END
    bool saved() const { return used; }
    void setSaved() { used = true; }

    bool present() const { return size > 0; }
    bool complete() const { return present() && done; }
    bool running(uint64_t now) const { return present() && !done && lastData && now - lastData < 10000; }
    // Somebody is at it
    bool recent(uint64_t now) const { return present() && !used && now - lastUse < 10000; }
    uint64_t expiry() const { return present() ? lastUse + 600000 : 0; }

    uint32_t transfer() const { return id; }
    uint32_t offset() const { return have; }
    uint32_t total() const { return size; }
    Kind kind() const { return type; }
    const Digest &digest() const { return sha; }
    const Error &failure() const { return broken; }
    std::string path() const { return dir + "/data"; }

private:
    bool saveMeta();
    bool openData();
    void newTransfer();

    std::string dir;
    Kind type = Package;
    Digest sha{};
    uint32_t id = 0, size = 0, have = 0;
    bool done = false, used = false;
    uint64_t lastData = 0, lastUse = 0;
    Sha256 hash;
    Error broken;
    Fd file;
};

// What is kept free for the rest of the system
const int64_t spaceReserve = 16 << 20;
