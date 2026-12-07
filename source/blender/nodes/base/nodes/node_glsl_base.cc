#include "BKE_global.hh"
#include "BKE_main.hh"
#include "BKE_node_runtime.hh"
#include "BKE_screen.hh"
#include "ED_screen.hh"

#include "DNA_material_types.h"
#include "NOD_socket.hh"

#include "node_util.hh"

#include "BLI_string.h"
#include "NOD_glsl_base.hh"
#include "UI_interface.hh"

#include <functional>
#include <unordered_set>

std::unordered_set<int32_t> evaluated_nodes;

namespace {
void setup_node_declaration_ex(nodes::NodeDeclarationBuilder &b,
                               std::vector<GlslUniform> &uniforms)
{
  for (const GlslUniform &uniform : uniforms) {
    switch (uniform.type) {
      case GlslUniformType::BOOL: {
        auto &builder = uniform.qualifier == GlslQualifierType::IN ?
                            b.add_input<nodes::decl::Bool>(uniform.name) :
                            b.add_output<nodes::decl::Bool>(uniform.name);

        builder.default_value(uniform.contains_value ? uniform.value.value_bool : false);
        break;
      }
      case GlslUniformType::FLOAT: {
        auto &builder = uniform.qualifier == GlslQualifierType::IN ?
                            b.add_input<nodes::decl::Float>(uniform.name) :
                            b.add_output<nodes::decl::Float>(uniform.name);

        builder.default_value(uniform.contains_value ? uniform.value.value_float : 0.0);
        break;
      }
      case GlslUniformType::INT: {
        auto &builder = uniform.qualifier == GlslQualifierType::IN ?
                            b.add_input<nodes::decl::Int>(uniform.name) :
                            b.add_output<nodes::decl::Int>(uniform.name);

        builder.default_value(uniform.contains_value ? uniform.value.value_int : 0);
        break;
      }
      case GlslUniformType::VEC2: {
        auto &builder = uniform.qualifier == GlslQualifierType::IN ?
                            b.add_input<nodes::decl::Vector>(uniform.name) :
                            b.add_output<nodes::decl::Vector>(uniform.name);

        builder.default_value(
            uniform.contains_value ?
                float3{uniform.value.value_vec2[0], uniform.value.value_vec2[1], 0.0} :
                float3{0.0, 0.0, 0.0});
        break;
      }
      case GlslUniformType::VEC3: {
        auto &builder = uniform.qualifier == GlslQualifierType::IN ?
                            b.add_input<nodes::decl::Vector>(uniform.name) :
                            b.add_output<nodes::decl::Vector>(uniform.name);

        builder.default_value(uniform.contains_value ? float3{uniform.value.value_vec3[0],
                                                              uniform.value.value_vec3[1],
                                                              uniform.value.value_vec3[2]} :
                                                       float3{0.0, 0.0, 0.0});
        break;
      }
      case GlslUniformType::VEC4: {
        // Vec4's are interpreted as colours, for now.
        auto &builder = uniform.qualifier == GlslQualifierType::IN ?
                            b.add_input<nodes::decl::Color>(uniform.name) :
                            b.add_output<nodes::decl::Color>(uniform.name);

        // builder.default_value(uniform.contains_value ? float3{uniform.value.value_vec3[0],
        //                                                       uniform.value.value_vec3[1],
        //                                                       uniform.value.value_vec3[2]} :
        //                                                float3{0.0, 0.0, 0.0});
        break;
      }
      case GlslUniformType::SAMPLER2D: {
        b.add_input<nodes::decl::Color>(uniform.name);
        break;
      }
    }
  }
}

void glsl_node_copy_uniforms_to_internal(NodeGlslBase *storage, ShaderType shader_type)
{
  auto shader = global_glsl_helper.get_shader(storage->shader_name, shader_type);
  int uniform_len = 0;

  for (const auto &i : shader->uniforms) {
    if (uniform_len == 32) {
      break;
    }
    auto internal_uniforms = &storage->uniforms[uniform_len];
    internal_uniforms->type = i.type;
    internal_uniforms->qualifier = i.qualifier;
    STRNCPY(internal_uniforms->name, i.name);
    uniform_len++;
  }

  storage->uniform_size = uniform_len;
}
}  // namespace

void default_to_stored_uniforms(nodes::NodeDeclarationBuilder &b, NodeGlslBase *storage)
{
  std::vector<GlslUniform> uniforms = {};
  for (int i; i < storage->uniform_size; i++) {
    const auto &stored_uniform = storage->uniforms[i];

    GlslUniform g_uniform;
    g_uniform.type = static_cast<GlslUniformType>(stored_uniform.type);
    g_uniform.qualifier = static_cast<GlslQualifierType>(stored_uniform.qualifier);
    g_uniform.contains_value = false;
    STRNCPY(g_uniform.name, stored_uniform.name);

    uniforms.push_back(g_uniform);
  }
  setup_node_declaration_ex(b, uniforms);
}

void glsl_node_declare(nodes::NodeDeclarationBuilder &b,
                       NodeGlslBase *storage,
                       ShaderType shader_type,
                       std::function<bNode *()> callback_get_node,
                       std::function<void()> callback_post)
{
  const bNode *node = b.node_or_null();
  if (node == nullptr) {
    return;
  }
  int32_t node_id = node->identifier;
  InMemoryShaderData *shader = nullptr;

  if (storage->shader_name[0] == '\0') {
    // this is odd as fuck!
    return;
  }

  shader = global_glsl_helper.get_shader(storage->shader_name, shader_type);

  if (evaluated_nodes.find(node_id) != evaluated_nodes.end()) {
    if (shader != nullptr) {
      setup_node_declaration_ex(b, shader->uniforms);
    }
    else {
      default_to_stored_uniforms(b, storage);
    }
    return;
  }

  if (shader == nullptr || shader->material_entry_point.empty()) {
    // default to copied uniforms from the last time the shader was working
    // to avoid destroying node links
    default_to_stored_uniforms(b, storage);
  }
  else {
    glsl_node_copy_uniforms_to_internal(storage, shader_type);
    setup_node_declaration_ex(b, shader->uniforms);
  }

  global_glsl_helper.add_callback(
      storage->shader_name, node_id, shader_type, [callback_get_node, shader_type, callback_post] {
        // Callback for shader updates
        auto node = callback_get_node();
        if (node == nullptr) {
          return;
        }
        evaluated_nodes.erase(node->identifier);
        auto storage = (NodeGlslBase *)node->storage;
        bNodeTypeHandle typeinfo = *node->typeinfo;
        build_node_declaration(typeinfo, *node->runtime->declaration, &node->owner_tree(), node);
        node_verify_sockets(&node->owner_tree(), node, true);
        // Tag to force redraw
        // (oof may run so much times)
        auto sh_type = reinterpret_cast<ShaderType>(shader_type);
        if (sh_type == ShaderType::MATERIAL) {
          LISTBASE_FOREACH (bScreen *, screen, &G.main->screens) {
            LISTBASE_FOREACH (ScrArea *, area, &screen->areabase) {
              if (area && area->spacetype == SPACE_VIEW3D) {
                ED_region_tag_redraw(BKE_area_find_region_active_win(area));
              }
            }
          }
        }

        if (callback_post != nullptr) {
          callback_post();
        }
        return;
      });

  evaluated_nodes.insert(node_id);
}

void glsl_node_draw_buttons(uiLayout *layout, bContext * /*C*/, PointerRNA *ptr)
{
  // uiItemR(layout, ptr, "shader_name", UI_ITEM_NONE, "", ICON_NONE);
}

void glsl_node_free(bNode *node, ShaderType shader_type, bke::NODE_FREE_REASON free_reason)
{
  if (node->storage) {
    auto storage = (NodeGlslBase *)node->storage;
    evaluated_nodes.erase(node->identifier);
    MEM_freeN(node->storage);
  }
}
