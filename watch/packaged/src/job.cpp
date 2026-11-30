// SPDX-License-Identifier: GPL-3.0-or-later
// watch-package-job: does what watch-packaged wrote down, see jobs.h. A unit of its own, because the
// scripts of packages need everything, and because a package can be watch-packaged itself.
#include "runner.h"
#include <getopt.h>
#include <unistd.h>

int main(int argc, char **argv)
{
    RunnerConfig config;
    // For tests
    static const option options[] = {{"root", required_argument, nullptr, 'r'}, {"state", required_argument, nullptr, 's'},
                                     {"opkg", required_argument, nullptr, 'o'}, {}};
    for (int o; (o = getopt_long(argc, argv, "", options, nullptr)) != -1;) {
        if (o == 'r')
            config.root = optarg;
        else if (o == 's')
            config.state = optarg;
        else if (o == 'o')
            config.opkg = optarg;
        else
            return 2;
    }
    if (access((config.state + "/job").c_str(), F_OK) < 0)
        return 0;
    return runJob(config) ? 0 : 1;
}
