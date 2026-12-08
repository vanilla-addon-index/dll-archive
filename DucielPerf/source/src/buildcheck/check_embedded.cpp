// Build-time check: every file given after the DLL must appear byte for byte in
// the DLL (the .incbin'd assets are stored uncompressed in .rdata). Catches a
// stale embedded.o reused from the compiler cache.
//
//   check_embedded <dll> <asset>...      exit 0 if all are found, 1 otherwise
#include <algorithm>
#include <cstdio>
#include <string>
#include <vector>

static bool read_file(const char *path, std::string &out) {
    FILE *f = std::fopen(path, "rb");
    if (!f) return false;
    char buf[65536];
    size_t n;
    out.clear();
    while ((n = std::fread(buf, 1, sizeof buf, f)) > 0) out.append(buf, n);
    std::fclose(f);
    return true;
}

int main(int argc, char **argv) {
    if (argc < 3) {
        std::fprintf(stderr, "usage: check_embedded <dll> <asset>...\n");
        return 2;
    }
    std::string dll;
    if (!read_file(argv[1], dll)) {
        std::fprintf(stderr, "check_embedded: cannot read %s\n", argv[1]);
        return 2;
    }
    int bad = 0;
    for (int i = 2; i < argc; i++) {
        std::string asset;
        if (!read_file(argv[i], asset)) {
            std::fprintf(stderr, "check_embedded: cannot read %s\n", argv[i]);
            bad++;
            continue;
        }
        if (std::search(dll.begin(), dll.end(), asset.begin(), asset.end()) == dll.end()) {
            std::fprintf(stderr, "check_embedded: %s is not in %s (stale embedded.o?)\n", argv[i], argv[1]);
            bad++;
        }
    }
    if (bad) return 1;
    std::printf("check_embedded: all %d embedded files match\n", argc - 2);
    return 0;
}
