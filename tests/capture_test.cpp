// Self-check for the PPM writer: header, row flip, size checks.
#include <cassert>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <unistd.h>

#include "capture.hpp"

int main() {
    const auto path = (std::filesystem::temp_directory_path() / ("sysonify_cap_" + std::to_string(getpid()) + ".ppm")).string();
    // 2x2, bottom row first: bottom = red, green; top = blue, white.
    const std::vector<std::uint8_t> px = {255, 0, 0, 0, 255, 0, 0, 0, 255, 255, 255, 255};
    assert(write_ppm(path, 2, 2, px));

    std::ifstream f(path, std::ios::binary);
    const std::string data((std::istreambuf_iterator<char>(f)), {});
    const std::string header = "P6\n2 2\n255\n";
    assert(data.size() == header.size() + 12);
    assert(data.compare(0, header.size(), header) == 0);
    const auto* body = reinterpret_cast<const std::uint8_t*>(data.data() + header.size());
    assert(body[0] == 0 && body[1] == 0 && body[2] == 255);   // top row first: blue
    assert(body[6] == 255 && body[7] == 0 && body[8] == 0);   // then the bottom row: red
    std::remove(path.c_str());

    assert(!write_ppm(path, 2, 2, {1, 2, 3}));            // wrong size
    assert(!write_ppm(path, 0, 2, {}));                   // empty
    assert(!write_ppm("/nonexistent-dir/x.ppm", 2, 2, px));

    std::puts("capture_test: ok");
}
