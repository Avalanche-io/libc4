// SPDX-License-Identifier: Apache-2.0
// The shared C4 ID parse vector (testdata/id-parse-vector; its README says
// how it was made). Every case goes through c4::ID::Parse and c4_id_parse:
// an accepted one gives its digest, and a refused one throws
// std::invalid_argument naming the kind of fault, checked in the vector's
// order (length, prefix, first bad character, range), while c4_id_parse
// returns C4_ERR_INVALID_ID. By the maintainer's ruling of 2026-12-16 a
// parser is strict: anything that is not a C4 ID is refused.

#include "c4/c4.h"
#include "c4/c4.hpp"

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <fstream>
#include <stdexcept>
#include <string>
#include <vector>

#ifndef C4_ID_PARSE_VECTOR_DIR
#error "C4_ID_PARSE_VECTOR_DIR must be defined by the build"
#endif

namespace {

struct Case {
    int line;
    std::string input;  // the bytes
    std::string verdict; // "ok" or "refuse"
    std::string detail;  // the digest's hex, or the kind
};

std::string unhex(const std::string &h) {
    auto nib = [](char c) -> int {
        if (c >= '0' && c <= '9') return c - '0';
        if (c >= 'a' && c <= 'f') return c - 'a' + 10;
        throw std::runtime_error("bad hex");
    };
    std::string out;
    for (size_t i = 0; i + 1 < h.size(); i += 2)
        out += static_cast<char>(nib(h[i]) * 16 + nib(h[i + 1]));
    return out;
}

std::string tohex(const uint8_t *p, size_t n) {
    static const char *d = "0123456789abcdef";
    std::string out;
    for (size_t i = 0; i < n; i++) {
        out += d[p[i] >> 4];
        out += d[p[i] & 0xf];
    }
    return out;
}

std::vector<Case> cases() {
    std::ifstream f(std::string(C4_ID_PARSE_VECTOR_DIR) + "/cases.tsv", std::ios::binary);
    REQUIRE(f.is_open());
    std::vector<Case> out;
    std::string line;
    int n = 0;
    while (std::getline(f, line)) {
        n++;
        if (line.empty() || line[0] == '#')
            continue;
        auto tab = line.find('\t');
        REQUIRE(tab != std::string::npos);
        std::string want = line.substr(tab + 1);
        auto sp = want.find(' ');
        REQUIRE(sp != std::string::npos);
        out.push_back({n, unhex(line.substr(0, tab)), want.substr(0, sp), want.substr(sp + 1)});
    }
    return out;
}

} // namespace

// The range check compares digits against the largest C4 ID, a literal in
// the parser. It is the encoder's own text for 64 bytes of 0xff.
TEST_CASE("id-parse vector: the largest C4 ID is the encoder's text for 64 bytes of 0xff", "[c4][id][vector][strict]") {
    uint8_t ff[64];
    std::fill(ff, ff + 64, 0xff);
    const std::string largest = c4::ID::FromDigest(ff, 64).String();
    REQUIRE(largest == "c467rpwLCuS5DGA8KGZXKsVQ7dnPb9goRLoKfgGbLfQg9WoLUgNY77E2jT11fem3coV9nAkguBACzrU1iyZM4B8roQ");
    REQUIRE(c4::ID::Parse(largest).String() == largest);
    // Its last digit raised by one is 2^512.
    std::string over = largest;
    over.back() = 'R';
    REQUIRE_THROWS_AS(c4::ID::Parse(over), std::invalid_argument);
}

TEST_CASE("id-parse vector: every case parses or is refused as it states", "[c4][id][vector][strict]") {
    const auto all = cases();
    REQUIRE(all.size() == 117);
    size_t ok = 0, refused = 0;
    for (const auto &c : all) {
        INFO("cases.tsv line " << c.line << ": " << c.verdict << " " << c.detail);
        c4_id_t *out = c4_id_new();
        const c4_error_t rc = c4_id_parse(c.input.data(), c.input.size(), out);
        if (c.verdict == "ok") {
            ok++;
            try {
                auto id = c4::ID::Parse(c.input);
                CHECK(tohex(id.Digest().data(), id.Digest().size()) == c.detail);
                CHECK(id.String() == c.input);
            } catch (const std::exception &e) {
                FAIL_CHECK("refused: " << e.what());
            }
            CHECK(rc == C4_OK);
            CHECK(tohex(c4_id_digest(out), 64) == c.detail);
        } else {
            REQUIRE(c.verdict == "refuse");
            refused++;
            try {
                (void)c4::ID::Parse(c.input);
                FAIL_CHECK("accepted; it must be refused: " << c.detail);
            } catch (const std::invalid_argument &e) {
                CHECK(std::string(e.what()).rfind("C4 ID " + c.detail + ":", 0) == 0);
            }
            CHECK(rc == C4_ERR_INVALID_ID);
        }
        c4_id_free(out);
    }
    CHECK(ok == 43);
    CHECK(refused == 74);
}
