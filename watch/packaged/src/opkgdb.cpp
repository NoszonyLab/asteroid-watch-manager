// SPDX-License-Identifier: GPL-3.0-or-later
#include "opkgdb.h"
#include <algorithm>
#include <dirent.h>

static const char applicationDir[] = "/usr/share/applications/";

bool validPackageName(const std::string &name)
{
    auto alnum = [](char c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9'); };
    return !name.empty() && name.size() <= 128 && alnum(name[0]) &&
        std::all_of(name.begin(), name.end(), [&](char c) { return alnum(c) || c == '+' || c == '-' || c == '.' || c == '_'; });
}

static std::string statusWord(const Package &package)
{
    auto words = split(package.status, ' ');
    return words.size() == 3 ? words[2] : "";
}

bool Package::installed() const
{
    return statusWord(*this) == "installed";
}

bool Package::present() const
{
    auto word = statusWord(*this);
    return word == "installed" || word == "unpacked" || word == "half-installed";
}

// "a (>= 1.0), b | c" to names
static std::vector<std::vector<std::string>> relations(const std::string &text)
{
    std::vector<std::vector<std::string>> out;
    for (auto &clause : split(text, ',')) {
        std::vector<std::string> alternatives;
        for (auto &alternative : split(clause, '|')) {
            std::string name = trim(alternative.substr(0, alternative.find('(')));
            name = name.substr(0, name.find_first_of(" \t:"));
            if (!name.empty())
                alternatives.push_back(name);
        }
        if (!alternatives.empty())
            out.push_back(alternatives);
    }
    return out;
}

std::map<std::string, Package> OpkgDb::parse(const std::string &text)
{
    std::map<std::string, Package> out;
    Package package;
    std::string key, value;
    auto field = [&] {
        if (key == "Package")
            package.name = value;
        else if (key == "Version")
            package.version = value;
        else if (key == "Architecture")
            package.architecture = value;
        else if (key == "Status")
            package.status = value;
        else if (key == "Depends" || key == "Pre-Depends") {
            for (auto &clause : relations(value))
                package.depends.push_back(clause);
        } else if (key == "Provides") {
            for (auto &clause : relations(value))
                package.provides.push_back(clause[0]);
        } else if (key == "Installed-Size")
            parseNumber(value, package.installedSize);
        else if (key == "Essential")
            package.essential = value == "yes";
        key.clear();
    };
    auto paragraph = [&] {
        field();
        if (validPackageName(package.name)) {
            // A package can be there twice, with the one that is not installed
            auto found = out.find(package.name);
            if (found == out.end())
                out.emplace(package.name, package);
            else if (!found->second.present())
                found->second = package;
        }
        package = {};
    };
    for (auto &line : split(text, '\n')) {
        if (trim(line).empty()) {
            paragraph();
        } else if (line[0] == ' ' || line[0] == '\t') {
            value += " " + trim(line);
        } else {
            field();
            size_t colon = line.find(':');
            if (colon != std::string::npos) {
                key = line.substr(0, colon);
                value = trim(line.substr(colon + 1));
            }
        }
    }
    paragraph();
    return out;
}

bool OpkgDb::load()
{
    std::string text;
    packages.clear();
    if (!readFile(statusPath(), text))
        return false;
    packages = parse(text);
    return true;
}

const Package *OpkgDb::find(const std::string &name) const
{
    auto found = packages.find(name);
    return found == packages.end() ? nullptr : &found->second;
}

std::vector<std::string> OpkgDb::dependants(const std::string &name) const
{
    std::set<std::string> gone{name}, kept;
    for (auto &[other, package] : packages) {
        if (!package.present())
            continue;
        auto &names = other == name ? gone : kept;
        names.insert(other);
        names.insert(package.provides.begin(), package.provides.end());
    }
    std::vector<std::string> out;
    for (auto &[other, package] : packages) {
        if (other == name || !package.present())
            continue;
        for (auto &clause : package.depends) {
            auto in = [&](const std::set<std::string> &names) {
                return std::any_of(clause.begin(), clause.end(), [&](auto &n) { return names.count(n) > 0; });
            };
            if (in(gone) && !in(kept)) {
                out.push_back(other);
                break;
            }
        }
    }
    return out;
}

std::vector<std::string> OpkgDb::missing(const Package &wanted) const
{
    std::set<std::string> names(wanted.provides.begin(), wanted.provides.end());
    names.insert(wanted.name);
    for (auto &[name, package] : packages) {
        if (!package.present())
            continue;
        names.insert(name);
        names.insert(package.provides.begin(), package.provides.end());
    }
    std::vector<std::string> out;
    for (auto &clause : wanted.depends)
        if (std::none_of(clause.begin(), clause.end(), [&](auto &n) { return names.count(n) > 0; }))
            out.push_back(clause[0]);
    return out;
}

static std::vector<std::string> entries(const std::string &path)
{
    std::vector<std::string> out;
    DIR *dir = opendir(path.c_str());
    if (!dir)
        return out;
    while (auto entry = readdir(dir))
        if (entry->d_name[0] != '.')
            out.push_back(entry->d_name);
    closedir(dir);
    std::sort(out.begin(), out.end());
    return out;
}

std::vector<std::string> OpkgDb::architectures() const
{
    std::vector<std::string> out;
    for (auto &file : entries(root + "/etc/opkg")) {
        std::string text;
        if (file.size() < 5 || file.substr(file.size() - 5) != ".conf" || !readFile(root + "/etc/opkg/" + file, text, 65536))
            continue;
        for (auto &line : split(text, '\n')) {
            std::vector<std::string> words;
            for (auto &word : split(line, ' '))
                if (!trim(word).empty())
                    words.push_back(trim(word));
            if (words.size() >= 2 && words[0] == "arch")
                out.push_back(words[1]);
        }
    }
    return out;
}

bool OpkgDb::hasFeeds() const
{
    return !entries(root + "/var/lib/opkg/lists").empty();
}

std::vector<std::string> OpkgDb::desktopFiles(const std::string &name) const
{
    std::vector<std::string> out;
    std::string text;
    // As long as the list of an application may be, such as the largest with all its translations
    if (!validPackageName(name) || !readFile(root + "/var/lib/opkg/info/" + name + ".list", text, 4 << 20))
        return out;
    if (text.find(applicationDir) == std::string::npos)
        return out;
    for (auto &line : split(text, '\n')) {
        std::string path = line.substr(0, line.find('\t'));
        const size_t prefix = sizeof(applicationDir) - 1;
        if (path.compare(0, prefix, applicationDir) || path.find('/', prefix) != std::string::npos)
            continue;
        if (path.size() > prefix + 8 && path.substr(path.size() - 8) == ".desktop")
            out.push_back(path);
    }
    return out;
}

bool OpkgDb::hasApplication(const std::string &name) const
{
    auto package = find(name);
    return package && package->present() && !desktopFiles(name).empty();
}

std::set<std::string> OpkgDb::needed() const
{
    std::map<std::string, std::set<std::string>> providers;
    for (auto &[name, package] : packages) {
        if (!package.present())
            continue;
        providers[name].insert(name);
        for (auto &provided : package.provides)
            providers[provided].insert(name);
    }
    std::set<std::string> out;
    for (auto &[name, package] : packages) {
        if (!package.present())
            continue;
        for (auto &clause : package.depends) {
            std::set<std::string> any;
            for (auto &alternative : clause) {
                auto found = providers.find(alternative);
                if (found != providers.end())
                    any.insert(found->second.begin(), found->second.end());
            }
            if (any.size() == 1 && *any.begin() != name)
                out.insert(*any.begin());
        }
    }
    return out;
}

std::vector<Application> OpkgDb::applications(const std::string &after, size_t count) const
{
    std::vector<Application> out;
    auto kept = needed();
    for (auto i = packages.upper_bound(after); i != packages.end() && out.size() < count; ++i) {
        auto &[name, package] = *i;
        if (!package.present())
            continue;
        auto files = desktopFiles(name);
        if (files.empty())
            continue;
        Application app;
        app.package = name;
        app.version = cleanText(package.version, 128);
        app.size = package.installedSize;
        app.removable = !package.essential && !kept.count(name);
        std::string text;
        if (readFile(root + files[0], text, 65536)) {
            bool entry = false;
            for (auto &line : split(text, '\n')) {
                if (!line.empty() && line[0] == '[')
                    entry = trim(line) == "[Desktop Entry]";
                size_t equals = line.find('=');
                if (!entry || equals == std::string::npos)
                    continue;
                std::string key = trim(line.substr(0, equals)), value = cleanText(trim(line.substr(equals + 1)), 128);
                if (key == "Name")
                    app.title = value;
                else if (key == "Icon")
                    app.icon = value;
            }
        }
        if (app.title.empty())
            app.title = name;
        out.push_back(app);
    }
    return out;
}
