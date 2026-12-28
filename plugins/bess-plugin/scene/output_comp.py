from bessplug.api import scene_v2
from bessplug.api.common import theme, vec2, vec3
from bessplug.api.sim_engine import LogicState


def _draw_digital_output(ctx: scene_v2.NodeDrawCtx) -> None:
    renderer = ctx.renderer
    if renderer is None:
        return

    decimal_value = 0
    for idx, port_state in enumerate(ctx.input_states):
        if port_state.state == LogicState.HIGH:
            decimal_value += 1 << idx
    hex_value = hex(decimal_value)

    dec_text = f"Dec = {decimal_value}"
    hex_text = f"Hex = {hex_value}"

    font_size = 9
    dec_size = renderer.get_text_render_size(dec_text, font_size)
    hex_size = renderer.get_text_render_size(hex_text, font_size)
    line_gap = 4.0

    text_color = theme.get_text_color()
    pick_id = ctx.picking_id.asUint64()

    dec_center_y = ctx.body_center.y - ((dec_size.y + line_gap) * 0.5)
    hex_center_y = ctx.body_center.y + ((hex_size.y + line_gap) * 0.5)
    dec_off_y = renderer.get_text_center_offset_y(dec_text, font_size)
    hex_off_y = renderer.get_text_center_offset_y(hex_text, font_size)

    renderer.draw_text(
        dec_text,
        vec3(
            ctx.body_center.x - (dec_size.x * 0.5),
            dec_center_y + dec_off_y,
            ctx.content_z,
        ),
        size=font_size,
        color=text_color,
        id=pick_id,
    )
    renderer.draw_text(
        hex_text,
        vec3(
            ctx.body_center.x - (hex_size.x * 0.5),
            hex_center_y + hex_off_y,
            ctx.content_z,
        ),
        size=font_size,
        color=text_color,
        id=pick_id,
    )


def register_digital_output(owner_plugin: str) -> None:
    scene_v2.register_component_extension(
        "Digital Output",
        min_body_size=vec2(68, 28),
        draw_body=_draw_digital_output,
        owner_plugin=owner_plugin,
    )
