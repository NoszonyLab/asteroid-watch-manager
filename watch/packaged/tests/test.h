// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <string>
#include <sys/stat.h>
#include <unistd.h>

#define CHECK(x) \
    do { \
        if (!(x)) { \
            fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #x); \
            abort(); \
        } \
    } while (0)

#define EQUAL(a, b) \
    do { \
        auto av = (a); \
        decltype(av) bv = (b); \
        if (!(av == bv)) { \
            fprintf(stderr, "%s:%d: %s is not %s\n", __FILE__, __LINE__, #a, #b); \
            show(av); \
            show(bv); \
            abort(); \
        } \
    } while (0)

inline void show(const std::string &s) { fprintf(stderr, "  \"%s\"\n", s.c_str()); }
template <typename T> void show(const T &v)
{
    if constexpr (std::is_arithmetic_v<T>)
        fprintf(stderr, "  %lld\n", (long long)v);
}

// A directory that is gone at the end
class Temporary {
public:
    Temporary()
    {
        char name[] = "/tmp/wp-test-XXXXXX";
        CHECK(mkdtemp(name));
        path = name;
    }
    ~Temporary() { std::filesystem::remove_all(path); }
    std::string path;
};

inline void put(const std::string &path, const std::string &text, mode_t mode = 0644)
{
    std::filesystem::create_directories(path.substr(0, path.rfind('/')));
    FILE *f = fopen(path.c_str(), "w");
    CHECK(f && fwrite(text.data(), 1, text.size(), f) == text.size());
    fclose(f);
    chmod(path.c_str(), mode);
}

inline std::string get(const std::string &path)
{
    std::string out;
    FILE *f = fopen(path.c_str(), "r");
    if (!f)
        return "(none)";
    char buffer[4096];
    for (size_t n; (n = fread(buffer, 1, sizeof(buffer), f));)
        out.append(buffer, n);
    fclose(f);
    return out;
}

inline void shell(const std::string &command) { CHECK(system(command.c_str()) == 0); }

// An ipk with one file, as opkg-build makes it
inline void makeIpk(const std::string &path, const std::string &control, size_t size, const std::string &compress = "--zstd")
{
    Temporary t;
    put(t.path + "/c/control", control);
    put(t.path + "/d/usr/share/app/blob", std::string(size, 'x'));
    put(t.path + "/d/usr/share/applications/app.desktop", "[Desktop Entry]\nName=App\n");
    put(t.path + "/debian-binary", "2.0\n");
    std::string ext = compress == "--zstd" ? "zst" : compress == "-z" ? "gz" : "xz";
    shell("cd " + t.path + "/c && tar -czf ../control.tar.gz ./control && cd ../d && tar " + compress + " -cf ../data.tar." + ext +
          " . && cd .. && rm -f " + path + " && ar rc " + path + " debian-binary control.tar.gz data.tar." + ext);
}
