#pragma once

#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

struct disc_cube_layout {
    uint16_t offset;
    uint16_t units;
};

struct disc_fragment_program {
    std::vector<uint32_t> ucode;
    uint32_t control = 0;
    uint32_t targets = 0;
    bool global = false;
    uint64_t type = 0;
    std::vector<disc_cube_layout> cubes;
};

struct disc_shader_programs {
    std::vector<disc_fragment_program> fragments;
    std::vector<std::vector<uint32_t>> vertices;
};

struct shader_source {
    virtual ~shader_source() = default;
    virtual uint64_t size() const = 0;
    virtual bool read(uint64_t offset, void* dst, size_t bytes) = 0;
};

void scan_package_shaders(shader_source& file, disc_shader_programs& out);
void scan_global_shaders(std::span<const uint8_t> file, disc_shader_programs& out);
void scan_cg_shaders(std::span<const uint8_t> data, disc_shader_programs& out);
uint64_t content_hash(uint64_t seed, const void* data, size_t bytes);
