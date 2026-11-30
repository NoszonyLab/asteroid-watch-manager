// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "jobs.h"
#include "opkgdb.h"
#include <functional>

struct RunnerConfig {
    std::string root; // empty but in tests
    std::string state = "/var/lib/watch-packaged";
    std::string opkg = "/usr/bin/opkg";
    std::vector<std::string> opkgOptions;
    std::string wakeLock = "/sys/power/wake_lock";
    std::string wakeUnlock = "/sys/power/wake_unlock";
};

// Does the job in the state directory, or finds out what came of it when it was interrupted.
// False when there is none or its result could not be written
bool runJob(const RunnerConfig &config);
