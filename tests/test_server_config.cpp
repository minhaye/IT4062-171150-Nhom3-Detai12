#include "server/auth/credentials.hpp"

#include <sys/stat.h>
#include <unistd.h>

#include <cstdlib>
#include <fstream>
#include <filesystem>
#include <iostream>
#include <string>
#include <vector>

namespace {
using namespace vctl::server;

void require(bool condition, const std::string& label) {
    if (!condition) {
        std::cerr << "FAIL F01 config: " << label << '\n';
        std::exit(1);
    }
}

// Disposable localhost-only test credentials; never print row contents.
std::string row(const std::string& pair = "p1", const std::string& controller = "c1",
                const std::string& vehicle = "v1") {
    return pair + '\t' + controller + '\t' + std::string(64, 'a') + '\t' +
           vehicle + '\t' + std::string(64, 'B') + '\n';
}

struct Fixture {
    std::string path;
    Fixture() {
        const auto directory = std::filesystem::is_directory("/tmp/opencode")
                                   ? std::filesystem::path("/tmp/opencode")
                                   : std::filesystem::temp_directory_path();
        auto name = (directory / "vctl-config-XXXXXX").string();
        const int fd = ::mkstemp(name.data());
        require(fd >= 0, "create owner-only fixture");
        ::close(fd);
        path = name;
    }
    ~Fixture() { ::unlink(path.c_str()); }
    void write(const std::string& text) const {
        std::ofstream file(path, std::ios::binary | std::ios::trunc);
        file << text;
        require(static_cast<bool>(file), "write fixture");
    }
};
} // namespace

int main() {
    Fixture file;
    CredentialMap output;
    std::string error;
    file.write("# DIC-1 disposable test fixture\n\n" + row() + row("p2", "c2", "v2"));
    require(load_credentials(file.path, output, error), "valid five-column multi-pair TSV");
    require(output.size() == 4, "two complete pairs");
    require(output.at("c1").role == EndpointRole::Controller &&
            output.at("v1").role == EndpointRole::Vehicle &&
            output.at("c2").pair_id == "p2", "configured identities/roles/pairs");
    require(output.at("c1").secret == auth::Secret(32, 0xaa) &&
            output.at("v1").secret == auth::Secret(32, 0xbb), "hex decoded, both cases");

    auto reject = [&](const std::string& text, const std::string& label) {
        file.write(text);
        error.clear();
        require(!load_credentials(file.path, output, error), label);
        require(!error.empty(), label + ": diagnostic");
        require(error.find(std::string(64, 'a')) == std::string::npos &&
                error.find(std::string(64, 'B')) == std::string::npos,
                label + ": no secret in diagnostic");
        // A malformed later row must not publish even a valid prefix.
        require(output.size() == 4 && output.at("c2").pair_id == "p2" &&
                output.at("v1").secret == auth::Secret(32, 0xbb), label + ": atomic output");
        std::cout << "PASS F01 config rejection: " << label << '\n';
    };

    reject("", "empty registry");
    reject("# comment\n\n", "comment-only registry");
    reject(row() + "broken\n", "valid prefix then malformed row");
    reject("p1 c1 " + std::string(64, 'a') + " v1 " + std::string(64, 'B') + '\n',
           "spaces are not TAB delimiters");
    reject("c1 CONTROLLER p1 " + std::string(64, 'a') + '\n', "legacy incomplete pair");
    reject(row() + row("p2", "c1", "v2"), "duplicate Controller ID");
    reject(row() + row("p2", "c2", "v1"), "duplicate Vehicle ID");
    reject(row() + row("p2", "v1", "v2"), "duplicate ID across roles");
    reject(row("p1", "same", "same"), "same ID in one pair");
    reject(row() + row("p1", "c2", "v2"), "duplicate pair ID");
    reject(row(""), "empty pair ID");
    reject(row("bad pair"), "invalid pair ID");
    reject(row(std::string(33, 'p')), "oversized pair ID");
    reject(row("p1", ""), "empty client ID");
    reject(row("p1", "c/1"), "invalid client ID");
    reject(row("p1", std::string(33, 'c')), "oversized client ID");
    reject(row("p1", "c\xc3\xa9"), "non-ASCII ID");
    reject(row("p1", std::string("c\0x", 3)), "embedded NUL ID");
    reject(" \n" + row(), "whitespace-only is not an empty line");
    reject(" # indented comment\n" + row(), "comment must begin with hash");
    reject(row() + '\t', "extra empty column/row");
    auto trailing = row();
    trailing.insert(trailing.size() - 1, "\t");
    reject(trailing, "trailing TAB creates sixth column");
    auto extra = row();
    extra.insert(extra.size() - 1, "\textra");
    reject(extra, "sixth column");
    for (const std::size_t length : {0u, 62u, 63u, 65u, 66u, 256u}) {
        reject("p1\tc1\t" + std::string(length, 'a') + "\tv1\t" + std::string(64, 'B') + '\n',
               "Controller PSK length " + std::to_string(length));
        reject("p1\tc1\t" + std::string(64, 'a') + "\tv1\t" + std::string(length, 'B') + '\n',
               "Vehicle PSK length " + std::to_string(length));
    }
    reject("p1\tc1\t" + std::string(63, 'a') + "g\tv1\t" + std::string(64, 'B') + '\n',
           "non-hex Controller PSK");
    reject("p1\tc1\t" + std::string(64, 'a') + "\tv1\t" + std::string(63, 'B') + "z\n",
           "non-hex Vehicle PSK");
    reject(std::string(1025, 'x'), "oversized row");
    std::string many;
    for (int i = 1; i <= 65; ++i)
        many += row("p" + std::to_string(i), "c" + std::to_string(i), "v" + std::to_string(i));
    reject(many, "capacity overflow is atomic");

    file.write(row());
    require(::chmod(file.path.c_str(), 0644) == 0, "change fixture permissions");
    require(!load_credentials(file.path, output, error) && output.size() == 4,
            "owner-only permissions preserved");
    require(!load_credentials(file.path + ".missing", output, error) && output.size() == 4,
            "missing file preserves output");
    require(!load_credentials(std::filesystem::path(file.path).parent_path(), output, error),
            "non-regular file rejected");
    require(::chmod(file.path.c_str(), 0600) == 0, "restore fixture permissions");
    file.write(row(std::string(32, 'p'), std::string(32, 'c'), std::string(32, 'v')));
    require(load_credentials(file.path, output, error) && output.size() == 2,
            "32-byte IDs accepted and output replaced");
    auto crlf = row("P_1-x.y", "C_1-x.y", "V_1-x.y");
    crlf.insert(crlf.size() - 1, "\r");
    file.write("# comment\r\n\r\n" + crlf);
    require(load_credentials(file.path, output, error), "CRLF and canonical punctuation");
    auto no_newline = row();
    no_newline.pop_back();
    file.write(no_newline);
    require(load_credentials(file.path, output, error), "final row without newline");
    many.clear();
    for (int i = 1; i <= 64; ++i)
        many += row("p" + std::to_string(i), "c" + std::to_string(i), "v" + std::to_string(i));
    file.write(many);
    require(load_credentials(file.path, output, error) && output.size() == 128,
            "64 complete pairs accepted at existing configured capacity");
    std::cout << "PASS F01 config: actual loader, strict TSV, complete pairs, atomic rejection\n";
}
