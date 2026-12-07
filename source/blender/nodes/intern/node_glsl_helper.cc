// This is a singleton that makes it easier for any nodes that utilizes custom GLSL code
#include "BLI_string.h"
#include "BLI_string_ref.hh"
#include "BLI_uuid.h"
#include "DNA_uuid_types.h"
#include "NOD_glsl_helper.hh"
#include "gpu_material_library.hh"

#include <regex>
#include <string>
namespace {

const std::unordered_map<std::string, GlslUniformType> to_uniform_lookup = {
    {"float", GlslUniformType::FLOAT},
    {"int", GlslUniformType::INT},
    {"bool", GlslUniformType::BOOL},
    {"vec2", GlslUniformType::VEC2},
    {"vec3", GlslUniformType::VEC3},
    {"vec4", GlslUniformType::VEC4},
    {"sampler2D", GlslUniformType::SAMPLER2D}};

const std::unordered_map<std::string, GlslQualifierType> to_qualifier_lookup = {
    {"in", GlslQualifierType::IN}, {"out", GlslQualifierType::OUT}};

GlslUniformType to_uniform_enum(const std::string &str)
{
  auto it = to_uniform_lookup.find(str);
  if (it != to_uniform_lookup.end()) {
    return it->second;
  }
  return GlslUniformType::UNDEFINED;
}

GlslQualifierType to_qualifier_enum(const std::string &str)
{
  auto it = to_qualifier_lookup.find(str);
  if (it != to_qualifier_lookup.end()) {
    return it->second;
  }
  return GlslQualifierType::IN;
}

std::string remove_comments(const std::string &source)
{
  const std::regex regex_rm_comment(R"(/\*[\s\S]*?\*/|//.*)");
  return std::regex_replace(source, regex_rm_comment, "");
}

struct ProcessResult {
  std::string code;
  bool main_found = false;
};
// This function does *a lot* of processing:
// - Attempts to prevent collisions by appending functions with an id,
// so similarly named ones in other shader files wont cause errors.
// - Defining function signatures on top of the GLSL code, to prevent undefined errors,
// which is important because the order of #includes may be out of order.
// - Moving global structs & variables on top of the GLSL code,
// to prevent undefined errors, which is important because the order of #includes may be out of
// order. Though that would need to be addressed later because of technical limitations with regex.
// So it's advised to not define structs, or global variables in #includes, just only utility
// functions for now.
ProcessResult uniqueify_code(std::string source, std::string &append_id, bool ignore_main = false)
{
  const std::regex regex_func(R"(\b[a-zA-Z_]\w*\s+([a-zA-Z_]\w*)\s*\([^)]*\)\s*\{)");
  ProcessResult result;

  std::vector<std::string> func_sig;
  std::vector<std::string> found_functions;

  auto iter = std::sregex_iterator(source.begin(), source.end(), regex_func);
  auto iter_end = std::sregex_iterator();
  size_t found_functions_str_len = 0;

  for (std::sregex_iterator i = iter; i != iter_end; ++i) {
    std::smatch match = *i;
    auto match_str = match[1].str();
    if (match_str == "main") {
      result.main_found = true;
    }
    if (match_str == "main" && ignore_main) {
      // put a dummy function in otherwise some weird bullshit will happen
      // with the regex
      match_str="dummydummypleasework";
      // continue;
    }
    found_functions.push_back(match_str);
    found_functions_str_len += match_str.length();

    auto full_func_str = match[0].str();
    full_func_str.back() = ';';
    func_sig.push_back(full_func_str);
  }
  {
    std::string shader_header;
    size_t str_len = 0;
    for (auto &i : func_sig) {
      str_len += i.length() + 1;
    }
    shader_header.reserve(str_len);
    for (auto &i : func_sig) {
      shader_header += i;
      shader_header += '\n';
    }
    source = shader_header + source;
  }
  std::string parsed_pattern;
  /// 8 for
  /// "\\b(" * 2
  auto found_function_size = found_functions.size();
  auto or_pattern_count = found_function_size - 1;
  parsed_pattern.reserve(8 + found_functions_str_len + or_pattern_count);
  parsed_pattern += R"(\b()";
  size_t or_pattern_inc = 0;
  for (const auto &i : found_functions) {
    parsed_pattern += i;
    if (or_pattern_inc < or_pattern_count) {
      parsed_pattern += "|";
    }
    or_pattern_inc += 1;
  }
  parsed_pattern += R"()\b)";
  result.code = std::regex_replace(source, std::regex(parsed_pattern), "$1_" + append_id);
  return result;
}

std::vector<std::string> parse_void_functions(const std::string &source)
{
  const std::regex regex_void_func(R"(\bvoid\s+([a-zA-Z_][a-zA-Z0-9_]*)\s*\()");
  std::vector<std::string> functions;

  auto iter = std::sregex_iterator(source.begin(), source.end(), regex_void_func);
  auto iter_end = std::sregex_iterator();

  for (std::sregex_iterator j = iter; j != iter_end; ++j) {
    std::smatch function_name = *j;
    functions.push_back(function_name[1].str());
  }

  return functions;
}

std::vector<GlslUniform> parse_uniform_material(const std::string &source,
                                                const std::string shader_name)
{

  const std::regex regex_func(R"((\w+)[ \t\r\n]+)" + shader_name + R"([ \t\r\n]*\(([^)]*)\))");
  const std::regex regex_param(
      R"((?:(in|out|inout)[ \t\r\n]+)?([A-Za-z_]\w*(?:[ \t\r\n]*\[[ \t\r\n]*\w*[ \t\r\n]*\])?)[ \t\r\n]+([A-Za-z_]\w*)(?:[ \t\r\n]*\[[ \t\r\n]*\w*[ \t\r\n]*\])?)");
  std::smatch func_match;
  std::vector<GlslUniform> uniforms;

  if (std::regex_search(source, func_match, regex_func)) {
    auto raw_params = func_match[2].str();
    auto param_start = std::sregex_iterator(raw_params.begin(), raw_params.end(), regex_param);
    auto param_end = std::sregex_iterator();

    for (std::sregex_iterator j = param_start; j != param_end; ++j) {
      std::smatch match = *j;
      auto qualifier = match[1].matched ? match[1].str() : "none";
      auto type = match[2].str();
      auto name = match[3].str();
      GlslUniform uniform;
      uniform.type = to_uniform_enum(type);
      uniform.qualifier = to_qualifier_enum(qualifier);
      STRNCPY(uniform.name, name.c_str());
      uniforms.push_back(uniform);
    }
  }
  return uniforms;
}

std::vector<GlslUniform> parse_uniforms(const std::string &source)
{
  std::vector<GlslUniform> uniforms;
  // regex for single-line uniforms
  const std::regex uniform_regex(
      R"(\buniform\s+([a-zA-Z0-9_]+)\s+([a-zA-Z0-9_]+)(?:\s*=\s*([^;]+))?\s*;)");
  // regex for extracting values in the uniform
  const std::regex uniform_value_regex(R"([^(),\s]+(?=[^()]*\)))");

  auto src_start = std::sregex_iterator(source.begin(), source.end(), uniform_regex);
  auto src_end = std::sregex_iterator();

  for (std::sregex_iterator i = src_start; i != src_end; ++i) {
    std::smatch match = *i;
    GlslUniform uniform;
    uniform.type = to_uniform_enum(match[1].str());
    auto uniform_name = match[2].str();
    STRNCPY(uniform.name, uniform_name.c_str());

    if (match[3].matched) {
      std::string val = match[3].str();
      std::vector<std::string> values(std::regex_token_iterator<std::string::iterator>(
                                          val.begin(), val.end(), uniform_value_regex),
                                      std::regex_token_iterator<std::string::iterator>());
      size_t value_size = values.size();

      switch (uniform.type) {
        case GlslUniformType::BOOL: {
          size_t found = val.find("true");
          uniform.value.value_bool = found != std::string::npos;
          uniform.contains_value = true;
          break;
        }
        case GlslUniformType::FLOAT: {
          if (value_size == 0) {
            uniform.value.value_float = std::stof(val);
          }
          else {
            uniform.value.value_float = std::stof(values[0]);
          }
          uniform.contains_value = true;
          break;
        }
        case GlslUniformType::INT: {
          if (value_size == 0) {
            uniform.value.value_int = std::stoi(val);
          }
          else {
            uniform.value.value_int = std::stoi(values[0]);
          }
          uniform.contains_value = true;
          break;
        }
        case GlslUniformType::VEC2: {
          float x = std::stof(values[0]);
          float y = x;
          if (value_size != 0) {
            y = std::stof(values[1]);
          }
          uniform.value.value_vec2[0] = x;
          uniform.value.value_vec2[1] = y;
          uniform.contains_value = true;
          break;
        }
        case GlslUniformType::VEC3: {
          float x = std::stof(values[0]);
          float y = x;
          float z = x;
          if (value_size != 0) {
            y = std::stof(values[1]);
            z = std::stof(values[2]);
          }
          uniform.value.value_vec3[0] = x;
          uniform.value.value_vec3[1] = y;
          uniform.value.value_vec3[2] = z;
          uniform.contains_value = true;
          break;
        }
      }
    }
    uniforms.push_back(uniform);
  }

  return uniforms;
}
}  // namespace

NodeGlslHelper::NodeGlslHelper()
    : compositor_shader_data_map{},
      material_shader_data_map{},
      compositor_shader_cb_map{},
      material_shader_cb_map{},
      blank_tex(nullptr)
{
}

ShaderMap *NodeGlslHelper::shader_data_from_type(ShaderType shader_type)
{
  switch (shader_type) {
    case ShaderType::COMPOSITOR: {
      return &compositor_shader_data_map;
    }
    case ShaderType::MATERIAL: {
      return &material_shader_data_map;
    }
  }
  return &compositor_shader_data_map;
}

ShaderCallbackMap *NodeGlslHelper::shader_cb_from_type(ShaderType shader_type)
{
  switch (shader_type) {
    case ShaderType::COMPOSITOR: {
      return &compositor_shader_cb_map;
    }
    case ShaderType::MATERIAL: {
      return &compositor_shader_cb_map;
    }
  }
  return &compositor_shader_cb_map;
}

std::vector<std::string> NodeGlslHelper::get_loaded_shaders_names(ShaderType shader_type)
{
  ShaderMap *shader_map = shader_data_from_type(shader_type);
  std::vector<std::string> loaded_shaders;
  for (const auto &value : *shader_map) {
    loaded_shaders.push_back(value.first);
  };
  return loaded_shaders;
}

InMemoryShaderData *NodeGlslHelper::get_shader(const char *shader_name,
                                               ShaderType shader_type,
                                               bool auto_create)
{
  ShaderMap *shader_map = shader_data_from_type(shader_type);
  if (shader_map->find(shader_name) == shader_map->end() && !auto_create) {
    return nullptr;
  }
  return &(*shader_map)[shader_name];
}

void NodeGlslHelper::remove_shader(const char *shader_name, ShaderType shader_type)
{
  auto memshader = get_shader(shader_name, shader_type, false);
  if (memshader == nullptr) {
    return;
  }

  GPU_SHADER_FREE_SAFE(memshader->shader);
  remove_runtime_shader_source(memshader->material_filename.c_str(),
                               memshader->material_entry_point.c_str());

  for (const auto &i : memshader->void_functions) {
    remove_runtime_shader_source(nullptr, i.c_str());
  }

  shader_data_from_type(shader_type)->erase(shader_name);
  shader_cb_from_type(shader_type)->erase(shader_name);
}

InMemoryShaderData *NodeGlslHelper::set_shader(const char *shader_name,
                                               const char *code,
                                               ShaderType shader_type)
{
  InMemoryShaderData *memshader = get_shader(shader_name, shader_type, true);
  // generate a uid for this run
  std::string generated_uid_str;
  {
    auto uuid = BLI_uuid_generate_random();
    char uuid_str[37];
    BLI_snprintf(uuid_str,
                 UUID_STRING_SIZE,
                 "%08x_%04x_%04x_%02x%02x_%02x%02x%02x%02x%02x%02x",
                 uuid.time_low,
                 uuid.time_mid,
                 uuid.time_hi_and_version,
                 uuid.clock_seq_hi_and_reserved,
                 uuid.clock_seq_low,
                 uuid.node[0],
                 uuid.node[1],
                 uuid.node[2],
                 uuid.node[3],
                 uuid.node[4],
                 uuid.node[5]);
    generated_uid_str = std::string(uuid_str);
  }

  auto buffer_str = remove_comments(code);

  if (shader_type == ShaderType::COMPOSITOR) {
    auto result = uniqueify_code(buffer_str, generated_uid_str, true);
    buffer_str = std::move(result.code);
    const auto define_header =
        "#define PIXEL_UV (gl_GlobalInvocationID.xy)\n"
        "#define UV (vec2(gl_GlobalInvocationID.xy) + vec2(0.5)) / vec2(imageSize(output_img))\n"
        "#define OUTPUT(colour) imageStore(output_img, ivec2(gl_GlobalInvocationID.xy), "
        "colour);\n";

    const std::regex layout_header_regex(
        R"(^[^\/\n]*layout\s*\(\s*local_size_x\s*=\s*(\d+)\s*,\s*local_size_y\s*=\s*(\d+)\s*,\s*local_size_z\s*=\s*(\d+)\s*\)\s*in\s*;)",
        std::regex_constants::ECMAScript | std::regex_constants::multiline);

    auto layout_header = "layout(binding=0,rgba16f) uniform image2D output_img;\n";

    // determine if we're using a custom layout
    if (!std::regex_search(buffer_str, layout_header_regex)) {
      // just append our own
      layout_header =
          "layout(binding=0,rgba16f) uniform image2D output_img;\n"
          "layout(local_size_x = 16, local_size_y = 16, local_size_z = 1) in;\n";
    }

    GPUShader *shader = GPU_shader_create_compute(
        buffer_str.c_str(), layout_header, define_header, "");

    if (shader == nullptr) {
      return nullptr;
    }

    GPU_SHADER_FREE_SAFE(memshader->shader);
    memshader->uid = generated_uid_str;
    memshader->material_entry_point =
        "main";  // Useless to add, but this is a valid way of checking if the shader was
                 // successfully created or not. Well, at least for the first time, since these are
                 // hot-reloadble shaders.
    memshader->shader = shader;
    memshader->uniforms = parse_uniforms(buffer_str);
  }
  else {
    auto result = uniqueify_code(buffer_str, generated_uid_str, false);
    if (!result.main_found) {
      return nullptr;
    }
    buffer_str = std::move(result.code);

    remove_runtime_shader_source(memshader->material_filename.c_str(),
                                 memshader->material_entry_point.c_str());

    for (const auto &i : memshader->void_functions) {
      remove_runtime_shader_source(nullptr, i.c_str());
    }

    std::string main_sig = "main_" + generated_uid_str;
    memshader->uid = generated_uid_str;
    // get the list of functions with a VOID return type, because those are going to be
    // registered and need to be tracked
    memshader->void_functions = parse_void_functions(buffer_str);
    memshader->material_entry_point = main_sig;
    memshader->material_src = preprocess_source(buffer_str);
    memshader->material_filename = std::string("gpu_shader_material_") + main_sig + ".glsl";
    // memshader->material_filepath = std::string("/internal/gpu_shader_material_") + main_sig +
    //                                ".glsl";
    memshader->uniforms = parse_uniform_material(buffer_str, main_sig);

    add_runtime_shader_source(memshader->material_src.c_str(),
                              memshader->material_filename.c_str(),
                              memshader->material_filename.c_str());
  }

  return memshader;
}

void NodeGlslHelper::add_callback(const char *shader_name,
                                  int32_t node_id,
                                  ShaderType shader_type,
                                  std::function<void()> callback)
{
  ShaderCallbackMap *cb_map = shader_cb_from_type(shader_type);
  (*cb_map)[shader_name][node_id] = callback;
}

void NodeGlslHelper::remove_callback(const char *shader_name,
                                     int32_t node_id,
                                     ShaderType shader_type)
{
  ShaderCallbackMap *cb_map = shader_cb_from_type(shader_type);
  (*cb_map)[shader_name].erase(node_id);
}

void NodeGlslHelper::fire_callback(const char *shader_name,
                                   int32_t node_id,
                                   ShaderType shader_type)
{
  ShaderCallbackMap *cb_map = shader_cb_from_type(shader_type);
  auto map = (*cb_map)[shader_name];
  auto cb = map.find(node_id);
  if (cb == map.end()) {
    return;
  }
  cb->second();
}

void NodeGlslHelper::fire_callback(const char *shader_name, ShaderType shader_type)
{
  ShaderCallbackMap *cb_map = shader_cb_from_type(shader_type);
  // The callback map is cloned. It is too risky to loop via reference because those callbacks may
  // do "remove_callback" or "add_callback" whuch interferes with the loop
  auto map = (*cb_map)[shader_name];
  for (const auto value : map) {
    value.second();
  }
}

// Returns a placeholder sampler2D
GPUTexture *NodeGlslHelper::placeholder_sampler2d_tex()
{
  if (blank_tex != nullptr) {
    return blank_tex;
  }
  blank_tex = GPU_texture_create_2d("blank_sampler_tex_image",
                                    1,
                                    1,
                                    1,
                                    GPU_RGBA8,
                                    GPU_TEXTURE_USAGE_SHADER_READ | GPU_TEXTURE_USAGE_ATTACHMENT,
                                    nullptr);
  return blank_tex;
}
NodeGlslHelper global_glsl_helper;
