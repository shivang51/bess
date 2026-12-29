import math

from bessplug.api import bess_ui, scene_v2
from bessplug.api.common import vec2
from bessplug.api.scene import (
    Dropdown,
    DropdownOption,
    Padding,
    Slider,
    TextBox,
    UIElementStyle,
    UILayoutAlignment,
    UILayoutSelfAlignment,
)
from components.clock import FrequencyUnit


FREQ_UNITS = [str(v.name) for v in FrequencyUnit]
FREQ_UNIT_INDEX = {str(v.name): idx for idx, v in enumerate(FrequencyUnit)}

_MIN_DUTY_CYCLE = 0.01
_MAX_DUTY_CYCLE = 0.99


def _clamp_duty(value: float) -> float:
    if not math.isfinite(value):
        return 0.5
    return min(_MAX_DUTY_CYCLE, max(_MIN_DUTY_CYCLE, float(value)))


def _format_freq(value: float) -> str:
    return f"{float(value):g}"


def _apply_clock_attr(
    comp_def, scene_id, entity_id, attr: str, value, merge_key: str = ""
) -> None:
    before = comp_def.to_json()
    setattr(comp_def, attr, value)
    scene_v2.commit_comp_def_change(scene_id, entity_id, before, merge_key)


def _build_clock_ui(ctx: scene_v2.NodeUICtx):
    comp_def = ctx.comp_def
    if comp_def is None:
        return None

    ui = ctx.ui
    scene_id = ctx.scene_id
    entity_id = ctx.entity_id

    freq = float(getattr(comp_def, "frequency", 1.0))
    duty_cycle = _clamp_duty(float(getattr(comp_def, "duty_cycle", 0.5)))
    unit = getattr(comp_def, "unit", FrequencyUnit.HZ)

    # Frequency label + textbox row
    lbl_style = UIElementStyle()
    lbl_style.padding = Padding.symmetric(2, 1)
    lbl_style.margin = Padding.zero()
    freq_label = ui.label("Freq", style=lbl_style)

    tb_style = UIElementStyle()
    tb_style.padding = Padding.symmetric(3, 1)
    tb_style.margin = Padding.only_left(4)
    freq_tb = ui.text_box(_format_freq(freq), style=tb_style)
    freq_tb.name = "clock_freq"
    freq_tb.set_tb_size(vec2(48, 16))

    def _commit_freq(raw_val: str):
        try:
            parsed = float(raw_val)
            if math.isfinite(parsed) and parsed > 0.0:
                _apply_clock_attr(
                    comp_def, scene_id, entity_id, "frequency", parsed
                )
        except ValueError:
            pass
        freq_tb.set_value(_format_freq(getattr(comp_def, "frequency", 1.0)))

    def _revert_freq(_raw_val: str):
        freq_tb.set_value(_format_freq(getattr(comp_def, "frequency", 1.0)))

    freq_tb.set_submit_cb(_commit_freq)
    freq_tb.set_cancel_cb(_revert_freq)

    row_style = UIElementStyle()
    row_style.draw_bg = False
    row_style.main_axis_alignment = UILayoutAlignment.start
    row_style.cross_axis_alignment = UILayoutAlignment.center
    row_style.align_self = UILayoutSelfAlignment.start
    row_style.padding = Padding.zero()
    row_style.margin = Padding.only_top(2)
    freq_row = ui.row(children=[freq_label, freq_tb], style=row_style)

    # Duty cycle slider
    def _on_duty_changed(val: float):
        if math.isfinite(val):
            _apply_clock_attr(
                comp_def,
                scene_id,
                entity_id,
                "duty_cycle",
                _clamp_duty(val),
                f"clock.duty.{int(entity_id)}",
            )

    slider_style = UIElementStyle()
    slider_style.padding = Padding.symmetric(0, 1)
    slider_style.margin = Padding.vertical(3)
    slider_style.align_self = UILayoutSelfAlignment.start
    duty_slider = ui.slider(
        "Duty",
        duty_cycle,
        _MIN_DUTY_CYCLE,
        _MAX_DUTY_CYCLE,
        changed_callback=_on_duty_changed,
        style=slider_style,
    )
    duty_slider.thumb_radius = 4.0
    duty_slider.set_step(0.01)
    duty_slider.set_slider_size(vec2(44, 0))

    # Unit dropdown row
    unit_label = ui.label("Unit", style=lbl_style)
    unit_opts = [DropdownOption(name, True) for name in FREQ_UNITS]

    def _on_unit_changed(index: int, _opt):
        if 0 <= index < len(FREQ_UNITS):
            _apply_clock_attr(
                comp_def,
                scene_id,
                entity_id,
                "unit",
                FrequencyUnit[FREQ_UNITS[index]],
            )

    dd_style = UIElementStyle()
    dd_style.padding = Padding.symmetric(4, 1)
    dd_style.margin = Padding.only_left(4)
    dd_style.align_self = UILayoutSelfAlignment.center
    dd_style.width = 52
    unit_dropdown = ui.dropdown(
        unit_opts,
        FREQ_UNIT_INDEX.get(str(unit.name), 0),
        changed_callback=_on_unit_changed,
        style=dd_style,
    )
    unit_dropdown.name = "clock_unit"

    unit_row = ui.row(children=[unit_label, unit_dropdown], style=row_style)

    col_style = UIElementStyle()
    col_style.draw_bg = False
    col_style.cross_axis_alignment = UILayoutAlignment.start
    col_style.padding = Padding.zero()
    col_style.margin = Padding.zero()
    return ui.column(children=[freq_row, duty_slider, unit_row], style=col_style)


def _sync_clock_ui(ctx: scene_v2.NodeUICtx, root, _sim_rev: int):
    comp_def = ctx.comp_def
    if comp_def is None or root is None:
        return

    freq_tb = ctx.find_widget(root, "clock_freq")
    if isinstance(freq_tb, TextBox):
        freq = float(getattr(comp_def, "frequency", 1.0))
        if not freq_tb.is_focused():
            expected = _format_freq(freq)
            if freq_tb.get_value() != expected:
                freq_tb.set_value(expected)

    duty_slider = ctx.find_widget(root, "Duty")
    if isinstance(duty_slider, Slider):
        duty = _clamp_duty(float(getattr(comp_def, "duty_cycle", 0.5)))
        if abs(duty_slider.get_value() - duty) > 1e-4:
            duty_slider.set_value(duty)

    unit_dropdown = ctx.find_widget(root, "clock_unit")
    if isinstance(unit_dropdown, Dropdown):
        unit = getattr(comp_def, "unit", FrequencyUnit.HZ)
        expected_idx = FREQ_UNIT_INDEX.get(str(unit.name), 0)
        if unit_dropdown.get_selected_index() != expected_idx:
            unit_dropdown.set_selected_index(expected_idx)


def _draw_clock_properties(ctx: scene_v2.NodePropertiesCtx):
    comp_def = ctx.comp_def
    if comp_def is None:
        return

    if not bess_ui.collapsing_node(0, "Clock Component"):
        return

    freq = float(getattr(comp_def, "frequency", 1.0))
    changed, val = bess_ui.slider_float("Frequency", freq, 1.0, 1000.0)
    if changed and math.isfinite(val) and val > 0.0:
        _apply_clock_attr(
            comp_def,
            ctx.scene_id,
            ctx.entity_id,
            "frequency",
            val,
            f"clock.prop_freq.{int(ctx.entity_id)}",
        )

    unit = getattr(comp_def, "unit", FrequencyUnit.HZ)
    changed, val = bess_ui.combo_box("Unit", str(unit.name), FREQ_UNITS)
    if changed and val in FREQ_UNIT_INDEX:
        _apply_clock_attr(
            comp_def, ctx.scene_id, ctx.entity_id, "unit", FrequencyUnit[val]
        )

    duty_cycle = _clamp_duty(float(getattr(comp_def, "duty_cycle", 0.5)))
    changed, val = bess_ui.slider_float(
        "Duty Cycle", duty_cycle, _MIN_DUTY_CYCLE, _MAX_DUTY_CYCLE
    )
    if changed and math.isfinite(val):
        _apply_clock_attr(
            comp_def,
            ctx.scene_id,
            ctx.entity_id,
            "duty_cycle",
            _clamp_duty(val),
            f"clock.prop_duty.{int(ctx.entity_id)}",
        )

    bess_ui.tree_pop()


def register_clock(owner_plugin: str) -> None:
    scene_v2.register_node_ui(
        "Clock",
        build=_build_clock_ui,
        sync=_sync_clock_ui,
        priority=100,
        auto_fit=True,
        sync_every_frame=True,
        owner_plugin=owner_plugin,
    )
    scene_v2.register_component_extension(
        "Clock",
        draw_properties=_draw_clock_properties,
        owner_plugin=owner_plugin,
    )
