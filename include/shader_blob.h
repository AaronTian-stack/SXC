#pragma once

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <span>
#include <string_view>
#include <type_traits>
#include <variant>

namespace SXC
{
// SXC shader container layout (.dxbc_blob, .dxil_blob, .spv_blob):
// [ShaderBlobHeader]
// [Entry0][Define0_0\0]...[Attributes0]
// [EntryN]...
// Attributes: one group per entry point that has user attributes:
//   [entry_name\0][attribute_count u32]
//     [attribute_name\0][args_size u32][args...]...
//   Each arg: [ShaderAttributeArgType u8] then an int32, a float, or [length u32][chars]
// [Shader0Bytecode][Shader1Bytecode]...[ShaderNBytecode]

using ShaderView = std::span<std::byte>;

struct ShaderBlobHeader
{
    uint32_t magic;
    uint32_t version;
    uint64_t shader_count;
};

struct ShaderBlobEntry
{
    uint64_t offset;
    uint64_t size;
    uint32_t attribute_metadata_size;
    uint32_t define_count;
};

constexpr uint32_t SHADER_BLOB_MAGIC = 0x53584342; // 'SXCB'
constexpr uint32_t SHADER_BLOB_VERSION = 4;

enum class ShaderAttributeArgType : uint8_t
{
    Int = 0,
    Float = 1,
    String = 2,
};

using ShaderAttributeArg = std::variant<int32_t, float, std::string_view>;

namespace detail
{
template<typename T> bool read_value(std::span<const std::byte>* remaining, T* value)
{
    static_assert(std::is_trivially_copyable_v<T>);
    if (remaining->size() < sizeof(T))
    {
        return false;
    }
    std::memcpy(value, remaining->data(), sizeof(T));
    *remaining = remaining->subspan(sizeof(T));
    return true;
}

inline bool read_bytes(std::span<const std::byte>* remaining, const size_t size, std::span<const std::byte>* bytes)
{
    if (remaining->size() < size)
    {
        return false;
    }
    *bytes = remaining->first(size);
    *remaining = remaining->subspan(size);
    return true;
}

inline bool read_cstr(std::span<const std::byte>* remaining, std::string_view* text)
{
    const char* const start = reinterpret_cast<const char*>(remaining->data());
    const char* const end = static_cast<const char*>(std::memchr(start, '\0', remaining->size()));
    if (!end)
    {
        return false;
    }
    *text = std::string_view(start, static_cast<size_t>(end - start));
    *remaining = remaining->subspan(text->size() + 1);
    return true;
}
} // namespace detail

// Arguments of one entry-point attribute, read in declaration order
class ShaderAttributeArgs
{
public:
    /**
     * Reads the next argument.
     * @return Whether an argument was read. Returns false once all arguments have been read.
     */
    bool read(ShaderAttributeArg* const arg)
    {
        ShaderAttributeArgType type;
        if (!arg || !detail::read_value(&m_bytes, &type))
        {
            return false;
        }
        switch (type)
        {
        case ShaderAttributeArgType::Int:
            return detail::read_value(&m_bytes, &arg->emplace<int32_t>());
        case ShaderAttributeArgType::Float:
            return detail::read_value(&m_bytes, &arg->emplace<float>());
        case ShaderAttributeArgType::String:
        {
            uint32_t length;
            std::span<const std::byte> bytes;
            if (!detail::read_value(&m_bytes, &length) || !detail::read_bytes(&m_bytes, length, &bytes))
            {
                return false;
            }
            *arg = std::string_view(reinterpret_cast<const char*>(bytes.data()), bytes.size());
            return true;
        }
        }
        return false;
    }

private:
    friend class ShaderAttributes;
    std::span<const std::byte> m_bytes;
};

// User attributes reflected from the entry points of one shader
class ShaderAttributes
{
public:
    /**
     * Finds a user attribute on an entry point.
     * @param entry Entry point name.
     * @param name Attribute name as declared in the shader.
     * @param args Receives a reader over the attribute's arguments.
     * @return Whether the attribute was found.
     */
    bool find(const std::string_view entry, const std::string_view name, ShaderAttributeArgs* const args) const
    {
        if (!args)
        {
            return false;
        }

        std::span<const std::byte> remaining = m_bytes;
        while (!remaining.empty())
        {
            std::string_view entry_name;
            uint32_t attribute_count;
            if (!detail::read_cstr(&remaining, &entry_name) || !detail::read_value(&remaining, &attribute_count))
            {
                return false;
            }
            for (uint32_t a = 0; a < attribute_count; a++)
            {
                std::string_view attribute_name;
                uint32_t size;
                std::span<const std::byte> bytes;
                if (!detail::read_cstr(&remaining, &attribute_name) || !detail::read_value(&remaining, &size) ||
                    !detail::read_bytes(&remaining, size, &bytes))
                {
                    return false;
                }
                if (entry_name == entry && attribute_name == name)
                {
                    args->m_bytes = bytes;
                    return true;
                }
            }
        }
        return false;
    }

private:
    friend class ShaderBlob;
    std::span<const std::byte> m_bytes;
};

class ShaderBlob
{
public:
    /**
     * Finds native shader bytecode matching the requested defines.
     * Returns the first shader when no defines are provided.
     * @param blob Loaded SXC shader container (.dxbc_blob, .dxil_blob, or .spv_blob).
     * @param out_shader Receives a non-owning view of the selected shader bytecode.
     * @param defines Array of null terminated define strings to match.
     * @param define_count Number of strings in the defines array.
     * @param out_attributes Optional view over the selected shader's entry-point user attributes.
     * @return Whether matching shader bytecode was found successfully.
     */
    static bool find_shader(const ShaderView& blob,
                            ShaderView* const out_shader,
                            const char* const* defines = nullptr,
                            const uint32_t define_count = 0,
                            ShaderAttributes* const out_attributes = nullptr)
    {
        if (!out_shader || !blob.data() || blob.size() < sizeof(ShaderBlobHeader) || (!defines && define_count != 0))
        {
            return false;
        }

        for (uint32_t i = 0; i < define_count; i++)
        {
            if (!defines[i])
            {
                return false;
            }
        }

        std::span<const std::byte> remaining = blob;
        ShaderBlobHeader header{};
        detail::read_value(&remaining, &header);
        if (header.magic != SHADER_BLOB_MAGIC || header.version != SHADER_BLOB_VERSION)
        {
            return false;
        }

        for (uint64_t i = 0; i < header.shader_count; i++)
        {
            ShaderBlobEntry entry{};
            const char* define_list = nullptr;
            std::span<const std::byte> attributes;
            if (!read_entry(&remaining, &entry, &define_list) ||
                !detail::read_bytes(&remaining, entry.attribute_metadata_size, &attributes))
            {
                return false;
            }

            bool match = true;
            for (uint32_t requested = 0; requested < define_count; requested++)
            {
                const std::string_view requested_define = defines[requested];
                bool found = false;
                const char* define_cursor = define_list;
                for (uint32_t d = 0; d < entry.define_count; d++)
                {
                    const std::string_view entry_define = define_cursor;
                    if (entry_define == requested_define)
                    {
                        found = true;
                        break;
                    }
                    define_cursor += entry_define.size() + 1;
                }
                if (!found)
                {
                    match = false;
                    break;
                }
            }

            if (match)
            {
                if (!set_shader_view(blob, entry, out_shader))
                {
                    return false;
                }
                if (out_attributes)
                {
                    out_attributes->m_bytes = attributes;
                }
                return true;
            }
        }

        return false;
    }

private:
    static bool read_entry(std::span<const std::byte>* const remaining,
                           ShaderBlobEntry* const out_entry,
                           const char** const out_defines)
    {
        if (!detail::read_value(remaining, out_entry))
        {
            return false;
        }
        *out_defines = reinterpret_cast<const char*>(remaining->data());

        for (uint32_t i = 0; i < out_entry->define_count; i++)
        {
            std::string_view define;
            if (!detail::read_cstr(remaining, &define))
            {
                return false;
            }
        }
        return true;
    }

    static bool set_shader_view(const ShaderView& blob, const ShaderBlobEntry& entry, ShaderView* const out_shader)
    {
        if (entry.offset > blob.size() || entry.size > blob.size() - entry.offset)
        {
            return false;
        }

        *out_shader = blob.subspan(entry.offset, entry.size);
        return true;
    }
};
} // namespace SXC
