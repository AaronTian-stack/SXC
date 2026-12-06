#include "slang_shader_compiler.h"

#include <algorithm>
#include <array>
#include <cassert>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <optional>
#include <string>

#include <magic_enum/magic_enum.hpp>

#if defined(_WIN32) || defined(_WIN64)
#include <windows.h>
#elif defined(__APPLE__) || defined(__linux__)
#include <dlfcn.h>
#include <cstdlib>
#endif

using namespace SXC;

namespace
{
constexpr std::array<const char*, 16> SPIRV_OPTIONS{
    "-fvk-use-dx-layout",
    "-fvk-use-dx-position-w",
    "-fspv-reflect",
    "-fvk-b-shift",
    "0",
    "all",
    "-fvk-s-shift",
    "0",
    "all",
    "-fvk-t-shift",
    "0",
    "all",
    "-fvk-u-shift",
    "0",
    "all",
    "-fvk-use-entrypoint-name",
};

constexpr std::array<const char*, 1> SPIRV_VERTEX_OPTIONS{
    "-fvk-invert-y",
};

constexpr size_t SHADER_PROFILE_SIZE = sizeof("sm_X_Y");

std::array<char, SHADER_PROFILE_SIZE> shader_profile(const ShaderModel model)
{
    const auto enum_name = magic_enum::enum_name(model);
    assert(enum_name.size() + 1 == SHADER_PROFILE_SIZE);

    std::array<char, SHADER_PROFILE_SIZE> profile{};
    std::memcpy(profile.data(), enum_name.data(), enum_name.size());
    profile[0] = 's';
    profile[1] = 'm';
    return profile;
}

SlangStage shader_stage(const ShaderType type)
{
    switch (type)
    {
    case ShaderType::VERTEX_SHADER:
        return SLANG_STAGE_VERTEX;
    case ShaderType::PIXEL_SHADER:
        return SLANG_STAGE_FRAGMENT;
    case ShaderType::COMPUTE_SHADER:
        return SLANG_STAGE_COMPUTE;
    }
    // Library shaders don't have an entrypoint
    assert(false);
    return SLANG_STAGE_NONE;
}

SlangOptimizationLevel optimization_level(const CompilerInput::Optimization optimization)
{
    switch (optimization)
    {
    case CompilerInput::Optimization::O0:
        return SLANG_OPTIMIZATION_LEVEL_NONE;
    case CompilerInput::Optimization::O1:
        return SLANG_OPTIMIZATION_LEVEL_DEFAULT;
    case CompilerInput::Optimization::O2:
        return SLANG_OPTIMIZATION_LEVEL_HIGH;
    case CompilerInput::Optimization::O3:
        return SLANG_OPTIMIZATION_LEVEL_MAXIMAL;
    }
    return SLANG_OPTIMIZATION_LEVEL_DEFAULT;
}

void set_diagnostics(SlangCompileRequest* request, CompilerOutput* output, const char* fallback)
{
    if (const auto diagnostics = spGetDiagnosticOutput(request); diagnostics && diagnostics[0] != '\0')
    {
        output->error_message = diagnostics;
    }
    else
    {
        output->error_message = fallback;
    }
}
} // namespace

SlangShaderCompiler::SlangShaderCompiler()
    : m_session(spCreateSession())
{
    if (!m_session)
    {
        fprintf(stderr, "SlangShaderCompiler: Failed to create Slang session\n");
        abort();
    }
}

SlangShaderCompiler::~SlangShaderCompiler()
{
    if (m_session)
    {
        spDestroySession(m_session);
    }
}

std::optional<std::filesystem::path> SXC::get_compiler_path()
{
#if defined(_WIN32) || defined(_WIN64)
    HMODULE slang_module = nullptr;
    constexpr auto flags = GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT;
    if (!GetModuleHandleExW(flags, reinterpret_cast<LPCWSTR>(&spCreateSession), &slang_module))
    {
        return std::nullopt;
    }

    // Grow the buffer until the whole path fits
    std::wstring path(MAX_PATH, L'\0');
    while (true)
    {
        const auto size = GetModuleFileNameW(slang_module, path.data(), static_cast<DWORD>(path.size()));
        if (size == 0)
        {
            return std::nullopt;
        }
        if (size < path.size())
        {
            path.resize(size);
            return std::filesystem::path(std::move(path));
        }
        path.resize(path.size() * 2);
    }
#elif defined(__APPLE__) || defined(__linux__)
    Dl_info info{};
    if (dladdr(reinterpret_cast<const void*>(&spCreateSession), &info) == 0 || !info.dli_fname)
    {
        return std::nullopt;
    }

    char* const resolved_path = realpath(info.dli_fname, nullptr);
    if (!resolved_path)
    {
        return std::nullopt;
    }

    std::filesystem::path path(resolved_path);
    free(resolved_path);
    return path;
#else
    return std::nullopt;
#endif
}

bool SlangShaderCompiler::compile(const CompilerInput& input, CompilerOutput* output, const ShaderIR ir)
{
    assert(output);
    output->error_message.clear();
    output->blob.setNull();
    output->dependencies.clear();

    auto request = spCreateCompileRequest(m_session);
    if (!request)
    {
        output->error_message = "SlangShaderCompiler: Failed to create compile request";
        return false;
    }

    struct RequestGuard
    {
        SlangCompileRequest* request;
        ~RequestGuard()
        {
            spDestroyCompileRequest(request);
        }
    } request_guard{request};

    SlangCompileTarget target;
    switch (ir)
    {
    case ShaderIR::DXBC:
        target = SLANG_DXBC;
        break;
    case ShaderIR::DXIL:
        target = SLANG_DXIL;
        break;
    case ShaderIR::SPIRV:
        target = SLANG_SPIRV;
        break;
    default:
        assert(false);
        return false;
    }
    const auto target_index = spAddCodeGenTarget(request, target);
    const auto profile_name = shader_profile(input.shader_model);
    const auto profile = spFindProfile(m_session, profile_name.data());
    if (profile == SLANG_PROFILE_UNKNOWN)
    {
        output->error_message = "SlangShaderCompiler: Slang does not support profile ";
        output->error_message += profile_name.data();
        return false;
    }
    spSetTargetProfile(request, target_index, profile);
    spSetMatrixLayoutMode(request, SLANG_MATRIX_LAYOUT_COLUMN_MAJOR);
    spSetOptimizationLevel(request, optimization_level(input.optimization));
    spSetDiagnosticFlags(request, spGetDiagnosticFlags(request) | SLANG_DIAGNOSTIC_FLAG_TREAT_WARNINGS_AS_ERRORS);

    if (input.flags & CompilerInput::DEBUG)
    {
        spSetDebugInfoLevel(request, SLANG_DEBUG_INFO_LEVEL_STANDARD);
        if (ir != ShaderIR::SPIRV)
        {
            spSetDebugInfoFormat(request, SLANG_DEBUG_INFO_FORMAT_C7);
        }
    }

    for (const auto& include : input.includes)
    {
        spAddSearchPath(request, include.c_str());
    }

    const auto input_path = std::filesystem::path(input.path);
    if (input_path.has_parent_path())
    {
        const auto input_directory = input_path.parent_path().string();
        spAddSearchPath(request, input_directory.c_str());
    }

    const auto& defines = input.defines;
    for (const auto& define : defines)
    {
        const auto separator = define.find('=');
        if (separator == std::string::npos)
        {
            spAddPreprocessorDefine(request, define.c_str(), "1");
            continue;
        }

        const auto name = define.substr(0, separator);
        spAddPreprocessorDefine(request, name.c_str(), define.c_str() + separator + 1);
    }

    if (ir == ShaderIR::SPIRV)
    {
        std::array<const char*, SPIRV_OPTIONS.size() + SPIRV_VERTEX_OPTIONS.size()> options{};
        auto option_end = std::ranges::copy(SPIRV_OPTIONS, options.begin()).out;
        if (input.shader_type == ShaderType::VERTEX_SHADER)
        {
            option_end = std::ranges::copy(SPIRV_VERTEX_OPTIONS, option_end).out;
        }
        const auto option_count = static_cast<int>(option_end - options.begin());
        if (SLANG_FAILED(spProcessCommandLineArguments(request, options.data(), option_count)))
        {
            set_diagnostics(request, output, "SlangShaderCompiler: Invalid SPIR-V compiler options");
            return false;
        }
    }

    const auto input_path_string = input_path.string();
    const auto source_language = input_path.extension() == ".slang" ? SLANG_SOURCE_LANGUAGE_SLANG
                                                                    : SLANG_SOURCE_LANGUAGE_HLSL;
    const auto translation_unit = spAddTranslationUnit(request, source_language, nullptr);
    spAddTranslationUnitSourceFile(request, translation_unit, input_path_string.c_str());

    const bool is_library = input.shader_type == ShaderType::LIBRARY_SHADER;
    int entry_point_index = -1;
    if (is_library)
    {
        spSetTargetFlags(request, target_index, SLANG_TARGET_FLAG_GENERATE_WHOLE_PROGRAM);
    }
    else
    {
        entry_point_index =
            spAddEntryPoint(request, translation_unit, input.entry_point.c_str(), shader_stage(input.shader_type));
    }

    if (SLANG_FAILED(spCompile(request)))
    {
        set_diagnostics(request, output, "SlangShaderCompiler: Compilation failed");
        return false;
    }

    const auto blob_result =
        is_library ? spGetTargetCodeBlob(request, target_index, output->blob.writeRef())
                   : spGetEntryPointCodeBlob(request, entry_point_index, target_index, output->blob.writeRef());
    if (SLANG_FAILED(blob_result) || !output->blob)
    {
        set_diagnostics(request, output, "SlangShaderCompiler: Failed to retrieve compiled bytecode");
        return false;
    }

    if (output->blob->getBufferSize() == 0 || !output->blob->getBufferPointer())
    {
        output->blob.setNull();
        set_diagnostics(request, output, "SlangShaderCompiler: Compiled bytecode is empty");
        return false;
    }

    const auto dependency_count = spGetDependencyFileCount(request);
    output->dependencies.reserve(dependency_count);
    for (int i = 0; i < dependency_count; i++)
    {
        output->dependencies.emplace_back(spGetDependencyFilePath(request, i));
    }
    return true;
}
