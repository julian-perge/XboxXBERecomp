#include <cstdio>
#include <fstream>
#include <iterator>

#include "app/title_image.h"

int main(int argc, char** argv) {
    for (int i = 1; i < argc; i++) {
        std::ifstream file(argv[i], std::ios::binary);
        const std::vector<uint8_t> xbe(std::istreambuf_iterator<char>(file), {});
        app::Picture picture;
        if (!app::DecodeTitleImage(xbe, picture)) {
            std::puts("none");
            continue;
        }
        std::printf("%ux%u ", picture.width, picture.height);
        for (uint8_t byte : picture.rgba) std::printf("%02x", byte);
        std::puts("");
    }
}
