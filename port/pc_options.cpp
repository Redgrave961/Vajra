#include "assists.h"
#include "game_files.h"
#include "guest.h"
#include "pc_options.h"
#include "ue3_reflect.h"
#include "rsx_core.h"
#include "vk/rsx_vk.h"
#include "../ps3recomp/libs/input/pad_bindings.h"
#include "../ps3recomp/libs/system/cellSysutil.h"
#include "../ps3recomp/libs/system/sysPrxForUser.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <fstream>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace {

using ue3::Elements;
using ue3::Member;
using ue3::elements;
using ue3::k_object_class;
using ue3::k_struct_super;
using ue3::object_name_eq;

#include "option_menu_tags.inc"

constexpr uint32_t k_memory_file_vtable = 0x01751910;
constexpr uint32_t k_set_return_value = 0xCC;
constexpr uint32_t k_value_number = 3;
constexpr uint32_t k_value_string = 4;
constexpr uint32_t k_value_size = 0x10;
constexpr uint32_t k_proxy_blur[] = { 0x14, 0x18, 0x1C };
constexpr uint32_t k_proxy_bloom_scale = 0x38;
constexpr uint32_t k_proxy_motion_blur = 0x110;
constexpr uint32_t k_scene_render_targets = 0x01A6CA90;
constexpr uint32_t k_sys_settings = 0x01A56AB4;
constexpr uint32_t k_sys_shadow_filter_quality_bias = k_sys_settings + 0x384;
constexpr uint32_t k_sys_min_shadow_res = k_sys_settings + 0x388;
constexpr uint32_t k_sys_min_preshadow_res = k_sys_settings + 0x38C;
constexpr uint32_t k_sys_max_shadow_res = k_sys_settings + 0x390;
constexpr uint32_t k_sys_max_dom_shadow_res = k_sys_settings + 0x394;
constexpr uint32_t k_sys_shadow_texels_per_pixel = k_sys_settings + 0x398;
constexpr uint32_t k_sys_preshadow_res_factor = k_sys_settings + 0x39C;
constexpr uint32_t k_sys_shadow_filter_radius = k_sys_settings + 0x3B8;
constexpr uint32_t k_sys_shadow_depth_bias = k_sys_settings + 0x3BC;
constexpr uint32_t k_sys_shadow_fade_res = k_sys_settings + 0x3E4;
constexpr uint32_t k_sys_preshadow_fade_res = k_sys_settings + 0x3E8;
constexpr uint32_t k_rhi_max_shadow_x = 0x019C2F6C;
constexpr uint32_t k_rhi_max_shadow_y = 0x019C2F70;
constexpr uint32_t k_rhi_max_dom_shadow = 0x019C2F74;
constexpr uint32_t k_shadow_res = 4096;
constexpr uint32_t k_sys_tex_lod_base = 0x01A56B58;
constexpr uint32_t k_sys_tex_lod_count = 28;
constexpr uint32_t k_sys_tex_lod_stride = 24;
constexpr uint32_t k_tex_mips = 0xC4;
constexpr uint32_t k_bulk_flags = 0x04;
constexpr uint32_t k_bulk_elements = 0x08;
constexpr uint32_t k_bulk_offset = 0x0C;
constexpr uint32_t k_bulk_size_on_disk = 0x10;
constexpr uint32_t k_bulk_data = 0x24;
constexpr uint32_t k_bulk_separate_file = 0x01;
constexpr uint32_t k_bulk_unused = 0x20;
constexpr uint32_t k_use_vsync = 0x01A56E04;
constexpr uint32_t k_key_config_types = 3;
constexpr uint8_t k_dialog_idle = 3;
constexpr uint8_t k_dialog_passive = 3;
constexpr uint8_t k_start_button = 4;
constexpr uint8_t k_start_command = 5;
constexpr uint32_t k_start_judged = 1u << 8;
constexpr char k_push_button_event[] = "BCSeqEvent_PushButton";
constexpr uint8_t k_left_rotation_first = 36, k_left_rotation_last = 39;
constexpr char k_start_word[] = "START", k_enter_word[] = "ENTER";
constexpr uint32_t k_view_user_data = 0xD0;
constexpr uint32_t k_user_data_player = 0xD4;
constexpr uint32_t k_value_managed = 0x40;
constexpr uint32_t k_gfx_engine = 0x019CF64C;
constexpr uint32_t k_gfx_set_viewport = 0x68;
constexpr uint32_t k_gfx_get_viewport = 0x6C;
constexpr uint32_t k_gfx_vp_size = 0x10;
constexpr uint32_t k_gfx_vp_pixel_aspect = 0x2C;
constexpr uint32_t k_gfx_vp_flags = 0x30;
constexpr uint32_t k_gfx_vp_render_texture = 1;
constexpr uint32_t k_gfx_root_level0 = 0x30;
constexpr uint32_t k_gfx_root_scale_mode = 0x84;
constexpr uint32_t k_gfx_show_all = 1;
constexpr uint32_t k_gfx_exact_fit = 2;
constexpr uint32_t k_gcm_ctx_ptr = 0x01B42038;
constexpr uint32_t k_bink_fullscreen_lr = 0x001547C0;
enum : uint32_t {
    hook_save_param = 1, hook_scene_manager, hook_stick_rotation, hook_judge_update, hook_judge_destroyed,
    hook_hud_project, hook_aim_revise, hook_lock_remove, hook_movie_fix, hook_deproject
};
constexpr std::pair<const char*, uint32_t> k_hooks[] = {
    { "BCGame.BCGameEngine.GetSaveParam", hook_save_param },
    { "BCGame.BCHUD.GetSceneManager", hook_scene_manager },
    { "BCGame.BCGFxMovieScene.GetSceneManager", hook_scene_manager },
    { "BCGame.BCInputJudgeSystem_StickRotation.Update", hook_stick_rotation },
    { "BCGame.BCInputJudgeSystem.Update", hook_judge_update },
    { "BCGame.BCInputJudgeSystem.Destroyed", hook_judge_destroyed },
    { "BCGame.BCGFxMoviePlayer.Project", hook_hud_project },
    { "BCGame.BCPlayerController.BCPlayerCombat.GetAimShotVelocityRevise", hook_aim_revise },
    { "BCGame.BCPlayerController_HeavyShoot.CheckRemoveLockOnTarget", hook_lock_remove },
    { "BCGame.BCHUD.DrawTextureMovieFix", hook_movie_fix },
    { "BCGame.BCPlayerController.DeProject", hook_deproject },
};
constexpr uint32_t k_frame_node = 0x10, k_frame_locals = 0x1C;
constexpr char k_prefix[] = "PCOpt_";
constexpr char k_bind_prefix[] = "bind_";
constexpr float k_mouse_units_per_step = 3.f;

struct Choice {
    std::string token;
    std::string label;
    uint32_t value;
    bool preferred = false;
};

using Choices = std::vector<Choice>;

const Choices k_display = {
    { "windowed", "Windowed", RSX_VK_WINDOWED },
    { "borderless", "Borderless", RSX_VK_BORDERLESS },
    { "fullscreen", "Fullscreen", RSX_VK_FULLSCREEN },
};
const Choices k_switch = {
    { "on", "", 1 },
    { "off", "", 0 },
};
const Choices k_damage_mult = {
    { "1x", "1x", 1 },
    { "2x", "2x", 2 },
    { "4x", "4x", 4 },
    { "8x", "8x", 8 },
    { "16x", "16x", 16 },
};
const Choices k_qte_timer = {
    { "off", "Off", 100 },
    { "1.5x", "1.5x", 150 },
    { "2x", "2x", 200 },
    { "3x", "3x", 300 },
};
const Choices k_language = {
    { "auto", "System Default", 0xFFFFFFFFu },
    { "en", "English", CELL_SYSUTIL_LANG_ENGLISH_US },
    { "ja", "Japanese", CELL_SYSUTIL_LANG_JAPANESE },
    { "fr", "French", CELL_SYSUTIL_LANG_FRENCH },
    { "es", "Spanish", CELL_SYSUTIL_LANG_SPANISH },
    { "de", "German", CELL_SYSUTIL_LANG_GERMAN },
    { "it", "Italian", CELL_SYSUTIL_LANG_ITALIAN },
};
const Choices k_prompt_style = {
    { "auto", "Automatic", (uint32_t)PAD_STYLE_AUTO },
    { "playstation", "PlayStation", PAD_STYLE_PLAYSTATION },
    { "xbox", "Xbox", PAD_STYLE_XBOX },
    { "nintendo", "Nintendo", PAD_STYLE_NINTENDO },
};

constexpr uint32_t k_max_scale = 12;

std::vector<rsx_vk_mode> g_modes;
Choices g_res_choices;
Choices g_fps_choices;
Choices g_upscaler_choices;
int g_upscaler_caps_cached = -1;
bool g_modes_valid = false;
bool g_res_choices_valid = false;
bool g_fps_choices_valid = false;

const std::vector<rsx_vk_mode>& display_modes()
{
    if (!g_modes_valid) {
        for (;;) {
            const uint32_t n = rsx_vk_display_modes(nullptr, 0);
            g_modes.resize(n);
            if (rsx_vk_display_modes(g_modes.data(), n) == n) break;
        }
        g_modes_valid = !g_modes.empty();
        g_res_choices_valid = false;
        g_fps_choices_valid = false;
    }
    return g_modes;
}

constexpr uint32_t k_resolution_heights[] = { 720, 900, 1080, 1440, 1800, 2160, 2880, 4320 };
constexpr std::pair<uint32_t, uint32_t> k_aspect_presets[] = {
    { 1280, 1024 }, { 1800, 1440 }, { 2560, 2048 },
    { 1280, 960 }, { 1440, 1080 }, { 1600, 1200 }, { 2048, 1536 }, { 2880, 2160 },
    { 1920, 1280 }, { 2160, 1440 }, { 3000, 2000 },
    { 1280, 800 }, { 1440, 900 }, { 1680, 1050 }, { 1920, 1200 }, { 2560, 1600 }, { 2880, 1800 }, { 3840, 2400 },
    { 2560, 1080 }, { 3440, 1440 }, { 3840, 1600 }, { 5120, 2160 },
    { 3840, 1200 },
    { 3840, 1080 }, { 5120, 1440 }, { 7680, 2160 },
    { 5760, 1200 },
    { 5760, 1080 }, { 7680, 1440 }, { 11520, 2160 },
    { 7680, 1080 }, { 10320, 1440 },
};

const char* aspect_tag(uint32_t w, uint32_t h)
{
    if (!h) return "";
    const double r = (double)w / (double)h;
    if (std::fabs(r - 5.0 / 4.0) < 0.03) return " (5:4)";
    if (std::fabs(r - 4.0 / 3.0) < 0.03) return " (4:3)";
    if (std::fabs(r - 3.0 / 2.0) < 0.03) return " (3:2)";
    if (std::fabs(r - 16.0 / 10.0) < 0.03) return " (16:10)";
    if (r <= 16.0 / 9.0 + 0.02) return "";
    if (std::fabs(r - 21.0 / 9.0) < 0.08) return " (21:9)";
    if (std::fabs(r - 32.0 / 10.0) < 0.08) return " (32:10)";
    if (std::fabs(r - 32.0 / 9.0) < 0.08) return " (32:9)";
    if (std::fabs(r - 48.0 / 10.0) < 0.08) return " (48:10)";
    if (std::fabs(r - 48.0 / 9.0) < 0.08) return " (48:9)";
    if (r >= 6.8 && r <= 7.3) return " (63:9)";
    return "";
}

constexpr uint32_t pack_resolution(uint32_t w, uint32_t h) { return (w << 16) | (h & 0xFFFFu); }
constexpr uint32_t res_width(uint32_t packed) { return packed >> 16; }
constexpr uint32_t res_height(uint32_t packed) { return packed & 0xFFFFu; }
constexpr bool is_16x9(uint32_t w, uint32_t h) { return (uint64_t)w * 9u == (uint64_t)h * 16u; }
uint32_t even_edge(double v) { return ((uint32_t)std::lround(v) + 1u) & ~1u; }

bool valid_resolution(uint32_t w, uint32_t h)
{
    return w >= 1280u && h >= 720u && w <= 1280u * k_max_scale && h <= 720u * k_max_scale && w >= h;
}

bool same_aspect(uint32_t aw, uint32_t ah, uint32_t bw, uint32_t bh)
{
    return ah && bh && std::fabs((double)aw / (double)ah - (double)bw / (double)bh) < 0.02;
}

std::optional<uint32_t> parse_resolution(const std::string& token)
{
    uint32_t w = 0, h = 0;
    char tail = 0;
    if (std::sscanf(token.c_str(), "%ux%u%c", &w, &h, &tail) != 2 || !valid_resolution(w, h)) return std::nullopt;
    return pack_resolution(w, h);
}

constexpr uint32_t k_console_fps = 30, k_fps_step = 5, k_fps_fine_max = 240, k_fps_coarse_step = 10, k_fps_max = 360, k_fps_custom_max = 1000;
constexpr uint32_t k_fps_standard[] = { 48, 72, 144 };

std::optional<uint32_t> parse_frame_rate(const std::string& token)
{
    if (token == "unlimited") return 0u;
    const uint32_t hz = (uint32_t)std::strtoul(token.c_str(), nullptr, 10);
    return hz >= k_console_fps && hz <= k_fps_custom_max ? std::optional<uint32_t>(hz) : std::nullopt;
}

template <const Choices& List> const Choices& fixed() { return List; }

constexpr uint32_t k_sensitivity_steps = 20;

const Choices& sensitivity_choices()
{
    static const Choices list = [] {
        Choices out;
        out.reserve(k_sensitivity_steps);
        for (uint32_t n = 1; n <= k_sensitivity_steps; n++) out.push_back({ std::to_string(n), std::to_string(n), n });
        return out;
    }();
    return list;
}

const Choices& resolution_choices()
{
    const std::vector<rsx_vk_mode>& modes = display_modes();
    if (!g_res_choices_valid) {
        g_res_choices.clear();
        if (!modes.empty()) {
            rsx_vk_mode native{};
            if (!rsx_vk_desktop_mode(&native)) {
                native = *std::max_element(modes.begin(), modes.end(), [](const rsx_vk_mode& a, const rsx_vk_mode& b) {
                    return (uint64_t)a.width * a.height < (uint64_t)b.width * b.height;
                });
            }
            std::vector<uint32_t> list;
            const auto add = [&](uint32_t w, uint32_t h) {
                if (valid_resolution(w, h)) list.push_back(pack_resolution(w, h));
            };
            for (const uint32_t h : k_resolution_heights) add(h * 16u / 9u, h);
            for (const rsx_vk_mode& m : modes)
                if (!is_16x9(m.width, m.height)) add(m.width, m.height);
            add(native.width, native.height);
            if (!is_16x9(native.width, native.height)) {
                for (const auto& [pw, ph] : k_aspect_presets)
                    if (same_aspect(pw, ph, native.width, native.height)) add(pw, ph);
                constexpr std::pair<uint32_t, uint32_t> k_scales[] = { { 3, 4 }, { 5, 4 }, { 3, 2 }, { 2, 1 } };
                for (const auto& [num, den] : k_scales)
                    add(even_edge((double)native.width * num / den), even_edge((double)native.height * num / den));
            }
            std::sort(list.begin(), list.end());
            list.erase(std::unique(list.begin(), list.end()), list.end());
            const auto bucket = [&](uint32_t p) -> int {
                const uint32_t w = res_width(p), h = res_height(p);
                if (same_aspect(w, h, native.width, native.height)) return 0;
                if (is_16x9(w, h)) return 1;
                return 2;
            };
            std::sort(list.begin(), list.end(), [&](uint32_t a, uint32_t b) {
                const int ba = bucket(a), bb = bucket(b);
                if (ba != bb) return ba < bb;
                const uint32_t aw = res_width(a), ah = res_height(a), bw = res_width(b), bh = res_height(b);
                if (ba == 2) {
                    const double ra = (double)aw / ah, rb = (double)bw / bh;
                    if (std::fabs(ra - rb) >= 0.02) return ra < rb;
                }
                return ah != bh ? ah < bh : aw < bw;
            });
            const uint32_t exact_native = pack_resolution(native.width, native.height);
            const auto distance = [&](uint32_t p) -> uint64_t {
                if (p == exact_native) return 0u;
                const uint32_t h = res_height(p);
                const uint64_t dh = h > native.height ? h - native.height : native.height - h;
                return (uint64_t)bucket(p) * 100000ull + dh + 1u;
            };
            const uint32_t preferred = *std::min_element(list.begin(), list.end(), [&](uint32_t a, uint32_t b) { return distance(a) < distance(b); });
            g_res_choices.reserve(list.size());
            for (const uint32_t p : list) {
                const uint32_t rw = res_width(p), rh = res_height(p);
                const std::string w = std::to_string(rw), h = std::to_string(rh);
                g_res_choices.push_back({ w + "x" + h, w + " x " + h + aspect_tag(rw, rh), p, p == preferred });
            }
        }
        g_res_choices_valid = g_modes_valid;
    }
    return g_res_choices;
}

uint32_t g_fps_current = 0;

const Choices& frame_rate_choices()
{
    const std::vector<rsx_vk_mode>& modes = display_modes();
    if (!g_fps_choices_valid) {
        std::vector<uint32_t> rates;
        for (const rsx_vk_mode& m : modes)
            if (const uint32_t hz = (uint32_t)std::lround(m.refresh); hz > k_console_fps) rates.push_back(hz);
        for (uint32_t hz = k_console_fps; hz <= k_fps_max; hz += hz < k_fps_fine_max ? k_fps_step : k_fps_coarse_step) rates.push_back(hz);
        rates.insert(rates.end(), std::begin(k_fps_standard), std::end(k_fps_standard));
        if (g_fps_current) rates.push_back(g_fps_current);
        std::sort(rates.begin(), rates.end());
        rates.erase(std::unique(rates.begin(), rates.end()), rates.end());
        g_fps_choices.clear();
        g_fps_choices.reserve(rates.size() + 1);
        for (const uint32_t hz : rates) g_fps_choices.push_back({ std::to_string(hz), std::to_string(hz), hz });
        g_fps_choices.push_back({ "unlimited", "Unlimited", 0 });
        g_fps_choices_valid = g_modes_valid;
    }
    return g_fps_choices;
}

constexpr uint32_t k_aa_smaa = 0x100u;

constexpr rsx_vk_upscaler k_upscalers[] = { RSX_VK_UPSCALER_FSR4, RSX_VK_UPSCALER_FSR3, RSX_VK_UPSCALER_DLSS };
constexpr const char* k_upscaler_token[RSX_VK_UPSCALER_COUNT] = { "", "fsr4_", "fsr3_", "dlss_" };
constexpr const char* k_upscaler_fallback_version[RSX_VK_UPSCALER_COUNT] = { "", "4", "3.1", "" };
constexpr rsx_vk_upscale_quality k_qualities[] = { RSX_VK_UPSCALE_NATIVE, RSX_VK_UPSCALE_QUALITY, RSX_VK_UPSCALE_BALANCED, RSX_VK_UPSCALE_PERFORMANCE };
constexpr const char* k_quality_token[] = { "native", "quality", "balanced", "performance" };
constexpr const char* k_quality_label[] = { "Native AA", "Quality", "Balanced", "Performance" };
constexpr char k_legacy_fsr_token[] = "fsr_";

std::string upscale_token(rsx_vk_upscaler u, rsx_vk_upscale_quality q)
{
    return u == RSX_VK_UPSCALER_DLSS && q == RSX_VK_UPSCALE_NATIVE ? "dlaa" : std::string(k_upscaler_token[u]) + k_quality_token[q];
}

std::string upscale_label(rsx_vk_upscaler u, rsx_vk_upscale_quality q)
{
    if (u == RSX_VK_UPSCALER_DLSS) return q == RSX_VK_UPSCALE_NATIVE ? "NVIDIA DLAA" : std::string("DLSS ") + k_quality_label[q];
    const char* version = rsx_vk_upscaler_version(u);
    return std::string("FSR ") + (version && *version ? version : k_upscaler_fallback_version[u]) + ' ' + k_quality_label[q];
}

const Choices& aa_choices()
{
    const int caps = rsx_vk_upscaler_caps() | std::max(g_upscaler_caps_cached, 0);
    if (caps != g_upscaler_caps_cached) {
        g_upscaler_choices = { { "off", "Off", 0u }, { "on", "SMAA", k_aa_smaa } };
        for (const rsx_vk_upscaler u : k_upscalers)
            if (caps & rsx_vk_upscaler_cap(u))
                for (const rsx_vk_upscale_quality q : k_qualities)
                    g_upscaler_choices.push_back({ upscale_token(u, q), upscale_label(u, q), (uint32_t)RSX_VK_UPSCALE(u, q) });
        g_upscaler_caps_cached = caps;
    }
    return g_upscaler_choices;
}

std::optional<uint32_t> parse_aa(const std::string& token)
{
    if (token == "off") return 0u;
    if (token == "on" || token == "smaa") return k_aa_smaa;
    for (const rsx_vk_upscaler u : k_upscalers)
        for (const rsx_vk_upscale_quality q : k_qualities)
            if (token == upscale_token(u, q)) return (uint32_t)RSX_VK_UPSCALE(u, q);
    return std::nullopt;
}

std::string migrate_aa(const std::string& token)
{
    return token.rfind(k_legacy_fsr_token, 0) == 0 ? k_upscaler_token[RSX_VK_UPSCALER_FSR4] + token.substr(sizeof k_legacy_fsr_token - 1) : token;
}

const Choices& fsr_sharpness_choices()
{
    static const Choices list = [] {
        Choices c;
        c.reserve(101);
        for (uint32_t v = 0; v <= 100u; ++v)
            c.push_back({ std::to_string(v), v ? std::to_string(v) + "%" : "Off", v });
        return c;
    }();
    return list;
}

std::optional<uint32_t> parse_fsr_sharpness(const std::string& token)
{
    if (token.empty()) return std::nullopt;
    char* end = nullptr;
    const unsigned long v = std::strtoul(token.c_str(), &end, 10);
    if (!end || *end != '\0' || v > 100ul) return std::nullopt;
    return (uint32_t)v;
}

bool g_settings_parsed;
std::atomic<bool> g_motion_blur{ true };
std::atomic<bool> g_depth_of_field{ true };
std::atomic<bool> g_bloom{ true };
std::atomic<bool> g_letterbox{ true };
constexpr const char* k_letterboxed_movies[] = { "AW_NEXT", "AW_S000_A000", "AW_S010_A0030", "AW_S040_A0100", "COLLECTIONMOVIE_101" };
constexpr uint32_t k_movie_picture_rows = 608;
std::atomic<uint32_t> g_movie_rows{ 720u };
std::atomic<float> g_mouse_units{ 30.f };
std::atomic<bool> g_invert_mouse{ false };
std::atomic<float> g_aspect{ 1.f };
std::atomic<bool> g_gfx_aspect_dirty{ false };
std::atomic<uint32_t> g_eff_w{ 1280u };
std::atomic<uint32_t> g_eff_h{ 720u };
std::mutex g_res_lock;
uint32_t g_base_res = pack_resolution(1280u, 720u);
uint32_t g_win_w = 0, g_win_h = 0;
uint32_t g_cur_display = RSX_VK_BORDERLESS;

void apply_effective_resolution_locked()
{
    uint32_t w = res_width(g_base_res), h = res_height(g_base_res);
    if (g_cur_display == RSX_VK_WINDOWED && g_win_w && g_win_h) {
        const double ar = std::max((double)g_win_w / (double)g_win_h, 1.0);
        if ((uint64_t)w * 9u < (uint64_t)h * 16u) h = even_edge(w * 9.0 / 16.0);
        else w = even_edge(h * 16.0 / 9.0);
        if (ar > 16.0 / 9.0 + 0.01) w = std::clamp(even_edge(h * ar), 1280u, 1280u * k_max_scale);
        else if (ar < 16.0 / 9.0 - 0.01) h = std::clamp(even_edge(w / ar), 720u, 720u * k_max_scale);
    }
    g_eff_w.store(w, std::memory_order_relaxed);
    g_eff_h.store(h, std::memory_order_relaxed);
    rsx_vk_set_resolution_scale(w, 1280u, h, 720u);
    const float aspect = ((float)w * 9.f) / ((float)h * 16.f);
    if (g_aspect.exchange(aspect, std::memory_order_relaxed) != aspect)
        g_gfx_aspect_dirty.store(true, std::memory_order_release);
}

void window_resized(uint32_t w, uint32_t h)
{
    std::lock_guard<std::mutex> hold(g_res_lock);
    g_win_w = w;
    g_win_h = h;
    if (g_cur_display == RSX_VK_WINDOWED) apply_effective_resolution_locked();
}

void apply_window_locked(uint32_t& rw, uint32_t& rh)
{
    if (g_cur_display == RSX_VK_WINDOWED) {
        rw = g_win_w = res_width(g_base_res);
        rh = g_win_h = res_height(g_base_res);
    }
    apply_effective_resolution_locked();
}

void apply_display(uint32_t value)
{
    uint32_t rw = 0, rh = 0;
    {
        std::lock_guard<std::mutex> hold(g_res_lock);
        g_cur_display = value;
        apply_window_locked(rw, rh);
    }
    rsx_vk_set_display((rsx_vk_display)value);
    if (rw && rh) rsx_vk_resize_window(rw, rh);
}
void apply_resolution(uint32_t value)
{
    uint32_t rw = 0, rh = 0;
    {
        std::lock_guard<std::mutex> hold(g_res_lock);
        g_base_res = value;
        apply_window_locked(rw, rh);
    }
    if (rw && rh) rsx_vk_resize_window(rw, rh);
}
void apply_aa(uint32_t value)
{
    if (value == k_aa_smaa) {
        rsx_vk_set_upscaler(RSX_VK_UPSCALE_OFF);
        rsx_vk_set_aa(RSX_VK_AA_SMAA);
    } else {
        rsx_vk_set_aa(RSX_VK_AA_OFF);
        rsx_vk_set_upscaler((int)value);
    }
}
void apply_fsr_sharpness(uint32_t value) { rsx_vk_set_sharpness((float)std::min(value, 100u) * 0.01f); }
void apply_frame_rate(uint32_t value)
{
    if (value && value != g_fps_current) {
        g_fps_current = value;
        g_fps_choices_valid = false;
    }
    const bool console = value == k_console_fps;
    rsx_vk_set_frame_rate(!console, console ? 0 : value);
    if (g_settings_parsed) vm_write32(k_use_vsync, console);
}
template <std::atomic<bool>& Flag> void apply_switch(uint32_t value) { Flag.store(value != 0, std::memory_order_relaxed); }
template <AssistFlag Flag> void apply_assist(uint32_t value) { assists_set_flag(Flag, value != 0); }
void apply_language(uint32_t value) { ps3_sysutil_set_language((int32_t)value); }
void apply_prompt_style(uint32_t value) { pad_force_gamepad_style((int32_t)value); }
void apply_sensitivity(uint32_t value) { g_mouse_units.store(value * k_mouse_units_per_step, std::memory_order_relaxed); }
void apply_damage_mult(uint32_t value) { assists_set_damage_mult(value); }
void apply_qte_timer(uint32_t value) { assists_set_qte_timer_pct(value); }

struct Option {
    const char* key;
    const char* title;
    const char* help;
    const Choices& (*choices)();
    const char* initial;
    std::optional<uint32_t> (*parse)(const std::string& token);
    void (*apply)(uint32_t value);
};

constexpr Option k_options[] = {
    { "display", "Display Mode", "Windowed, borderless window, or exclusive fullscreen at the display's native mode.", fixed<k_display>, "borderless", nullptr, apply_display },
    { "resolution", "Resolution", "Rendering resolution. With FSR or DLSS this is the output resolution, and Quality, Balanced and Performance render below it.", resolution_choices, nullptr, parse_resolution, apply_resolution },
    { "frame_rate", "Frame Rate", "Frame rate limit. 30 uses the console's original pacing.", frame_rate_choices, "unlimited", parse_frame_rate, apply_frame_rate },
    { "anti_aliasing", "Anti-Aliasing / Upscaling", "SMAA, or AMD FSR and NVIDIA DLSS. Native AA and DLAA anti-alias at full resolution; Quality, Balanced and Performance render lower and upscale for more speed. FSR 4 gives the best image, FSR 3.1 is lighter on older GPUs.", aa_choices, "on", parse_aa, apply_aa },
    { "rcas_sharpness", "RCAS Sharpness", "Extra sharpening after FSR or DLSS. 0% turns it off.", fsr_sharpness_choices, "0", parse_fsr_sharpness, apply_fsr_sharpness },
    { "motion_blur", "Motion Blur", "Blur from camera and object motion.", fixed<k_switch>, "on", nullptr, apply_switch<g_motion_blur> },
    { "depth_of_field", "Depth of Field", "Blur outside the camera's focus, mainly in cutscenes.", fixed<k_switch>, "on", nullptr, apply_switch<g_depth_of_field> },
    { "bloom", "Bloom", "Glow around bright lights.", fixed<k_switch>, "on", nullptr, apply_switch<g_bloom> },
    { "letterbox", "Cinematic Letterbox", "Black bars in cutscenes. Off shows the full picture and enlarges letterboxed movies on wide screens.", fixed<k_switch>, "on", nullptr, apply_switch<g_letterbox> },
    { "language", "Language", "Text and menu language. Takes effect after restarting the game.", fixed<k_language>, "auto", nullptr, apply_language },
    { "button_prompts", "Controller Button Icons", "Button icons for controllers. Automatic follows the connected controller; pick a style when a remote or remapped controller reports the wrong type.", fixed<k_prompt_style>, "auto", nullptr, apply_prompt_style },
    { "god_mode", "God Mode", "Invincibility and full health.", fixed<k_switch>, "off", nullptr, apply_assist<ASSIST_GOD_MODE> },
    { "inf_burst", "Infinite Burst", "Any Burst gauge gain fills the gauge completely. Spending it works normally, so scripted Burst scenes play as intended.", fixed<k_switch>, "off", nullptr, apply_assist<ASSIST_INF_BURST> },
    { "inf_unlimited", "Infinite Unlimited", "Any Unlimited gauge gain fills the gauge completely, and Unlimited mode is not force-ended.", fixed<k_switch>, "off", nullptr, apply_assist<ASSIST_INF_UNLIMITED> },
    { "one_hit_kill", "One-Hit Kills", "Defeat enemies in a single hit.", fixed<k_switch>, "off", nullptr, apply_assist<ASSIST_ONE_HIT_KILL> },
    { "damage_mult", "Damage Multiplier", "Multiply damage dealt to enemies.", fixed<k_damage_mult>, "1x", nullptr, apply_damage_mult },
    { "auto_qte", "Automatic Perfect QTEs", "Instantly complete button, stick, and mash QTEs, and hit timed Synchronic Impacts with Excellent timing.", fixed<k_switch>, "off", nullptr, apply_assist<ASSIST_AUTO_QTE> },
    { "hold_mash", "Hold Instead of Mash", "Hold the prompted button instead of rapidly mashing.", fixed<k_switch>, "off", nullptr, apply_assist<ASSIST_HOLD_MASH> },
    { "ext_qte_timer", "Extended QTE Timers", "Slow QTE countdowns and widen Synchronic timing windows.", fixed<k_qte_timer>, "off", nullptr, apply_qte_timer },
    { "unlock_episodes", "Unlock All Episodes", "Access all episodes without modifying your save file.", fixed<k_switch>, "off", nullptr, apply_assist<ASSIST_UNLOCK_EPISODES> },
    { "unlock_gauges", "Unlock All Gauges", "Access all gauges without modifying your save file.", fixed<k_switch>, "off", nullptr, apply_assist<ASSIST_UNLOCK_GAUGES> },
    { "unlock_extras", "Unlock All Extras", "Access all Art, CG, Movies, and Interludes without modifying your save.", fixed<k_switch>, "off", nullptr, apply_assist<ASSIST_UNLOCK_EXTRAS> },
    { "mouse_sensitivity", "Sensitivity", "Mouse: How fast the camera turns with the mouse.", sensitivity_choices, "10", nullptr, apply_sensitivity },
    { "invert_mouse_y", "Invert Y", "Mouse: Moving the mouse forward looks down.", fixed<k_switch>, "off", nullptr, apply_switch<g_invert_mouse> },
};

constexpr uint32_t option_row(std::string_view key)
{
    for (uint32_t i = 0; i < (uint32_t)std::size(k_options); ++i)
        if (key == k_options[i].key) return i;
    return (uint32_t)std::size(k_options);
}

constexpr uint32_t row_display = option_row("display");
constexpr uint32_t row_frame_rate = option_row("frame_rate");
constexpr uint32_t row_language = option_row("language");
constexpr uint32_t row_cheats = option_row("god_mode");
constexpr uint32_t row_auto_qte = option_row("auto_qte");
constexpr uint32_t row_aa = option_row("anti_aliasing");
constexpr uint32_t row_mouse = option_row("mouse_sensitivity");
static_assert(row_display < std::size(k_options) && row_frame_rate < std::size(k_options) &&
              row_language < std::size(k_options) && row_cheats < std::size(k_options) &&
              row_auto_qte < std::size(k_options) && row_mouse < std::size(k_options) && row_aa < std::size(k_options));

const char* const k_action_keys[PAD_ACTION_COUNT] = {
    "cross", "circle", "square", "triangle", "l1", "r1", "l2", "r2", "l3", "r3", "start", "select",
    "dpad_up", "dpad_down", "dpad_left", "dpad_right", "move_forward", "move_back", "move_left", "move_right",
    "look_up", "look_down", "look_left", "look_right", "menu_confirm", "menu_back", "menu_prev", "menu_next", "menu_extra",
};

struct Binding {
    int action;
    const char* title;
    const char* help;
};

const Binding k_bindings[] = {
    { PAD_SQUARE, "Attack", "Combat: Asura's basic melee attack." },
    { PAD_TRIANGLE, "Heavy Attack / Counter", "Combat: Strong hit that overheats for a while; also catches missiles." },
    { PAD_CIRCLE, "Shoot", "Combat: Fire at range; hold for rapid fire." },
    { PAD_L1, "Lock On", "Combat: Lock on to an enemy." },
    { PAD_LOOK_RIGHT, "Switch Target Right", "Combat: Switch to the next target while locked on." },
    { PAD_LOOK_LEFT, "Switch Target Left", "Combat: Switch to the previous target while locked on." },
    { PAD_R1, "Evade", "Combat: Dash out of the way of enemy attacks." },
    { PAD_CROSS, "Jump", "Combat: Jump, air dash with a direction, and recover after a hit." },
    { PAD_R2, "Burst", "Special: Unleash Burst when the Burst Gauge is full." },
    { PAD_L2, "Unlimited Mode", "Special: Activate Unlimited Mode when its gauge is full." },
    { PAD_R3, "Reset Camera", "Special: Reset the free camera." },
    { PAD_MOVE_UP, "Forward", "Movement: Move forward, or aim the reticle up." },
    { PAD_MOVE_DOWN, "Back", "Movement: Move back, or aim the reticle down." },
    { PAD_MOVE_LEFT, "Left", "Movement: Move left, or aim the reticle left." },
    { PAD_MOVE_RIGHT, "Right", "Movement: Move right, or aim the reticle right." },
    { PAD_START, "Pause", "Menus & System: Open the pause menu." },
    { PAD_SELECT, "Skip Movie", "Menus & System: Skip the current movie." },
    { PAD_MENU_CONFIRM, "Confirm", "Menus & System: Confirm in menus. Jump confirms too." },
    { PAD_MENU_BACK, "Back", "Menus & System: Go back in menus. Shoot goes back too." },
    { PAD_MENU_PREV, "Previous Tab", "Menus & System: Previous page or tab in menus." },
    { PAD_MENU_NEXT, "Next Tab", "Menus & System: Next page or tab in menus." },
    { PAD_MENU_EXTRA, "Zoom / Select All", "Menus & System: Zoom artwork or toggle all items in Collection." },
    { PAD_UP, "Menu Up", "Menus & System: Move the menu cursor up." },
    { PAD_DOWN, "Menu Down", "Menus & System: Move the menu cursor down." },
    { PAD_LEFT, "Menu Left", "Menus & System: Move the menu cursor left." },
    { PAD_RIGHT, "Menu Right", "Menus & System: Move the menu cursor right." },
};

constexpr uint32_t k_rows = (uint32_t)std::size(k_options);
constexpr uint32_t k_reset_row = k_rows + (uint32_t)std::size(k_bindings);
constexpr uint32_t k_all_rows = k_reset_row + 1;
constexpr char k_bind_hint[] = "  Left/Right picks a key, Confirm rebinds";
constexpr char k_capture_hint[] = "Esc to cancel, Delete to clear";
constexpr char k_separator[] = "  /  ";

bool binding_row(uint32_t row)
{
    return row >= k_rows && row < k_reset_row;
}

struct Page {
    const char* title;
    const char* help;
    uint32_t first;
    uint32_t end;
};

const Page k_pages[] = {
    { "Graphics", "Display, resolution, frame rate and image effects.", 0, row_language },
    { "Keyboard & Mouse", "Key and mouse button bindings, mouse sensitivity and inversion.", row_mouse, k_all_rows },
    { "Cheats", "Gameplay assists, QTE accessibility, and non-destructive unlocks.", row_cheats, row_mouse },
    { "Interface", "Text language and controller button icons.", row_language, row_cheats },
};

std::atomic<int> g_capture{ -1 };
uint32_t g_slot[std::size(k_bindings)];
int g_swap_row = -1;
std::string g_swap_text;

std::atomic<uint64_t> g_save_param{ 0 };
std::atomic<uint32_t> g_stick_lit{ 0 };
std::atomic<uint64_t> g_spin_ms{ 0 };
std::atomic<uint8_t> g_spin_cmd{ 0 };
std::atomic<uint64_t> g_scene_manager{ 0 };
std::atomic<uint64_t> g_prompt{ 0 };
std::atomic<uint64_t> g_hud{ 0 };
std::atomic<bool> g_controller_screen{ false };
std::string g_saved[k_rows];
std::optional<uint32_t> g_applied[k_rows];
std::vector<std::string> g_foreign;
std::mutex g_settings_lock;
std::filesystem::path g_settings_path;

std::string trimmed(std::string_view s)
{
    const size_t a = s.find_first_not_of(" \t\r");
    const size_t b = s.find_last_not_of(" \t\r");
    return a == std::string_view::npos ? std::string() : std::string(s.substr(a, b - a + 1));
}

void load()
{
    std::ifstream f(g_settings_path, std::ios::binary);
    if (!f) return;
    bool legacy_perfect_qte = false;
    for (std::string line; std::getline(f, line);) {
        if (line.rfind("\xEF\xBB\xBF", 0) == 0) line.erase(0, 3);
        const size_t eq = line.find('=');
        const std::string whole = trimmed(line);
        if (eq == std::string::npos) {
            if (!whole.empty()) g_foreign.push_back(whole);
            continue;
        }
        const std::string key = trimmed(std::string_view(line).substr(0, eq));
        const std::string val = trimmed(std::string_view(line).substr(eq + 1));
        if (key == "perfect_qte") {
            legacy_perfect_qte = val == "on";
            continue;
        }
        bool known = false;
        for (uint32_t r = 0; r < k_rows; r++)
            if (key == k_options[r].key) {
                g_saved[r] = r == row_aa ? migrate_aa(val) : val;
                known = true;
            }
        for (int a = 0; a < PAD_ACTION_COUNT && key.rfind(k_bind_prefix, 0) == 0; a++) {
            if (key.compare(sizeof k_bind_prefix - 1, std::string::npos, k_action_keys[a])) continue;
            known = true;
            const char* at = val.c_str();
            for (int s = 0; s < PAD_BINDING_SLOTS; s++, at += *at == ',') {
                char* end = nullptr;
                pad_binding_set(a, s, (int)std::strtol(at, &end, 10));
                at = end;
            }
        }
        if (!known) g_foreign.push_back(whole);
    }
    if (legacy_perfect_qte && g_saved[row_auto_qte].empty()) g_saved[row_auto_qte] = "on";
}

std::optional<uint32_t> selected(uint32_t row, const Choices& list)
{
    const char* initial = k_options[row].initial;
    std::optional<uint32_t> fallback;
    for (uint32_t c = 0; c < list.size(); c++) {
        if (list[c].token == g_saved[row]) return c;
        if (initial ? list[c].token == initial : list[c].preferred) fallback = c;
    }
    return fallback;
}

std::optional<uint32_t> value(uint32_t row)
{
    const Choices& list = k_options[row].choices();
    for (const Choice& c : list)
        if (c.token == g_saved[row]) return c.value;
    if (k_options[row].parse)
        if (const auto v = k_options[row].parse(g_saved[row])) return v;
    if (const auto c = selected(row, list)) return list[*c].value;
    return std::nullopt;
}

void sync(uint32_t row)
{
    const auto v = value(row);
    if (!v || g_applied[row] == v) return;
    g_applied[row] = v;
    k_options[row].apply(*v);
}

void save()
{
    std::string ini;
    for (uint32_t r = 0; r < k_rows; r++) {
        std::string token = g_saved[r];
        if (token.empty()) {
            const Choices& list = k_options[r].choices();
            if (const auto c = selected(r, list)) token = list[*c].token;
        }
        if (!token.empty()) ini += std::string(k_options[r].key) + '=' + token + '\n';
    }
    for (int a = 0; a < PAD_ACTION_COUNT; a++) {
        ini += std::string(k_bind_prefix) + k_action_keys[a] + '=';
        for (int s = 0; s < PAD_BINDING_SLOTS; s++) ini += (s ? "," : "") + std::to_string(pad_binding(a, s));
        ini += '\n';
    }
    for (const std::string& line : g_foreign) ini += line + '\n';
    write_file_atomic(g_settings_path, ini);
}

void set(uint32_t row, uint32_t index)
{
    if (binding_row(row) && index < PAD_BINDING_SLOTS && g_slot[row - k_rows] != index) {
        g_slot[row - k_rows] = index;
        g_swap_row = -1;
    }
    std::lock_guard<std::mutex> hold(g_settings_lock);
    if (row >= k_rows) return;
    const Choices& list = k_options[row].choices();
    if (index >= list.size() || selected(row, list) == index) return;
    g_saved[row] = list[index].token;
    sync(row);
    save();
}

void reset(const Page& page)
{
    std::lock_guard<std::mutex> hold(g_settings_lock);
    for (uint32_t r = page.first; r < page.end && r < k_rows; r++) {
        g_saved[r] = k_options[r].initial ? k_options[r].initial : "";
        sync(r);
    }
    if (page.end > k_rows) pad_bindings_reset();
    save();
}

bool capturing(uint32_t row)
{
    return pad_capturing() && g_capture.load(std::memory_order_relaxed) == (int)row;
}

uint32_t decide(uint32_t row)
{
    g_swap_row = -1;
    if (row == k_reset_row) {
        reset(k_pages[1]);
        return 2;
    }
    if (!binding_row(row)) return 0;
    g_capture.store((int)row, std::memory_order_relaxed);
    pad_capture(k_bindings[row - k_rows].action, (int)g_slot[row - k_rows]);
    return 1;
}

std::string action_title(int action)
{
    for (const Binding& b : k_bindings)
        if (b.action == action) return b.title;
    return k_action_keys[action];
}

uint32_t capture(bool cancel)
{
    if (cancel) pad_capture(-1, 0);
    if (pad_capturing()) return 1;
    const int row = g_capture.exchange(-1, std::memory_order_relaxed);
    if (row < 0) return 0;
    int input;
    if (const int other = pad_last_swap(&input); other >= 0) {
        g_swap_row = row;
        g_swap_text = "Swapped: " + action_title(other) + " is now " + (input ? pad_input_name(input) : "unbound");
    }
    std::lock_guard<std::mutex> hold(g_settings_lock);
    save();
    return 0;
}

std::string binding_label(uint32_t row, uint32_t slot)
{
    if (capturing(row)) return "Press a key or mouse button...";
    std::string text;
    for (uint32_t s = 0; s < PAD_BINDING_SLOTS; s++) {
        const int input = pad_binding(k_bindings[row - k_rows].action, (int)s);
        const std::string name = input ? pad_input_name(input) : "None";
        text += (s ? k_separator : "") + (s == slot ? "[" + name + "]" : name);
    }
    return text;
}

const char* title(uint32_t row)
{
    return row < k_rows ? k_options[row].title : binding_row(row) ? k_bindings[row - k_rows].title : "Restore Default Controls";
}

std::string help(uint32_t row)
{
    if (row < k_rows) return k_options[row].help;
    if (!binding_row(row)) return "Restore the default keyboard and mouse controls.";
    if (capturing(row)) return k_capture_hint;
    if ((int)row == g_swap_row) return g_swap_text;
    return std::string(k_bindings[row - k_rows].help) + k_bind_hint;
}

void display_toggled(rsx_vk_display display)
{
    {
        std::lock_guard<std::mutex> hold(g_res_lock);
        g_cur_display = (uint32_t)display;
        apply_effective_resolution_locked();
    }
    std::lock_guard<std::mutex> hold(g_settings_lock);
    for (const Choice& c : k_display)
        if (c.value == (uint32_t)display) g_saved[row_display] = c.token;
    g_applied[row_display] = (uint32_t)display;
    save();
}

void display_modes_changed()
{
    std::lock_guard<std::mutex> hold(g_settings_lock);
    g_modes_valid = false;
    g_res_choices_valid = false;
    g_fps_choices_valid = false;
    for (uint32_t r = 0; r < k_rows; r++) sync(r);
}

uint32_t count(uint32_t row)
{
    if (row >= k_rows) return binding_row(row) ? PAD_BINDING_SLOTS : 1;
    std::lock_guard<std::mutex> hold(g_settings_lock);
    const Choices& list = k_options[row].choices();
    return list.empty() || list[0].label.empty() ? 0 : (uint32_t)list.size();
}

std::string label(uint32_t row, uint32_t index)
{
    if (row == k_reset_row) return "Reset";
    if (row >= k_rows) return binding_label(row, index);
    std::lock_guard<std::mutex> hold(g_settings_lock);
    const Choices& list = k_options[row].choices();
    return index < list.size() ? list[index].label : std::string();
}

uint32_t current(uint32_t row)
{
    if (row >= k_rows) return binding_row(row) ? g_slot[row - k_rows] : 0;
    std::lock_guard<std::mutex> hold(g_settings_lock);
    return selected(row, k_options[row].choices()).value_or(0);
}

double argument(const ppu_context* ctx, uint32_t i)
{
    if (i >= (uint32_t)ctx->gpr[7]) return 0;
    const uint32_t at = (uint32_t)ctx->gpr[6] + i * k_value_size;
    if ((vm_read32(at + 4) & 0xF) != k_value_number) return 0;
    return from_bits64(vm_read64(at + 8));
}

void reply(ppu_context* ctx, uint64_t number, const char* text)
{
    const uint32_t view = (uint32_t)ctx->gpr[4];
    const uint32_t length = text ? (uint32_t)std::strlen(text) + 1u : 0u;
    const GuestFrame frame(ctx, 0x80u + ((length + 15u) & ~15u));
    const uint32_t result = frame.base + 0x70, chars = result + k_value_size;
    if (text) ppu_store_block(chars, text, length);
    vm_write32(result, 0);
    vm_write32(result + 4, text ? k_value_string : k_value_number);
    vm_write64(result + 8, text ? (uint64_t)chars << 32 : number);
    ctx->gpr[3] = view;
    ctx->gpr[4] = result;
    guest_call(ctx, vm_read32(vm_read32(view) + k_set_return_value));
}

void reply_number(ppu_context* ctx, double v)
{
    reply(ctx, to_bits64(v), nullptr);
}

Member m_current_scene{ "CurrentScene" }, m_pause_menu{ "PauseMenu" }, m_common{ "Common" }, m_movie_open{ "bMovieIsOpen" },
    m_dialog_state{ "DialogState" }, m_dialog_type{ "dialogType" }, m_system_param{ "SystemParam" }, m_key_config{ "KeyConfigType" },
    m_judging{ "bJudge" }, m_command{ "CommandType" }, m_title_menu{ "TitleMenu" }, m_enable_input{ "bEnableInput" },
    m_judge_info{ "JudgeInfo" }, m_request{ "Request" }, m_buttons{ "Buttons" }, m_input_info{ "InputInfo" }, m_enable_judge{ "bEnableJudge" },
    m_paused{ "bPause" }, m_shown{ "bShow" }, m_succeeded{ "bSuccess" },
    m_player_owner{ "PlayerOwner" }, m_player_pawn{ "BCPlayerPawn" }, m_generated_events{ "GeneratedEvents" }, m_enabled{ "bEnabled" },
    m_trigger_count{ "TriggerCount" }, m_max_trigger_count{ "MaxTriggerCount" }, m_input_buttons{ "InputButtons" };
std::atomic<uint32_t> g_push_button_class{ 0 };
std::atomic<uint32_t> g_texture2d_class{ 0 };

bool is_texture2d(uint32_t object)
{
    const uint32_t cls = object ? vm_read32(object + k_object_class) : 0;
    if (!cls) return false;
    const uint32_t cached = g_texture2d_class.load(std::memory_order_relaxed);
    if (cached && cls == cached) return true;
    for (uint32_t c = cls; c; c = vm_read32(c + k_struct_super)) {
        if (cached ? (c == cached) : object_name_eq(c, "Texture2D")) {
            if (!cached) g_texture2d_class.store(c, std::memory_order_relaxed);
            return true;
        }
    }
    return false;
}

bool mip_has_data(uint32_t mip)
{
    if (!mip) return false;
    const uint32_t flags = vm_read32(mip + k_bulk_flags);
    if (flags & k_bulk_unused) return false;
    if ((int32_t)vm_read32(mip + k_bulk_elements) <= 0) return false;
    const int32_t size_on_disk = (int32_t)vm_read32(mip + k_bulk_size_on_disk);
    if (flags & k_bulk_separate_file)
        return size_on_disk > 0 && vm_read32(mip + k_bulk_offset) != 0xFFFFFFFFu;
    return vm_read32(mip + k_bulk_data) != 0 || size_on_disk > 0;
}

bool push_button_event(uint32_t event)
{
    const uint32_t cls = vm_read32(event + k_object_class);
    if (cls == g_push_button_class.load(std::memory_order_relaxed)) return true;
    if (!object_name_eq(cls, k_push_button_event)) return false;
    g_push_button_class.store(cls, std::memory_order_relaxed);
    return true;
}

bool waits_for_start(uint32_t hud)
{
    const uint32_t player = hud ? m_player_owner.obj(hud) : 0;
    const uint32_t pawn = player ? m_player_pawn.obj(player) : 0;
    const uint32_t events = pawn ? m_generated_events.at(pawn, vm_read32(pawn + k_object_class)) : 0;
    for (uint32_t i = 0, n = events ? vm_read32(events + 4) : 0; i < n; i++) {
        const uint32_t event = vm_read32(vm_read32(events) + i * 4);
        if (!event || !push_button_event(event) || !m_enabled.flag(event)) continue;
        const uint32_t limit = m_max_trigger_count.obj(event);
        if (limit && m_trigger_count.obj(event) >= limit) continue;
        const uint32_t buttons = m_input_buttons.at(event, vm_read32(event + k_object_class));
        for (uint32_t b = 0, count = buttons ? vm_read32(buttons + 4) : 0; b < count; b++)
            if (vm_read8(vm_read32(buttons) + b) == k_start_button) return true;
    }
    return false;
}

uint32_t stick_bits(uint8_t command)
{
    constexpr uint8_t k_directions[4] = { 1, 4, 2, 8 };
    return command >= 17 && command <= 24 ? (uint32_t)k_directions[(command - 17) & 3] << ((command - 17) & 4) : command == 42 ? 4 | 8 : 0;
}

uint32_t stick_lit(uint32_t system)
{
    uint32_t lit = 0;
    const Elements judges = elements(m_judge_info, system, vm_read32(system + k_object_class));
    for (uint32_t j = 0; j < judges.count; j++) {
        const uint32_t judge = judges.data + j * judges.stride;
        uint32_t req_type = 0;
        const uint32_t request = m_request.at(judge, judges.type, &req_type);
        if (!request || !m_enable_judge.sflag(judge, judges.type) || m_paused.sflag(judge, judges.type)) continue;
        const Elements buttons = elements(m_buttons, request, req_type);
        const Elements inputs = elements(m_input_info, judge, judges.type);
        for (uint32_t b = 0; b < buttons.count && b < inputs.count; b++) {
            const uint32_t input = inputs.data + b * inputs.stride;
            if (m_succeeded.sflag(input, inputs.type)) continue;
            const uint8_t command = vm_read8(buttons.data + b * buttons.stride);
            if (command == k_start_command) lit |= k_start_judged;
            else if (m_shown.sflag(input, inputs.type)) lit |= stick_bits(command);
        }
    }
    return lit;
}

uint32_t live(const std::atomic<uint64_t>& slot)
{
    const uint64_t key = slot.load(std::memory_order_relaxed);
    const uint32_t object = (uint32_t)(key >> 32);
    return key && vm_read32(object + k_object_class) == (uint32_t)key ? object : 0;
}

void remember(std::atomic<uint64_t>& slot, uint32_t object)
{
    if (object) slot.store((uint64_t)object << 32 | vm_read32(object + k_object_class), std::memory_order_relaxed);
}

int face_layout()
{
    const uint32_t save = live(g_save_param);
    if (!save) return 0;
    uint32_t sys_type = 0;
    const uint32_t system = m_system_param.at(save, vm_read32(save + k_object_class), &sys_type);
    const uint32_t key = system ? m_key_config.at(system, sys_type) : 0;
    const uint32_t type = key ? vm_read8(key) : 0;
    return type < k_key_config_types ? (int)type : 0;
}

uint64_t now_ms()
{
    return (uint64_t)std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count();
}

int ui_context()
{
    static std::atomic<uint64_t> cached{ 0 };
    const uint64_t now = now_ms();
    const uint64_t prev = cached.load(std::memory_order_relaxed);
    if (prev && now - (prev >> 8) < 8u) return (int)(prev & 0xFFu);

    int res = 0;
    const uint32_t scenes = live(g_scene_manager);
    if (scenes) {
        if (m_current_scene.obj(scenes)) res = PAD_CONTEXT_UI;
        else if (const uint32_t pause = m_pause_menu.obj(scenes); pause && m_movie_open.flag(pause)) res = PAD_CONTEXT_UI;
        else if (const uint32_t title = m_title_menu.obj(scenes); title && m_movie_open.flag(title) && m_enable_input.flag(title)) res = PAD_CONTEXT_UI;
        else if (const uint32_t common = m_common.obj(scenes); common && m_dialog_state.byte(common) != k_dialog_idle && m_dialog_type.byte(common) != k_dialog_passive) res = PAD_CONTEXT_UI;
        else if (const uint32_t prompt = live(g_prompt); prompt && m_movie_open.flag(prompt)) res = PAD_CONTEXT_UI;
        else if ((g_stick_lit.load(std::memory_order_relaxed) & k_start_judged) || waits_for_start(live(g_hud))) res = PAD_CONTEXT_START;
    }
    cached.store((now << 8) | (uint64_t)(res & 0xFF), std::memory_order_relaxed);
    return res;
}

uint32_t movie_player(ppu_context* ctx)
{
    uint64_t saved[5];
    std::copy_n(&ctx->gpr[3], std::size(saved), saved);
    const uint64_t link = ctx->lr;
    const uint32_t view = (uint32_t)ctx->gpr[4];
    ctx->gpr[3] = view;
    guest_call(ctx, vm_read32(vm_read32(view) + k_view_user_data));
    const uint32_t movie = (uint32_t)ctx->gpr[3];
    std::copy_n(saved, std::size(saved), &ctx->gpr[3]);
    ctx->lr = link;
    return movie ? vm_read32(movie + k_user_data_player) : 0;
}

std::string text_argument(const ppu_context* ctx, uint32_t i)
{
    std::string text;
    if (i >= (uint32_t)ctx->gpr[7]) return text;
    const uint32_t at = (uint32_t)ctx->gpr[6] + i * k_value_size, type = vm_read32(at + 4);
    if ((type & 0xF) != k_value_string) return text;
    uint32_t chars = vm_read32(at + 8);
    if (type & k_value_managed) chars = vm_read32(chars);
    for (; const char c = (char)vm_read8(chars); ++chars) text += c;
    return text;
}

std::string start_text(std::string text)
{
    if (const size_t at = text.find(k_start_word); pad_kbm_last() && at != std::string::npos)
        text.replace(at, sizeof k_start_word - 1, k_enter_word);
    return text;
}

struct SavedArgs {
    ppu_context* ctx;
    uint64_t gpr[8];
    double fpr[5];
    uint64_t lr;

    explicit SavedArgs(ppu_context* c) : ctx(c), lr(c->lr)
    {
        std::copy_n(&c->gpr[3], 8, gpr);
        std::copy_n(&c->fpr[1], 5, fpr);
    }

    ~SavedArgs()
    {
        std::copy_n(gpr, 8, &ctx->gpr[3]);
        std::copy_n(fpr, 5, &ctx->fpr[1]);
        ctx->lr = lr;
    }
};

void refresh_gfx_viewports(ppu_context* ctx)
{
    const uint32_t engine = vm_read32(k_gfx_engine);
    if (!engine) return;
    const uint32_t data = vm_read32(engine + 0x14u);
    const uint32_t count = vm_read32(engine + 0x18u);
    if (!data || !count || count > 64u) return;
    const SavedArgs saved(ctx);
    const GuestFrame frame(ctx, 0xC0u);
    const uint32_t vp = frame.base + 0x70u;
    for (uint32_t i = 0; i < count; i++) {
        const uint32_t movie = vm_read32(data + i * 4u);
        const uint32_t view = movie ? vm_read32(movie + 0x34u) : 0u;
        const uint32_t vtbl = view ? vm_read32(view) : 0u;
        if (!vtbl) continue;
        ctx->gpr[3] = view;
        ctx->gpr[4] = vp;
        guest_call(ctx, vm_read32(vtbl + k_gfx_get_viewport));
        ctx->gpr[3] = view;
        ctx->gpr[4] = vp;
        guest_call(ctx, vm_read32(vtbl + k_gfx_set_viewport));
    }
}

void refresh_gfx_viewports_if_dirty(ppu_context* ctx)
{
    if (__builtin_expect(g_gfx_aspect_dirty.exchange(false, std::memory_order_acq_rel), 0))
        refresh_gfx_viewports(ctx);
}

void set_gcm_viewport_scale(ppu_context* ctx, float scale_x, float scale_y)
{
    const uint32_t gcm = vm_read32(k_gcm_ctx_ptr);
    if (!gcm) return;
    const SavedArgs saved(ctx);
    const GuestFrame frame(ctx, 0xB0u);
    const uint32_t sc = frame.base + 0x80u;
    const uint32_t of = frame.base + 0x90u;
    vm_write_f32(sc + 0x00u, scale_x);
    vm_write_f32(sc + 0x04u, scale_y);
    vm_write_f32(sc + 0x08u, 1.f);
    vm_write_f32(sc + 0x0Cu, 0.f);
    vm_write_f32(of + 0x00u, 640.f);
    vm_write_f32(of + 0x04u, 360.f);
    vm_write_f32(of + 0x08u, 0.f);
    vm_write_f32(of + 0x0Cu, 0.f);
    vm_write64(frame.base + 0x70u, of);
    ctx->gpr[3] = gcm;
    ctx->gpr[4] = 0;
    ctx->gpr[5] = 0;
    ctx->gpr[6] = 1280;
    ctx->gpr[7] = 720;
    ctx->gpr[10] = sc;
    ctx->fpr[1] = 0.0;
    ctx->fpr[2] = 1.0;
    run(func_00CF1D34, ctx);
}

bool external_call(ppu_context* ctx)
{
    char name[24] = {};
    const uint32_t at = (uint32_t)ctx->gpr[5];
    for (uint32_t i = 0; i + 1 < sizeof name && (name[i] = (char)vm_read8(at + i)); i++) {}
    if (std::strncmp(name, k_prefix, sizeof k_prefix - 1)) return false;
    const char* op = name + sizeof k_prefix - 1;
    const double first = argument(ctx, 0);
    const uint32_t row = (uint32_t)first % k_all_rows;
    const Page& page = k_pages[(uint32_t)first % std::size(k_pages)];
    if (!std::strcmp(op, "Rows")) reply_number(ctx, page.end - page.first);
    else if (!std::strcmp(op, "First")) reply_number(ctx, page.first);
    else if (!std::strcmp(op, "Page")) reply(ctx, 0, page.title);
    else if (!std::strcmp(op, "PageHelp")) reply(ctx, 0, page.help);
    else if (!std::strcmp(op, "Title")) reply(ctx, 0, title(row));
    else if (!std::strcmp(op, "Help")) reply(ctx, 0, help(row).c_str());
    else if (!std::strcmp(op, "Count")) reply_number(ctx, count(row));
    else if (!std::strcmp(op, "Label")) reply(ctx, 0, label(row, (uint32_t)argument(ctx, 1)).c_str());
    else if (!std::strncmp(op, "Get", 3)) reply_number(ctx, current(std::strtoul(op + 3, nullptr, 10) % k_all_rows));
    else if (!std::strncmp(op, "Set", 3)) {
        set(std::strtoul(op + 3, nullptr, 10), (uint32_t)first);
        refresh_gfx_viewports_if_dirty(ctx);
    } else if (!std::strcmp(op, "Default")) {
        reset(page);
        refresh_gfx_viewports_if_dirty(ctx);
    } else if (!std::strcmp(op, "Decide")) reply_number(ctx, decide(row));
    else if (!std::strcmp(op, "Capture")) reply_number(ctx, capture(first != 0));
    else if (!std::strcmp(op, "Prompt")) first ? remember(g_prompt, movie_player(ctx)) : g_prompt.store(0, std::memory_order_relaxed);
    else if (!std::strcmp(op, "StartText")) reply(ctx, 0, start_text(text_argument(ctx, 0)).c_str());
    else if (!std::strcmp(op, "Diagram")) g_controller_screen.store(first != 0, std::memory_order_relaxed);
    else if (!std::strcmp(op, "Letterbox")) reply_number(ctx, g_letterbox.load(std::memory_order_relaxed));
    else if (!std::strcmp(op, "Aspect")) reply_number(ctx, g_aspect.load(std::memory_order_relaxed));
    else if (!std::strcmp(op, "Quit")) ps3_process_exit(0);
    return true;
}

uint64_t fnv1a(const uint8_t* p, uint32_t n)
{
    uint64_t h = 0xCBF29CE484222325ull;
    for (uint32_t i = 0; i < n; i++) h = (h ^ p[i]) * 0x100000001B3ull;
    return h;
}

uint32_t le32(const uint8_t* p) { return p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24; }

uint32_t first_frame(const uint8_t* swf)
{
    uint32_t at = 8u + (5u + 4u * (swf[8] >> 3) + 7u) / 8u + 4u;
    for (;;) {
        const uint32_t head = swf[at] | swf[at + 1] << 8;
        const bool long_form = (head & 0x3F) == 0x3F;
        if (head >> 6 == 1) return at;
        at += (long_form ? 6u + le32(swf + at + 2) : 2u + (head & 0x3F));
    }
}

struct Menu {
    uint32_t size;
    uint64_t hash;
    std::span<const uint8_t> tags;
    uint32_t patched = 0;
    uint32_t patched_size = 0;
};

Menu g_menus[] = {
    { 150929, 0x79296EE1A4592172ull, k_title_menu_tags },
    { 137803, 0xA9057316A0914E31ull, k_pause_menu_tags },
    { 84243, 0x5577A21354B4EAFFull, k_start_menu_tags },
    { 45352, 0xC58DF766DDD3BC80ull, k_logo_menu_tags },
    { 30905, 0x6EDFF88E0597725Cull, k_wide_cover_tags },
    { 29122, 0x3061C63AEE2F9405ull, k_wide_cover_tags },
    { 51014, 0x8722369DB976359Cull, k_cinema_cover_tags },
    { 152942, 0xFEA232BDB048DB28ull, k_huds_cover_tags },
    { 11478, 0xCD5D2682D7F8597Aull, k_dying_cover_tags },
    { 40610, 0x6FB349C69C741270ull, k_synchronic_cover_tags },
    { 31708, 0x63576831D3868097ull, k_advertise_cover_tags },
    { 149418, 0x516294C249D30D44ull, k_gameover_cover_tags },
    { 164572, 0xAA40ED1D1867183Full, k_chapter_cover_tags },
    { 273475, 0xAD60C4AEFF0BEB19ull, k_collection_cover_tags },
    { 121101, 0xE730A261EFBA7521ull, k_interval_cover_tags },
    { 170358, 0xA03BD6264ED9B167ull, k_result_cover_tags },
    { 60334, 0x65BE596A27F57E71ull, k_lastcheck_cover_tags },
    { 60533, 0xB9AB6D384A71FEADull, k_loading_cover_tags },
    { 36866, 0xF229E491E64B0787ull, k_eyecatch_cover_tags },
    { 13046, 0x8FD82834452577B3ull, k_partend_cover_tags },
    { 23807, 0x6C697E0B8B6600A9ull, k_titleattack_cover_tags },
    { 45430, 0xD9E3D761FB7C6FD4ull, k_tbc_cover_tags },
    { 52499, 0xC332D85C8E2758CDull, k_endcredit_cover_tags },
};
std::mutex g_menu_lock;

void build_menu(ppu_context* ctx, const uint8_t* swf, Menu& menu)
{
    const uint32_t split = first_frame(swf);
    std::vector<uint8_t> out(swf, swf + split);
    out.insert(out.end(), menu.tags.begin(), menu.tags.end());
    out.insert(out.end(), swf + split, swf + menu.size);
    const uint32_t size = (uint32_t)out.size();
    for (int i = 0; i < 4; i++) out[4 + i] = (uint8_t)(size >> 8 * i);
    ctx->gpr[3] = size;
    ctx->gpr[4] = 16;
    run(func_0002AED0, ctx);
    ppu_store_block((uint32_t)ctx->gpr[3], out.data(), size);
    menu.patched_size = size;
    menu.patched = (uint32_t)ctx->gpr[3];
}

constexpr float k_stage_cx = 640.f, k_stage_cy = 360.f;
constexpr uint8_t k_ex_float_const = 0x1E;

struct Spread {
    float x, y;
    bool unit() const { return x == 1.f && y == 1.f; }
};

Spread stage_spread()
{
    const float a = g_aspect.load(std::memory_order_relaxed);
    return { std::max(a, 1.f), std::max(1.f / a, 1.f) };
}

Member m_aim_cursor{ "AimShotCurosorPos" }, m_player_camera{ "PlayerCamera" }, m_camera_cache{ "CameraCache" }, m_pov{ "POV" },
    m_fov{ "FOV" }, m_viewport_size{ "ViewportSize" }, m_viewport_real{ "ViewportSizeReal" };

struct Swap {
    uint32_t at = 0;
    uint32_t bits[2]{};
    uint32_t words = 0;

    bool put(uint32_t where, const float* values, uint32_t n)
    {
        if (!where) return false;
        at = where;
        words = n;
        for (uint32_t i = 0; i < n; i++) {
            bits[i] = vm_read32(at + 4u * i);
            vm_write_f32(at + 4u * i, values[i]);
        }
        return true;
    }

    void restore()
    {
        for (uint32_t i = 0; i < words && at; i++) vm_write32(at + 4u * i, bits[i]);
        at = 0;
    }
};
Swap g_aim_swap, g_fov_swap;

struct PromptBounds {
    uint32_t x = 0, y = 0;
    float aspect = 0.f;
} g_prompt_bounds;

float float_literal(uint32_t at)
{
    if (vm_read8(at) != k_ex_float_const) return NAN;
    uint32_t bits = 0;
    for (uint32_t i = 1; i <= 4u; i++) bits = bits << 8 | vm_read8(at + i);
    return from_bits(bits);
}

void set_float_literal(uint32_t at, float value)
{
    const uint32_t bits = to_bits(value);
    const uint8_t be[4] = { (uint8_t)(bits >> 24), (uint8_t)(bits >> 16), (uint8_t)(bits >> 8), (uint8_t)bits };
    ppu_store_block(at + 1u, be, 4);
}

uint32_t find_edge_clamp(uint32_t code, uint32_t size, float extent)
{
    uint32_t found = 0;
    for (uint32_t i = 0; i + 16u <= size; i++)
        if (float_literal(code + i) == 32.f && float_literal(code + i + 6u) == extent && float_literal(code + i + 11u) == 32.f) {
            if (found) return 0;
            found = code + i;
        }
    return found;
}

void bind_prompt_bounds(uint32_t function)
{
    const uint32_t code = vm_read32(function + 0x4C), size = vm_read32(function + 0x50);
    g_prompt_bounds = { find_edge_clamp(code, size, 1280.f), find_edge_clamp(code, size, 720.f), 0.f };
}

void refresh_prompt_bounds()
{
    const float aspect = g_aspect.load(std::memory_order_relaxed);
    if (g_prompt_bounds.aspect == aspect) return;
    g_prompt_bounds.aspect = aspect;
    const Spread s = stage_spread();
    const float bx = k_stage_cx * (s.x - 1.f), by = k_stage_cy * (s.y - 1.f);
    if (const uint32_t at = g_prompt_bounds.x) {
        set_float_literal(at, 32.f - bx);
        set_float_literal(at + 6u, 1280.f + bx);
    }
    if (const uint32_t at = g_prompt_bounds.y) {
        set_float_literal(at, 32.f - by);
        set_float_literal(at + 6u, 720.f + by);
    }
}

void hud_from_canvas(uint32_t pos)
{
    refresh_prompt_bounds();
    const Spread s = stage_spread();
    if (s.unit()) return;
    vm_write_f32(pos, k_stage_cx + (vm_read_f32(pos) - k_stage_cx) * s.x);
    vm_write_f32(pos + 4u, k_stage_cy + (vm_read_f32(pos + 4u) - k_stage_cy) * s.y);
}

bool aim_cursor_to_canvas(uint32_t controller)
{
    const Spread s = stage_spread();
    if (s.unit()) return false;
    const uint32_t at = m_aim_cursor.at(controller, vm_read32(controller + k_object_class));
    if (!at) return false;
    const float canvas[2] = { k_stage_cx + (vm_read_f32(at) - k_stage_cx) / s.x, k_stage_cy + (vm_read_f32(at + 4u) - k_stage_cy) / s.y };
    return g_aim_swap.put(at, canvas, 2);
}

Member m_clamped_screen{ "lNewCurLoc_Screen" };
std::atomic<uint32_t> g_aim_ctrl_fn{ 0 }, g_aim_revise_fn{ 0 };

struct ExactScreen {
    float x = 0.f, y = 0.f;
    bool valid = false;
} g_exact_screen;

bool hold_exact_screen(uint32_t self, uint32_t stack)
{
    const uint32_t node = vm_read32(stack + k_frame_node);
    uint32_t at = 0;
    if (node && node == g_aim_ctrl_fn.load(std::memory_order_relaxed)) at = m_clamped_screen.at(vm_read32(stack + k_frame_locals), node);
    else if (node && node == g_aim_revise_fn.load(std::memory_order_relaxed)) at = m_aim_cursor.at(self, vm_read32(self + k_object_class));
    if (!at) return false;
    g_exact_screen = { vm_read_f32(at), vm_read_f32(at + 4u), true };
    return true;
}

bool widen_lock_on_fov(uint32_t controller)
{
    const Spread s = stage_spread();
    if (s.x == 1.f) return false;
    const uint32_t camera = m_player_camera.obj(controller);
    if (!camera) return false;
    uint32_t cache_struct = 0, pov_struct = 0;
    const uint32_t cache = m_camera_cache.at(camera, vm_read32(camera + k_object_class), &cache_struct);
    const uint32_t pov = cache ? m_pov.at(cache, cache_struct, &pov_struct) : 0;
    const uint32_t fov = pov ? m_fov.at(pov, pov_struct) : 0;
    if (!fov) return false;
    constexpr float k_deg = 3.14159265f / 180.f;
    const float wide = 2.f * std::atan(std::tan(vm_read_f32(fov) * 0.5f * k_deg) * s.x) / k_deg;
    return g_fov_swap.put(fov, &wide, 1);
}

void fit_movie_area(uint32_t hud)
{
    const uint32_t cls = vm_read32(hud + k_object_class);
    const uint32_t size = m_viewport_size.at(hud, cls), real = m_viewport_real.at(hud, cls);
    if (!size || !real) return;
    const Spread s = stage_spread();
    vm_write_f32(real, vm_read_f32(size) / s.x);
    vm_write_f32(real + 4u, vm_read_f32(size + 4u) / s.y);
}

}

hook_table<6> g_pc_options_hooks;

void pc_options_load(const std::filesystem::path& dir)
{
    std::lock_guard<std::mutex> hold(g_settings_lock);
    g_settings_path = dir / "asura_settings.ini";
    load();
    sync(row_language);
}

void pc_options_boot()
{
    std::lock_guard<std::mutex> hold(g_settings_lock);
    rsx_vk_on_display_toggle(display_toggled);
    rsx_vk_on_display_modes(display_modes_changed);
    rsx_vk_on_window_resize(window_resized);
    pad_set_menu_probe(ui_context);
    pad_set_layout_probe(face_layout);
    pad_set_mouse_route_probe(mouse_route);
    for (uint32_t r = 0; r < k_rows; r++) sync(r);
}

void pc_options_link(uint32_t function, const std::string& path)
{
    if (path == "BCGame.BCGFxMovieButton.Draw") return bind_prompt_bounds(function);
    if (path == "BCGame.BCPlayerController.BCPlayerCombat.AimShotAimingCtrl") return g_aim_ctrl_fn.store(function, std::memory_order_relaxed);
    if (path == "BCGame.BCPlayerController.BCPlayerCombat.GetAimShotVelocityRevise") g_aim_revise_fn.store(function, std::memory_order_relaxed);
    for (const auto& [name, id] : k_hooks)
        if (path == name) return g_pc_options_hooks.link(function, id);
}

uint32_t pc_options_call_hook(uint32_t hook, uint32_t self, uint32_t stack)
{
    if (hook == hook_deproject) return hold_exact_screen(self, stack) ? hook : 0;
    if (hook == hook_judge_update || hook == hook_judge_destroyed) {
        g_stick_lit.store(hook == hook_judge_update ? stick_lit(self) : 0, std::memory_order_relaxed);
        return 0;
    }
    if (hook == hook_aim_revise) return aim_cursor_to_canvas(self) ? hook : 0;
    if (hook == hook_lock_remove) return widen_lock_on_fov(self) ? hook : 0;
    if (hook == hook_movie_fix) {
        fit_movie_area(self);
        return 0;
    }
    if (hook == hook_scene_manager && m_player_owner.obj(self)) remember(g_hud, self);
    if (hook != hook_stick_rotation) return hook;
    const uint8_t command = m_command.byte(self);
    if (m_judging.flag(self) && command >= k_left_rotation_first && command <= k_left_rotation_last) {
        note_stick_rotation();
        g_spin_cmd.store(command, std::memory_order_relaxed);
        g_spin_ms.store(now_ms(), std::memory_order_relaxed);
    }
    return 0;
}

void pc_options_returned(uint32_t hook, uint32_t result)
{
    if (hook == hook_deproject) {
        g_exact_screen.valid = false;
        return;
    }
    if (hook == hook_aim_revise) return g_aim_swap.restore();
    if (hook == hook_lock_remove) return g_fov_swap.restore();
    if (!result) return;
    if (hook == hook_hud_project) return hud_from_canvas(result);
    remember(hook == hook_save_param ? g_save_param : g_scene_manager, vm_read32(result));
}

void pc_options_movie(uint32_t name)
{
    std::string id;
    for (uint32_t i = 0; i < 64u; i++) {
        const uint16_t c = vm_read16(name + 2 * i);
        if (!c) break;
        id += (char)(c >= 'a' && c <= 'z' ? c - 32 : c);
    }
    const bool boxed = std::any_of(std::begin(k_letterboxed_movies), std::end(k_letterboxed_movies),
                                   [&](const char* prefix) { return id.starts_with(prefix); });
    g_movie_rows.store(boxed ? k_movie_picture_rows : 720u, std::memory_order_relaxed);
}

bool pc_options_controller_screen()
{
    return g_controller_screen.load(std::memory_order_relaxed) && ui_context();
}

uint32_t pc_options_stick_lit()
{
    uint32_t lit = g_stick_lit.load(std::memory_order_relaxed) & ~k_start_judged;
    uint64_t spin_ms = g_spin_ms.load(std::memory_order_relaxed);
    if (spin_ms) {
        const uint64_t now = now_ms();
        if (now - spin_ms < 150u) {
            constexpr uint32_t k_cw[4]  = { 1u, 8u, 4u, 2u };
            constexpr uint32_t k_ccw[4] = { 1u, 2u, 4u, 8u };
            const uint32_t phase = (uint32_t)((now / 140u) & 3u);
            const uint8_t cmd = g_spin_cmd.load(std::memory_order_relaxed);
            lit = (lit & ~0xFu) | ((cmd & 1u) ? k_ccw[phase] : k_cw[phase]);
        } else {
            g_spin_ms.compare_exchange_strong(spin_ms, 0, std::memory_order_relaxed);
        }
    }
    return lit;
}

void pc_options_mouse_scale(float* yaw, float* pitch)
{
    *yaw = g_mouse_units.load(std::memory_order_relaxed);
    *pitch = g_invert_mouse.load(std::memory_order_relaxed) ? -*yaw : *yaw;
}

void func_001F43B4(ppu_context* ctx)
{
    const uint32_t tex = (uint32_t)ctx->gpr[4];
    run(func_001F43B4_lifted, ctx);
    const int32_t bias = (int32_t)ctx->gpr[3];
    if (bias < 0 || !is_texture2d(tex)) return;
    const uint32_t mips_data = vm_read32(tex + k_tex_mips);
    const int32_t mips_num = (int32_t)vm_read32(tex + k_tex_mips + 4u);
    if (!mips_data || mips_num <= 1 || bias >= mips_num) return;
    int32_t valid = bias;
    while (valid < mips_num && !mip_has_data(vm_read32(mips_data + (uint32_t)valid * 4u)))
        valid++;
    if (valid < mips_num && valid != bias)
        ctx->gpr[3] = (uint64_t)(int64_t)valid;
}

extern void func_00873378_lifted(ppu_context* ctx);

void func_00873378(ppu_context* ctx)
{
    run(func_00873378_lifted, ctx);
    vm_write32(k_rhi_max_shadow_x, k_shadow_res);
    vm_write32(k_rhi_max_shadow_y, k_shadow_res);
    vm_write32(k_rhi_max_dom_shadow, k_shadow_res);
}

void func_001F8100(ppu_context* ctx)
{
    run(func_001F8100_lifted, ctx);
    std::lock_guard<std::mutex> hold(g_settings_lock);
    g_settings_parsed = true;
    vm_write32(k_use_vsync, g_applied[row_frame_rate] == 30u);
    for (uint32_t g = 0; g < k_sys_tex_lod_count; g++) {
        const uint32_t bias_ea = k_sys_tex_lod_base + g * k_sys_tex_lod_stride + 8u;
        if ((int32_t)vm_read32(bias_ea) > 0) vm_write32(bias_ea, 0u);
    }
    vm_write32(k_sys_shadow_filter_quality_bias, 1u);
    vm_write32(k_sys_min_shadow_res, 128u);
    vm_write32(k_sys_min_preshadow_res, 32u);
    vm_write32(k_sys_max_shadow_res, k_shadow_res);
    vm_write32(k_sys_max_dom_shadow_res, k_shadow_res);
    vm_write32(k_sys_shadow_texels_per_pixel, to_bits(8.0f));
    vm_write32(k_sys_preshadow_res_factor, to_bits(1.0f));
    vm_write32(k_sys_shadow_filter_radius, to_bits(2.0f));
    vm_write32(k_sys_shadow_depth_bias, to_bits(0.012f));
    vm_write32(k_sys_shadow_fade_res, 256u);
    vm_write32(k_sys_preshadow_fade_res, 64u);
}

void func_014749B8(ppu_context* ctx)
{
    if (!external_call(ctx)) run(func_014749B8_lifted, ctx);
}

void func_01472450(ppu_context* ctx)
{
    run(func_01472450_lifted, ctx);
    const uint32_t file = (uint32_t)ctx->gpr[3];
    if (!file || vm_read32(file) != k_memory_file_vtable || vm_read32(file + 0xC) < 8) return;
    const uint32_t size = vm_read32(file + 0xC);
    const uint32_t swf_ea = vm_read32(file + 8);
    if (!swf_ea) return;
    const uint8_t* swf = vm_base + swf_ea;
    for (Menu& menu : g_menus) {
        if (size < menu.size || le32(swf + 4) != menu.size || fnv1a(swf, menu.size) != menu.hash) continue;
        uint32_t patched = 0, patched_size = 0;
        {
            const std::lock_guard<std::mutex> hold(g_menu_lock);
            if (!menu.patched) build_menu(ctx, swf, menu);
            patched = menu.patched;
            patched_size = menu.patched_size;
        }
        vm_write32(file + 8, patched);
        vm_write32(file + 0xC, patched_size);
        ctx->gpr[3] = file;
        return;
    }
}

extern void func_010ED3A0_lifted(ppu_context* ctx);
extern void func_001333A0_lifted(ppu_context* ctx);
extern void func_00133BD0_lifted(ppu_context* ctx);
namespace {

struct captured_view {
    uint32_t mode = RSX_VK_UPSCALE_OFF;
    uint32_t render_w = 1280u;
    uint32_t render_h = 720u;
    float view[16]{};
    float curr_vp[16]{};
    float inv_curr_vp[16]{};
    float fwd[3]{};
    float pos[3]{};
    float jx = 0.f;
    float jy = 0.f;
    float near_clip = 10.f;
    float far_clip = 100000.f;
    float fov_y = 1.04719755f;
};

struct upscale_state {
    std::mutex lock;
    bool has_prev = false;
    bool vel_valid = false;
    uint32_t frame_index = 0;
    uint32_t prev_mode = RSX_VK_UPSCALE_OFF;
    float prev_vp[16]{};
    float prev_fwd[3]{};
    float prev_pos[3]{};
    float prev_fov = 1.04719755f;
    float prev_jx = 0.f;
    float prev_jy = 0.f;
    float vel_coeff_x = 0.f;
    float vel_coeff_y = 0.f;
    std::deque<captured_view> queue;
    captured_view last;
    std::chrono::steady_clock::time_point last_time{};
    bool early_sent = false;
    rsx_vk_upscale_frame early_frame{};
} g_up;

void flush_guest_gcm()
{
    const uint32_t gcm = vm_read32(k_gcm_ctx_ptr);
    if (!gcm) return;
    const uint32_t cur = vm_read32(gcm + 8u);
    const uint32_t io = rsx_ea_to_io(cur);
    if (io != 0xFFFFFFFFu) {
        vm_write32(RSX_PUT_EA, io);
        rsx_core_doorbell();
    }
}

void clear_filter_target(ppu_context* ctx, uint32_t target)
{
    const SavedArgs saved(ctx);
    const GuestFrame frame(ctx, 0x90u);
    const uint32_t black = frame.base + 0x70u;
    for (uint32_t i = 0; i < 4u; i++) vm_write32(black + i * 4u, 0u);
    for (int half = 0; half < 2; half++) {
        ctx->gpr[3] = k_scene_render_targets;
        ctx->gpr[4] = target;
        run(func_00689108, ctx);
        ctx->gpr[3] = 1u;
        ctx->gpr[4] = black;
        ctx->gpr[5] = 0u;
        ctx->fpr[1] = 1.0;
        ctx->gpr[7] = 0u;
        ctx->gpr[8] = 0u;
        run(func_00875D68, ctx);
        ctx->gpr[3] = k_scene_render_targets;
        ctx->gpr[4] = target;
        run(func_006891B8, ctx);
    }
}

}

void func_001333A0(ppu_context* ctx)
{
    clear_filter_target(ctx, (uint32_t)ctx->gpr[6]);
    run(func_001333A0_lifted, ctx);
}

void func_00133BD0(ppu_context* ctx)
{
    clear_filter_target(ctx, 1u);
    clear_filter_target(ctx, 2u);
    run(func_00133BD0_lifted, ctx);
}

void func_00214910(ppu_context* ctx)
{
    run(func_00214910_lifted, ctx);
    const uint32_t proxy = (uint32_t)ctx->gpr[3];
    if (!proxy) return;
    if (!g_depth_of_field.load(std::memory_order_relaxed))
        for (const uint32_t field : k_proxy_blur) vm_write32(proxy + field, 0);
    if (!g_bloom.load(std::memory_order_relaxed)) vm_write32(proxy + k_proxy_bloom_scale, 0);
}

void func_010ED3A0(ppu_context* ctx)
{
    const uint32_t proxy = (uint32_t)ctx->gpr[3];
    const bool suppress_mb = proxy && !g_motion_blur.load(std::memory_order_relaxed);
    uint32_t orig_mb = 0;
    if (suppress_mb) {
        orig_mb = vm_read32(proxy + k_proxy_motion_blur);
        vm_write32(proxy + k_proxy_motion_blur, 0);
    }
    run(func_010ED3A0_lifted, ctx);
    if (suppress_mb) vm_write32(proxy + k_proxy_motion_blur, orig_mb);
}

bool read_main_view(uint32_t sr, float cur_view[16], bool& prev_transforms_reset);
void submit_upscale(const float cur_view[16], bool prev_transforms_reset, bool early);

void func_006AC518(ppu_context* ctx)
{
    const bool mb = g_motion_blur.load(std::memory_order_relaxed);
    const uint32_t up = (uint32_t)rsx_vk_upscaler_active();
    if (!mb && up == RSX_VK_UPSCALE_OFF) return;
    if (up == RSX_VK_UPSCALE_OFF) {
        run(func_006AC518_lifted, ctx);
        return;
    }
    const uint32_t dpg = (uint32_t)ctx->gpr[4];
    const uint32_t sr = (uint32_t)ctx->gpr[3];
    const uint32_t views = sr ? vm_read32(sr + 0x58u) : 0u;
    const uint32_t count = sr ? std::min(vm_read32(sr + 0x5Cu), 4u) : 0u;
    struct saved_vel { uint32_t view, fam, vs, mv, ts; } saved[4]{};
    uint32_t nsaved = 0;
    float aspect = 9.f / 16.f;
    float cur_view[16]{};
    bool prev_transforms_reset = false;
    const bool main_view = dpg == 1u && read_main_view(sr, cur_view, prev_transforms_reset);
    if (dpg == 1u) {
        for (uint32_t i = 0; i < count && views; ++i) {
            const uint32_t v = views + i * 0x10A0u;
            if ((vm_read32(v + 0xF38u) & 0x40000000u) == 0u) continue;
            const uint32_t fam = vm_read32(v + 0x04u);
            if (!fam) continue;
            const float sx = vm_read_f32(v + 0x38u), sy = vm_read_f32(v + 0x3Cu);
            if (sx < 1024.f || sy < 576.f) continue;
            if (!nsaved) aspect = sy / sx;
            saved[nsaved++] = { v, fam, vm_read32(v + 0x100Cu), vm_read32(v + 0x1010u), vm_read32(fam + 0x238u) };
            vm_write_f32(v + 0x100Cu, 1.f);
            vm_write_f32(v + 0x1010u, 8.f);
            vm_write_f32(fam + 0x238u, 1.f);
        }
    }
    run(func_006AC518_lifted, ctx);
    for (uint32_t i = 0; i < nsaved; ++i) {
        vm_write32(saved[i].view + 0x100Cu, saved[i].vs);
        vm_write32(saved[i].view + 0x1010u, saved[i].mv);
        vm_write32(saved[i].fam + 0x238u, saved[i].ts);
    }
    if (!nsaved) return;
    flush_guest_gcm();
    rsx_vk_upscale_capture_velocity(mb ? 1 : 0);
    {
        const float cx = -2.f * (8.f * 0.0125f);
        std::lock_guard<std::mutex> hold(g_up.lock);
        g_up.vel_coeff_x = cx;
        g_up.vel_coeff_y = cx / aspect;
        g_up.vel_valid = true;
    }
    if (mb) run(func_006AC518_lifted, ctx);
    if (main_view) submit_upscale(cur_view, prev_transforms_reset, true);
}
extern void func_00661DA8_lifted(ppu_context* ctx);
extern void func_00662E70_lifted(ppu_context* ctx);
extern void func_006784C4_lifted(ppu_context* ctx);

namespace {

void mat4_mul_f64(const float a[16], const float b[16], float out[16])
{
    for (int r = 0; r < 4; ++r) {
        for (int c = 0; c < 4; ++c) {
            double s = 0.0;
            for (int k = 0; k < 4; ++k)
                s += (double)a[r * 4 + k] * (double)b[k * 4 + c];
            out[r * 4 + c] = (float)s;
        }
    }
}

bool mat4_invert_f64(const float in[16], float out[16])
{
    double m[4][8]{};
    for (int r = 0; r < 4; ++r) {
        for (int c = 0; c < 4; ++c) {
            m[r][c] = (double)in[r * 4 + c];
            m[r][c + 4] = (r == c) ? 1.0 : 0.0;
        }
    }
    for (int i = 0; i < 4; ++i) {
        int piv = i;
        double best = std::fabs(m[i][i]);
        for (int r = i + 1; r < 4; ++r) {
            const double v = std::fabs(m[r][i]);
            if (v > best) {
                best = v;
                piv = r;
            }
        }
        if (best < 1e-18) return false;
        if (piv != i) {
            for (int c = 0; c < 8; ++c) std::swap(m[i][c], m[piv][c]);
        }
        const double inv = 1.0 / m[i][i];
        for (int c = 0; c < 8; ++c) m[i][c] *= inv;
        for (int r = 0; r < 4; ++r) {
            if (r == i) continue;
            const double f = m[r][i];
            for (int c = 0; c < 8; ++c) m[r][c] -= f * m[i][c];
        }
    }
    for (int r = 0; r < 4; ++r)
        for (int c = 0; c < 4; ++c)
            out[r * 4 + c] = (float)m[r][c + 4];
    return true;
}

}

namespace {

struct ViewJitter {
    uint32_t view = 0;
    float dx = 0.f, dy = 0.f;
};
std::mutex g_view_jitter_lock;
std::array<ViewJitter, 8> g_view_jitter{};
uint32_t g_view_jitter_next = 0;
thread_local uint32_t t_temporary_views = 0;

void note_view_jitter(uint32_t view, float dx, float dy)
{
    std::lock_guard<std::mutex> hold(g_view_jitter_lock);
    for (ViewJitter& j : g_view_jitter)
        if (j.view == view) {
            j.dx = dx;
            j.dy = dy;
            return;
        }
    g_view_jitter[g_view_jitter_next++ % g_view_jitter.size()] = { view, dx, dy };
}

ViewJitter view_jitter(uint32_t view)
{
    std::lock_guard<std::mutex> hold(g_view_jitter_lock);
    for (const ViewJitter& j : g_view_jitter)
        if (view && j.view == view) return j;
    return {};
}

void build_temporary_view(ppu_context* ctx, void (*lifted)(ppu_context*))
{
    ++t_temporary_views;
    run(lifted, ctx);
    --t_temporary_views;
}

}

static void widen_scene_view(ppu_context* ctx, void (*lifted)(ppu_context*))
{
    refresh_gfx_viewports_if_dirty(ctx);
    const uint32_t scene_view = (uint32_t)ctx->gpr[3];
    const float aspect = g_aspect.load(std::memory_order_relaxed);
    const uint32_t up_mode = (uint32_t)rsx_vk_upscaler_active();
    uint32_t proj_ea = 0, orig_m00 = 0, orig_m11 = 0, orig_m20 = 0, orig_m21 = 0;
    bool patched = false, jittered = false;
    float jitter_dx = 0.f, jitter_dy = 0.f;
    const float sx = (float)ctx->fpr[3], sy = (float)ctx->fpr[4];
    const bool wide_view = sx >= 16.f && sy >= 9.f && sx * 10.f >= sy * 15.f;
    if (wide_view && (aspect != 1.f || up_mode != RSX_VK_UPSCALE_OFF)) {
        proj_ea = vm_read32((uint32_t)ctx->gpr[1] + 0xACu);
        if (proj_ea && vm_read_f32(proj_ea + 0x2Cu) != 0.f && vm_read_f32(proj_ea + 0x3Cu) == 0.f) {
            if (aspect != 1.f) {
                orig_m00 = vm_read32(proj_ea);
                orig_m11 = vm_read32(proj_ea + 0x14u);
                vm_write_f32(proj_ea, from_bits(orig_m00) / std::max(aspect, 1.f));
                vm_write_f32(proj_ea + 0x14u, from_bits(orig_m11) / std::max(1.f / aspect, 1.f));
                patched = true;
            }
            if (up_mode != RSX_VK_UPSCALE_OFF && !t_temporary_views && sx >= 1024.f && sy >= 576.f &&
                std::fabs(vm_read_f32(proj_ea + 0x20u)) < 1e-6f && std::fabs(vm_read_f32(proj_ea + 0x24u)) < 1e-6f) {
                const uint32_t view_ea = vm_read32((uint32_t)ctx->gpr[1] + 0xA4u);
                if (view_ea) {
                    float view[16], proj[16], vp[16], inv_vp[16];
                    for (uint32_t i = 0; i < 16u; ++i) {
                        view[i] = vm_read_f32(view_ea + i * 4u);
                        proj[i] = vm_read_f32(proj_ea + i * 4u);
                    }
                    mat4_mul_f64(view, proj, vp);
                    if (mat4_invert_f64(vp, inv_vp)) {
                        const uint32_t dw = g_eff_w.load(std::memory_order_relaxed);
                        const uint32_t dh = g_eff_h.load(std::memory_order_relaxed);
                        uint32_t rw = dw, rh = dh;
                        rsx_vk_upscale_render_size(dw, dh, (int)up_mode, &rw, &rh);
                        if (rw && rh) {
                            float jx = 0.f, jy = 0.f;
                            {
                                std::lock_guard<std::mutex> hold(g_up.lock);
                                if (rsx_vk_upscale_next()) rsx_vk_upscale_jitter((int)up_mode, rw, dw, g_up.frame_index++, &jx, &jy);
                                captured_view cv{};
                                cv.mode = up_mode;
                                cv.render_w = rw;
                                cv.render_h = rh;
                                std::memcpy(cv.view, view, sizeof view);
                                std::memcpy(cv.curr_vp, vp, sizeof vp);
                                std::memcpy(cv.inv_curr_vp, inv_vp, sizeof inv_vp);
                                cv.fwd[0] = view[2];
                                cv.fwd[1] = view[6];
                                cv.fwd[2] = view[10];
                                cv.pos[0] = -(view[12] * view[0] + view[13] * view[1] + view[14] * view[2]);
                                cv.pos[1] = -(view[12] * view[4] + view[13] * view[5] + view[14] * view[6]);
                                cv.pos[2] = -(view[12] * view[8] + view[13] * view[9] + view[14] * view[10]);
                                cv.jx = jx;
                                cv.jy = jy;
                                const float m22 = proj[10], m32 = proj[14], m11 = proj[5];
                                cv.near_clip = std::fabs(m22) > 1e-6f ? std::max(0.01f, -m32 / m22) : 10.f;
                                cv.far_clip = (m22 > 1.000001f)
                                    ? std::max(cv.near_clip + 1.f, -m32 / (m22 - 1.f)) : 100000.f;
                                cv.fov_y = std::fabs(m11) > 1e-6f ? 2.f * std::atan(1.f / std::fabs(m11)) : 1.04719755f;
                                if (g_up.queue.size() >= 6u) g_up.queue.pop_front();
                                g_up.queue.push_back(cv);
                            }
                            if (jx != 0.f || jy != 0.f) {
                                jitter_dx = (2.f * jx) / (float)rw;
                                jitter_dy = (-2.f * jy) / (float)rh;
                                orig_m20 = vm_read32(proj_ea + 0x20u);
                                orig_m21 = vm_read32(proj_ea + 0x24u);
                                vm_write_f32(proj_ea + 0x20u, from_bits(orig_m20) + jitter_dx);
                                vm_write_f32(proj_ea + 0x24u, from_bits(orig_m21) + jitter_dy);
                                jittered = true;
                            }
                        }
                    }
                }
            }
        }
    }
    run(lifted, ctx);
    note_view_jitter(scene_view, jitter_dx, jitter_dy);
    if (jittered) {
        vm_write32(proj_ea + 0x20u, orig_m20);
        vm_write32(proj_ea + 0x24u, orig_m21);
    }
    if (patched) {
        vm_write32(proj_ea, orig_m00);
        vm_write32(proj_ea + 0x14u, orig_m11);
    }
}

void func_00661DA8(ppu_context* ctx) { widen_scene_view(ctx, func_00661DA8_lifted); }
void func_00662E70(ppu_context* ctx) { widen_scene_view(ctx, func_00662E70_lifted); }

extern void func_01156F14_lifted(ppu_context* ctx);
extern void func_01156CB0_lifted(ppu_context* ctx);
extern void func_00627B68_lifted(ppu_context* ctx);
extern void func_014D75F8_lifted(ppu_context* ctx);

void func_01156F14(ppu_context* ctx) { build_temporary_view(ctx, func_01156F14_lifted); }
void func_01156CB0(ppu_context* ctx) { build_temporary_view(ctx, func_01156CB0_lifted); }

constexpr uint32_t k_canvas_clip = 0x48, k_canvas_scene_view = 0x74;
constexpr uint32_t k_view_view_projection = 0x270, k_game_view_projection = 0x3E0;

void func_00627B68(ppu_context* ctx)
{
    const uint32_t canvas = (uint32_t)ctx->gpr[3], result = (uint32_t)ctx->gpr[5];
    run(func_00627B68_lifted, ctx);
    const ViewJitter j = view_jitter(vm_read32(canvas + k_canvas_scene_view));
    if (j.dx == 0.f && j.dy == 0.f) return;
    vm_write_f32(result, vm_read_f32(result) - j.dx * vm_read_f32(canvas + k_canvas_clip) * 0.5f);
    vm_write_f32(result + 4u, vm_read_f32(result + 4u) + j.dy * vm_read_f32(canvas + k_canvas_clip + 4u) * 0.5f);
}

void func_014D75F8(ppu_context* ctx)
{
    const uint32_t game = (uint32_t)ctx->gpr[3];
    run(func_014D75F8_lifted, ctx);
    const uint32_t vp = game + k_game_view_projection;
    std::array<ViewJitter, 8> views;
    {
        std::lock_guard<std::mutex> hold(g_view_jitter_lock);
        views = g_view_jitter;
    }
    for (const ViewJitter& j : views) {
        if (j.dx == 0.f && j.dy == 0.f) continue;
        bool same = true;
        for (uint32_t i = 0; i < 16u && same; ++i) same = vm_read32(j.view + k_view_view_projection + 4u * i) == vm_read32(vp + 4u * i);
        if (!same) continue;
        for (uint32_t r = 0; r < 4u; ++r) {
            const uint32_t row = vp + 16u * r;
            const float w = vm_read_f32(row + 12u);
            vm_write_f32(row, vm_read_f32(row) - j.dx * w);
            vm_write_f32(row + 4u, vm_read_f32(row + 4u) - j.dy * w);
        }
        return;
    }
}

extern void func_006631A8_lifted(ppu_context* ctx);

namespace {

constexpr uint32_t k_view_size = 0x38, k_view_matrix = 0x60, k_view_inv_projection = 0x2B0;

bool deproject_screen(uint32_t view, double sx, double sy, double origin[3], double dir[3])
{
    float inv_proj[16], view_m[16], inv_view[16];
    for (uint32_t i = 0; i < 16u; ++i) {
        inv_proj[i] = vm_read_f32(view + k_view_inv_projection + 4u * i);
        view_m[i] = vm_read_f32(view + k_view_matrix + 4u * i);
    }
    if (!mat4_invert_f64(view_m, inv_view)) return false;
    const ViewJitter j = view_jitter(view);
    const double ssx = (sx / vm_read_f32(view + k_view_size) - 0.5) * 2.0 + j.dx;
    const double ssy = (0.5 - sy / vm_read_f32(view + k_view_size + 4u)) * 2.0 + j.dy;
    auto unproject = [&](double z, double out[3]) {
        const double v[4] = { ssx, ssy, z, 1.0 };
        double h[4];
        for (int c = 0; c < 4; ++c) h[c] = v[0] * inv_proj[c] + v[1] * inv_proj[4 + c] + v[2] * inv_proj[8 + c] + v[3] * inv_proj[12 + c];
        for (int c = 0; c < 3; ++c) out[c] = h[3] != 0.0 ? h[c] / h[3] : h[c];
    };
    double start[3], end[3];
    unproject(0.0, start);
    unproject(0.5, end);
    const double d[3] = { end[0] - start[0], end[1] - start[1], end[2] - start[2] };
    for (int c = 0; c < 3; ++c) {
        origin[c] = start[0] * inv_view[c] + start[1] * inv_view[4 + c] + start[2] * inv_view[8 + c] + inv_view[12 + c];
        dir[c] = d[0] * inv_view[c] + d[1] * inv_view[4 + c] + d[2] * inv_view[8 + c];
    }
    const double len = std::sqrt(dir[0] * dir[0] + dir[1] * dir[1] + dir[2] * dir[2]);
    if (len > 0.0)
        for (int c = 0; c < 3; ++c) dir[c] /= len;
    return true;
}

}

void func_006631A8(ppu_context* ctx)
{
    const uint32_t view = (uint32_t)ctx->gpr[3], pos = (uint32_t)ctx->gpr[4];
    const uint32_t out_origin = (uint32_t)ctx->gpr[5], out_dir = (uint32_t)ctx->gpr[6];
    const float sx = vm_read_f32(pos), sy = vm_read_f32(pos + 4u);
    double px = sx, py = sy;
    if (g_exact_screen.valid) {
        const auto exact = [](double scaled, double exact_pos) {
            const double pixel = std::trunc(exact_pos);
            return scaled + (exact_pos - pixel) * (pixel != 0.0 ? scaled / pixel : 1.0);
        };
        px = exact(sx, g_exact_screen.x);
        py = exact(sy, g_exact_screen.y);
    }
    double o[3], d[3];
    if (!deproject_screen(view, px, py, o, d)) return run(func_006631A8_lifted, ctx);
    for (uint32_t c = 0; c < 3u; ++c) {
        vm_write_f32(out_origin + 4u * c, (float)o[c]);
        vm_write_f32(out_dir + 4u * c, (float)d[c]);
    }
}

bool read_main_view(uint32_t sr, float cur_view[16], bool& prev_transforms_reset)
{
    prev_transforms_reset = false;
    if (!sr) return false;
    const uint32_t views = vm_read32(sr + 0x58u);
    const uint32_t count = vm_read32(sr + 0x5Cu);
    if (!views || !count) return false;
    const float sx = vm_read_f32(views + 0x38u), sy = vm_read_f32(views + 0x3Cu);
    if (sx < 1024.f || sy < 576.f) return false;
    for (uint32_t i = 0; i < 16u; ++i)
        cur_view[i] = vm_read_f32(views + 0x60u + i * 4u);
    prev_transforms_reset = true;
    for (uint32_t i = 0; i < 48u && prev_transforms_reset; i += 4u)
        prev_transforms_reset = vm_read32(views + 0xF40u + i) == vm_read32(views + 0x1D0u + i);
    return true;
}

void submit_upscale(const float cur_view[16], bool prev_transforms_reset, bool early)
{
    const uint32_t up_mode = (uint32_t)rsx_vk_upscaler_active();
    if (up_mode == RSX_VK_UPSCALE_OFF) {
        std::lock_guard<std::mutex> hold(g_up.lock);
        g_up.queue.clear();
        g_up.has_prev = false;
        g_up.vel_valid = false;
        g_up.early_sent = false;
        return;
    }
    rsx_vk_upscale_frame frame{};
    {
        std::lock_guard<std::mutex> hold(g_up.lock);
        const bool stale = g_up.queue.empty();
        if (stale && !g_up.has_prev) return;
        captured_view cv = g_up.last;
        if (stale) {
            cv.jx = 0.f;
            cv.jy = 0.f;
        } else {
            size_t match = g_up.queue.size();
            for (size_t i = 0; i < g_up.queue.size(); ++i) {
                if (std::memcmp(g_up.queue[i].view, cur_view, sizeof g_up.queue[i].view) == 0) {
                    match = i;
                    break;
                }
            }
            if (match < g_up.queue.size()) {
                for (size_t i = 0; i < match; ++i) g_up.queue.pop_front();
            }
            cv = g_up.queue.front();
            g_up.queue.pop_front();
        }
        const auto now = std::chrono::steady_clock::now();
        float raw_dt_ms = 16.6667f;
        if (g_up.last_time.time_since_epoch().count() != 0)
            raw_dt_ms = std::chrono::duration<float, std::milli>(now - g_up.last_time).count();
        const float dt_ms = std::clamp(raw_dt_ms, 1.f, 250.f);
        g_up.last_time = now;
        int reset = (stale || prev_transforms_reset || !g_up.has_prev || g_up.prev_mode != cv.mode || g_up.prev_mode != up_mode || raw_dt_ms > 150.f) ? 1 : 0;
        if (!reset) {
            const float dot = cv.fwd[0] * g_up.prev_fwd[0] + cv.fwd[1] * g_up.prev_fwd[1] + cv.fwd[2] * g_up.prev_fwd[2];
            const float dx = cv.pos[0] - g_up.prev_pos[0];
            const float dy = cv.pos[1] - g_up.prev_pos[1];
            const float dz = cv.pos[2] - g_up.prev_pos[2];
            if (dot < 0.85f || (dx * dx + dy * dy + dz * dz) > 10000.f || std::fabs(cv.fov_y - g_up.prev_fov) > 0.08f)
                reset = 1;
        }
        std::memcpy(frame.inv_curr_vp, cv.inv_curr_vp, sizeof frame.inv_curr_vp);
        std::memcpy(frame.prev_vp, reset ? cv.curr_vp : g_up.prev_vp, sizeof frame.prev_vp);
        frame.jitter_x = cv.jx;
        frame.jitter_y = cv.jy;
        frame.near_clip = cv.near_clip;
        frame.far_clip = cv.far_clip;
        frame.fov_y = cv.fov_y;
        frame.dt_ms = dt_ms;
        frame.vel_scale_x = g_up.vel_valid ? g_up.vel_coeff_x * (float)cv.render_w : 0.f;
        frame.vel_scale_y = g_up.vel_valid ? g_up.vel_coeff_y * (float)cv.render_h : 0.f;
        frame.prev_jitter_x = reset ? cv.jx : g_up.prev_jx;
        frame.prev_jitter_y = reset ? cv.jy : g_up.prev_jy;
        frame.reset = reset;
        frame.hdr = early ? 1 : 0;
        g_up.vel_valid = false;
        g_up.prev_jx = cv.jx;
        g_up.prev_jy = cv.jy;
        g_up.prev_fov = cv.fov_y;
        std::memcpy(g_up.prev_vp, cv.curr_vp, sizeof g_up.prev_vp);
        std::memcpy(g_up.prev_fwd, cv.fwd, sizeof g_up.prev_fwd);
        std::memcpy(g_up.prev_pos, cv.pos, sizeof g_up.prev_pos);
        g_up.prev_mode = up_mode;
        g_up.last = cv;
        g_up.has_prev = true;
    }
    {
        std::lock_guard<std::mutex> hold(g_up.lock);
        g_up.early_sent = early;
        if (early) g_up.early_frame = frame;
    }
    flush_guest_gcm();
    rsx_vk_upscale_trigger(&frame);
}

void func_006784C4(ppu_context* ctx)
{
    float cur_view[16]{};
    bool prev_transforms_reset = false;
    const bool main_view = read_main_view((uint32_t)ctx->gpr[3], cur_view, prev_transforms_reset);
    run(func_006784C4_lifted, ctx);
    if (!main_view) return;
    rsx_vk_upscale_frame fallback{};
    {
        std::lock_guard<std::mutex> hold(g_up.lock);
        if (std::exchange(g_up.early_sent, false)) {
            fallback = g_up.early_frame;
            fallback.hdr = 0;
            fallback.reset = 1;
        }
    }
    if (fallback.dt_ms > 0.f) {
        flush_guest_gcm();
        rsx_vk_upscale_trigger(&fallback);
        return;
    }
    submit_upscale(cur_view, prev_transforms_reset, false);
}
extern void func_00D71F04_lifted(ppu_context* ctx);

bool gfx_stage_16x9(uint32_t root)
{
    uint32_t p = vm_read32(root + k_gfx_root_level0);
    for (const uint32_t off : { 0x1Cu, 0x0Cu, 0x20u }) p = p ? vm_read32(p + off) : 0u;
    if (!p) return false;
    const float w = vm_read_f32(p + 0x38u) - vm_read_f32(p + 0x30u), h = vm_read_f32(p + 0x3Cu) - vm_read_f32(p + 0x34u);
    return std::fabs(w * 9.f - h * 16.f) <= 180.f;
}

void func_00D71F04(ppu_context* ctx)
{
    refresh_gfx_viewports_if_dirty(ctx);
    const uint32_t root = (uint32_t)ctx->gpr[3], vp = (uint32_t)ctx->gpr[4];
    if (vp && !(vm_read32(vp + k_gfx_vp_flags) & k_gfx_vp_render_texture)) {
        const int64_t w = (int32_t)vm_read32(vp + k_gfx_vp_size), h = (int32_t)vm_read32(vp + k_gfx_vp_size + 4u);
        if (w * 9 == h * 16 && vm_read32(root + k_gfx_root_scale_mode) == k_gfx_exact_fit && gfx_stage_16x9(root))
            vm_write32(root + k_gfx_root_scale_mode, k_gfx_show_all);
        vm_write_f32(vp + k_gfx_vp_pixel_aspect, g_aspect.load(std::memory_order_relaxed));
    }
    run(func_00D71F04_lifted, ctx);
}

extern void func_002BE2A8_lifted(ppu_context* ctx);

void func_002BE2A8(ppu_context* ctx)
{
    const float aspect = g_aspect.load(std::memory_order_relaxed);
    const float zoom = g_letterbox.load(std::memory_order_relaxed) ? 1.f : 720.f / (float)g_movie_rows.load(std::memory_order_relaxed);
    const float sx = 640.f * std::min(1.f, zoom / aspect), sy = -360.f * std::min(zoom, aspect);
    const bool fitted = (sx != 640.f || sy != -360.f) && (uint32_t)ctx->lr == k_bink_fullscreen_lr;
    if (fitted) set_gcm_viewport_scale(ctx, sx, sy);
    run(func_002BE2A8_lifted, ctx);
    if (fitted) set_gcm_viewport_scale(ctx, 640.f, -360.f);
}
