// Writes the procedurally drawn app icon, the same one the game sets on its
// window at runtime. Run at build time:
// - on Windows as a multi-resolution .ico (32-bit BMP entries) for the .exe;
// - on Linux as one PNG per size for the hicolor icon theme. The PNG is
//   written with uncompressed (stored) deflate blocks, so no zlib is needed.
//
// Usage: mud_icongen output.ico
//        mud_icongen output.png SIZE

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>

#include "gfx/art.h"
#include "gfx/canvas.h"

namespace {

void put16(std::vector<uint8_t>& b, uint32_t v) {
    b.push_back(uint8_t(v));
    b.push_back(uint8_t(v >> 8));
}

void put32(std::vector<uint8_t>& b, uint32_t v) {
    put16(b, v & 0xFFFF);
    put16(b, v >> 16);
}

std::vector<uint8_t> dibImage(int size) {
    mud::Canvas c(size, size);
    mud::art::icon(mud::Pen(c), true);
    const std::vector<uint8_t> rgba = c.toRGBA8();

    std::vector<uint8_t> b;
    const uint32_t maskRow = uint32_t(((size + 31) / 32) * 4);
    put32(b, 40);                    // BITMAPINFOHEADER size
    put32(b, uint32_t(size));        // width
    put32(b, uint32_t(size * 2));    // height (image + mask)
    put16(b, 1);                     // planes
    put16(b, 32);                    // bits per pixel
    put32(b, 0);                     // BI_RGB
    put32(b, uint32_t(size * size * 4) + maskRow * uint32_t(size));
    put32(b, 0);
    put32(b, 0);
    put32(b, 0);
    put32(b, 0);
    for (int y = size - 1; y >= 0; --y) {  // bottom-up BGRA
        for (int x = 0; x < size; ++x) {
            const uint8_t* p = &rgba[size_t((y * size + x) * 4)];
            b.push_back(p[2]);
            b.push_back(p[1]);
            b.push_back(p[0]);
            b.push_back(p[3]);
        }
    }
    b.insert(b.end(), size_t(maskRow) * size_t(size), 0);  // AND mask unused with alpha
    return b;
}

void putBE32(std::vector<uint8_t>& b, uint32_t v) {
    b.push_back(uint8_t(v >> 24));
    b.push_back(uint8_t(v >> 16));
    b.push_back(uint8_t(v >> 8));
    b.push_back(uint8_t(v));
}

uint32_t crc32(const uint8_t* p, size_t n) {
    uint32_t c = 0xFFFFFFFFu;
    for (size_t i = 0; i < n; ++i) {
        c ^= p[i];
        for (int k = 0; k < 8; ++k) c = (c >> 1) ^ (0xEDB88320u & (0u - (c & 1u)));
    }
    return ~c;
}

void pngChunk(std::vector<uint8_t>& out, const char* type, const std::vector<uint8_t>& data) {
    putBE32(out, uint32_t(data.size()));
    const size_t start = out.size();
    out.insert(out.end(), type, type + 4);
    out.insert(out.end(), data.begin(), data.end());
    putBE32(out, crc32(&out[start], out.size() - start));
}

// 8-bit RGBA, non-interlaced PNG of the icon at size x size.
std::vector<uint8_t> pngImage(int size) {
    mud::Canvas c(size, size);
    mud::art::icon(mud::Pen(c), true);
    const std::vector<uint8_t> rgba = c.toRGBA8();

    std::vector<uint8_t> raw;  // each row: filter type 0, then the pixels
    const size_t row = size_t(size) * 4;
    for (int y = 0; y < size; ++y) {
        raw.push_back(0);
        raw.insert(raw.end(), rgba.begin() + std::ptrdiff_t(size_t(y) * row),
                   rgba.begin() + std::ptrdiff_t(size_t(y + 1) * row));
    }

    std::vector<uint8_t> z = {0x78, 0x01};  // zlib header, no compression
    for (size_t pos = 0; pos < raw.size();) {
        const size_t n = raw.size() - pos < 65535 ? raw.size() - pos : 65535;
        z.push_back(pos + n == raw.size() ? 1 : 0);  // BFINAL, BTYPE=00 (stored)
        put16(z, uint32_t(n));
        put16(z, uint32_t(~n & 0xFFFF));
        z.insert(z.end(), raw.begin() + std::ptrdiff_t(pos), raw.begin() + std::ptrdiff_t(pos + n));
        pos += n;
    }
    uint32_t a = 1, b = 0;  // Adler-32 of the uncompressed data
    for (uint8_t v : raw) {
        a = (a + v) % 65521;
        b = (b + a) % 65521;
    }
    putBE32(z, (b << 16) | a);

    std::vector<uint8_t> ihdr;
    putBE32(ihdr, uint32_t(size));
    putBE32(ihdr, uint32_t(size));
    ihdr.insert(ihdr.end(), {8, 6, 0, 0, 0});  // 8 bits, RGBA, deflate, no filter, no interlace

    std::vector<uint8_t> out = {0x89, 'P', 'N', 'G', '\r', '\n', 0x1A, '\n'};
    pngChunk(out, "IHDR", ihdr);
    pngChunk(out, "IDAT", z);
    pngChunk(out, "IEND", {});
    return out;
}

bool writeFile(const char* path, const std::vector<uint8_t>& data) {
    FILE* f = std::fopen(path, "wb");
    if (!f) {
        std::fprintf(stderr, "cannot write %s\n", path);
        return false;
    }
    const bool ok = std::fwrite(data.data(), 1, data.size(), f) == data.size();
    std::fclose(f);
    return ok;
}

}  // namespace

int main(int argc, char** argv) {
    if (argc < 2) {
        std::fprintf(stderr, "usage: %s output.ico | %s output.png SIZE\n", argv[0], argv[0]);
        return 2;
    }
    const size_t len = std::strlen(argv[1]);
    if (len > 4 && !std::strcmp(argv[1] + len - 4, ".png")) {
        const int size = argc > 2 ? std::atoi(argv[2]) : 0;
        if (size < 8 || size > 1024) {
            std::fprintf(stderr, "%s: give a PNG size from 8 to 1024\n", argv[0]);
            return 2;
        }
        return writeFile(argv[1], pngImage(size)) ? 0 : 1;
    }

    const int sizes[] = {16, 24, 32, 48, 64, 128, 256};
    const int count = int(sizeof(sizes) / sizeof(sizes[0]));
    std::vector<std::vector<uint8_t>> images;
    for (int s : sizes) images.push_back(dibImage(s));

    std::vector<uint8_t> out;
    put16(out, 0);
    put16(out, 1);  // icon
    put16(out, uint16_t(count));
    uint32_t offset = 6 + 16 * uint32_t(count);
    for (int i = 0; i < count; ++i) {
        out.push_back(uint8_t(sizes[i] >= 256 ? 0 : sizes[i]));
        out.push_back(uint8_t(sizes[i] >= 256 ? 0 : sizes[i]));
        out.push_back(0);  // palette
        out.push_back(0);  // reserved
        put16(out, 1);     // planes
        put16(out, 32);    // bpp
        put32(out, uint32_t(images[size_t(i)].size()));
        put32(out, offset);
        offset += uint32_t(images[size_t(i)].size());
    }
    for (const auto& img : images) out.insert(out.end(), img.begin(), img.end());
    return writeFile(argv[1], out) ? 0 : 1;
}
