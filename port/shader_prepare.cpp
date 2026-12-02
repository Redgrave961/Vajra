#include "shader_prepare.h"
#include "shader_scan.h"

#include "vk/rsx_vk.h"
#include "../ps3recomp/libs/codec/stb_image.h"
#include "../ps3recomp/libs/filesystem/ps3_vfs.h"

#include <algorithm>
#include <cctype>
#include <cstring>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace {

enum class kind { package, cg, global };

struct source_file {
    std::string path;
    size_t root;
    kind type;
    uint64_t size;
    int64_t mtime;
};

bool ends_with(const std::string& s, const char* tail)
{
    const size_t n = std::strlen(tail);
    return s.size() >= n && !s.compare(s.size() - n, n, tail);
}

void collect(const std::string& dir, size_t root, std::vector<source_file>& out)
{
    ps3_vdir* d = ps3_vdir_open(dir.c_str());
    if (!d) return;
    int is_dir = 0;
    while (const char* name = ps3_vdir_next(d, &is_dir)) {
        const std::string entry = name;
        if (entry == "." || entry == "..") continue;
        const std::string full = dir + "/" + entry;
        if (is_dir) {
            collect(full, root, out);
            continue;
        }
        std::string upper = full.substr(root);
        std::transform(upper.begin(), upper.end(), upper.begin(), [](unsigned char c) { return (char)std::toupper(c); });
        kind type;
        if (ends_with(upper, ".XXX")) type = kind::package;
        else if (ends_with(upper, ".BIN") && upper.find("/BINK/") != std::string::npos) type = kind::cg;
        else if (ends_with(upper, ".BIN") && upper.find("SHADER") != std::string::npos) type = kind::global;
        else continue;
        ps3_vstat st{};
        if (ps3_vfs_stat(full.c_str(), &st) == PS3_VFS_OK) out.push_back({ full, root, type, st.size, st.mtime });
    }
    ps3_vdir_close(d);
}

std::vector<source_file> gather(const game_files& files)
{
    std::vector<source_file> sources;
    const std::string disc = utf8_from_path(files.bdvd / "PS3_GAME" / "USRDIR", true), installed = utf8_from_path(files.hdd0 / "game", true);
    const auto relative = [](const source_file& a, const source_file& b) { return a.path.compare(a.root, std::string::npos, b.path, b.root) < 0; };
    collect(disc, disc.size(), sources);
    std::sort(sources.begin(), sources.end(), relative);
    const size_t first_installed = sources.size();
    collect(installed, installed.size(), sources);
    std::sort(sources.begin() + (ptrdiff_t)first_installed, sources.end(), relative);
    return sources;
}

uint64_t fingerprint(const std::vector<source_file>& sources, uint64_t executable_hash)
{
    uint64_t h = content_hash(0, &executable_hash, sizeof executable_hash);
    for (const source_file& f : sources) {
        h = content_hash(h, f.path.data() + f.root, f.path.size() - f.root);
        h = content_hash(h, &f.size, sizeof f.size);
        h = content_hash(h, &f.mtime, sizeof f.mtime);
    }
    return h;
}

std::vector<uint8_t> read_file(const std::string& path, uint64_t size)
{
    std::vector<uint8_t> bytes((size_t)size);
    ps3_vfile* f = ps3_vfile_open(path.c_str(), "rb");
    if (!f) return {};
    bytes.resize(ps3_vfile_read(bytes.data(), bytes.size(), f));
    ps3_vfile_close(f);
    return bytes;
}

class vfs_source final : public shader_source {
public:
    vfs_source(const std::string& path, uint64_t size) : m_file(ps3_vfile_open(path.c_str(), "rb")), m_size(size) {}
    ~vfs_source() override
    {
        if (m_file) ps3_vfile_close(m_file);
    }
    explicit operator bool() const { return m_file != nullptr; }
    uint64_t size() const override { return m_size; }
    bool read(uint64_t offset, void* dst, size_t bytes) override
    {
        return ps3_vfile_seek(m_file, (int64_t)offset, SEEK_SET) == 0 && ps3_vfile_read(dst, bytes, m_file) == bytes;
    }

private:
    ps3_vfile* m_file;
    uint64_t m_size;
};

class forwarder {
public:
    explicit forwarder(rsx_vk_shader_compiler* c) : m_c(c) {}
    void send(disc_shader_programs& p)
    {
        for (disc_fragment_program& f : p.fragments) {
            if (std::all_of(f.cubes.begin(), f.cubes.end(), [&](const disc_cube_layout& l) { return l.units == f.cubes.front().units; })) {
                for (const disc_cube_layout& l : f.cubes) m_votes[f.type][l.offset]++;
                fragment(f, f.cubes.empty() ? 0u : f.cubes.front().units);
            } else if (const auto [it, fresh] = m_held_index.try_emplace(program_key(f) ^ f.type, m_held.size()); fresh) {
                m_held.push_back(std::move(f));
            } else {
                disc_fragment_program& held = m_held[it->second];
                held.targets |= f.targets;
                held.global = held.global || f.global;
            }
        }
        for (const std::vector<uint32_t>& v : p.vertices)
            if (m_vertices.insert(content_hash(0, v.data(), v.size() * 4u)).second)
                rsx_vk_compiler_vertex(m_c, v.data(), (u32)v.size());
        p = {};
    }
    void finish()
    {
        for (const disc_fragment_program& f : m_held) {
            const disc_cube_layout* best = nullptr;
            uint32_t most = 0;
            if (const auto votes = m_votes.find(f.type); votes != m_votes.end())
                for (const disc_cube_layout& l : f.cubes)
                    if (const auto v = votes->second.find(l.offset); v != votes->second.end() && v->second > most) best = &l, most = v->second;
            if (best) fragment(f, best->units);
            else
                for (const disc_cube_layout& l : f.cubes) fragment(f, l.units);
        }
    }

private:
    struct info {
        uint32_t targets;
        bool global;
    };

    static uint64_t program_key(const disc_fragment_program& f)
    {
        return content_hash(f.control, f.ucode.data(), f.ucode.size() * 4u);
    }
    void fragment(const disc_fragment_program& f, uint32_t cube_units)
    {
        const auto [it, fresh] = m_fragments.try_emplace(program_key(f) ^ (cube_units * 0x9E3779B97F4A7C15ull), info{ f.targets, f.global });
        info& i = it->second;
        if (!fresh) {
            if (!(f.targets & ~i.targets) && (!f.global || i.global)) return;
            i = { i.targets | f.targets, i.global || f.global };
        }
        rsx_vk_compiler_fragment(m_c, f.ucode.data(), (u32)f.ucode.size(), f.control, cube_units, i.targets, i.global);
    }

    rsx_vk_shader_compiler* m_c;
    std::unordered_map<uint64_t, info> m_fragments;
    std::unordered_set<uint64_t> m_vertices;
    std::unordered_map<uint64_t, std::unordered_map<uint16_t, uint32_t>> m_votes;
    std::vector<disc_fragment_program> m_held;
    std::unordered_map<uint64_t, size_t> m_held_index;
};

}

void prepare_shaders(const game_files& files)
{
    const std::vector<source_file> sources = gather(files);
    const uint64_t content = fingerprint(sources, content_hash(0, files.elf.data(), files.elf.size()));
    if (!rsx_vk_prepare_needed(content)) return;

    int width = 0, height = 0, channels = 0;
    stbi_uc* backdrop = nullptr;
    const std::string pic = utf8_from_path(files.bdvd / "PS3_GAME" / "PIC1.PNG", true);
    ps3_vstat st{};
    if (ps3_vfs_stat(pic.c_str(), &st) == PS3_VFS_OK) {
        const std::vector<uint8_t> png = read_file(pic, st.size);
        backdrop = stbi_load_from_memory(png.data(), (int)png.size(), &width, &height, &channels, 4);
    }
    const bool now = rsx_vk_prepare_prompt(backdrop, (u32)width, (u32)height) != 0;
    stbi_image_free(backdrop);
    if (!now) return;

    rsx_vk_shader_compiler* c = rsx_vk_compiler_open();
    if (c) {
        uint64_t total = files.elf.size(), read = total;
        for (const source_file& f : sources) total += f.size;
        forwarder out(c);
        disc_shader_programs programs;
        scan_cg_shaders(files.elf, programs);
        out.send(programs);
        rsx_vk_compiler_read(read, total);
        for (const source_file& f : sources) {
            if (f.type == kind::package) {
                vfs_source file(f.path, f.size);
                if (file) scan_package_shaders(file, programs);
            } else {
                const std::vector<uint8_t> bytes = read_file(f.path, f.size);
                if (f.type == kind::cg) scan_cg_shaders(bytes, programs);
                else scan_global_shaders(bytes, programs);
            }
            out.send(programs);
            rsx_vk_compiler_read(read += f.size, total);
        }
        out.finish();
        rsx_vk_compiler_scanned(c);
    }
    rsx_vk_compiler_close(c, content);
}
