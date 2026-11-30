// SPDX-License-Identifier: GPL-3.0-or-later
// A phone and a computer that send anything: the first byte of a piece says what it is, the second how long
#include "server.h"
#include <cstdlib>
#include <filesystem>
#include <memory>
#include <sys/stat.h>
#include <unistd.h>

struct Silent : Host {
    uint64_t time = 1000;
    std::vector<std::function<void(int)>> units;
    uint32_t transfer = 0;
    uint64_t now() override { return time; }
    void notify(const uint8_t *, size_t size) override
    {
        if (size > WM_CHUNK_MAX)
            abort();
    }
    void runUnit(const char *, bool, std::function<void(int)> done) override { units.push_back(done); }
};

static std::string dir;

static void put(const std::string &path, const std::string &text)
{
    std::filesystem::create_directories(path.substr(0, path.rfind('/')));
    writeFile(path, text);
}

extern "C" int LLVMFuzzerInitialize(int *, char ***)
{
    char name[] = "/dev/shm/wp-fuzz-XXXXXX";
    dir = mkdtemp(name);
    mkdir((dir + "/state").c_str(), 0700);
    mkdir((dir + "/run").c_str(), 0700);
    put(dir + "/etc/opkg/arch.conf", "arch all 1\n");
    put(dir + "/var/lib/opkg/status", "Package: app\nVersion: 1\nStatus: install ok installed\n\n");
    put(dir + "/var/lib/opkg/info/app.list", "/usr/share/applications/app.desktop\t0100644\n");
    atexit([] { std::filesystem::remove_all(dir); });
    return 0;
}

extern "C" int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    Silent host;
    Config config;
    config.root = dir;
    config.state = dir + "/state";
    config.runtime = dir + "/run";
    config.maxPackage = config.maxWallpaper = 4096;
    auto server = std::make_unique<Server>(host, config);
    auto computer = [&host] { return std::make_unique<Client>(Client::Computer, [&host](const uint8_t *chunk, size_t n) { host.notify(chunk, n); }); };
    auto desk = computer();
    server->attach(*desk);
    const uint8_t hello[] = {0x80, 4, 0, 1, 1, 0, 0xa1, 0x61, 'v', 1};
    server->request("/a", 517, hello, sizeof(hello));
    server->request(*desk, hello, sizeof(hello));
    while (size >= 2) {
        uint8_t what = data[0];
        size_t n = std::min<size_t>(data[1] + (what & 0x80 ? 256 : 0), size - 2);
        const uint8_t *p = data + 2;
        data += 2 + n;
        size -= 2 + n;
        switch (what & 7) {
        case 0:
        case 1:
            server->request(what & 8 ? "/a" : "/b", 23 + what, p, std::min<size_t>(n, WM_CHUNK_MAX));
            break;
        case 2: { // a whole message
            if (!n)
                break;
            uint8_t message[WM_HEADER + 512];
            wm_header(message, p[0], 1 + what, n - 1);
            std::copy(p + 1, p + n, message + WM_HEADER);
            wm_tx tx;
            wm_tx_init(&tx, message, WM_HEADER + n - 1);
            uint8_t chunk[WM_CHUNK_MAX];
            while (size_t c = wm_tx_next(&tx, 517, chunk)) {
                if (what & 16)
                    server->request(*desk, chunk, c);
                else
                    server->request("/a", 517, chunk, c);
            }
            break;
        }
        case 3:
            if (what & 16)
                server->data(*desk, p, std::min<size_t>(n, WM_CHUNK_MAX));
            else
                server->data("/a", 517, p, std::min<size_t>(n, WM_CHUNK_MAX));
            break;
        case 4:
            host.time += 100 * n;
            server->tick();
            break;
        case 5:
            if (what & 16) {
                server->detach(*desk);
                desk = computer();
                server->attach(*desk);
                server->request(*desk, hello, sizeof(hello));
            } else if (what & 8)
                server->disconnected("/a");
            else
                server->jobChanged();
            break;
        case 6:
            if (!host.units.empty()) {
                auto done = host.units.front();
                host.units.erase(host.units.begin());
                done(int(n) - 1);
            }
            break;
        case 7:
            host.units.clear();
            server = std::make_unique<Server>(host, config);
            desk = computer();
            server->attach(*desk);
            break;
        }
    }
    for (auto &file : std::filesystem::directory_iterator(config.state))
        std::filesystem::remove(file);
    return 0;
}
