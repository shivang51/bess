from bessplug.api import scene_v2
from components.digital_gates import icons, schematic_diagrams, schematic_insets


def register_digital_gates(owner_plugin: str) -> None:
    for name, diagram in schematic_diagrams.items():
        left_inset, right_inset = schematic_insets.get(name, (0.0, 0.0))
        scene_v2.register_schematic_symbol(
            name,
            diagram,
            left_pin_inset=left_inset,
            right_pin_inset=right_inset,
            show_name=diagram.show_name,
            owner_plugin=owner_plugin,
        )

    for name, icon in icons.items():
        if icon:
            scene_v2.register_component_extension(
                name,
                icon=icon,
                owner_plugin=owner_plugin,
            )
