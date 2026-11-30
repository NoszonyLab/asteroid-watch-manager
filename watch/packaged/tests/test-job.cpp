// SPDX-License-Identifier: GPL-3.0-or-later
// The job with an opkg that does what it is told, in a root of its own
#include "test.h"
#include "runner.h"

static const char base[] = "Package: libc6\nVersion: 2\nStatus: install ok installed\n\nPackage: app\nVersion: 1\nStatus: install ok installed\n\n";
static const char added[] = "Package: new\nVersion: 1:2.0\nStatus: install ok installed\n\n";

struct Setup {
    Temporary t;
    RunnerConfig config;

    Setup()
    {
        config.root = t.path + "/root";
        config.state = t.path + "/state";
        config.opkg = t.path + "/opkg";
        config.wakeLock = t.path + "/wake_lock";
        config.wakeUnlock = t.path + "/wake_unlock";
        put(config.wakeLock, "");
        put(config.wakeUnlock, "");
        mkdir(config.state.c_str(), 0700);
        put(status(), base);
        for (auto name : {"libc6", "app"})
            put(config.root + "/var/lib/opkg/info/" + name + ".control", "");
    }
    std::string status() { return config.root + "/var/lib/opkg/status"; }
    void opkg(const std::string &script)
    {
        put(config.opkg, "#!/bin/sh\nR=" + config.root + "\nS=" + status() + "\necho \"$@\" >> " + t.path + "/calls\n" + script, 0755);
    }
    void job(bool install, const std::string &name, const std::string &control = "Package: new\nVersion: 1:2.0\nArchitecture: all\n")
    {
        unlink((config.state + "/result").c_str());
        CHECK(writeJob(config.state, {5, install, name, install ? "1:2.0" : ""}));
        if (install)
            makeIpk(config.state + "/job.ipk", control, 3000);
    }
    Error run()
    {
        CHECK(runJob(config));
        for (auto name : {"/job", "/job.ipk", "/started", "/progress"})
            CHECK(access((config.state + name).c_str(), F_OK) < 0);
        CHECK(access((status() + ".watch-packaged").c_str(), F_OK) < 0);
        Result r;
        CHECK(readResult(config.state, r) && r.job.id == 5);
        return r.error;
    }
};

int main()
{
    {
        Setup s;
        s.opkg("");
        CHECK(!runJob(s.config));
    }
    {
        Setup s;
        s.opkg("[ -s $R/../started ] && exit 9; cp " + s.config.state + "/progress $R/../p1; test -f " + s.config.state +
               "/started || exit 8; test -f $S.watch-packaged || exit 7\n[ \"$LC_ALL$HOME\" = C/root ] || exit 6\n"
               "echo 'Installing new (1:2.0) on root'; echo 'Configuring new.'; printf '" + std::string(added) + "' >> $S\n");
        s.job(true, "new");
        EQUAL(s.run().code, "");
        EQUAL(get(s.t.path + "/calls"), "--force-reinstall install " + s.config.state + "/job.ipk\n");
        EQUAL(get(s.t.path + "/p1"), "stage=check\n");
        EQUAL(get(s.config.wakeLock), "watch-package-job 1800000000000");
        EQUAL(get(s.config.wakeUnlock), "watch-package-job");
        EQUAL(get(s.status()), std::string(base) + added);
        // The same once more, but opkg does nothing: what was there before does not count
        s.opkg("exit 255");
        s.job(true, "new");
        EQUAL(s.run().code, "opkg");
        s.opkg("echo 'Configuring new.'");
        s.job(true, "new");
        EQUAL(s.run().code, "");
    }
    {
        // rc 255 because of another package
        Setup s;
        s.opkg("printf '" + std::string(added) + "' >> $S; exit 255");
        s.job(true, "new");
        EQUAL(s.run().code, "");
    }
    {
        // rc 0, but it is not there; the end of the output counts
        Setup s;
        s.opkg("i=0; while [ $i -lt 500 ]; do echo \"line $i of it\"; i=$((i+1)); done; printf last");
        s.job(true, "new");
        auto e = s.run();
        EQUAL(e.code, "opkg");
        CHECK(e.numbers[0].second == 0 && e.texts[0].second.size() <= 1024 && e.texts[0].second.find("line 499 of it\nlast") != std::string::npos);
    }
    {
        // Scripts failed
        Setup s;
        s.opkg("printf 'Package: new\\nVersion: 1:2.0\\nStatus: install ok unpacked\\n\\n' >> $S; echo no >&2; exit 255");
        s.job(true, "new");
        auto e = s.run();
        CHECK(e.code == "opkg" && e.numbers[0].second == 255 && e.texts[0].second == "no\n");
    }
    {
        // No opkg; killed; a child of it that stays does not hold the job
        Setup s;
        s.job(true, "new");
        EQUAL(s.run().numbers[0].second, 127);
        s.opkg("kill -9 $$");
        s.job(true, "new");
        EQUAL(s.run().numbers[0].second, 137);
        s.opkg("sleep 1000 & echo $! > $R/../pid; printf '" + std::string(added) + "' >> $S");
        s.job(true, "new");
        EQUAL(s.run().code, "");
        shell("kill $(cat " + s.t.path + "/pid)");
    }
    {
        // Not what was said, not a package, no space
        Setup s;
        s.opkg("touch $R/../called");
        s.job(true, "other");
        EQUAL(s.run().code, "bad_file");
        s.job(true, "new");
        put(s.config.state + "/job.ipk", "x");
        EQUAL(s.run().code, "bad_file");
        EQUAL(get(s.t.path + "/called"), "(none)");
        s.job(true, "new");
        shell("rm " + s.status());
        EQUAL(s.run().code, "io");
    }
    {
        // Files did not fit: rc is 0 and it looks installed
        Setup s;
        s.opkg("if [ \"$1\" = remove ]; then printf '" + std::string(base) + "' > $S; exit; fi\n"
               "echo \"Warning when extracting archive entry '/usr/share/app/blob': Write failed (errno=28)\"\n"
               "echo 'Configuring new.'; printf '" + std::string(added) + "' >> $S");
        s.job(true, "new");
        auto code = s.run().code;
        CHECK(code == "io" || code == "no_space");
        CHECK(get(s.t.path + "/calls").find("remove new") != std::string::npos);
        EQUAL(get(s.status()), std::string(base));
        // A script of a package that says so is not enough
        s.opkg("echo 'No space left on device'; printf '" + std::string(added) + "' >> $S");
        s.job(true, "new");
        EQUAL(s.run().code, "");
    }
    {
        // The list of packages is cut off
        Setup s;
        for (auto rest : {"head -c 20 $S.watch-packaged > $S", ": > $S", "rm $S", "head -c 80 $S.watch-packaged > $S"}) {
            s.opkg(rest);
            s.job(true, "new");
            auto code = s.run().code;
            CHECK(code == "io" || code == "no_space");
            EQUAL(get(s.status()), std::string(base));
        }
        // A package that opkg really took away
        s.opkg("rm $R/var/lib/opkg/info/app.control; printf 'Package: libc6\\nVersion: 2\\nStatus: install ok installed\\n\\n" + std::string(added) + "' > $S");
        s.job(true, "new");
        EQUAL(s.run().code, "");
        CHECK(get(s.status()).find("app") == std::string::npos);
    }
    {
        // Removal
        Setup s;
        s.opkg("echo 'Removing app (1) from root...'; rm $R/var/lib/opkg/info/app.*; printf 'Package: libc6\\nVersion: 2\\nStatus: install ok installed\\n\\n' > $S; exit 255");
        s.job(false, "app");
        EQUAL(s.run().code, "");
        EQUAL(get(s.t.path + "/calls"), "remove app\n");
        s.opkg("exit 0");
        s.job(false, "libc6");
        EQUAL(s.run().code, "opkg");
    }
    {
        // Interrupted: nothing is done again, only looked at
        Setup s;
        s.opkg("touch $R/../called");
        auto interrupt = [&] {
            put(s.config.state + "/started", "");
            put(s.status() + ".watch-packaged", base);
        };
        s.job(true, "new");
        interrupt();
        EQUAL(s.run().code, "interrupted");
        s.job(true, "new");
        interrupt();
        put(s.status(), std::string(base) + added);
        EQUAL(s.run().code, "");
        s.job(true, "new");
        interrupt();
        put(s.status(), "Package: libc6\nVer");
        EQUAL(s.run().code, "interrupted");
        EQUAL(get(s.status()), std::string(base));
        s.job(false, "app");
        interrupt();
        shell("rm " + s.config.root + "/var/lib/opkg/info/app.control");
        put(s.status(), "Package: libc6\nVersion: 2\nStatus: install ok installed\n\n");
        EQUAL(s.run().code, "");
        EQUAL(get(s.t.path + "/called"), "(none)");
    }
    {
        // Interrupted after the result was written: that one stays
        Setup s;
        s.opkg("touch $R/../called");
        s.job(true, "new");
        CHECK(writeResult(s.config.state, {{5, true, "new", "1:2.0"}, Error("opkg", "as it was")}));
        EQUAL(s.run().msg, "as it was");
        EQUAL(get(s.t.path + "/called"), "(none)");
    }
    {
        // The epoch that opkg leaves out
        Setup s;
        s.opkg("printf 'Package: new\\nVersion: 2.0\\nStatus: install ok installed\\n\\n' >> $S");
        s.job(true, "new", "Package: new\nVersion: 0:2.0\nArchitecture: all\n");
        EQUAL(s.run().code, "");
    }
    {
        // An upgrade that did not fit is not removed, and nothing is said to be
        Setup s;
        put(s.status(), std::string(base) + "Package: new\nVersion: 1\nStatus: install ok installed\n\n");
        s.opkg("echo \"Warning when extracting archive entry '/x': Write failed (errno=28)\"; printf '" + std::string(base) + added + "' > $S");
        s.job(true, "new");
        CHECK(s.run().msg.find("damaged") != std::string::npos);
        CHECK(get(s.t.path + "/calls").find("remove") == std::string::npos);
        // Nor when opkg does not remove it
        put(s.status(), base);
        s.job(true, "new");
        CHECK(s.run().msg.find("damaged") != std::string::npos);
    }
    {
        // What stays behind may print for ever
        Setup s;
        s.opkg("yes & echo $! > $R/../pid; printf '" + std::string(added) + "' >> $S");
        s.job(true, "new");
        EQUAL(s.run().code, "");
        shell("kill $(cat " + s.t.path + "/pid) 2>/dev/null; true");
    }
    puts("job: ok");
}
