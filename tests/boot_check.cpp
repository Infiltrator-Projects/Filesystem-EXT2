// SPDX-License-Identifier: GPL-3.0-or-later
// Select the newest published BOOT build, including prereleases.
#include "record.hpp"
#include <regex>
using namespace records;
int main(int argc, char **argv) try {
    require(argc == 2, "Expected release list or --lineage");
    if (string(argv[1]) == "--lineage") {
        std::cout << load().at("status").line() << '\n';
        return 0;
    }
    auto releases = load(argv[1]);
    const std::regex tagPattern(R"(v[0-9]+\.[0-9]+\.[0-9]+)");
    const Value *chosen = nullptr;
    for (auto &r : releases.array()) {
        if (r.at("draft").flag() || !std::regex_match(r.at("tag_name").text(),tagPattern)) continue;
        const string &date = r.at("published_at").line();
        if (!chosen || date >= chosen->at("published_at").line()) chosen = &r;
    }
    require(chosen, "Missing versioned BOOT release");
    const auto &tag = chosen->at("tag_name").text();
    const string package = "infiltrator-boot_"+tag.substr(1)+"_amd64.deb";
    string sha;
    for (auto &asset : chosen->at("assets").array()) {
        if (asset.at("name").text() != package) continue;
        require(sha.empty(), "Ambiguous BOOT package");
        auto digest = asset.at("digest").text();
        require(std::regex_match(digest,std::regex("sha256:[0-9a-f]{64}")), "Invalid BOOT digest");
        sha = digest.substr(7);
    }
    require(!sha.empty(), "Missing BOOT package");
    std::cout << tag << '\t' << sha << '\n';
} catch (const std::exception &e) {
    std::cerr << e.what() << '\n';
    return 1;
}
