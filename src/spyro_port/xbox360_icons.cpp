// [spyro port] The Xbox 360 button pictures from the player's Xbox 360 game (xbox360_icons.h).
#include "spyro_port/xbox360_icons.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <set>
#include <string_view>

namespace spyro_port::xbox360 {
namespace {

namespace fs = std::filesystem;

uint32_t Be16(const uint8_t* p) { return static_cast<uint32_t>(p[0]) << 8 | p[1]; }
uint32_t Be32(const uint8_t* p) {
    return static_cast<uint32_t>(p[0]) << 24 | static_cast<uint32_t>(p[1]) << 16 | static_cast<uint32_t>(p[2]) << 8 | p[3];
}
uint32_t Le16(const uint8_t* p) { return static_cast<uint32_t>(p[0]) | static_cast<uint32_t>(p[1]) << 8; }
uint32_t Le32(const uint8_t* p) {
    return static_cast<uint32_t>(p[0]) | static_cast<uint32_t>(p[1]) << 8 | static_cast<uint32_t>(p[2]) << 16 |
           static_cast<uint32_t>(p[3]) << 24;
}
float LeFloat(const uint8_t* p) {
    const uint32_t u = Le32(p);
    float f;
    std::memcpy(&f, &u, sizeof f);
    return f;
}
std::string Lower(std::string s) {
    for (char& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

// ---- LZX ------------------------------------------------------------------------------------------------------------
// The bits: 16-bit little-endian words, each read from its top bit.
struct Bits {
    const uint8_t* p = nullptr;
    const uint8_t* end = nullptr;
    uint64_t buf = 0;  // the next bits, from the top
    int left = 0;
    size_t past = 0;  // bytes asked for past the end (read as zeros)
    void Start(const uint8_t* data, size_t size) {
        p = data;
        end = data + size;
        buf = 0;
        left = 0;
        past = 0;
    }
    uint32_t Byte() {
        if (p < end) return *p++;
        ++past;
        return 0;
    }
    void Ensure(int n) {
        while (left < n) {
            const uint32_t lo = Byte(), hi = Byte();
            buf |= static_cast<uint64_t>(hi << 8 | lo) << (48 - left);
            left += 16;
        }
    }
    uint32_t Peek(int n) const { return static_cast<uint32_t>(buf >> (64 - n)); }
    void Remove(int n) {
        buf <<= n;
        left -= n;
    }
    uint32_t Read(int n) {
        if (n == 0) return 0;
        Ensure(n);
        const uint32_t v = Peek(n);
        Remove(n);
        return v;
    }
};

// A canonical Huffman code (code lengths 1..16, the shorter codes first, by symbol within a length), read through a
// table of the next 16 bits: symbol << 5 | length, 0 where no code starts.
struct Huffman {
    std::vector<uint16_t> table;
    bool empty = true;
    // False when the lengths make no complete code (all of them 0 is the empty code: true, `empty`).
    bool Build(const uint8_t* lens, int count) {
        table.assign(size_t(1) << 16, 0);
        uint32_t next = 0;
        empty = true;
        for (int len = 1; len <= 16; ++len) {
            const uint32_t span = 1u << (16 - len);
            for (int s = 0; s < count; ++s) {
                if (lens[s] != len) continue;
                empty = false;
                if (next + span > (1u << 16)) return false;
                std::fill(table.begin() + next, table.begin() + next + span, static_cast<uint16_t>(s << 5 | len));
                next += span;
            }
        }
        return empty || next == (1u << 16);
    }
    bool Decode(Bits& bits, int* symbol) const {
        bits.Ensure(16);
        const uint16_t e = table[bits.Peek(16)];
        if (e == 0) return false;
        bits.Remove(e & 31);
        *symbol = e >> 5;
        return true;
    }
};

constexpr int kSafety = 64;  // the length runs may go a little past their table

// The pre-tree (20 lengths of 4 bits) and with it the lengths [first, last), each a change of the previous block's
// (17: 4..19 zeros, 18: 20..51 zeros, 19: 4..5 times one change, else the change itself; modulo 17).
bool ReadLengths(Bits& bits, uint8_t* lens, int first, int last) {
    uint8_t pre[20];
    for (uint8_t& len : pre) len = static_cast<uint8_t>(bits.Read(4));
    Huffman tree;
    if (!tree.Build(pre, 20) || tree.empty) return false;
    for (int x = first; x < last;) {
        int z = 0;
        if (!tree.Decode(bits, &z)) return false;
        int run = 1;
        if (z == 17 || z == 18) {
            run = z == 17 ? static_cast<int>(bits.Read(4)) + 4 : static_cast<int>(bits.Read(5)) + 20;
            z = -1;
        } else if (z == 19) {
            run = static_cast<int>(bits.Read(1)) + 4;
            if (!tree.Decode(bits, &z) || z > 16) return false;
        }
        if (x + run > last + kSafety) return false;
        int value = 0;
        if (z >= 0) {
            value = lens[x] - z;
            if (value < 0) value += 17;
        }
        while (run-- > 0) lens[x++] = static_cast<uint8_t>(value);
    }
    return true;
}

struct Frame {
    const uint8_t* data;
    size_t size;
    size_t outSize;
};

// Intel E8 call translation undone in one frame (when the stream asks for it).
void UndoE8(uint8_t* data, size_t size, int32_t position, int32_t fileSize) {
    if (size <= 10) return;
    uint8_t* p = data;
    uint8_t* const end = data + size - 10;
    while (p < end) {
        if (*p++ != 0xe8) {
            ++position;
            continue;
        }
        const int32_t absolute = static_cast<int32_t>(Le32(p));
        if (absolute >= -position && absolute < fileSize) {
            const int32_t relative = absolute >= 0 ? absolute - position : absolute + fileSize;
            for (int k = 0; k < 4; ++k) p[k] = static_cast<uint8_t>(static_cast<uint32_t>(relative) >> (8 * k));
        }
        p += 4;
        position += 5;
    }
}

// One LZX stream: the frames -> out (their outSize together), the window 2^windowBits.
bool DecodeLzx(const std::vector<Frame>& frames, uint8_t* out, size_t outSize, int windowBits, std::string* error) {
    auto fail = [&](const char* what, size_t frame) {
        char text[160];
        std::snprintf(text, sizeof text, "LZX: %s (frame %zu)", what, frame);
        *error = text;
        return false;
    };
    if (frames.empty()) return fail("no frames", 0);
    if (windowBits < 15 || windowBits > 21) return fail("window size out of range", 0);
    const int slots = windowBits == 21 ? 50 : windowBits == 20 ? 42 : windowBits * 2;
    const int mainCount = 256 + slots * 8;
    constexpr int kLengthCount = 249;
    const size_t window = size_t(1) << windowBits;
    uint32_t extra[52], base[52];
    for (int i = 0, j = 0; i < 52; i += 2) {
        extra[i] = extra[i + 1] = static_cast<uint32_t>(j);
        if (i != 0 && j < 17) ++j;
    }
    for (uint32_t i = 0, j = 0; i < 52; ++i) {
        base[i] = j;
        j += 1u << extra[i];
    }
    std::vector<uint8_t> mainLens(static_cast<size_t>(mainCount) + kSafety, 0), lengthLens(kLengthCount + kSafety, 0);
    uint8_t alignedLens[8] = {};
    Huffman mainTree, lengthTree, alignedTree;
    Bits bits;
    bits.Start(frames[0].data, frames[0].size);
    uint32_t intelSize = 0;
    if (bits.Read(1) != 0) {
        const uint32_t hi = bits.Read(16), lo = bits.Read(16);
        intelSize = hi << 16 | lo;
    }
    bool intelStarted = false;
    std::vector<bool> translate(frames.size(), false);
    uint32_t r0 = 1, r1 = 1, r2 = 1;
    uint32_t blockType = 0;
    size_t blockLength = 0, blockLeft = 0;
    bool padPending = false;  // an odd-sized uncompressed block ended inside its frame: a pad byte follows
    size_t pos = 0;
    for (size_t f = 0; f < frames.size(); ++f) {
        if (f > 0) {
            bits.Start(frames[f].data, frames[f].size);
            padPending = false;
        }
        const size_t frameEnd = pos + frames[f].outSize;
        if (frameEnd > outSize) return fail("more frames than output", f);
        while (pos < frameEnd) {
            if (blockLeft == 0) {
                if (padPending) {
                    bits.Byte();
                    padPending = false;
                }
                blockType = bits.Read(3);
                const uint32_t hi = bits.Read(16), lo = bits.Read(8);
                blockLength = blockLeft = hi << 8 | lo;
                if (blockType == 2) {
                    for (uint8_t& len : alignedLens) len = static_cast<uint8_t>(bits.Read(3));
                    if (!alignedTree.Build(alignedLens, 8) || alignedTree.empty) return fail("bad aligned tree", f);
                }
                if (blockType == 1 || blockType == 2) {
                    if (!ReadLengths(bits, mainLens.data(), 0, 256) || !ReadLengths(bits, mainLens.data(), 256, mainCount) ||
                        !mainTree.Build(mainLens.data(), mainCount) || mainTree.empty) {
                        return fail("bad main tree", f);
                    }
                    if (mainLens[0xe8] != 0) intelStarted = true;
                    if (!ReadLengths(bits, lengthLens.data(), 0, kLengthCount) || !lengthTree.Build(lengthLens.data(), kLengthCount)) {
                        return fail("bad length tree", f);
                    }
                } else if (blockType == 3) {
                    // Uncompressed: 1 to 16 bits of padding to the next 16-bit word, the three repeated offsets
                    // (32-bit little-endian), then the bytes as they are (a pad byte after an odd count).
                    intelStarted = true;
                    if (bits.left == 0) bits.Ensure(16);
                    bits.buf = 0;
                    bits.left = 0;
                    uint8_t b[12];
                    for (uint8_t& byte : b) byte = static_cast<uint8_t>(bits.Byte());
                    r0 = Le32(b);
                    r1 = Le32(b + 4);
                    r2 = Le32(b + 8);
                } else {
                    return fail("unknown block type", f);
                }
            }
            const size_t run = std::min(blockLeft, frameEnd - pos);
            blockLeft -= run;
            const size_t runEnd = pos + run;
            if (blockType == 3) {
                while (pos < runEnd) out[pos++] = static_cast<uint8_t>(bits.Byte());
                if (blockLeft == 0 && (blockLength & 1) != 0) padPending = true;
            } else {
                while (pos < runEnd) {
                    int symbol = 0;
                    if (!mainTree.Decode(bits, &symbol)) return fail("bad main symbol", f);
                    if (symbol < 256) {
                        out[pos++] = static_cast<uint8_t>(symbol);
                        continue;
                    }
                    symbol -= 256;
                    uint32_t length = static_cast<uint32_t>(symbol) & 7;
                    if (length == 7) {
                        int footer = 0;
                        if (lengthTree.empty || !lengthTree.Decode(bits, &footer)) return fail("bad length symbol", f);
                        length += static_cast<uint32_t>(footer);
                    }
                    length += 2;
                    const uint32_t slot = static_cast<uint32_t>(symbol) >> 3;
                    uint32_t offset = 0;
                    if (slot == 0) {
                        offset = r0;
                    } else if (slot == 1) {
                        offset = r1;
                        r1 = r0;
                        r0 = offset;
                    } else if (slot == 2) {
                        offset = r2;
                        r2 = r0;
                        r0 = offset;
                    } else {
                        const int ex = slot >= 36 ? 17 : static_cast<int>(extra[slot]);
                        offset = base[slot] - 2;
                        if (blockType == 1) {
                            offset = slot == 3 ? 1 : offset + bits.Read(ex);
                        } else if (ex > 3) {
                            offset += bits.Read(ex - 3) << 3;
                            int aligned = 0;
                            if (!alignedTree.Decode(bits, &aligned)) return fail("bad aligned symbol", f);
                            offset += static_cast<uint32_t>(aligned);
                        } else if (ex == 3) {
                            int aligned = 0;
                            if (!alignedTree.Decode(bits, &aligned)) return fail("bad aligned symbol", f);
                            offset += static_cast<uint32_t>(aligned);
                        } else if (ex > 0) {
                            offset += bits.Read(ex);
                        } else {
                            offset = 1;
                        }
                        r2 = r1;
                        r1 = r0;
                        r0 = offset;
                    }
                    if (pos + length > runEnd) return fail("a match runs past its frame", f);
                    if (offset == 0 || offset > pos || offset > window) return fail("a match from before the stream", f);
                    for (uint32_t k = 0; k < length; ++k, ++pos) out[pos] = out[pos - offset];
                }
            }
        }
        // The frame's end: its bits end on a 16-bit word, which must be inside its bytes.
        if (bits.left > 0) bits.Ensure(16);
        bits.Remove(bits.left & 15);
        const size_t used = static_cast<size_t>(bits.p - frames[f].data) + bits.past - static_cast<size_t>(bits.left / 8);
        if (used > frames[f].size) return fail("a frame reads past its bytes", f);
        translate[f] = intelStarted && intelSize != 0 && f < 32768;
    }
    if (pos != outSize) return fail("the frames give too little output", frames.size());
    if (intelSize != 0) {
        size_t start = 0;
        for (size_t f = 0; f < frames.size(); ++f) {
            if (translate[f]) UndoE8(out + start, frames[f].outSize, static_cast<int32_t>(start), static_cast<int32_t>(intelSize));
            start += frames[f].outSize;
        }
    }
    return true;
}

// ---- the disc image (XDVDFS) ----------------------------------------------------------------------------------------
class DiscImage {
public:
    bool Open(const fs::path& path, std::string* error) {
        in_.open(path, std::ios::binary);
        if (!in_) {
            *error = "cannot open " + path.string();
            return false;
        }
        static const char kMagic[] = "MICROSOFT*XBOX*MEDIA";
        for (uint64_t partition : {uint64_t(0), uint64_t(0xfd90000), uint64_t(0x2080000), uint64_t(0x18300000)}) {
            uint8_t head[28];
            if (!ReadAt(partition + 0x10000, head, sizeof head) || std::memcmp(head, kMagic, 20) != 0) continue;
            partition_ = partition;
            rootSector_ = Le32(head + 20);
            rootSize_ = Le32(head + 24);
            return true;
        }
        *error = "this is not an Xbox 360 disc image (no XDVDFS volume found)";
        return false;
    }
    // A file by its path in the image ("Data/LVL000/00LLC000.KXE"; any case).
    bool Read(const std::string& inner, std::vector<uint8_t>* out) {
        uint32_t sector = rootSector_, size = rootSize_;
        bool directory = true;
        size_t start = 0;
        while (start <= inner.size()) {
            size_t slash = inner.find('/', start);
            if (slash == std::string::npos) slash = inner.size();
            const std::string name = inner.substr(start, slash - start);
            start = slash + 1;
            if (name.empty()) continue;
            if (!directory || !Find(sector, size, name, &sector, &size, &directory)) return false;
        }
        if (directory || size > (256u << 20)) return false;
        out->resize(size);
        return ReadAt(partition_ + static_cast<uint64_t>(sector) * 2048, out->data(), size);
    }

private:
    bool ReadAt(uint64_t offset, void* dst, size_t size) {
        in_.clear();
        in_.seekg(static_cast<std::streamoff>(offset));
        in_.read(static_cast<char*>(dst), static_cast<std::streamsize>(size));
        return static_cast<size_t>(in_.gcount()) == size;
    }
    // A directory's entries are a binary tree: u16 left and right (in 4-byte steps from the directory's start; 0
    // none), u32 sector, u32 size, u8 attributes (0x10 directory), u8 name length, the name. 0xffff pads a sector.
    bool Find(uint32_t dirSector, uint32_t dirSize, const std::string& name, uint32_t* sector, uint32_t* size,
              bool* directory) {
        if (dirSize == 0 || dirSize > (16u << 20)) return false;
        std::vector<uint8_t> dir(dirSize);
        if (!ReadAt(partition_ + static_cast<uint64_t>(dirSector) * 2048, dir.data(), dir.size())) return false;
        const std::string want = Lower(name);
        std::vector<uint32_t> todo = {0};
        std::set<uint32_t> seen;
        while (!todo.empty()) {
            const uint32_t at = todo.back();
            todo.pop_back();
            if (at + 14 > dir.size() || !seen.insert(at).second) continue;
            const uint32_t left = Le16(&dir[at]), right = Le16(&dir[at + 2]);
            if (left == 0xffff) continue;
            const uint32_t length = dir[at + 13];
            if (at + 14 + length > dir.size()) continue;
            if (Lower(std::string(reinterpret_cast<const char*>(&dir[at + 14]), length)) == want) {
                *sector = Le32(&dir[at + 4]);
                *size = Le32(&dir[at + 8]);
                *directory = (dir[at + 12] & 0x10) != 0;
                return true;
            }
            if (left != 0) todo.push_back(left * 4);
            if (right != 0) todo.push_back(right * 4);
        }
        return false;
    }
    std::ifstream in_;
    uint64_t partition_ = 0;
    uint32_t rootSector_ = 0, rootSize_ = 0;
};

bool ReadWholeFile(const fs::path& path, std::vector<uint8_t>* out) {
    std::ifstream in(path, std::ios::binary);
    if (!in) return false;
    in.seekg(0, std::ios::end);
    const std::streamoff size = in.tellg();
    if (size <= 0 || size > (256 << 20)) return false;
    in.seekg(0);
    out->resize(static_cast<size_t>(size));
    in.read(reinterpret_cast<char*>(out->data()), size);
    return static_cast<std::streamoff>(in.gcount()) == size;
}

// The first level's language file (any language) from the disc image or folder; `name` gets which one.
bool ReadLanguageFile(const std::string& source, std::vector<uint8_t>* out, std::string* name, std::string* error) {
    std::error_code ec;
    fs::path path(source);  // (the command line's code page, as dotd's other paths)
    if (!fs::exists(path, ec)) {
        *error = "not found: " + source;
        return false;
    }
    const std::string ext = Lower(path.extension().string());
    if (fs::is_regular_file(path, ec) && ext == ".xex") path = path.parent_path();
    if (fs::is_directory(path, ec)) {
        for (int language = 0; language < 10; ++language) {
            char file[32];
            std::snprintf(file, sizeof file, "%02dLLC000.KXE", language);
            for (const fs::path& at : {path / "Data" / "LVL000" / file, path / "LVL000" / file, path / file}) {
                if (fs::is_regular_file(at, ec) && ReadWholeFile(at, out)) {
                    *name = file;
                    return true;
                }
            }
        }
        *error = "this folder holds no Data\\LVL000\\00LLC000.KXE: pick the folder of the Xbox 360 game's files "
                 "(the one with default.xex) or its disc image";
        return false;
    }
    DiscImage image;
    if (!image.Open(path, error)) return false;
    for (int language = 0; language < 10; ++language) {
        char file[40];
        std::snprintf(file, sizeof file, "Data/LVL000/%02dLLC000.KXE", language);
        if (image.Read(file, out)) {
            *name = file + 12;
            return true;
        }
    }
    *error = "this Xbox 360 disc image holds no Data\\LVL000\\00LLC000.KXE: is it The Legend of Spyro: Dawn of the Dragon?";
    return false;
}

// ---- the fonts ------------------------------------------------------------------------------------------------------
constexpr uint32_t kChunkImage = 0x18, kChunkFont = 0x199, kChunkStruct = 1;
constexpr int kButtons = 24;  // 0xe800 .. 0xe82f: 24 buttons, each then pressed

struct Image {
    int w = 0, h = 0, stride = 0;
    const uint8_t* rgba = nullptr;
};
struct Cell {
    int x0, y0, x1, y1;
    int page;  // the font's page
};

// The font page named `name`: its u16 length and the name, the mask's u16 length and the mask, then the image chunk
// (LoadFontTextures' order): {width, height, depth, stride} in its struct chunk, the rows. Only 32-bit pages.
bool FindPage(const std::vector<uint8_t>& d, const std::string& name, Image* image) {
    const size_t n = d.size();
    for (size_t at = 0; (at = std::string_view(reinterpret_cast<const char*>(d.data()), n).find(name, at)) != std::string::npos; ++at) {
        if (at < 2 || Le16(&d[at - 2]) != name.size()) continue;
        size_t q = at + name.size();
        if (q + 2 > n) continue;
        q += 2 + Le16(&d[q]);
        if (q + 40 > n || Le32(&d[q]) != kChunkImage || Le32(&d[q + 12]) != kChunkStruct || Le32(&d[q + 16]) < 16) continue;
        const int w = static_cast<int>(Le32(&d[q + 24])), h = static_cast<int>(Le32(&d[q + 28]));
        const int depth = static_cast<int>(Le32(&d[q + 32])), stride = static_cast<int>(Le32(&d[q + 36]));
        if (depth != 32 || w <= 0 || h <= 0 || w > 4096 || h > 4096 || stride < w * 4) continue;
        if (q + 40 + static_cast<size_t>(stride) * h > n) continue;
        image->w = w;
        image->h = h;
        image->stride = stride;
        image->rgba = &d[q + 40];
        return true;
    }
    return false;
}

// The 48 button cells of the first bitmap font that has them all (Rt2dFontStreamRead's layout).
bool FindButtonCells(const std::vector<uint8_t>& d, std::vector<Cell>* cells, std::vector<Image>* pages, std::string* error) {
    const size_t n = d.size();
    for (size_t at = 0; at + 12 + 36 <= n; ++at) {
        if (Le32(&d[at]) != kChunkFont || (Le32(&d[at + 8]) >> 16) == 0) continue;
        size_t o = at + 12;
        if (static_cast<int8_t>(Le32(&d[o]) >> 24) <= 0 || Le32(&d[o + 4]) != 0) continue;  // a version; bitmap font
        const uint32_t offset = Le32(&d[o + 24]), count = Le32(&d[o + 28]), indexCount = Le32(&d[o + 32]);
        o += 36;
        if (count == 0 || count > 0x10000 || indexCount > 0x10000 || o + indexCount * 2 + 256 + count * 21 + 4 > n) continue;
        const size_t indexAt = o;
        o += indexCount * 2 + 256;
        const size_t rectsAt = o;
        o += count * 21;
        const uint32_t pageCount = Le32(&d[o]);
        o += 4;
        if (pageCount == 0 || pageCount > 8 || o + pageCount * 32 > n) continue;
        std::vector<std::string> names;
        for (uint32_t k = 0; k < pageCount; ++k) {
            const char* s = reinterpret_cast<const char*>(&d[o + 32 * k]);
            names.emplace_back(s, std::find(s, s + 32, '\0'));
        }
        std::vector<Cell> found;
        std::vector<Image> fontPages(pageCount);
        std::vector<bool> loaded(pageCount, false);
        for (int code = 0xe800; code < 0xe800 + 2 * kButtons; ++code) {
            const int64_t i = static_cast<int64_t>(code) - offset;
            if (i < 0 || i >= static_cast<int64_t>(indexCount)) break;
            const int16_t index = static_cast<int16_t>(Le16(&d[indexAt + 2 * static_cast<size_t>(i)]));
            if (index < 0 || static_cast<uint32_t>(index) >= count) break;
            const uint8_t* r = &d[rectsAt + 21 * static_cast<size_t>(index)];
            const uint32_t page = r[20];
            if (page >= pageCount) break;
            if (!loaded[page]) {
                if (!FindPage(d, names[page], &fontPages[page])) break;
                loaded[page] = true;
            }
            const Image& img = fontPages[page];
            const float u0 = LeFloat(r), v0 = LeFloat(r + 4), u1 = LeFloat(r + 8), v1 = LeFloat(r + 12);
            Cell c;
            c.x0 = std::clamp(static_cast<int>(std::lround(std::min(u0, u1) * img.w)), 0, img.w);
            c.x1 = std::clamp(static_cast<int>(std::lround(std::max(u0, u1) * img.w)), 0, img.w);
            c.y0 = std::clamp(static_cast<int>(std::lround(std::min(v0, v1) * img.h)), 0, img.h);
            c.y1 = std::clamp(static_cast<int>(std::lround(std::max(v0, v1) * img.h)), 0, img.h);
            c.page = static_cast<int>(page);
            if (c.x1 - c.x0 < 4 || c.y1 - c.y0 < 4) break;
            found.push_back(c);
        }
        if (found.size() != 2 * kButtons) continue;
        *pages = std::move(fontPages);
        *cells = std::move(found);
        return true;
    }
    *error = "no font with the button pictures was found in the language file";
    return false;
}

}  // namespace

bool UnpackXctd(const std::vector<uint8_t>& file, std::vector<uint8_t>* out, std::string* error) {
    if (file.size() < 16 || Be32(&file[0]) != 0x0ff512edu) {
        *error = "not an Xbox 360 compressed file (XCTD)";
        return false;
    }
    const uint32_t flags = Be32(&file[12]);
    const int windowBits = 15 + static_cast<int>((flags >> 4) & 3);
    const size_t block = size_t(1) << windowBits;
    const uint32_t count = (flags >> 6) & 0xffff;
    const uint32_t bits = (flags & 0xc00000) != 0 ? 32 : 20;
    const size_t header = ((static_cast<size_t>(bits) * count + 31) / 32 + 4) * 4;
    if (header > file.size()) {
        *error = "XCTD: the header runs past the file";
        return false;
    }
    std::vector<size_t> sizes(count);
    size_t total = 0;
    for (uint32_t i = 0; i < count; ++i) {
        uint64_t v = 0;
        for (uint32_t b = 0; b < bits; ++b) {
            const size_t bit = static_cast<size_t>(i) * bits + b;
            v = v << 1 | ((file[16 + bit / 8] >> (7 - bit % 8)) & 1);
        }
        sizes[i] = static_cast<size_t>(v);
        total += sizes[i];
    }
    if (total > (512u << 20)) {
        *error = "XCTD: the unpacked size is out of range";
        return false;
    }
    out->assign(total, 0);
    size_t written = 0;
    for (uint32_t i = 0; i < count; ++i) {
        size_t at = std::max(static_cast<size_t>(i) * block, header);
        const size_t end = std::min(static_cast<size_t>(i + 1) * block, file.size());
        std::vector<Frame> frames;
        size_t left = sizes[i];
        while (at + 2 <= end && left > 0) {
            size_t outSize = std::min<size_t>(left, 0x8000), size = 0;
            if (file[at] == 0xff) {  // a frame with its own output size
                if (at + 5 > end) break;
                outSize = Be16(&file[at + 1]);
                size = Be16(&file[at + 3]);
                at += 5;
            } else {
                size = Be16(&file[at]);
                at += 2;
                if (size == 0) break;
            }
            if (at + size > end || outSize == 0 || outSize > left) {
                *error = "XCTD: block " + std::to_string(i) + " has a bad frame";
                return false;
            }
            frames.push_back({&file[at], size, outSize});
            at += size;
            left -= outSize;
        }
        if (left != 0) {
            *error = "XCTD: block " + std::to_string(i) + " is short";
            return false;
        }
        std::string why;
        if (!DecodeLzx(frames, out->data() + written, sizes[i], windowBits, &why)) {
            *error = "XCTD: block " + std::to_string(i) + ": " + why;
            return false;
        }
        written += sizes[i];
    }
    return true;
}

// "SIC2": the magic, u32 width, u32 height, u32 count (48), count x {u16 x, y, w, h}, then the RGBA atlas (straight
// alpha, rows from the top). The cells in the 360 font's order: 2b the button b, 2b + 1 the same pressed, b numbered as
// the 360 game numbers its buttons (0..3 left stick up / down / left / right, 4..7 d-pad, 8..11 right stick, 12 Start,
// 13 Back, 14 LS click, 15 RS click, 16 A, 17 B, 18 X, 19 Y, 20 LT, 21 RT, 22 LB, 23 RB).
bool ExtractButtonIcons(const std::string& source, const std::string& outPath, std::string* message) {
    std::vector<uint8_t> packed, data;
    std::string name, error;
    if (!ReadLanguageFile(source, &packed, &name, &error) || !UnpackXctd(packed, &data, &error)) {
        *message = error;
        return false;
    }
    std::vector<Cell> cells;
    std::vector<Image> pages;
    if (!FindButtonCells(data, &cells, &pages, &error)) {
        *message = error + " (" + name + ")";
        return false;
    }
    int slotW = 0, slotH = 0;
    for (const Cell& c : cells) {
        slotW = std::max(slotW, c.x1 - c.x0 + 2);
        slotH = std::max(slotH, c.y1 - c.y0 + 2);
    }
    constexpr int kColumns = 8;
    const int width = kColumns * slotW, height = static_cast<int>((cells.size() + kColumns - 1) / kColumns) * slotH;
    std::vector<uint8_t> atlas(static_cast<size_t>(width) * height * 4, 0);
    std::vector<uint16_t> rects;
    for (size_t i = 0; i < cells.size(); ++i) {
        const Cell& c = cells[i];
        const Image& page = pages[static_cast<size_t>(c.page)];
        const int x = static_cast<int>(i % kColumns) * slotW + 1, y = static_cast<int>(i / kColumns) * slotH + 1;
        const int w = c.x1 - c.x0, h = c.y1 - c.y0;
        for (int row = 0; row < h; ++row) {
            std::memcpy(&atlas[(static_cast<size_t>(y + row) * width + x) * 4],
                        page.rgba + static_cast<size_t>(c.y0 + row) * page.stride + static_cast<size_t>(c.x0) * 4,
                        static_cast<size_t>(w) * 4);
        }
        for (int v : {x, y, w, h}) rects.push_back(static_cast<uint16_t>(v));
    }
    std::error_code ec;
    const fs::path out(outPath);
    if (out.has_parent_path()) fs::create_directories(out.parent_path(), ec);
    fs::path temp = out;
    temp += ".tmp";
    {
        std::ofstream file(temp, std::ios::binary | std::ios::trunc);
        const uint32_t head[4] = {0x32434953u, static_cast<uint32_t>(width), static_cast<uint32_t>(height),
                                  static_cast<uint32_t>(cells.size())};
        file.write(reinterpret_cast<const char*>(head), sizeof head);
        file.write(reinterpret_cast<const char*>(rects.data()), static_cast<std::streamsize>(rects.size() * 2));
        file.write(reinterpret_cast<const char*>(atlas.data()), static_cast<std::streamsize>(atlas.size()));
        if (!file) {
            *message = "could not write " + outPath;
            return false;
        }
    }
    fs::rename(temp, out, ec);
    if (ec) {
        fs::remove(temp, ec);
        *message = "could not write " + outPath;
        return false;
    }
    *message = "the Xbox 360 button pictures (" + std::to_string(cells.size()) + ") read from " + name + " into " + outPath;
    return true;
}

}  // namespace spyro_port::xbox360
