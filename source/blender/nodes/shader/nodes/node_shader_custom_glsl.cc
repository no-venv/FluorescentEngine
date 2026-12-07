/* SPDX-FileCopyrightText: 2026 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

/** \file
 * \ingroup shdnodes
 */

#include "BKE_global.hh"
#include "BKE_main.hh"
#include "BKE_node_runtime.hh"
#include "BLI_listbase.h"
#include "DNA_material_types.h"
#include "DNA_world_types.h"
#include "GPU_material.hh"
#include "GPU_shader.hh"
#include "NOD_glsl_base.hh"
#include "NOD_glsl_helper.hh"
#include "NOD_socket.hh"
#include "RNA_access.hh"

#include "draw_manager_c.hh"
#include "eevee_private.hh"
#include "node_shader_util.hh"
#include "node_util.hh"

const ShaderType MATERIAL_SH_TYPE = ShaderType::MATERIAL;

namespace blender::nodes::node_shader_custom_glsl_cc {

static void node_init(bNodeTree *ntree, bNode *node)
{
  NodeShaderCustomGLSL *tex = MEM_cnew<NodeShaderCustomGLSL>(__func__);
  node->storage = tex;
}

static void node_declare(NodeDeclarationBuilder &b)
{
  const bNode *node = b.node_or_null();
  if (node == nullptr) {
    return;
  }

  int32_t node_id = node->identifier;
  NodeShaderCustomGLSL *storage = (NodeShaderCustomGLSL *)node->storage;
  glsl_node_declare(
      b,
      &storage->base,
      MATERIAL_SH_TYPE,
      [node_id] {
        LISTBASE_FOREACH (World *, world, &G.main->worlds) {
          if (!world->nodetree) {
            continue;
          }
          auto n = world->nodetree->node_by_id(node_id);
          if (n == nullptr) {
            continue;
          }
          return n;
        }
        LISTBASE_FOREACH (Material *, mat, &G.main->materials) {
          if (!mat->nodetree) {
            continue;
          }
          auto n = mat->nodetree->node_by_id(node_id);
          if (n == nullptr) {
            continue;
          }
          return n;
        }
        return static_cast<bNode *>(nullptr);
      },
      [node_id] {
        LISTBASE_FOREACH (World *, world, &G.main->worlds) {
          if (!world->nodetree) {
            continue;
          }
          auto n = world->nodetree->node_by_id(node_id);
          if (n == nullptr) {
            continue;
          }
          GPU_material_mark_force_recompile(world->id.name);
        }
        LISTBASE_FOREACH (Material *, mat, &G.main->materials) {
          if (!mat->nodetree) {
            continue;
          }
          auto n = mat->nodetree->node_by_id(node_id);
          if (n == nullptr) {
            continue;
          }
          GPU_material_mark_force_recompile(mat->id.name);
        }
      });
}

static int gpu_shader_exec_gl(GPUMaterial *mat,
                              bNode *node,
                              bNodeExecData * /*execdata*/,
                              GPUNodeStack *in,
                              GPUNodeStack *out)
{
  GPU_material_flag_set(mat, GPU_MATFLAG_SCREEN_READ);
  GPU_material_flag_set(mat, GPU_MATFLAG_SCREEN_NORMAL_READ);
  auto storage = (NodeShaderCustomGLSL *)node->storage;
  auto base = &storage->base;
  auto shader = global_glsl_helper.get_shader(base->shader_name, MATERIAL_SH_TYPE);
  if (shader == nullptr || shader->material_entry_point.empty()) {
    return false;
  }
  // replace any blank Sampler2D inputs with a placeholder gpu texture
  auto iter = 0;
  for (const auto &i : shader->uniforms) {
    if (i.type == GlslUniformType::SAMPLER2D) {
      if (in[iter].link == nullptr) {
        in[iter].link = GPU_texture(mat, global_glsl_helper.placeholder_sampler2d_tex());
      }
    }
    iter++;
  }
  return GPU_stack_link(mat, node, shader->material_entry_point.c_str(), in, out);
}

}  // namespace blender::nodes::node_shader_custom_glsl_cc

void register_node_type_sh_custom_glsl()
{
  namespace file_ns = blender::nodes::node_shader_custom_glsl_cc;

  static blender::bke::bNodeType ntype;

  sh_node_type_base(&ntype, "ShaderNodeCustomGlsl", SH_NODE_CUSTOM_GLSL);
  ntype.ui_name = "Custom GLSL";
  ntype.ui_description = "";
  ntype.enum_name_legacy = "SHADERNODECUSTOMGLSL";
  ntype.nclass = NODE_CLASS_SHADER;
  ntype.declare = file_ns::node_declare;
  ntype.gpu_fn = file_ns::gpu_shader_exec_gl;
  ntype.draw_buttons = glsl_node_draw_buttons;
  ntype.initfunc = file_ns::node_init;
  ntype.freefunc_verbose = [](bNode *node, bke::NODE_FREE_REASON free_reason) {
    glsl_node_free(node, MATERIAL_SH_TYPE, free_reason);
  };

  blender::bke::node_type_storage(
      &ntype, "NodeShaderCustomGLSL", nullptr, node_copy_standard_storage);
  blender::bke::node_register_type(&ntype);
}
