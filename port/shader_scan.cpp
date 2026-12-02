#include "shader_scan.h"

#include <zlib.h>

#include <algorithm>
#include <cstring>
#include <string_view>

namespace {

constexpr uint64_t k_hash_seed = 0xCBF29CE484222325ull;
constexpr uint32_t k_tag = 0x9E2A83C1u;
constexpr uint32_t k_fp_control_bits = 0x0Eu | 0x40u;

enum : uint8_t { k_shader = 1, k_shader_cache = 2, k_depth = 4 };

uint32_t be32(const uint8_t* p) { return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3]; }
uint32_t be16(const uint8_t* p) { return (uint32_t)p[0] << 8 | p[1]; }
uint32_t halfswap(uint32_t x) { return (x & 0xFFFFu) << 16 | x >> 16; }

bool lzf_decode(const uint8_t* d, size_t p, size_t outlen, size_t end, std::vector<uint8_t>& out)
{
    out.clear();
    while (out.size() < outlen) {
        if (p >= end) return false;
        const uint32_t c = d[p++];
        if (c < 32u) {
            const size_t n = c + 1u;
            if (p + n > end) return false;
            out.insert(out.end(), d + p, d + p + n);
            p += n;
        } else {
            if (p + 2u > end) return false;
            size_t n = c >> 5;
            if (n == 7u) n += d[p++];
            const size_t back = ((size_t)(c & 31u) << 8) + d[p++] + 1u;
            if (back > out.size()) return false;
            const size_t ref = out.size() - back;
            for (size_t k = 0; k < n + 2u; k++) out.push_back(out[ref + k]);
        }
    }
    return out.size() == outlen && p == end;
}

bool fp_has_constant(const uint8_t* insn)
{
    for (int k = 1; k < 4; k++)
        if ((halfswap(be32(insn + 4 * k)) & 3u) == 2u) return true;
    return false;
}

std::vector<uint32_t> fragment_words(const uint8_t* u, size_t bytes)
{
    const size_t slots = bytes / 16u;
    size_t i = 0;
    bool ended = false;
    while (i < slots && !ended) {
        ended = halfswap(be32(u + i * 16u)) & 1u;
        i += fp_has_constant(u + i * 16u) ? 2u : 1u;
    }
    if (!ended || i > slots) return {};
    std::vector<uint32_t> words(i * 4u);
    std::memcpy(words.data(), u, i * 16u);
    for (size_t s = 0; s < i;) {
        const bool constant = fp_has_constant(u + s * 16u);
        s++;
        if (constant) std::fill_n(words.begin() + (ptrdiff_t)(s * 4u), 4, 0u), s++;
    }
    return words;
}

std::vector<uint32_t> vertex_words(const uint8_t* code, size_t bytes)
{
    std::vector<uint32_t> words;
    for (size_t i = 0; i + 16u <= bytes; i += 16u) {
        for (int k = 0; k < 4; k++) words.push_back(be32(code + i + 4u * k));
        if (words.back() & 1u) return words;
    }
    return {};
}

struct record {
    size_t at;
    size_t end;
    bool pixel;
    uint32_t packed;
    uint32_t control;
    std::vector<uint32_t> words;
};

bool parse_record(std::span<const uint8_t> d, size_t o, record& r, std::vector<uint8_t>& scratch)
{
    if (d[o] != 1u || (d[o + 1] != 0u && d[o + 1] != 3u) || d[o + 2] || d[o + 3] || o + 6u + 0x20u > d.size()) return false;
    const uint32_t num = be32(&d[o + 2]);
    const size_t h = o + 6u;
    if (num <= 0x10u || num >= 0x10000u || h + num > d.size()) return false;
    r.at = h;
    r.end = h + num;
    r.pixel = d[o + 1] == 3u;
    if (r.pixel) {
        const uint32_t csz = be16(&d[h + 0x10]), usz = be16(&d[h + 0x1A]);
        if (num <= 0x20u || !usz || usz % 16u || 0x20u + csz > num || !lzf_decode(d.data(), h + 0x20u, usz, h + 0x20u + csz, scratch)) return false;
        r.packed = csz;
        r.control = be32(&d[h + 4]) & k_fp_control_bits;
        r.words = fragment_words(scratch.data(), scratch.size());
    } else {
        const uint32_t code = be32(&d[h]), count = be32(&d[h + 4]);
        if (!code || code % 16u || 16u + code + 20u * (uint64_t)count != num) return false;
        r.words = vertex_words(&d[h + 16], code);
    }
    return !r.words.empty();
}

struct sampler_table {
    uint8_t unit[16];
    uint32_t count;
};

void sampler_tables(std::span<const uint8_t> d, const record& r, std::vector<sampler_table>& out)
{
    out.clear();
    const size_t h = r.at;
    const uint32_t n = be16(&d[h + 0x14]), extra = be16(&d[h + 0x16]), offsets = be16(&d[h + 0x18]), mask = be16(&d[h + 0x12]);
    if (n > 16u || (uint32_t)__builtin_popcount(mask) != n || 2u * offsets + extra + n > r.end - h) return;
    const size_t tail = r.end - 2u * offsets, floor = h + 0x20u + r.packed;
    for (size_t pad = 0; pad < 16u && tail >= floor + pad + extra + n; pad++) {
        if (pad && d[tail - pad]) break;
        const size_t e = tail - pad, s = e - extra - n;
        if (std::find(d.begin() + (ptrdiff_t)(e - extra), d.begin() + (ptrdiff_t)e, 0) != d.begin() + (ptrdiff_t)e) continue;
        sampler_table t{ {}, n };
        uint32_t seen = 0;
        for (uint32_t i = 0; i < n; i++) seen |= 1u << (t.unit[i] = d[s + i] & 15u);
        if (seen != mask || std::any_of(d.begin() + (ptrdiff_t)s, d.begin() + (ptrdiff_t)(s + n), [](uint8_t v) { return v > 15u; })) continue;
        if (std::none_of(out.begin(), out.end(), [&](const sampler_table& o) { return !std::memcmp(o.unit, t.unit, n); })) out.push_back(t);
    }
}

bool parameter_array(std::span<const uint8_t> d, size_t& o, bool texture, uint32_t& bases)
{
    if (o + 4u > d.size()) return false;
    const uint32_t n = be32(&d[o]);
    if (n > 64u || o + 4u + 10ull * n > d.size()) return false;
    bases = 0;
    for (uint32_t k = 0; k < n; k++) {
        const size_t e = o + 4u + 10u * k;
        const uint32_t base = be16(&d[e + 4]);
        if (be32(&d[e]) > 255u) return false;
        if (texture) {
            if (base >= 16u || be16(&d[e + 6]) != 1u || be16(&d[e + 8]) != base) return false;
            bases |= 1u << base;
        }
    }
    o += 4u + 10ull * n;
    return true;
}

void cube_layouts(std::span<const uint8_t> d, const record& r, const std::vector<sampler_table>& tables, std::vector<disc_cube_layout>& out)
{
    constexpr size_t k_search = 900;
    for (size_t off = 0; off < k_search && r.end + off < d.size(); off++) {
        size_t o = r.end + off;
        uint32_t unused = 0, flat = 0, cube = 0;
        if (!parameter_array(d, o, false, unused) || !parameter_array(d, o, false, unused) || !parameter_array(d, o, true, flat)) continue;
        o += 36u;
        if (!parameter_array(d, o, true, cube) || (flat & cube)) continue;
        for (const sampler_table& t : tables) {
            if ((flat | cube) >> t.count) continue;
            uint32_t units = 0;
            for (uint32_t b = cube; b; b &= b - 1u) units |= 1u << t.unit[__builtin_ctz(b)];
            out.push_back({ (uint16_t)off, (uint16_t)units });
        }
    }
}

class package {
public:
    bool open(shader_source& file);
    bool read(uint64_t off, uint64_t len, std::vector<uint8_t>& out);
    void scan(disc_shader_programs& out);

private:
    struct block {
        uint64_t uoff;
        uint32_t usize;
        uint32_t csize;
        uint64_t src;
    };
    struct object {
        uint8_t flags;
        uint8_t class_flags;
        uint32_t size;
        uint32_t offset;
    };

    bool add_chunk(uint64_t at, uint64_t uoff);
    const uint8_t* inflated(size_t b);
    bool u32(uint64_t off, uint32_t& v);
    uint64_t name(std::span<const uint8_t> d, size_t at) const;

    shader_source* m_file = nullptr;
    uint64_t m_prefix = 0;
    std::vector<uint8_t> m_packed;
    std::vector<block> m_blocks;
    std::vector<std::vector<uint8_t>> m_inflated;
    std::vector<uint8_t> m_scratch;
    std::vector<uint8_t> m_names;
    std::vector<uint64_t> m_name_hashes;
    std::vector<uint8_t> m_imports;
    std::vector<object> m_exports;
};

bool package::add_chunk(uint64_t at, uint64_t uoff)
{
    uint8_t head[16];
    if (at + 16u > m_file->size() || !m_file->read(at, head, 16) || be32(head) != k_tag) return false;
    const uint32_t bs = be32(head + 4), total = be32(head + 12);
    if (!bs || (bs & (bs - 1u)) || bs > 0x100000u) return false;
    const size_t count = (total + bs - 1u) / bs;
    std::vector<uint8_t> table(count * 8u);
    uint64_t data = at + 16u + table.size();
    if (data > m_file->size() || !m_file->read(at + 16u, table.data(), table.size())) return false;
    for (size_t k = 0; k < count; k++) {
        const uint32_t cs = be32(&table[k * 8u]), us = be32(&table[k * 8u + 4]);
        if (data + cs > m_file->size()) return false;
        m_blocks.push_back({ uoff, us, cs, data });
        uoff += us;
        data += cs;
    }
    return true;
}

const uint8_t* package::inflated(size_t b)
{
    std::vector<uint8_t>& v = m_inflated[b];
    if (v.empty()) {
        m_packed.resize(m_blocks[b].csize);
        if (!m_file->read(m_blocks[b].src, m_packed.data(), m_packed.size())) return nullptr;
        v.resize(m_blocks[b].usize);
        uLongf n = (uLongf)v.size();
        if (uncompress(v.data(), &n, m_packed.data(), (uLong)m_packed.size()) != Z_OK || n != v.size()) return nullptr;
    }
    return v.data();
}

bool package::read(uint64_t off, uint64_t len, std::vector<uint8_t>& out)
{
    out.resize(len);
    uint64_t done = 0;
    while (done < len) {
        const uint64_t at = off + done;
        if (at < m_prefix) {
            const uint64_t n = std::min(len - done, m_prefix - at);
            if (at + n > m_file->size() || !m_file->read(at, out.data() + done, n)) return false;
            done += n;
            continue;
        }
        const auto it = std::upper_bound(m_blocks.begin(), m_blocks.end(), at, [](uint64_t v, const block& b) { return v < b.uoff; });
        if (it == m_blocks.begin()) return false;
        const size_t b = (size_t)(it - m_blocks.begin()) - 1u;
        if (at >= m_blocks[b].uoff + m_blocks[b].usize) return false;
        const uint8_t* p = inflated(b);
        if (!p) return false;
        const uint64_t in = at - m_blocks[b].uoff, n = std::min(len - done, m_blocks[b].usize - in);
        std::memcpy(out.data() + done, p + in, n);
        done += n;
    }
    return true;
}

bool package::u32(uint64_t off, uint32_t& v)
{
    if (!read(off, 4, m_scratch)) return false;
    v = be32(m_scratch.data());
    return true;
}

bool package::open(shader_source& file)
{
    m_file = &file;
    uint8_t head[8];
    if (file.size() < 64u || !file.read(0, head, 8) || be32(head) != k_tag) return false;
    const uint32_t word = be32(head + 4);
    if (word >= 0x8000u && !(word & (word - 1u))) {
        if (!add_chunk(0, 0)) return false;
    } else {
        m_prefix = file.size();
    }
    m_inflated.resize(m_blocks.size());
    uint32_t folder = 0, name_count = 0, name_offset = 0, export_count = 0, export_offset = 0, import_count = 0, import_offset = 0;
    if (!u32(12, folder)) return false;
    uint64_t o = 16u + ((int32_t)folder >= 0 ? folder : 2ull * (uint32_t)-(int32_t)folder) + 4u;
    if (!u32(o, name_count) || !u32(o + 4, name_offset) || !u32(o + 8, export_count) || !u32(o + 12, export_offset) || !u32(o + 16, import_count) ||
        !u32(o + 20, import_offset))
        return false;
    o += 24u + 20u + 16u;
    uint32_t generations = 0, compression = 0, chunks = 0;
    if (!u32(o, generations)) return false;
    o += 4u + 12ull * generations + 8u;
    if (!u32(o, compression) || !u32(o + 4, chunks)) return false;
    if (m_prefix && compression && chunks) {
        if (!read(o + 8, 16ull * chunks, m_scratch)) return false;
        const std::vector<uint8_t> table = m_scratch;
        m_prefix = be32(&table[0]);
        for (uint32_t k = 0; k < chunks; k++) {
            if (!add_chunk(be32(&table[16u * k + 8]), be32(&table[16u * k]))) return false;
        }
        m_inflated.resize(m_blocks.size());
    }

    std::vector<uint8_t> scratch;
    m_names.resize(name_count);
    m_name_hashes.resize(name_count);
    uint64_t at = name_offset;
    for (uint32_t i = 0; i < name_count; i++) {
        uint32_t raw = 0;
        if (!u32(at, raw)) return false;
        const int32_t n = (int32_t)raw;
        at += 4u;
        if (n > 0) {
            if (!read(at, (uint32_t)n, scratch)) return false;
            const std::string_view s(reinterpret_cast<const char*>(scratch.data()), (size_t)n - 1u);
            uint8_t f = s.find("Shader") != std::string_view::npos ? k_shader : 0;
            if (s.find("DepthOnly") != std::string_view::npos || s.find("ShadowDepth") != std::string_view::npos) f |= k_depth;
            if (s == "ShaderCache") f |= k_shader_cache;
            m_names[i] = f;
            m_name_hashes[i] = content_hash(k_hash_seed, s.data(), s.size());
            at += (uint32_t)n;
        } else {
            at += 2ull * (uint32_t)-n;
        }
        at += 8u;
    }
    const auto flags_of = [&](uint32_t name) { return name < name_count ? m_names[name] : (uint8_t)0; };
    if (!read(import_offset, 28ull * import_count, scratch)) return false;
    m_imports.resize(import_count);
    for (uint32_t i = 0; i < import_count; i++) m_imports[i] = flags_of(be32(&scratch[28u * i + 20]));
    std::vector<int32_t> classes(export_count);
    m_exports.resize(export_count);
    at = export_offset;
    for (uint32_t i = 0; i < export_count; i++) {
        if (!read(at, 48, scratch)) return false;
        classes[i] = (int32_t)be32(&scratch[0]);
        m_exports[i] = { flags_of(be32(&scratch[12])), 0, be32(&scratch[32]), be32(&scratch[36]) };
        at += 48u + 4ull * be32(&scratch[44]) + 20u;
    }
    for (uint32_t i = 0; i < export_count; i++) {
        const int32_t c = classes[i];
        m_exports[i].class_flags = c < 0 ? ((uint32_t)-c <= import_count ? m_imports[(uint32_t)-c - 1u] : 0) : (c > 0 && (uint32_t)c <= export_count ? m_exports[(uint32_t)c - 1u].flags : 0);
    }
    return true;
}

uint64_t package::name(std::span<const uint8_t> d, size_t at) const
{
    if (at + 8u > d.size() || be32(&d[at + 4]) || be32(&d[at]) >= m_names.size()) return 0;
    return m_name_hashes[be32(&d[at])];
}

void package::scan(disc_shader_programs& out)
{
    std::vector<uint8_t> bytes, scratch;
    std::vector<sampler_table> tables;
    for (const object& cache : m_exports) {
        if (!(cache.class_flags & k_shader_cache) || !read(cache.offset, cache.size, bytes)) continue;
        const std::span<const uint8_t> d(bytes);
        record r;
        for (size_t o = 0; o + 6u < d.size();) {
            const size_t type = parse_record(d, o, r, scratch) ? r.end + 20u : 0u;
            if (!type || type + 8u > d.size() || be32(&d[type]) >= m_names.size() || !(m_names[be32(&d[type])] & k_shader) || be32(&d[type + 4])) {
                o++;
                continue;
            }
            if (r.pixel) {
                disc_fragment_program f{ std::move(r.words), r.control, (m_names[be32(&d[type])] & k_depth) ? 1u : 2u, false,
                                         name(d, type) ^ (name(d, r.end + 52u) * 0x9E3779B97F4A7C15ull), {} };
                sampler_tables(d, r, tables);
                cube_layouts(d, r, tables, f.cubes);
                out.fragments.push_back(std::move(f));
            } else {
                out.vertices.push_back(std::move(r.words));
            }
            o = r.end;
        }
    }
}

}

void scan_package_shaders(shader_source& file, disc_shader_programs& out)
{
    package p;
    if (p.open(file)) p.scan(out);
}

void scan_global_shaders(std::span<const uint8_t> file, disc_shader_programs& out)
{
    std::vector<uint8_t> scratch;
    record r;
    for (size_t o = 0; o + 6u < file.size();) {
        if (!parse_record(file, o, r, scratch)) {
            o++;
            continue;
        }
        if (r.pixel) out.fragments.push_back({ std::move(r.words), r.control, 3u, true, 0u, {} });
        else out.vertices.push_back(std::move(r.words));
        o = r.end;
    }
}

void scan_cg_shaders(std::span<const uint8_t> d, disc_shader_programs& out)
{
    for (size_t o = 0; o + 32 <= d.size(); o++) {
        if (d[o] || d[o + 1] || d[o + 2] != 0x1Bu || (d[o + 3] != 0x5Bu && d[o + 3] != 0x5Cu) || d[o + 4] || d[o + 5] || d[o + 6] ||
            (d[o + 7] != 6u && d[o + 7] != 7u))
            continue;
        const uint32_t total = be32(&d[o + 8]), program = be32(&d[o + 20]), size = be32(&d[o + 24]), ucode = be32(&d[o + 28]);
        if (!total || total >= 0x100000u || ucode >= total || !size || size > total - ucode || total > d.size() - o || total < 24u || program > total - 24u) continue;
        const uint8_t* u = &d[o + ucode];
        if (d[o + 3] == 0x5Cu) {
            std::vector<uint32_t> words = fragment_words(u, size);
            const uint8_t* header = &d[o + program];
            const uint32_t control = (header[19] ? 0u : 0x40u) | (header[20] ? 0x0Eu : 0u);
            if (!words.empty()) out.fragments.push_back({ std::move(words), control, 3u, true, 0u, {} });
        } else {
            std::vector<uint32_t> words = vertex_words(u, size);
            if (!words.empty()) out.vertices.push_back(std::move(words));
        }
    }
}

uint64_t content_hash(uint64_t h, const void* data, size_t bytes)
{
    const uint8_t* p = static_cast<const uint8_t*>(data);
    size_t i = 0;
    for (; i + 8u <= bytes; i += 8u) {
        uint64_t w;
        std::memcpy(&w, p + i, 8u);
        h = (h ^ (w * 0x9E3779B97F4A7C15ull)) * 0xFF51AFD7ED558CCDull;
        h ^= h >> 29;
    }
    for (; i < bytes; i++) h = (h ^ p[i]) * 0x100000001B3ull;
    return h ^ (h >> 32);
}
