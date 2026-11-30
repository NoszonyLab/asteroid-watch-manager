// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "util.h"

// The files with which watch-packaged and watch-package-job talk, in the state directory:
//   job        what is to be done; there until it is done
//   started    opkg was started for it
//   progress   stage=
//   result     the outcome of the last job, until the phone has it
//   job.ipk    the package to install
struct Job {
    uint32_t id = 0;
    bool install = false;
    std::string name, version;
    bool computer = false; // who asked for it: a computer, or the phone
};

bool readJob(const std::string &state, Job &job);
bool writeJob(const std::string &state, const Job &job);

struct Result {
    Job job;
    Error error; // none: it worked
};

bool readResult(const std::string &state, Result &result);
bool writeResult(const std::string &state, const Result &result);
// After the result, so that a job is never lost
void clearJob(const std::string &state);
