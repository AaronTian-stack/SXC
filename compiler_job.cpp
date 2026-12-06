#include "compiler_job.h"

#include <tbb/concurrent_hash_map.h>
#include <tbb/concurrent_vector.h>
#include <tbb/enumerable_thread_specific.h>
#include <tbb/parallel_for_each.h>
#include <tbb/parallel_pipeline.h>
#include <filesystem>
#include <fstream>
#include <functional>
#include <mutex>
#include <set>
#include <sstream>
#include <stdexcept>

#include <magic_enum/magic_enum.hpp>

#include <argparse/argparse.hpp>

#include "slang_shader_compiler.h"

#include "shader_blob.h"

using namespace SXC;

namespace
{
std::string shader_target_name(const ShaderType type, const ShaderModel model)
{
    // e.g. vs_6_6 from vs and SM_6_6
    return std::string(magic_enum::enum_name(type)) + std::string(magic_enum::enum_name(model).substr(2));
}

std::string compute_input_hash(const std::vector<CompilerInput>& inputs)
{
    constexpr std::hash<std::string_view> hasher;
    size_t combined_hash = 0;
    const auto combine = [&combined_hash](const size_t hash)
    {
        // Boost hash combine
        combined_hash ^= hash + 0x9e3779b9 + (combined_hash << 6) + (combined_hash >> 2);
    };

    for (const auto& input : inputs)
    {
        for (const auto& define : input.defines)
        {
            combine(hasher(define));
        }
        for (const auto& include : input.includes)
        {
            combine(hasher(include));
        }
        combine(hasher(input.path));
        combine(hasher(input.entry_point));
        combine(input.optimization);
        combine(input.flags);
    }

    std::ostringstream oss;
    oss << std::hex << combined_hash;
    return oss.str();
}

fs::path meta_file_path(const fs::path& output_path)
{
    fs::path path = output_path;
    path += ".meta";
    return path;
}

bool write_meta_file(const fs::path& output_path,
                     const std::string& input_hash,
                     const std::vector<CompilerOutput>& outputs)
{
    std::set<std::string_view> dependencies;
    for (const auto& output : outputs)
    {
        dependencies.insert(output.dependencies.begin(), output.dependencies.end());
    }

    std::ofstream out(meta_file_path(output_path));
    out << input_hash << '\n';
    for (const auto& dependency : dependencies)
    {
        out << dependency << '\n';
    }
    return out.good();
}

bool needs_to_recompile_shader(const fs::path& output_path, const std::vector<CompilerInput>& inputs, const bool force)
{
    if (force || !fs::exists(output_path))
    {
        return true;
    }

    std::ifstream meta(meta_file_path(output_path));
    std::string line;
    if (!std::getline(meta, line) || line != compute_input_hash(inputs))
    {
        return true; // Missing or hash mismatch
    }

    const auto output_time = fs::last_write_time(output_path);
    while (std::getline(meta, line))
    {
        // A dependency that no longer exists was moved or deleted, so let the compiler report it
        std::error_code error;
        const auto dependency_time = fs::last_write_time(line, error);
        if (error || dependency_time > output_time)
        {
            return true;
        }
    }
    return false;
}

bool write_shader_blob(const fs::path& output_path,
                       const std::vector<CompilerOutput>& outputs,
                       const std::vector<CompilerInput>& inputs)
{
    std::ofstream out(output_path, std::ios::binary);
    if (!out.is_open())
    {
        return false;
    }

    const ShaderBlobHeader header{
        .magic = SHADER_BLOB_MAGIC,
        .version = SHADER_BLOB_VERSION,
        .shader_count = outputs.size(),
    };
    out.write(reinterpret_cast<const char*>(&header), sizeof(header));

    uint64_t current_offset = sizeof(ShaderBlobHeader);

    for (size_t i = 0; i < outputs.size(); i++)
    {
        current_offset += sizeof(ShaderBlobEntry);

        const auto& defines = inputs[i].defines;
        for (const auto& def : defines)
        {
            current_offset += def.size() + 1; // Include null terminator
        }
    }

    auto data_offset = current_offset;

    for (size_t i = 0; i < outputs.size(); i++)
    {
        const auto& co = outputs[i];
        const auto& defines = inputs[i].defines;
        ShaderBlobEntry entry{
            .offset = data_offset,
            .size = co.blob->getBufferSize(),
            .define_count = static_cast<uint32_t>(defines.size()),
        };
        out.write(reinterpret_cast<const char*>(&entry), sizeof(entry));

        for (const auto& def : defines)
        {
            assert(def.size() + 1 <= std::numeric_limits<long long>::max());
            out.write(def.c_str(), def.size() + 1); // Include null terminator
        }

        data_offset += co.blob->getBufferSize();
    }

    for (const auto& co : outputs)
    {
        out.write(static_cast<const char*>(co.blob->getBufferPointer()), co.blob->getBufferSize());
    }

    if (!out.good())
    {
        return false;
    }

    return write_meta_file(output_path, compute_input_hash(inputs), outputs);
}

} // namespace

int SXC::parse_config(const CLIInput& input, tbb::concurrent_vector<std::vector<CompilerInput>>* compiler_inputs)
{
    assert(compiler_inputs);
    std::ifstream config_file(input.config_path);
    if (!config_file.is_open())
    {
        fprintf(stderr, "Failed to open config file: %s\n", input.config_path.c_str());
        return -1;
    }

    std::vector<std::vector<std::string>> args;
    std::string line;
    while (std::getline(config_file, line))
    {
        args.emplace_back();
        auto& arg = args.back();
        arg.emplace_back("");

        std::istringstream iss(line);
        std::string token;
        while (iss >> token)
        {
            arg.push_back(token);
        }
    }

    tbb::concurrent_vector<std::pair<size_t, std::string>> parse_errors;

    tbb::parallel_for(static_cast<size_t>(0),
                      args.size(),
                      [&](size_t i)
                      {
                          CompilerInput compiler_input{
                              .includes = input.include_paths,
                              .shader_model = input.shader_model,
                              // shader type determined below
                              .flags = input.embed_debug ? CompilerInput::ShaderFlags::DEBUG
                                                         : CompilerInput::ShaderFlags::NONE,
                              .optimization = input.optimization, // May be overridden by config
                          };

                          const auto& arg = args[i];
                          argparse::ArgumentParser program("config");
                          program.set_prefix_chars("-+/");
                          program.set_assign_chars("=:");
                          program.add_argument("-p", "--path").nargs(1).required();
                          program.add_argument("-e", "--entry-point")
                              .store_into(compiler_input.entry_point) // Store entry point directly
                              .nargs(1);
                          program.add_argument("-d", "--define").default_value(std::vector<std::string>{}).append();
                          program.add_argument("-o", "--optimization").choices("O0", "O1", "O2", "O3").nargs(1);
                          program.add_argument("-st", "--shader-type").choices("vs", "ps", "cs", "lib").required();

                          try
                          {
                              program.parse_args(arg);

                              compiler_input.shader_type =
                                  magic_enum::enum_cast<ShaderType>(program.get<std::string>("--shader-type")).value();

                              if (const auto optimization = program.present<std::string>("--optimization"))
                              {
                                  compiler_input.optimization =
                                      magic_enum::enum_cast<CompilerInput::Optimization>(*optimization).value();
                              }

                              // Enforce entry-point for non-library shaders
                              const auto ep_present = program.present<std::string>("--entry-point");
                              if (compiler_input.shader_type != ShaderType::LIBRARY_SHADER && !ep_present.has_value())
                              {
                                  throw std::runtime_error("-e: required.");
                              }

                              // Could be {1,2,3} format
                              // Strings may get moved out so invalid after expand_defines routine
                              auto defines = program.get<std::vector<std::string>>("--define");

                              std::vector<std::vector<std::string>> parsed_defines;
                              parsed_defines.reserve(defines.size() + input.global_defines.size());
                              auto expand_defines = [&parsed_defines](auto self, std::string& d)
                              {
                                  auto& current_defines_list = parsed_defines.back();

                                  const auto opening = d.find('{');

                                  if (opening == std::string::npos)
                                  {
                                      current_defines_list.push_back(std::move(d));
                                      return;
                                  }

                                  const auto closing = d.find('}', opening);
                                  if (closing == std::string::npos)
                                  {
                                      // The entire line will fail which could cause multiple compiles to be missed
                                      throw std::runtime_error("Missing '}' in define: " + d);
                                  }

                                  size_t current = opening + 1;
                                  while (true)
                                  {
                                      size_t comma = d.find(',', current);
                                      if (comma == std::string::npos || comma > closing)
                                      {
                                          comma = closing;
                                      }
                                      // Precompute the size for the new string to minimize allocations
                                      const size_t prefix_len = opening;
                                      const size_t middle_len = comma - current;
                                      const size_t suffix_len = d.size() - (closing + 1);
                                      std::string new_config;
                                      new_config.reserve(prefix_len + middle_len + suffix_len);

                                      new_config.append(d, 0, prefix_len);
                                      new_config.append(d, current, middle_len);
                                      new_config.append(d, closing + 1, suffix_len);
                                      // Continue expanding other {}
                                      self(self, new_config);

                                      current = comma + 1;
                                      if (comma >= closing)
                                      {
                                          break;
                                      }
                                  }
                              };

                              for (auto& d : input.global_defines)
                              {
                                  parsed_defines.emplace_back();
                                  std::string copy = d;
                                  expand_defines(expand_defines, copy);
                              }

                              for (auto& d : defines)
                              {
                                  parsed_defines.emplace_back();
                                  expand_defines(expand_defines, d);
                              }

                              // Make compiler input for all combinations of defines
                              std::vector<CompilerInput> inputs;
                              auto generate_combinations = [&parsed_defines, &inputs, &compiler_input, &program](
                                                               auto self, std::vector<std::string>& per_compile_defines)
                              {
                                  if (per_compile_defines.size() == parsed_defines.size())
                                  {
                                      CompilerInput input_copy = compiler_input;
                                      input_copy.path = program.get<std::string>("--path");
                                      input_copy.defines = per_compile_defines;
                                      inputs.push_back(std::move(input_copy));
                                      return;
                                  }
                                  for (const auto& define : parsed_defines[per_compile_defines.size()])
                                  {
                                      // Recursively generate combinations
                                      per_compile_defines.push_back(define);
                                      self(self, per_compile_defines);
                                      // Backtrack
                                      per_compile_defines.pop_back();
                                  }
                              };

                              std::vector<std::string> per_compile_defines;
                              generate_combinations(generate_combinations, per_compile_defines);

                              compiler_inputs->push_back(std::move(inputs));
                          }
                          catch (const std::exception& err)
                          {
                              parse_errors.emplace_back(i + 1, std::string(err.what()));
                          }
                      });

    for (const auto& error : parse_errors)
    {
        fprintf(stderr, "Failed to parse config line: %zu\n\t%s\n", error.first, error.second.c_str());
    }
    return parse_errors.empty() ? 0 : -1;
}

namespace
{
fs::path get_resolved_output_name(const OutputInfo& info,
                                  const fs::path& input_path,
                                  const std::string& output_dir,
                                  const ShaderIR ir_format)
{
    // SXC always writes a shader blob container, even for single-variant shaders.
    fs::path filename = input_path.filename();
    if (filename.has_extension())
    {
        filename.replace_extension();
    }

    filename += "_";
    filename += magic_enum::enum_name(info.st);
    filename += "_";

    const auto sm = magic_enum::enum_name(info.sm);
    assert(!sm.empty());

    filename += sm.substr(sm.find('_') + 1);

    // Library profiles contain multiple entry points so none is appended here.
    if (info.st != ShaderType::LIBRARY_SHADER)
    {
        filename += "_";
        filename += info.entry_point;
    }

    switch (ir_format)
    {
    case ShaderIR::DXBC:
        filename += ".dxbc_blob";
        break;
    case ShaderIR::DXIL:
        filename += ".dxil_blob";
        break;
    case ShaderIR::SPIRV:
        filename += ".spv_blob";
        break;
    default:
        assert(false);
    }

    return fs::path(output_dir) / filename;
}
} // namespace

ShaderResultCount SXC::execute_compilation_job(tbb::concurrent_vector<std::vector<CompilerInput>>* inputs,
                                               const std::string& output_dir,
                                               bool force,
                                               ShaderIR ir_format,
                                               const std::optional<fs::path>& marker_path)
{
    // Go through inputs and just return the same one
    size_t index = 0;
    const auto collect_inputs =
        tbb::make_filter<void, std::vector<CompilerInput>*>(tbb::filter_mode::serial_in_order,
                                                            [&](tbb::flow_control& fc) -> std::vector<CompilerInput>*
                                                            {
                                                                while (index < inputs->size())
                                                                {
                                                                    const auto civ = &(*inputs)[index++];
                                                                    if (!civ->empty())
                                                                    {
                                                                        return civ;
                                                                    }
                                                                }
                                                                fc.stop();
                                                                return nullptr;
                                                            });

    struct OutputPathAndCompilerInputVector
    {
        fs::path output_path;
        std::vector<CompilerInput>* input_vector = nullptr;
    };

    std::atomic_uint64_t skipped_count{0};
    // Check if input needs to be compiled
    const auto filter_shaders = tbb::make_filter<std::vector<CompilerInput>*, OutputPathAndCompilerInputVector>(
        tbb::filter_mode::parallel,
        [&output_dir, &skipped_count, force, ir_format](
            std::vector<CompilerInput>* input) -> OutputPathAndCompilerInputVector
        {
            assert(input); // nullptr should have stopped pipeline from last filter
            assert(!input->empty());

            // Assumes that all inputs are the same shader

            // Check if the shader needs to be compiled
            // Since all inputs are the same shader just with different defines, we can cull entire groups
            // This is done by returning nullptr, which is then ignored by the next filter

            const auto& ci = input->at(0);

            const OutputInfo info{
                .sm = ci.shader_model,
                .st = ci.shader_type,
                .entry_point = ci.entry_point,
            };
            const fs::path input_path = ci.path;
            const fs::path output_path = get_resolved_output_name(info, input_path, output_dir, ir_format);

            if (needs_to_recompile_shader(output_path, *input, force))
            {
                return {.output_path = output_path, .input_vector = input};
            }

            skipped_count += input->size();

            return {};
        });

    struct PathAndOutputs
    {
        fs::path path;
        std::vector<CompilerOutput> output;
        std::vector<CompilerInput>* input_vector;
    };

    tbb::enumerable_thread_specific<SlangShaderCompiler> slang_compilers;
    // Compile shader
    auto compile_shaders = tbb::make_filter<OutputPathAndCompilerInputVector, PathAndOutputs>(
        tbb::filter_mode::parallel,
        [&slang_compilers, ir_format](const OutputPathAndCompilerInputVector& out_and_vector) -> PathAndOutputs
        {
            const auto& out_path = out_and_vector.output_path;
            const auto input_vector = out_and_vector.input_vector;

            if (!input_vector)
            {
                return {};
            }

            std::vector<CompilerOutput> output(input_vector->size());

            tbb::parallel_for(static_cast<size_t>(0),
                              input_vector->size(),
                              [&output, &slang_compilers, input_vector, ir_format](const size_t i)
                              {
                                  const auto& input = (*input_vector)[i];
                                  auto& out = output[i];
                                  const auto success = slang_compilers.local().compile(input, &out, ir_format);

                                  const auto tm = shader_target_name(input.shader_type, input.shader_model);

                                  if (success)
                                  {
                                      printf("Permutation #%zu: Compiling shader: %s %s\n",
                                             i,
                                             input.path.c_str(),
                                             tm.data());
                                  }
                                  else
                                  {
                                      printf("Permutation #%zu: Compiling shader: %s %s %s\n",
                                             i,
                                             input.path.c_str(),
                                             tm.data(),
                                             out.error_message.data());
                                  }
                              });

            return {.path = out_path, .output = std::move(output), .input_vector = input_vector};
        });

    std::atomic_uint64_t succeeded_count{0};
    std::atomic_uint64_t failed_count{0};
    std::once_flag marker_once;
    const auto create_marker = [&marker_path, &marker_once]
    {
        if (!marker_path)
        {
            return;
        }
        std::call_once(marker_once,
                       [&marker_path]
                       {
                           std::ofstream marker(*marker_path, std::ios::app);
                           marker.close();
                           if (!marker)
                           {
                               throw std::runtime_error("Failed to create marker: " + marker_path->string());
                           }
                       });
    };
    auto collect_compile_results = tbb::make_filter<PathAndOutputs, void>(
        tbb::filter_mode::parallel,
        [&failed_count, &succeeded_count, &create_marker](const PathAndOutputs& pa)
        {
            if (pa.input_vector)
            {
                bool any_failed = false;
                for (const auto& co : pa.output)
                {
                    if (!co.error_message.empty())
                    {
                        ++failed_count;
                        any_failed = true;
                    }
                    else
                    {
                        ++succeeded_count;
                    }
                }

                if (!any_failed)
                {
                    create_marker();
                    if (!write_shader_blob(pa.path, pa.output, *pa.input_vector))
                    {
                        printf("Failed to write shader blob to file: %s\n", pa.path.string().c_str());
                        failed_count += pa.output.size();
                        succeeded_count -= pa.output.size();
                    }
                }
            }
        });

    constexpr auto max_tokens = 2;
    parallel_pipeline(max_tokens, collect_inputs, filter_shaders, compile_shaders, collect_compile_results);

    return {
        .succeeded_count = succeeded_count.load(),
        .failed_count = failed_count.load(),
        .skipped_count = skipped_count.load(),
    };
}
