#include "params_log.hpp"
#include <algorithm>
#include <cmath>
#include <fstream>
#include <map>

std::vector<std::string> csv_fields(const std::string& line) {
    std::vector<std::string> out(1);
    bool quoted = false;
    for (size_t i = 0; i < line.size(); ++i) {
        const char c = line[i];
        if (quoted) {
            if (c == '"' && i + 1 < line.size() && line[i + 1] == '"') out.back() += '"', ++i;
            else if (c == '"') quoted = false;
            else out.back() += c;
        } else if (c == '"') {
            quoted = true;
        } else if (c == ',') {
            out.emplace_back();
        } else if (c != '\r') {
            out.back() += c;
        }
    }
    return out;
}

bool ParamsLog::load(const std::string& path, std::string& error) {
    std::ifstream in(path);
    if (!in) {
        error = "can't read " + path;
        return false;
    }
    std::string line;
    if (!std::getline(in, line)) {
        error = path + " is empty";
        return false;
    }
    std::map<std::string, size_t> col;
    const auto header = csv_fields(line);
    for (size_t i = 0; i < header.size(); ++i) col[header[i]] = i;
    for (const char* need : {"made", "close", "left", "variance", "scale", "nu", "version", "release"})
        if (!col.count(need)) {
            error = path + " has no column " + need;
            return false;
        }
    std::vector<Params> runs;
    for (int row = 2; std::getline(in, line); ++row) {
        if (line.empty()) continue;
        const auto f = csv_fields(line);
        if (f.size() != header.size()) {
            error = path + " row " + std::to_string(row) + " has " + std::to_string(f.size()) + " fields";
            return false;
        }
        Params p;
        try {
            p.made_ms = int64_t(std::llround(std::stod(f[col["made"]]) * 1000));
            p.close_ms = int64_t(std::llround(std::stod(f[col["close"]]) * 1000));
            p.tau_s = std::stod(f[col["left"]]) * 60;
            p.variance = std::stod(f[col["variance"]]);
            p.scale = std::stod(f[col["scale"]]);
            p.nu = std::stod(f[col["nu"]]);
        } catch (const std::exception&) {
            error = path + " row " + std::to_string(row) + " has a value that isn't a number";
            return false;
        }
        p.version = f[col["version"]];
        p.status = f[col["release"]].empty() ? "ok" : "release";
        if (p.close_ms <= p.made_ms || !(p.tau_s >= 60) || !(p.variance > 0) || !(p.scale > 0) || !(p.nu > 2)) {
            error = path + " row " + std::to_string(row) + " has values out of range";
            return false;
        }
        runs.push_back(std::move(p));
    }
    std::stable_sort(runs.begin(), runs.end(), [](const Params& a, const Params& b) { return a.made_ms < b.made_ms; });
    runs_ = std::move(runs);
    return true;
}

const Params* ParamsLog::at(int64_t now_ms) const {
    auto it = std::upper_bound(runs_.begin(), runs_.end(), now_ms, [](int64_t t, const Params& p) { return t < p.made_ms; });
    return it == runs_.begin() ? nullptr : &*std::prev(it);
}
