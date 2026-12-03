#include "shader_prepare.h"
#include "shader_scan.h"

#include "vk/rsx_vk.h"
#include "../ps3recomp/libs/codec/stb_image.h"
#include "../ps3recomp/libs/filesystem/ps3_vfs.h"

#ifdef _WIN32
#include <windows.h>
#else
#include <cerrno>
#include <fcntl.h>
#include <signal.h>
#include <spawn.h>
#include <sys/wait.h>
#include <unistd.h>
extern char** environ;
#endif

#include <algorithm>
#include <atomic>
#include <cctype>
#include <condition_variable>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace {

enum class kind { package, cg, global };

struct source_file {
    std::string path;
    std::string key;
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
        std::string upper = full.substr(root);
        std::transform(upper.begin(), upper.end(), upper.begin(), [](unsigned char c) { return (char)std::toupper(c); });
        if (is_dir) {
            if (!ends_with(upper, "/FIOS-UNREALENGINE3")) collect(full, root, out);
            continue;
        }
        kind type;
        if (ends_with(upper, ".XXX")) type = kind::package;
        else if (ends_with(upper, ".BIN") && upper.find("/BINK/") != std::string::npos) type = kind::cg;
        else if (ends_with(upper, ".BIN") && upper.find("SHADER") != std::string::npos) type = kind::global;
        else continue;
        ps3_vstat st{};
        if (ps3_vfs_stat(full.c_str(), &st) == PS3_VFS_OK) out.push_back({ full, upper, type, st.size, st.mtime });
    }
    ps3_vdir_close(d);
}

std::vector<source_file> gather(const game_files& files)
{
    std::vector<source_file> sources;
    const std::string disc = utf8_from_path(files.bdvd / "PS3_GAME" / "USRDIR", true), installed = utf8_from_path(files.hdd0 / "game", true);
    const auto relative = [](const source_file& a, const source_file& b) { return a.key < b.key; };
    collect(disc, disc.size(), sources);
    std::sort(sources.begin(), sources.end(), relative);
    const size_t first_installed = sources.size();
    collect(installed, installed.size(), sources);
    std::sort(sources.begin() + (ptrdiff_t)first_installed, sources.end(), relative);
    return sources;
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

void scan(const source_file& f, disc_shader_programs& out)
{
    if (f.type == kind::package) {
        vfs_source file(f.path, f.size);
        if (file) scan_package_shaders(file, out);
        return;
    }
    const std::vector<uint8_t> bytes = read_file(f.path, f.size);
    if (f.type == kind::cg) scan_cg_shaders(bytes, out);
    else scan_global_shaders(bytes, out);
}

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

#ifdef _WIN32
std::wstring quoted(const std::wstring& arg)
{
    if (!arg.empty() && arg.find_first_of(L" \t\n\v\"") == std::wstring::npos) return arg;
    std::wstring q = L"\"";
    size_t slashes = 0;
    for (const wchar_t c : arg) {
        if (c == L'\\') {
            slashes++;
            continue;
        }
        q.append(c == L'"' ? slashes * 2 + 1 : slashes, L'\\');
        q.push_back(c);
        slashes = 0;
    }
    q.append(slashes * 2, L'\\');
    q.push_back(L'"');
    return q;
}
#endif

class child_process {
public:
    bool start(const std::filesystem::path& exe, const std::vector<std::string>& args)
    {
#ifdef _WIN32
        SECURITY_ATTRIBUTES sa{ sizeof sa, nullptr, TRUE };
        HANDLE in_read = nullptr, out_write = nullptr, err = nullptr;
        if (!CreatePipe(&m_out, &out_write, &sa, 0)) return false;
        if (!CreatePipe(&in_read, &m_in, &sa, 0)) {
            CloseHandle(out_write);
            return false;
        }
        SetHandleInformation(m_out, HANDLE_FLAG_INHERIT, 0);
        SetHandleInformation(m_in, HANDLE_FLAG_INHERIT, 0);
        const HANDLE parent_err = GetStdHandle(STD_ERROR_HANDLE);
        if (parent_err && parent_err != INVALID_HANDLE_VALUE)
            DuplicateHandle(GetCurrentProcess(), parent_err, GetCurrentProcess(), &err, 0, TRUE, DUPLICATE_SAME_ACCESS);
        HANDLE inherit[3] = { in_read, out_write, err };
        const DWORD inherit_count = err ? 3u : 2u;
        SIZE_T list_size = 0;
        InitializeProcThreadAttributeList(nullptr, 1, 0, &list_size);
        std::vector<uint8_t> list(list_size);
        STARTUPINFOEXW si{};
        si.StartupInfo.cb = sizeof si;
        si.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
        si.StartupInfo.hStdInput = in_read;
        si.StartupInfo.hStdOutput = out_write;
        si.StartupInfo.hStdError = err;
        si.lpAttributeList = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(list.data());
        std::wstring cmd = quoted(exe.wstring());
        for (const std::string& a : args) cmd += L" " + quoted(path_from_utf8(a).wstring());
        PROCESS_INFORMATION pi{};
        const bool listed = InitializeProcThreadAttributeList(si.lpAttributeList, 1, 0, &list_size);
        const bool started = listed &&
                             UpdateProcThreadAttribute(si.lpAttributeList, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST, inherit, inherit_count * sizeof(HANDLE), nullptr, nullptr) &&
                             CreateProcessW(exe.c_str(), cmd.data(), nullptr, nullptr, TRUE, CREATE_NO_WINDOW | EXTENDED_STARTUPINFO_PRESENT, nullptr, nullptr,
                                            &si.StartupInfo, &pi);
        if (listed) DeleteProcThreadAttributeList(si.lpAttributeList);
        CloseHandle(in_read);
        CloseHandle(out_write);
        if (err) CloseHandle(err);
        if (!started) return false;
        CloseHandle(pi.hThread);
        m_process = pi.hProcess;
        return true;
#else
        int in[2], out[2];
        if (pipe2(in, O_CLOEXEC)) return false;
        if (pipe2(out, O_CLOEXEC)) {
            close(in[0]);
            close(in[1]);
            return false;
        }
        posix_spawn_file_actions_t actions;
        posix_spawn_file_actions_init(&actions);
        posix_spawn_file_actions_adddup2(&actions, in[0], STDIN_FILENO);
        posix_spawn_file_actions_adddup2(&actions, out[1], STDOUT_FILENO);
        const std::string path = exe.string();
        std::vector<char*> argv{ const_cast<char*>(path.c_str()) };
        for (const std::string& a : args) argv.push_back(const_cast<char*>(a.c_str()));
        argv.push_back(nullptr);
        const bool started = posix_spawn(&m_pid, path.c_str(), &actions, nullptr, argv.data(), environ) == 0;
        posix_spawn_file_actions_destroy(&actions);
        close(in[0]);
        close(out[1]);
        m_in = in[1];
        m_out = out[0];
        if (!started) m_pid = 0;
        return started;
#endif
    }

    bool read_line(std::string& line)
    {
        for (;;) {
            if (const size_t end = m_buffer.find('\n'); end != std::string::npos) {
                line.assign(m_buffer, 0, end && m_buffer[end - 1] == '\r' ? end - 1 : end);
                m_buffer.erase(0, end + 1);
                return true;
            }
            char chunk[4096];
#ifdef _WIN32
            DWORD got = 0;
            if (!ReadFile(m_out, chunk, sizeof chunk, &got, nullptr) || !got) return false;
#else
            const ssize_t got = read(m_out, chunk, sizeof chunk);
            if (got < 0 && errno == EINTR) continue;
            if (got <= 0) return false;
#endif
            m_buffer.append(chunk, (size_t)got);
        }
    }

    bool send(const char* text)
    {
        const size_t n = std::strlen(text);
#ifdef _WIN32
        DWORD wrote = 0;
        return WriteFile(m_in, text, (DWORD)n, &wrote, nullptr) && wrote == n;
#else
        return write(m_in, text, n) == (ssize_t)n;
#endif
    }

    void kill()
    {
#ifdef _WIN32
        if (m_process) TerminateProcess(m_process, 1);
#else
        if (m_pid) ::kill(m_pid, SIGKILL);
#endif
    }

    ~child_process()
    {
#ifdef _WIN32
        if (m_in) CloseHandle(m_in);
        if (m_out) CloseHandle(m_out);
        if (m_process) {
            WaitForSingleObject(m_process, INFINITE);
            CloseHandle(m_process);
        }
#else
        if (m_in >= 0) close(m_in);
        if (m_out >= 0) close(m_out);
        int status;
        if (m_pid) waitpid(m_pid, &status, 0);
#endif
    }

private:
#ifdef _WIN32
    HANDLE m_in = nullptr, m_out = nullptr, m_process = nullptr;
#else
    int m_in = -1, m_out = -1;
    pid_t m_pid = 0;
#endif
    std::string m_buffer;
};

uint64_t fingerprint(const std::vector<source_file>& sources, const std::vector<uint8_t>& elf, const std::filesystem::path& executable)
{
    std::error_code ec;
    const uint64_t exe_size = std::filesystem::file_size(executable, ec);
    const int64_t exe_time = (int64_t)std::filesystem::last_write_time(executable, ec).time_since_epoch().count();
    uint64_t h = content_hash(0, elf.data(), elf.size());
    h = content_hash(h, &exe_size, sizeof exe_size);
    h = content_hash(h, &exe_time, sizeof exe_time);
    for (const source_file& f : sources) {
        h = content_hash(h, f.key.data(), f.key.size());
        h = content_hash(h, &f.size, sizeof f.size);
        h = content_hash(h, &f.mtime, sizeof f.mtime);
    }
    return h;
}

void scan_all(const game_files& files, const std::vector<source_file>& sources, rsx_vk_shader_compiler* c)
{
    forwarder out(c);
    disc_shader_programs programs;
    scan_cg_shaders(files.elf, programs);
    out.send(programs);

    std::vector<disc_shader_programs> results(sources.size());
    std::vector<char> scanned(sources.size(), 0);
    std::mutex lock;
    std::condition_variable ready;
    std::atomic<size_t> next{ 0 };
    std::vector<std::thread> readers;
    for (unsigned n = std::max(1u, std::thread::hardware_concurrency()); n--;)
        readers.emplace_back([&] {
            for (size_t i; (i = next++) < sources.size();) {
                disc_shader_programs found;
                scan(sources[i], found);
                {
                    std::lock_guard<std::mutex> hold(lock);
                    results[i] = std::move(found);
                    scanned[i] = 1;
                }
                ready.notify_all();
            }
        });
    for (size_t i = 0; i < sources.size(); i++) {
        {
            std::unique_lock<std::mutex> hold(lock);
            ready.wait(hold, [&] { return scanned[i] != 0; });
            programs = std::move(results[i]);
        }
        out.send(programs);
    }
    for (std::thread& t : readers) t.join();
    out.finish();
}

bool report(const char* format, ...)
{
    va_list args;
    va_start(args, format);
    const bool wrote = std::vfprintf(stdout, format, args) > 0;
    va_end(args);
    return wrote && std::fflush(stdout) == 0;
}

}

void prepare_shaders(const game_files& files, const std::filesystem::path& executable, const std::vector<std::string>& args)
{
    const uint64_t content = fingerprint(gather(files), files.elf, executable);
    if (rsx_vk_prepare_state(content) != 1) return;

    std::vector<std::string> child_args(args.begin() + (args.empty() ? 0 : 1), args.end());
    child_args.push_back("--shader-check");
    child_process child;
    bool prepared = false;
    std::string line;
    u32 checked = 0;
    int missing = -1;
    const bool started = child.start(executable, child_args);
    while (started && child.read_line(line) && line != "missing" && std::sscanf(line.c_str(), "checked %u %d", &checked, &missing) != 2) {}
    if (started) {
        if (missing == 0) {
            prepared = true;
        } else if (line == "missing" || missing > 0) {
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
            if (now && child.send("build\n")) {
                while (child.read_line(line)) {
                    u32 done, total;
                    unsigned long long cost_done, cost_total;
                    int built;
                    if (std::sscanf(line.c_str(), "progress %u %u %llu %llu", &done, &total, &cost_done, &cost_total) == 4) {
                        rsx_vk_prepare_progress(done, total, cost_done, cost_total);
                    } else if (std::sscanf(line.c_str(), "built %d", &built) == 1) {
                        prepared = built != 0;
                        break;
                    }
                }
            } else {
                child.kill();
            }
        }
    }
    rsx_vk_prepare_finish(prepared);
}

int check_shaders(const game_files& files, const std::filesystem::path& cache_dir, const std::filesystem::path& executable)
{
    const std::string cache = utf8_from_path(cache_dir);
    rsx_vk_shader_compiler* c = rsx_vk_compiler_open(cache.c_str(), [](void*) { report("missing\n"); }, nullptr);
    if (!c) return 1;
    const std::vector<source_file> sources = gather(files);
    const uint64_t content = fingerprint(sources, files.elf, executable);
    scan_all(files, sources, c);
    u32 checked = 0;
    const int missing = rsx_vk_compiler_missing(c, &checked);
    if (missing == 0 && rsx_vk_compiler_mark(c, cache.c_str(), content)) report("checked %u 0\n", checked);
    else if (missing > 0 && report("checked %u %d\n", checked, missing)) {
        char command[16];
        if (std::fgets(command, sizeof command, stdin) && !std::strcmp(command, "build\n")) {
            const int built = rsx_vk_compiler_build(c, [](void*, u32 done, u32 total, uint64_t cost_done, uint64_t cost_total) {
                return report("progress %u %u %llu %llu\n", done, total, (unsigned long long)cost_done, (unsigned long long)cost_total) ? 1 : 0;
            }, nullptr);
            report("built %d\n", built && rsx_vk_compiler_mark(c, cache.c_str(), content) ? 1 : 0);
        }
    }
    rsx_vk_compiler_close(c);
    return 0;
}
