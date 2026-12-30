from typing import override

from bessplug import Plugin
from bessplug.api import bess_ui, scene as scene_api, sim_engine
from bessplug.api.common import vec2
from bessplug.api.sim_engine.driver import CompDef

from components import seven_segment_display, seven_segment_display_driver
from components.clock import clock_def
from components.combinational_circuits import combinational_circuits
from components.digital_gates import digital_gates
from components.flip_flops import flip_flops
from components.latches import latches
from components.tristate_buffer import tristate_buffer_def
from scene.clock_comp import register_clock
from scene.digital_gate_comp import register_digital_gates
from scene.output_comp import register_digital_output
from scene.seven_seg_disp_comp import register_seven_seg_display
from ui.scripting_panel import ScriptingPanel
from ui.truth_table_panel import TruthTablePanel


class BessPlugin(Plugin):
    def __init__(self):
        super().__init__()
        self.name = "BESS Plugin"
        self.version = "1.0.0.dev"
        self.scripting_panel = ScriptingPanel()
        self.truth_table_panel = TruthTablePanel()

    @override
    def on_comp_catalog_load(self) -> list[CompDef]:
        if not sim_engine.core.has_sim_driver("digitalsimdriver"):
            return []

        return [
            *combinational_circuits,
            *digital_gates,
            *flip_flops,
            *latches,
            clock_def,
            tristate_buffer_def,
            seven_segment_display.seven_seg_disp_def,
            seven_segment_display_driver.seven_seg_disp_driver_def,
        ]

    @override
    def on_register(self):
        register_digital_gates(self.name)
        register_clock(self.name)
        register_digital_output(self.name)
        register_seven_seg_display(self.name)

    @override
    def cleanup(self):
        self.truth_table_panel.cleanup()
        scene_api.unregister_plugin_extensions(self.name)

    @override
    def draw_ui(self):
        bess_ui.begin_menu_bar()
        if bess_ui.begin_menu("View"):
            bess_ui.separator()
            bess_ui.set_next_window_size(vec2(300, 0))
            if bess_ui.begin_menu(self.name):
                [changed, val] = bess_ui.checkbox(
                    self.scripting_panel.name, self.scripting_panel.is_open
                )
                if changed:
                    self.scripting_panel.is_open = val

                [changed, val] = bess_ui.checkbox(
                    self.truth_table_panel.name, self.truth_table_panel.is_open
                )
                if changed:
                    self.truth_table_panel.is_open = val
                bess_ui.end_menu()
            bess_ui.end_menu()
        bess_ui.end_menu_bar()

        self.scripting_panel.draw()
        self.truth_table_panel.draw()


plugin_hwd = BessPlugin()

if __name__ == "__main__":
    print("This is a plugin module and cannot be run directly.")
