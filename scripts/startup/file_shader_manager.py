"""
Manages file shaders for fluorescent
"""

import os
from pathlib import Path

import bpy
from bpy.app.handlers import persistent
from bpy.path import *
from fluorescent.shaders import *


class ShaderType:
    COMP = 0
    MAT = 1


class LoadedShader:
    ts = 0.0
    type = 0
    name = ""


class State:
    ignore_lib = {}
    loaded_shaders = {}

    def reset(self):
        self.ignore_lib = {}
        self.loaded_shaders = {}


state = State()


def load_shaders_ex(path) -> bool:
    has_loaded_shader = False
    dir = Path(path)
    files = [f for f in dir.rglob("*.glsl") if f.is_file()]
    for file in files:
        if (
            file in state.loaded_shaders
            and file.stat().st_mtime == state.loaded_shaders[file].ts
        ):
            has_loaded_shader = True
            continue
        glsl_file_name = file.stem
        shader_type = ShaderType.COMP

        if glsl_file_name.startswith("mat"):
            shader_type = ShaderType.MAT
        # read to the right of cmp_* or mat_* prefixes
        name_sep = glsl_file_name.split("_")[1:]
        sh_name = " ".join(name_sep)
        code = open(file).read()

        set_shader(sh_name, code, shader_type)

        loaded_shader_info = LoadedShader()
        loaded_shader_info.ts = file.stat().st_mtime
        loaded_shader_info.type = shader_type
        loaded_shader_info.name = sh_name
        state.loaded_shaders[file] = loaded_shader_info
        has_loaded_shader = True

    return has_loaded_shader


def unload_shaders():
    for shader in state.loaded_shaders.values():
        remove_shader(shader.name, shader.type)


def load_shaders():
    load_shaders_ex(Path(bpy.data.filepath).parents[0])
    for lib in bpy.data.libraries:
        if lib in state.ignore_lib:
            continue
        if not load_shaders_ex(Path(os.path.abspath(abspath(lib.filepath))).parents[0]):
            # ignore path because there is no shader to be found
            state.ignore_lib[lib] = True


class WindowModal(bpy.types.Operator):
    bl_idname = "wm.shader_fs_manager"
    bl_label = "shader fs manager"

    def modal(self, context, event):
        if event.type == "WINDOW_ACTIVATE":
            load_shaders()
        return {"PASS_THROUGH"}

    def invoke(self, context, event):
        context.window_manager.modal_handler_add(self)
        return {"RUNNING_MODAL"}


@persistent
def on_file_loaded(dummy):
    print("Shader Runtime loading for:", bpy.data.filepath)
    unload_shaders()
    state.reset()
    if bpy.data.filepath == "":
        return
    load_shaders()
    bpy.ops.wm.shader_fs_manager("INVOKE_DEFAULT")


def register():
    bpy.utils.register_class(WindowModal)
    if on_file_loaded not in bpy.app.handlers.load_post:
        bpy.app.handlers.load_post.append(on_file_loaded)


def unregister():
    bpy.utils.unregister_class(WindowModal)
    if on_file_loaded in bpy.app.handlers.load_post:
        bpy.app.handlers.load_post.remove(on_file_loaded)


if __name__ == "__main__":
    register()
