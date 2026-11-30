// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "util.h"
#include <cstdint>
#include <map>
#include <set>
#include <string>
#include <vector>

// A paragraph of opkg's status file or of the control file of a package
struct Package {
    std::string name, version, architecture, status;
    std::vector<std::vector<std::string>> depends; // all of: one of
    std::vector<std::string> provides;
    uint64_t installedSize = 0;
    bool essential = false;

    bool installed() const; // and configured
    bool present() const;   // at least unpacked
};

struct Application {
    std::string package, version, title, icon;
    uint64_t size = 0;
    bool removable = false;
};

class OpkgDb {
public:
    // root is empty but in tests
    explicit OpkgDb(std::string root = {}) : root(std::move(root)) {}
    bool load();
    static std::map<std::string, Package> parse(const std::string &text);

    const Package *find(const std::string &name) const;
    const std::map<std::string, Package> &all() const { return packages; }
    // Installed packages that need this one, and what nothing installed provides; versions are left to opkg
    std::vector<std::string> dependants(const std::string &name) const;
    std::vector<std::string> missing(const Package &package) const;
    std::vector<std::string> architectures() const;
    // With lists of a feed opkg may download what is missing
    bool hasFeeds() const;
    // Sorted; after that name, at most count
    std::vector<Application> applications(const std::string &after = {}, size_t count = SIZE_MAX) const;
    bool hasApplication(const std::string &name) const;

    std::string statusPath() const { return root + "/var/lib/opkg/status"; }

private:
    // Those that something else needs
    std::set<std::string> needed() const;
    std::vector<std::string> desktopFiles(const std::string &name) const;
    std::string root;
    std::map<std::string, Package> packages;
};

bool validPackageName(const std::string &name);
