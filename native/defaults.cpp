// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 CoAsia Nexell Co., Ltd.
// swisp_live_defaults <out.yaml> [--overrides f.yaml] [--usage f.yaml] [--isp-config f.yaml]
//
// The ISP settings a session opens with, written in readIspConfig() form.
// With no option: the shipped settings, as the session opens them without an
// overrides file (installed profiles + the module's usage profile) -- the ISP
// panel's defaults. The options read an exported file the way an application
// does, to check it without installing it:
//   --overrides   ProfileParams::overrides (what /var/lib/nexell_swisp/overrides.yaml is)
//   --usage       ProfileParams::usage_profile
//   --isp-config  readIspConfig() over that config (what setConfig() would apply)
#include "nexell/swisp/isp_config_io.hpp"
#include "nexell/swisp/session.hpp"
#include "nexell/swisp/version.hpp"

#include <cstdio>
#include <string>

int main(int argc, char** argv) {
    namespace sw = nexell::swisp;
    const char* usage =
        "usage: swisp_live_defaults <out.yaml> [--overrides f.yaml] [--usage f.yaml] [--isp-config f.yaml]\n";
    std::string out, isp_config;
    sw::ProfileParams pp;
    pp.overrides.clear();   // never this machine's /var/lib file
    for (int i = 1; i < argc; ++i) {
        const std::string a = argv[i];
        if (a == "--overrides" || a == "--usage" || a == "--isp-config") {
            if (i + 1 >= argc) { std::fprintf(stderr, "%s needs a file\n%s", a.c_str(), usage); return 2; }
            const std::string f = argv[++i];
            if (std::FILE* fp = std::fopen(f.c_str(), "r")) std::fclose(fp);
            else { std::fprintf(stderr, "%s: cannot read %s\n", a.c_str(), f.c_str()); return 1; }
            if (a == "--overrides") pp.overrides = f;
            else if (a == "--usage") pp.usage_profile = f;
            else isp_config = f;
        } else if (out.empty() && a.rfind("--", 0) != 0) {
            out = a;
        } else {
            std::fprintf(stderr, "%s", usage);
            return 2;
        }
    }
    if (out.empty()) {
        std::fprintf(stderr, "%s", usage);
        return 2;
    }
    sw::Status st;
    sw::IspConfig c = sw::IspSession::defaultConfig(pp, &st);
    if (!st.ok()) {
        std::fprintf(stderr, "defaultConfig: %s\n", st.message().c_str());
        return 1;
    }
    std::string err;
    if (!isp_config.empty() && !sw::readIspConfig(isp_config, c, err)) {
        std::fprintf(stderr, "--isp-config: %s\n", err.c_str());
        return 1;
    }
    if (!sw::writeIspConfig(out, c, err)) {
        std::fprintf(stderr, "%s\n", err.c_str());
        return 1;
    }
    std::printf("%s\n", NEXELL_SWISP_VERSION_STRING);
    return 0;
}
