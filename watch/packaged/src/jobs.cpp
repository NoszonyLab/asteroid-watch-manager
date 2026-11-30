// SPDX-License-Identifier: GPL-3.0-or-later
#include "jobs.h"
#include "opkgdb.h"
#include <unistd.h>

static Record record(const Job &job)
{
    return {{"id", std::to_string(job.id)}, {"op", job.install ? "install" : "remove"}, {"name", job.name}, {"version", job.version},
            {"by", job.computer ? "computer" : "phone"}};
}

static bool fromRecord(const Record &r, Job &job)
{
    auto get = [&](const char *key) {
        auto found = r.find(key);
        return found == r.end() ? std::string() : found->second;
    };
    uint64_t id;
    if (!parseNumber(get("id"), id, INT32_MAX) || !id || !validPackageName(get("name")))
        return false;
    job.id = id;
    job.install = get("op") == "install";
    job.name = get("name");
    job.version = get("version");
    job.computer = get("by") == "computer";
    return job.install || get("op") == "remove";
}

bool readJob(const std::string &state, Job &job)
{
    Record r;
    return readRecord(state + "/job", r) && fromRecord(r, job);
}

bool writeJob(const std::string &state, const Job &job)
{
    return writeRecord(state + "/job", record(job));
}

bool readResult(const std::string &state, Result &result)
{
    Record r;
    result = {};
    if (!readRecord(state + "/result", r) || !fromRecord(r, result.job))
        return false;
    result.error.code = r["code"];
    result.error.msg = r["msg"];
    for (auto &[key, value] : r) {
        uint64_t n;
        if (key.compare(0, 2, "n.") == 0 && parseNumber(value, n, INT64_MAX))
            result.error.numbers.push_back({key.substr(2), int64_t(n)});
        else if (key.compare(0, 2, "t.") == 0)
            result.error.texts.push_back({key.substr(2), value});
    }
    if (!r["names"].empty())
        result.error.names = split(r["names"], '\n');
    return true;
}

bool writeResult(const std::string &state, const Result &result)
{
    Record r = record(result.job);
    r["code"] = result.error.code;
    r["msg"] = result.error.msg;
    for (auto &[key, value] : result.error.numbers)
        r["n." + key] = std::to_string(value < 0 ? 0 : value);
    for (auto &[key, value] : result.error.texts)
        r["t." + key] = value;
    for (auto &name : result.error.names)
        r["names"] += (r["names"].empty() ? "" : "\n") + name;
    return writeRecord(state + "/result", r);
}

void clearJob(const std::string &state)
{
    for (auto name : {"/job.ipk", "/progress", "/job", "/started"})
        unlink((state + name).c_str());
}
