#pragma once

#include <filesystem>
#include <optional>

#include <slang.h>

#include <shader_compiler.h>

namespace SXC
{
class SlangShaderCompiler
{
    SlangSession* m_session = nullptr;

public:
    SlangShaderCompiler();
    SlangShaderCompiler(const SlangShaderCompiler&) = delete;
    SlangShaderCompiler& operator=(const SlangShaderCompiler&) = delete;

    bool compile(const CompilerInput& input, CompilerOutput* output, ShaderIR ir);

    ~SlangShaderCompiler();
};
// Path of the loaded Slang library, if the OS can report it
std::optional<std::filesystem::path> get_compiler_path();
} // namespace SXC
