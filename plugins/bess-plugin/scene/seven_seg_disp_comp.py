from bessplug.api import scene_v2
from bessplug.api.asset_manager import AssetManager, TextureAssetID
from bessplug.api.common import vec2, vec3, vec4
from bessplug.api.scene.renderer import SubTexture
from bessplug.api.sim_engine import LogicState


_tex_id: TextureAssetID | None = None
_sub_textures: list[SubTexture] = []
_tex_draw_size = vec2(64, 117)
_load_failed = False


def _ensure_subtextures() -> bool:
    global _tex_id, _tex_draw_size, _load_failed
    if _sub_textures:
        return True
    if _load_failed:
        return False

    if _tex_id is None:
        _tex_id = AssetManager.register_texture_asset(
            "assets/images/7-seg-display-tilemap.png"
        )

    tex = AssetManager.get_texture_asset(_tex_id)
    if tex is None:
        _load_failed = True
        return False

    margin = 4
    size = vec2(128, 234)
    coords = [
        vec2(0, 0),
        vec2(1, 0),
        vec2(2, 0),
        vec2(3, 0),
        vec2(4, 0),
        vec2(0, 1),
        vec2(1, 1),
        vec2(2, 1),
    ]
    for coord in coords:
        _sub_textures.append(SubTexture.create(tex, coord, size, margin, vec2(1, 1)))

    tex_size = _sub_textures[0].size
    if tex_size.x > 0:
        _tex_draw_size = vec2(64, 64 * (tex_size.y / tex_size.x))
    return True


def _cleanup_subtextures() -> None:
    global _tex_id, _load_failed
    _sub_textures.clear()
    _tex_id = None
    _load_failed = False


def _draw_seven_seg(ctx: scene_v2.NodeDrawCtx) -> None:
    renderer = ctx.renderer
    if renderer is None or not _ensure_subtextures():
        return

    pick_id = ctx.picking_id.asUint64()
    pos = vec3(ctx.body_center.x, ctx.body_center.y, ctx.content_z)

    renderer.draw_sub_textured_quad(
        pos,
        _tex_draw_size,
        vec4(1, 1, 1, 1),
        pick_id,
        _sub_textures[0],
        0,
    )

    lit_pos = vec3(ctx.body_center.x, ctx.body_center.y, ctx.content_z + 0.0005)
    for idx, port_state in enumerate(ctx.input_states):
        seg_index = idx + 1
        if port_state.state == LogicState.HIGH and seg_index < len(_sub_textures):
            renderer.draw_sub_textured_quad(
                lit_pos,
                _tex_draw_size,
                vec4(1, 1, 1, 1),
                pick_id,
                _sub_textures[seg_index],
                0,
            )


def register_seven_seg_display(owner_plugin: str) -> None:
    scene_v2.register_component_extension(
        "Seven Segment Display",
        min_body_size=vec2(72, 124),
        draw_body=_draw_seven_seg,
        on_cleanup=_cleanup_subtextures,
        owner_plugin=owner_plugin,
    )
