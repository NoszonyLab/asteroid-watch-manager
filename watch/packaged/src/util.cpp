// SPDX-License-Identifier: GPL-3.0-or-later
#include "util.h"
#include <cerrno>
#include <cstring>
#include <fcntl.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <unistd.h>

Error ioError(const std::string &what)
{
    return Error(errno == ENOSPC || errno == EDQUOT ? "no_space" : "io", what + ": " + strerror(errno));
}

void Fd::reset()
{
    if (fd >= 0)
        close(fd);
    fd = -1;
}

bool readFile(const std::string &path, std::string &out, size_t limit)
{
    Fd fd(open(path.c_str(), O_RDONLY | O_CLOEXEC | O_NONBLOCK));
    out.clear();
    if (fd < 0)
        return false;
    char buffer[16384];
    for (;;) {
        ssize_t n = read(fd, buffer, sizeof(buffer));
        if (n < 0 && errno == EINTR)
            continue;
        if (n < 0)
            return false;
        if (n == 0)
            return true;
        if (out.size() + n > limit) {
            errno = EFBIG;
            return false;
        }
        out.append(buffer, n);
    }
}

bool writeAll(int fd, const void *data, size_t size)
{
    auto p = static_cast<const char *>(data);
    while (size) {
        ssize_t n = write(fd, p, size);
        if (n < 0 && errno == EINTR)
            continue;
        if (n <= 0)
            return false;
        p += n;
        size -= n;
    }
    return true;
}

bool writeFile(const std::string &path, const std::string &content, mode_t mode)
{
    std::string part = path + ".new";
    Fd fd(open(part.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC | O_NOFOLLOW, mode));
    if (fd < 0)
        return false;
    if (!writeAll(fd, content.data(), content.size()) || fchmod(fd, mode) < 0 || fsync(fd) < 0 ||
        rename(part.c_str(), path.c_str()) < 0) {
        int saved = errno;
        unlink(part.c_str());
        errno = saved;
        return false;
    }
    Fd dir(open(path.substr(0, path.rfind('/') + 1).c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC));
    return dir >= 0 && fsync(dir) == 0;
}

std::string recordText(const Record &record)
{
    std::string out;
    for (auto &[key, value] : record) {
        out += key + '=';
        for (char c : value) {
            if (c == '\n')
                out += "\\n";
            else if (c == '\\')
                out += "\\\\";
            else
                out += c;
        }
        out += '\n';
    }
    return out;
}

Record recordFrom(const std::string &text)
{
    Record out;
    for (auto &line : split(text, '\n')) {
        size_t equals = line.find('=');
        if (equals == std::string::npos)
            continue;
        std::string value;
        for (size_t i = equals + 1; i < line.size(); i++) {
            if (line[i] == '\\' && i + 1 < line.size()) {
                i++;
                value += line[i] == 'n' ? '\n' : line[i];
            } else {
                value += line[i];
            }
        }
        out[line.substr(0, equals)] = value;
    }
    return out;
}

bool readRecord(const std::string &path, Record &out)
{
    std::string text;
    if (!readFile(path, text, 65536))
        return false;
    out = recordFrom(text);
    return true;
}

bool writeRecord(const std::string &path, const Record &record)
{
    return writeFile(path, recordText(record));
}

bool parseNumber(const std::string &text, uint64_t &out, uint64_t max)
{
    if (text.empty() || text.size() > 20)
        return false;
    uint64_t value = 0;
    for (char c : text) {
        if (c < '0' || c > '9' || value > (UINT64_MAX - (c - '0')) / 10)
            return false;
        value = value * 10 + (c - '0');
    }
    if (value > max)
        return false;
    out = value;
    return true;
}

std::string cleanText(const std::string &text, size_t limit)
{
    std::string out;
    for (size_t i = 0; i < text.size();) {
        uint8_t c = text[i];
        size_t n = c < 0x80 ? 1 : c >= 0xc2 && c < 0xe0 ? 2 : c >= 0xe0 && c < 0xf0 ? 3 : c >= 0xf0 && c < 0xf5 ? 4 : 0;
        bool good = n && c && i + n <= text.size();
        for (size_t k = 1; good && k < n; k++)
            good = (uint8_t(text[i + k]) & 0xc0) == 0x80;
        if (good && n >= 3) {
            uint8_t d = text[i + 1];
            good = !(c == 0xe0 && d < 0xa0) && !(c == 0xed && d >= 0xa0) && !(c == 0xf0 && d < 0x90) && !(c == 0xf4 && d >= 0x90);
        }
        size_t width = good ? n : 1;
        if (out.size() + width > limit)
            break;
        out += good ? text.substr(i, n) : "?";
        i += good ? n : 1;
    }
    return out;
}

std::vector<std::string> split(const std::string &text, char separator)
{
    std::vector<std::string> out;
    size_t start = 0;
    for (;;) {
        size_t end = text.find(separator, start);
        out.push_back(text.substr(start, end == std::string::npos ? end : end - start));
        if (end == std::string::npos)
            return out;
        start = end + 1;
    }
}

std::string trim(const std::string &text)
{
    size_t start = text.find_first_not_of(" \t\r\n");
    if (start == std::string::npos)
        return {};
    return text.substr(start, text.find_last_not_of(" \t\r\n") - start + 1);
}

std::string hex(const void *data, size_t size)
{
    static const char digits[] = "0123456789abcdef";
    auto p = static_cast<const uint8_t *>(data);
    std::string out;
    for (size_t i = 0; i < size; i++) {
        out += digits[p[i] >> 4];
        out += digits[p[i] & 15];
    }
    return out;
}

static int nibble(char c)
{
    return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : -1;
}

bool unhex(const std::string &text, void *data, size_t size)
{
    if (text.size() != 2 * size)
        return false;
    auto p = static_cast<uint8_t *>(data);
    for (size_t i = 0; i < size; i++) {
        int high = nibble(text[2 * i]), low = nibble(text[2 * i + 1]);
        if (high < 0 || low < 0)
            return false;
        p[i] = high << 4 | low;
    }
    return true;
}

int64_t freeSpace(const std::string &path)
{
    struct statvfs s;
    if (statvfs(path.c_str(), &s) < 0)
        return -1;
    return int64_t(s.f_bavail) * int64_t(s.f_frsize);
}
