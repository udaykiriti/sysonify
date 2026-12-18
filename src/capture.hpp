#pragma once
// Save a rendered frame as a binary PPM (convert with e.g. `magick shot.ppm shot.png`).
#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

// `rgb` is w*h*3 bytes, bottom row first (as glReadPixels returns it); the file is written top row first.
inline bool write_ppm(const std::string& path, int w, int h, const std::vector<std::uint8_t>& rgb) {
    if (w <= 0 || h <= 0 || rgb.size() != static_cast<std::size_t>(w) * h * 3) return false;
    std::FILE* f = std::fopen(path.c_str(), "wb");
    if (!f) return false;
    bool ok = std::fprintf(f, "P6\n%d %d\n255\n", w, h) > 0;
    const std::size_t row = static_cast<std::size_t>(w) * 3;
    for (int y = h - 1; ok && y >= 0; --y) ok = std::fwrite(rgb.data() + y * row, 1, row, f) == row;
    return std::fclose(f) == 0 && ok;
}
