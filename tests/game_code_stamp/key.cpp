#include <iostream>

#include "app/game_code_stamp.h"

int main(int argc, char** argv) {
    if (argc != 2) return 1;
    std::cout << app::RecompilerKey(argv[1]) << '\n';
}
