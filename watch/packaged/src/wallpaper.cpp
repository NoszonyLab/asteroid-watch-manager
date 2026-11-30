// SPDX-License-Identifier: GPL-3.0-or-later
// watch-wallpaper: saves the picture on stdin as $NAME in the user's folder of
// wallpapers. Runs as the user, started by watch-packaged.
#include "util.h"
#include <cerrno>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

// Exit status: 0, 1 cannot be read, 2 wrong call, 3 cannot be written, 4 no space (server.h)
static int failed(const char *what)
{
    int status = errno == ENOSPC || errno == EDQUOT ? 4 : 3;
    fprintf(stderr, "%s: %s\n", what, strerror(errno));
    return status;
}

int main()
{
    const char *home = getenv("HOME"), *n = getenv("NAME");
    std::string name = n ? n : "";
    if (geteuid() == 0 || !home || home[0] != '/') {
        fprintf(stderr, "not started for a user\n");
        return 2;
    }
    if (name.compare(0, 6, "phone-") || name.size() > 64 ||
        name.find_first_not_of("abcdefghijklmnopqrstuvwxyz0123456789.-") != std::string::npos) {
        fprintf(stderr, "not a name\n");
        return 2;
    }
    umask(022);
    std::string dir = home;
    for (auto part : {"/.local", "/share", "/asteroid-launcher", "/wallpapers", "/full"}) {
        dir += part;
        if (mkdir(dir.c_str(), 0755) < 0 && errno != EEXIST)
            return failed(dir.c_str());
    }
    std::string target = dir + "/" + name, part = dir + "/." + name + ".part";
    unlink(part.c_str());
    Fd out(open(part.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC | O_NOFOLLOW, 0644));
    if (out < 0)
        return failed(part.c_str());
    int status = 0;
    char buffer[65536];
    ssize_t size;
    while ((size = read(0, buffer, sizeof(buffer))) > 0 && !status)
        if (!writeAll(out, buffer, size))
            status = failed("write");
    if (!status && size < 0)
        status = 1;
    if (!status && (fsync(out) < 0 || rename(part.c_str(), target.c_str()) < 0))
        status = failed(target.c_str());
    if (status)
        unlink(part.c_str());
    return status;
}
