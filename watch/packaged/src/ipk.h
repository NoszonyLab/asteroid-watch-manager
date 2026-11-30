// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "opkgdb.h"

// Reads control: what the package says about itself
Error readControl(const std::string &path, Package &out);

// What the files take on a disk with blocks of 4096 bytes. Reads the whole archive; above limit: no_space
Error readSize(const std::string &path, uint64_t &size, uint64_t limit);
