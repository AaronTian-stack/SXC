#pragma once

#include <cstddef>
#include <span>
#include <string>
#include <vector>

#include <slang-com-ptr.h>
#include <magic_enum/magic_enum.hpp>

namespace SXC
{
enum class ShaderType : uint8_t
{
    VERTEX_SHADER,
    PIXEL_SHADER,
    COMPUTE_SHADER,
    LIBRARY_SHADER,
};

enum class ShaderModel
{
    SM_5_0,
    SM_6_0,
    SM_6_1,
    SM_6_2,
    SM_6_3,
    SM_6_4,
    SM_6_5,
    SM_6_6,
    SM_6_7,
    SM_6_8,
    SM_6_9,
};

struct CompilerInput
{
    std::string path;
    std::vector<std::string> defines;
    std::string entry_point;
    std::span<const std::string> includes;
    ShaderModel shader_model;
    ShaderType shader_type;
    enum ShaderFlags : uint8_t
    {
        NONE = 0,
        DEBUG = 1,
    } flags = NONE;
    enum Optimization : uint8_t
    {
        O0,
        O1,
        O2,
        O3
    } optimization = O3;
};

enum class ShaderIR : uint8_t
{
    DXBC,
    DXIL,
    SPIRV,
};

struct CompilerOutput
{
    std::string error_message;
    // TODO: Use own blob type?
    Slang::ComPtr<ISlangBlob> blob;
    std::vector<std::string> dependencies;
    // Entry-point user attributes in the shader blob layout
    std::vector<std::byte> attribute_metadata;
};
} // namespace SXC

template<>
constexpr magic_enum::customize::customize_t magic_enum::customize::enum_name<SXC::ShaderType>(
    const SXC::ShaderType type) noexcept
{
    switch (type)
    {
    case SXC::ShaderType::VERTEX_SHADER:
        return "vs";
    case SXC::ShaderType::PIXEL_SHADER:
        return "ps";
    case SXC::ShaderType::COMPUTE_SHADER:
        return "cs";
    case SXC::ShaderType::LIBRARY_SHADER:
        return "lib";
    }
    return default_tag;
}
