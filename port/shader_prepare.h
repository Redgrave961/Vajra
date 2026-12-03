#pragma once

#include "game_files.h"

#include <filesystem>
#include <string>
#include <vector>

void prepare_shaders(const game_files& files, const std::filesystem::path& executable, const std::vector<std::string>& args);
int check_shaders(const game_files& files, const std::filesystem::path& cache_dir, const std::filesystem::path& executable);
