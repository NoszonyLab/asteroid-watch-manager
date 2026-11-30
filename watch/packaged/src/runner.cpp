// SPDX-License-Identifier: GPL-3.0-or-later
#include "runner.h"
#include "ipk.h"
#include "store.h"
#include <algorithm>
#include <cerrno>
#include <cstring>
#include <fcntl.h>
#include <poll.h>
#include <spawn.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

namespace {

const char lockName[] = "watch-package-job";

// The watch does not fall asleep in the middle; ends by itself should the job be killed
class WakeLock {
public:
    explicit WakeLock(const RunnerConfig &c) : config(c) { put(config.wakeLock, std::string(lockName) + " 1800000000000"); }
    ~WakeLock() { put(config.wakeUnlock, lockName); }

private:
    static void put(const std::string &path, const std::string &text)
    {
        Fd fd(open(path.c_str(), O_WRONLY | O_CLOEXEC));
        if (fd >= 0)
            writeAll(fd, text.data(), text.size());
    }
    const RunnerConfig &config;
};

class Runner {
public:
    explicit Runner(const RunnerConfig &c) : config(c), db(c.root), backup(db.statusPath() + ".watch-packaged") {}

    bool run()
    {
        if (!readJob(config.state, job))
            return false;
        WakeLock lock(config);
        Result last;
        if (readResult(config.state, last) && last.job.id == job.id) {
            clean(); // done already, but for this
            return true;
        }
        bool interrupted = access((config.state + "/started").c_str(), F_OK) == 0;
        Error error;
        if (interrupted) {
            error = finish(-1);
        } else {
            error = check();
            if (!error && !start())
                error = ioError("cannot save the list of packages");
            if (!error)
                error = finish(opkg(job.install ? std::vector<std::string>{"--force-reinstall", "install", package}
                                                : std::vector<std::string>{"remove", job.name}));
        }
        if (error.code == "no_space" && error.numbers.empty())
            error.numbers = {{"need", spaceReserve}, {"free", std::max<int64_t>(0, freeSpace(config.root + "/var/lib/opkg"))}};
        // opkg does not see to it that its list is on the disk
        Fd dir(open((config.root + "/var/lib/opkg").c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC));
        if (dir >= 0)
            syncfs(dir);
        bool written = writeResult(config.state, {job, error});
        if (!written && job.install && unlink(package.c_str()) == 0) // a full disk
            written = writeResult(config.state, {job, error});
        if (!written)
            return false;
        clean();
        return true;
    }

private:
    void clean()
    {
        unlink(backup.c_str());
        clearJob(config.state);
    }

    void stage(const std::string &name)
    {
        if (name != lastStage)
            writeRecord(config.state + "/progress", {{"stage", name}});
        lastStage = name;
    }

    Error check()
    {
        stage("check");
        if (!db.load())
            return ioError("cannot read the list of packages");
        if (!job.install)
            return {};
        Fd file(open(package.c_str(), O_RDONLY | O_CLOEXEC));
        if (file < 0 || fdatasync(file) < 0)
            return ioError("cannot read the package");
        file.reset();
        Package p;
        if (auto error = readControl(package, p))
            return error;
        if (p.name != job.name)
            return Error("bad_file", "another package");
        int64_t free = freeSpace(config.root + "/var/lib/opkg");
        uint64_t limit = free < 0 ? UINT64_MAX / 2 : free > spaceReserve ? free - spaceReserve : 0;
        return readSize(package, size, limit);
    }

    // opkg writes its list of packages in place: keep the one from before
    bool start()
    {
        std::string text;
        return readFile(db.statusPath(), text) && writeFile(backup, text, 0644) && writeFile(config.state + "/started", "");
    }

    int opkg(std::vector<std::string> arguments)
    {
        arguments.insert(arguments.begin(), config.opkgOptions.begin(), config.opkgOptions.end());
        arguments.insert(arguments.begin(), "opkg");
        std::vector<char *> argv;
        for (auto &argument : arguments)
            argv.push_back(argument.data());
        argv.push_back(nullptr);
        const char *environment[] = {"PATH=/usr/sbin:/usr/bin:/sbin:/bin", "HOME=/root", "LC_ALL=C", nullptr};
        // In a pipe opkg's output would come at its end, all at once
        Fd in(posix_openpt(O_RDWR | O_NOCTTY | O_CLOEXEC)), out;
        char name[64];
        if (in < 0 || grantpt(in) < 0 || unlockpt(in) < 0 || ptsname_r(in, name, sizeof(name)))
            return 127;
        out = Fd(open(name, O_RDWR | O_NOCTTY | O_CLOEXEC));
        if (out < 0)
            return 127;
        posix_spawn_file_actions_t actions;
        posix_spawn_file_actions_init(&actions);
        posix_spawn_file_actions_addopen(&actions, 0, "/dev/null", O_RDONLY, 0);
        posix_spawn_file_actions_adddup2(&actions, out, 1);
        posix_spawn_file_actions_adddup2(&actions, out, 2);
        pid_t pid;
        int r = posix_spawn(&pid, config.opkg.c_str(), &actions, nullptr, argv.data(), const_cast<char **>(environment));
        posix_spawn_file_actions_destroy(&actions);
        out.reset();
        if (r) {
            log += std::string("opkg: ") + strerror(r) + "\n";
            return 127;
        }
        return follow(pid, in);
    }

    // A daemon that a maintainer script left behind may keep the pipe: opkg's end counts
    int follow(pid_t pid, int in)
    {
        std::string line;
        char buffer[4096];
        int status = 0;
        fcntl(in, F_SETFL, O_NONBLOCK);
        size_t after = 0; // what was read since opkg's end
        for (bool ended = false;;) {
            if (!ended && waitpid(pid, &status, WNOHANG) == pid)
                ended = true;
            ssize_t n = read(in, buffer, sizeof(buffer));
            if (n > 0) {
                for (ssize_t i = 0; i < n; i++) {
                    if (buffer[i] != '\n') {
                        if (line.size() < 1024 && buffer[i] != '\r')
                            line += buffer[i];
                        continue;
                    }
                    output(line);
                    line.clear();
                }
                if (ended && (after += n) > 65536)
                    break;
                continue;
            }
            if (ended || n == 0 || (errno != EAGAIN && errno != EINTR))
                break; // EIO: nobody has the other end
            pollfd p = {in, POLLIN, 0};
            poll(&p, 1, 200);
        }
        int more;
        if (waitpid(pid, &more, 0) == pid)
            status = more;
        if (!line.empty())
            output(line);
        return WIFEXITED(status) ? WEXITSTATUS(status) : 128 + WTERMSIG(status);
    }

    void output(const std::string &line)
    {
        printf("%s\n", line.c_str());
        fflush(stdout);
        log += line + "\n";
        if (log.size() > 16384)
            log.erase(0, log.size() - 8192);
        auto starts = [&](const std::string &prefix) { return line.compare(0, prefix.size(), prefix) == 0; };
        if (starts("Installing " + job.name + " ") || starts("Upgrading " + job.name + " ") || starts("Downgrading " + job.name + " "))
            stage("unpack");
        else if (starts("Configuring " + job.name + ".")) {
            stage("configure");
            configured = true;
        } else if (starts("Removing " + job.name + " "))
            stage("remove");
        // rc is 0 with files that did not fit, and they have their full size
        if ((starts("Warning when extracting archive entry") && line.find("(errno=28)") != std::string::npos) ||
            (starts("error: opkg_") && line.find("No space left on device") != std::string::npos))
            writeFailed = true;
    }

    // exit: of opkg, -1 when the job was interrupted. What counts is what is installed: opkg also
    // fails because of other packages, and does not always fail when it should.
    Error finish(int exit)
    {
        bool repaired = repair();
        if (!db.load())
            return ioError("cannot read the list of packages");
        auto now = db.find(job.name);
        bool done;
        auto version = plain(fullVersion());
        if (job.install) {
            done = now && now->installed() && plain(now->version) == version;
            auto old = before.find(job.name);
            if (old != before.end() && old->second.installed() && plain(old->second.version) == version)
                done = done && configured;
            if (done && writeFailed) {
                unlink(package.c_str());
                if (old != before.end() && old->second.present())
                    return noSpace("files did not fit: the package is damaged, install it again");
                opkg({"remove", job.name});
                repair(); // of what did not fit then
                bool gone = db.load() && (!db.find(job.name) || !db.find(job.name)->present());
                return noSpace(gone ? "files did not fit: the package was removed again" :
                                      "files did not fit: the package is damaged, install it again");
            }
        } else {
            done = !now || !now->present();
        }
        if (done)
            return {};
        if (exit < 0)
            return Error("interrupted", repaired ? "the list of packages was restored" : "");
        if (repaired || writeFailed)
            return noSpace(repaired ? "the list of packages was restored" : "opkg could not write");
        Error error("opkg");
        error.numbers = {{"exit", exit}};
        error.texts = {{"log", cleanText(tail(), 1024)}};
        return error;
    }

    // opkg leaves out the epoch 0
    static std::string plain(const std::string &version) { return version.compare(0, 2, "0:") ? version : version.substr(2); }

    std::string fullVersion()
    {
        Package p;
        return readControl(package, p) ? job.version : p.version;
    }

    Error noSpace(const std::string &why)
    {
        int64_t free = freeSpace(config.root + "/var/lib/opkg");
        Error error(free < spaceReserve ? "no_space" : "io", why);
        error.numbers = {{"need", int64_t(size) + spaceReserve}, {"free", std::max<int64_t>(0, free)}};
        if (error.code == "io")
            error.numbers.clear();
        return error;
    }

    // Packages that are gone from the list although opkg did not delete its other files about them
    bool repair()
    {
        std::string text;
        if (!readFile(backup, text))
            return false;
        before = OpkgDb::parse(text);
        OpkgDb after(config.root);
        bool readable = after.load();
        for (auto &[name, package] : before) {
            if (!package.present())
                continue;
            auto there = after.find(name);
            if (readable && there && there->present())
                continue;
            if (readable && access((config.root + "/var/lib/opkg/info/" + name + ".control").c_str(), F_OK) < 0)
                continue;
            return rename(backup.c_str(), db.statusPath().c_str()) == 0;
        }
        return false;
    }

    std::string tail()
    {
        if (log.size() <= 1024)
            return log;
        return log.substr(log.size() - 1024);
    }

    const RunnerConfig &config;
    OpkgDb db;
    std::string backup;
    std::string package = config.state + "/job.ipk";
    Job job;
    uint64_t size = 0;
    std::map<std::string, Package> before;
    std::string log, lastStage;
    bool configured = false, writeFailed = false;
};
}

bool runJob(const RunnerConfig &config)
{
    return Runner(config).run();
}
