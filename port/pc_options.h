#pragma once

#include "hook_table.h"

#include <cstdint>
#include <filesystem>
#include <string>

extern hook_table<6> g_pc_options_hooks;

void pc_options_load(const std::filesystem::path& dir);
void pc_options_boot();
void pc_options_link(uint32_t function, const std::string& path);
uint32_t pc_options_call_hook(uint32_t hook, uint32_t self, uint32_t stack);
static inline uint32_t pc_options_call(uint32_t self, uint32_t function, uint32_t stack)
{
    const uint32_t hook = g_pc_options_hooks.find(function);
    return __builtin_expect(!hook, 1) ? 0 : pc_options_call_hook(hook, self, stack);
}
void pc_options_returned(uint32_t hook, uint32_t result);
void pc_options_movie(uint32_t name);
bool pc_options_controller_screen();
uint32_t pc_options_stick_lit();
void pc_options_mouse_scale(float* yaw, float* pitch);
