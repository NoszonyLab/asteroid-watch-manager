// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <cstdint>
#include <map>
#include <string>
#include <utility>
#include <vector>

// What an ERROR or a RESULT tells the phone
struct Error {
    std::string code; // empty: no error
    std::string msg;
    std::vector<std::pair<std::string, int64_t>> numbers;
    std::vector<std::pair<std::string, std::string>> texts;
    std::vector<std::string> names;

    Error() = default;
    explicit Error(std::string code, std::string msg = {}) : code(std::move(code)), msg(std::move(msg)) {}
    explicit operator bool() const { return !code.empty(); }
};

Error ioError(const std::string &what);

// Closes what it holds
class Fd {
public:
    explicit Fd(int fd = -1) : fd(fd) {}
    Fd(Fd &&other) noexcept : fd(other.fd) { other.fd = -1; }
    Fd &operator=(Fd &&other) noexcept
    {
        std::swap(fd, other.fd);
        return *this;
    }
    ~Fd() { reset(); }
    void reset();
    operator int() const { return fd; }

private:
    int fd;
};

// Reads at most limit bytes; false when it cannot be read or is longer
bool readFile(const std::string &path, std::string &out, size_t limit = 8 << 20);
// Replaces the file in one step, on the disk when it returns
bool writeFile(const std::string &path, const std::string &content, mode_t mode = 0600);
bool writeAll(int fd, const void *data, size_t size);

// Records of one key=value per line, with \n and \\ escaped
using Record = std::map<std::string, std::string>;
bool readRecord(const std::string &path, Record &out);
bool writeRecord(const std::string &path, const Record &record);
std::string recordText(const Record &record);
Record recordFrom(const std::string &text);

bool parseNumber(const std::string &text, uint64_t &out, uint64_t max = UINT64_MAX);
// Valid UTF-8 without NUL, cut at a character within limit bytes
std::string cleanText(const std::string &text, size_t limit);
std::vector<std::string> split(const std::string &text, char separator);
std::string trim(const std::string &text);
std::string hex(const void *data, size_t size);
bool unhex(const std::string &text, void *data, size_t size);
// Free bytes for everybody on the file system of path; -1: unknown
int64_t freeSpace(const std::string &path);
