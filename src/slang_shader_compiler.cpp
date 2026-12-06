#include "slang_shader_compiler.h"

#include <algorithm>
#include <array>
#include <cassert>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <string>
#include <vector>

#include <magic_enum/magic_enum.hpp>

#include "shader_blob.h"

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

// Writes entry-point user attributes in the layout ShaderAttributes reads
std::vector<std::byte> collect_attribute_metadata(SlangCompileRequest* const request)
{
    std::vector<std::byte> metadata;
    slang::ProgramLayout* const layout = slang::ProgramLayout::get(request);
    if (!layout)
    {
        return metadata;
    }

    const auto append_bytes = [&metadata](const void* const data, const size_t size)
    {
        const auto* const bytes = static_cast<const std::byte*>(data);
        metadata.insert(metadata.end(), bytes, bytes + size);
    };
    const auto append_value = [&append_bytes](const auto& value)
    {
        append_bytes(&value, sizeof(value));
    };

    const auto entry_count = layout->getEntryPointCount();
    for (SlangUInt i = 0; i < entry_count; i++)
    {
        slang::EntryPointReflection* const entry = layout->getEntryPointByIndex(i);
        slang::FunctionReflection* const function = entry->getFunction();
        const uint32_t attribute_count = function ? function->getUserAttributeCount() : 0;
        if (attribute_count == 0)
        {
            continue;
        }

        const char* const entry_name = entry->getName();
        append_bytes(entry_name, std::strlen(entry_name) + 1);
        append_value(attribute_count);
        for (uint32_t a = 0; a < attribute_count; a++)
        {
            slang::UserAttribute* const attribute = function->getUserAttributeByIndex(a);
            const char* const name = attribute->getName();
            append_bytes(name, std::strlen(name) + 1);

            // Patched once the arguments are written
            const size_t args_size_offset = metadata.size();
            append_value(uint32_t{0});

            const uint32_t arg_count = attribute->getArgumentCount();
            for (uint32_t arg = 0; arg < arg_count; arg++)
            {
                int integer;
                float number;
                size_t length;
                if (SLANG_SUCCEEDED(attribute->getArgumentValueInt(arg, &integer)))
                {
                    append_value(ShaderAttributeArgType::Int);
                    append_value(static_cast<int32_t>(integer));
                }
                else if (SLANG_SUCCEEDED(attribute->getArgumentValueFloat(arg, &number)))
                {
                    append_value(ShaderAttributeArgType::Float);
                    append_value(number);
                }
                else if (const char* const string = attribute->getArgumentValueString(arg, &length))
                {
                    append_value(ShaderAttributeArgType::String);
                    append_value(static_cast<uint32_t>(length));
                    append_bytes(string, length);
                }
                else
                {
                    assert(false);
                }
            }

            const auto args_size = static_cast<uint32_t>(metadata.size() - args_size_offset - sizeof(uint32_t));
            std::memcpy(metadata.data() + args_size_offset, &args_size, sizeof(args_size));
        }
    }
    return metadata;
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

bool SlangShaderCompiler::compile(const CompilerInput& input, CompilerOutput* output, const ShaderIR ir)
{
    assert(output);
    output->error_message.clear();
    output->blob.setNull();
    output->dependencies.clear();
    output->attribute_metadata.clear();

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

    output->attribute_metadata = collect_attribute_metadata(request);

    const auto dependency_count = spGetDependencyFileCount(request);
    output->dependencies.reserve(dependency_count);
    for (int i = 0; i < dependency_count; i++)
    {
        output->dependencies.emplace_back(spGetDependencyFilePath(request, i));
    }
    return true;
}
