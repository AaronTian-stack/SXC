#pragma once

#include <filesystem>
#include <optional>
#include <string>
#include <vector>

#include <oneapi/tbb/concurrent_vector.h>

#include <shader_compiler.h>

namespace SXC
{
namespace fs = std::filesystem;

struct CLIInput
{
    std::string config_path;
    std::string output_dir;
    std::span<const std::string> global_defines;
    std::span<const std::string> include_paths;
    ShaderModel shader_model;
    CompilerInput::Optimization optimization;
    bool embed_debug;
    bool force_recompile;
    ShaderIR output_IR;
};

struct CompilerInputFile
{
    CompilerInput input;
    std::filesystem::path output_path;
};

struct OutputInfo
{
    ShaderModel sm;
    ShaderType st;
    std::string_view entry_point;
};

int parse_config(const CLIInput& input, tbb::concurrent_vector<std::vector<CompilerInput>>* compiler_inputs);

struct ShaderResultCount
{
    uint64_t succeeded_count;
    uint64_t failed_count;
    uint64_t skipped_count;
};

ShaderResultCount execute_compilation_job(tbb::concurrent_vector<std::vector<CompilerInput>>* inputs,
                                          const std::string& output_dir,
                                          bool force,
                                          ShaderIR ir_format,
                                          const std::optional<fs::path>& marker_path);
} // namespace SXC
