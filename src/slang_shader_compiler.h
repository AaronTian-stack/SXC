#pragma once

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
} // namespace SXC
