set(PROJECT_NAME BessCore)
set(CMAKE_POSITION_INDEPENDENT_CODE ON)

add_library(BessCoreApi INTERFACE)
add_library(BessCore::Api ALIAS BessCoreApi)

target_compile_features(BessCoreApi INTERFACE cxx_std_23)
target_include_directories(BessCoreApi INTERFACE
	"$<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>"
)
target_link_libraries(BessCoreApi INTERFACE
	common
	BessJson
	BessExtDeps
	EventSystem
	BessSimEngine
)

set(Header_Files
	"include/bess_core/g_app_context.h"
	"include/bess_core/viewport.h"

	"include/bess_core/style/bess_theme.h"
	"include/bess_core/style/color_scheme.h"
	"include/bess_core/style/color_utils.h"

	"include/bess_core/scene/schematic_diagram.h"
	"include/bess_core/scene/scene.h"
	"include/bess_core/scene/scene_draw_context.h"
	"include/bess_core/scene/widgets/scene_widgets_internal.h"
	"include/bess_core/scene/widgets/scene_widgets.h"
	"include/bess_core/scene/scene_types.h"
	"include/bess_core/scene/scene_component_types.h"
	"include/bess_core/scene/scene_events.h"
	"include/bess_core/scene/camera.h"
	"include/bess_core/scene/scene_event_builder.h"
	"include/bess_core/scene/scene_layer.h"
	"include/bess_core/scene/scene_event.h"
	"include/bess_core/scene/scene_ser_reg.h"
	"include/bess_core/scene/scene_state/components/scene_component.h"
	"include/bess_core/scene/scene_state/components/behaviours/mouse_behaviour.h"
	"include/bess_core/scene/scene_state/components/behaviours/drag_behaviour.h"
	"include/bess_core/scene/scene_state/components/scene_component_types.h"
	"include/bess_core/scene/scene_state/components/styles/comp_style.h"
	"include/bess_core/scene/scene_state/components/styles/sim_comp_style.h"
	"include/bess_core/scene/scene_state/scene_state.h"
	"include/bess_core/scene/scene_serializer.h"
	"include/bess_core/scene/scene_draw_helpers.h"
	"include/bess_core/scene/scene_ui/layout.h"
	"include/bess_core/scene/scene_ui/text_box_context.h"
	"include/bess_core/scene/scene_ui/ui_scene_component.h"
	"include/bess_core/scene/scene_ui/ui_view.h"
	"include/bess_core/scene/scene_ui/controls/button_comp.h"
	"include/bess_core/scene/scene_ui/controls/checkbox_comp.h"
	"include/bess_core/scene/scene_ui/controls/container_comp.h"
	"include/bess_core/scene/scene_ui/controls/context_menu_comp.h"
	"include/bess_core/scene/scene_ui/controls/dropdown_comp.h"
	"include/bess_core/scene/scene_ui/controls/editable_label_comp.h"
	"include/bess_core/scene/scene_ui/controls/float_text_box_comp.h"
	"include/bess_core/scene/scene_ui/controls/image_comp.h"
	"include/bess_core/scene/scene_ui/controls/int_text_box_comp.h"
	"include/bess_core/scene/scene_ui/controls/label_comp.h"
	"include/bess_core/scene/scene_ui/controls/list_box_comp.h"
	"include/bess_core/scene/scene_ui/controls/numeric_text_box_comp.h"
	"include/bess_core/scene/scene_ui/controls/panel_comp.h"
	"include/bess_core/scene/scene_ui/controls/progress_bar_comp.h"
	"include/bess_core/scene/scene_ui/controls/scalar_input_comp.h"
	"include/bess_core/scene/scene_ui/controls/selectable_button_comp.h"
	"include/bess_core/scene/scene_ui/controls/segmented_button_comp.h"
	"include/bess_core/scene/scene_ui/controls/slider_comp.h"
	"include/bess_core/scene/scene_ui/controls/spacer_comp.h"
	"include/bess_core/scene/scene_ui/controls/text_box_comp.h"
	"include/bess_core/scene/scene_ui/controls/toggle_btn_comp.h"
	"include/bess_core/scene/scene_ui/controls/tree_node_comp.h"
	"include/bess_core/scene/layers/components_layer.h"
	"include/bess_core/scene/layers/scratch_layer.h"
	"include/bess_core/scene/layers/screen_space_overlay_layer.h"
	"include/bess_core/scene/layers/overlay_layer.h"
	"include/bess_core/scene/layers/hover_layer.h"
	"include/bess_core/scene/layers/grid_layer.h"
	"include/bess_core/scene/layers/scene_widgets_layer.h"
	"include/bess_core/scene/layers/ui_components_layer.h"
	"include/bess_core/scene/layers/interaction_layer.h"

	"include/bess_core/scene_driver.h"

	"include/bess_core/project_session/edit_hooks.h"
	"include/bess_core/project_session/project_document.h"
	"include/bess_core/project_session/project_session.h"
	"include/bess_core/project_session/project_transaction.h"
	"include/bess_core/project_session/project_archive_service.h"
	"include/bess_core/project_session/status.h"

	"include/bess_core/scene_v2/scene_base.h"
	"include/bess_core/scene_v2/components_scene.h"
	"include/bess_core/scene_v2/schematic_symbol_registry.h"
	"include/bess_core/scene_v2/schematic_scene.h"
	"include/bess_core/scene_v2/component_extension_registry.h"
	"include/bess_core/scene_v2/connection_ops.h"
	"include/bess_core/scene_v2/slot_ops.h"
	"include/bess_core/scene_v2/module_ops.h"
	"include/bess_core/scene_v2/monitor_ops.h"
	"include/bess_core/scene_v2/layout_ops.h"
	"include/bess_core/scene_v2/node_ui_registry.h"
	"include/bess_core/scene_v2/scene_ui_system.h"
	"include/bess_core/scene_v2/scene_binary_serializer.h"
	"include/bess_core/scene_v2/scene_clipboard.h"
	"include/bess_core/viewport_client/viewport_client.h"

	"include/bess_core/asset_manager/asset_loader.h"
	"include/bess_core/asset_manager/asset_manager.h"
	"include/bess_core/asset_manager/asset_id.h"

	"include/bess_core/renderer/texture.h"
	"include/bess_core/renderer/colors.h"
	"include/bess_core/renderer/renderer_types.h"
	"include/bess_core/renderer/renderer_path.h"
	"include/bess_core/renderer/subtexture.h"
	"include/bess_core/renderer/shader.h"
	"include/bess_core/renderer/renderer_2d.h"
	"include/bess_core/renderer/msdf_font.h"
	"include/bess_core/renderer/glyph_extractor.h"
	"include/bess_core/renderer/font.h"
	
	"include/bess_core/settings/settings.h"
	"include/bess_core/settings/themes.h"
	"include/bess_core/settings/viewport_theme.h"
	
	"include/bess_core/sub_systems/input_sub_system.h"
	"include/bess_core/sub_systems/input_sub_system_types.h"
	"include/bess_core/sub_systems/action_system/action_sub_system.h"
	"include/bess_core/sub_systems/action_system/actions/scene/add_comp.h"
)

source_group("include/bess_core" FILES ${Header_Files})

set(Source_Files
	"src/bess_core/asset_manager.cpp"
	"src/bess_core/viewport.cpp"

	"src/bess_core/style/bess_theme.cpp"
	"src/bess_core/style/color_scheme.cpp"
	"src/bess_core/style/color_utils.cpp"
	
	"src/bess_core/scene/schematic_diagram.cpp"
	"src/bess_core/scene/scene_serializer.cpp"
	"src/bess_core/scene/widgets/scene_widgets_text_box.cpp"
	"src/bess_core/scene/widgets/scene_widgets_controls.cpp"
	"src/bess_core/scene/widgets/scene_widgets_slider.cpp"
	"src/bess_core/scene/widgets/scene_widgets_input.cpp"
	"src/bess_core/scene/widgets/scene_widgets_state.cpp"
	"src/bess_core/scene/widgets/scene_widgets_dropdown.cpp"
	"src/bess_core/scene/scene_ser_reg.cpp"
	"src/bess_core/scene/scene_state/components/scene_component_types.cpp"
	"src/bess_core/scene/scene_state/components/scene_component.cpp"
	"src/bess_core/scene/scene_state/scene_state.cpp"
	"src/bess_core/scene/scene.cpp"
	"src/bess_core/scene/camera.cpp"
	"src/bess_core/scene/scene_event_builder.cpp"
	"src/bess_core/scene/layers/components_layer.cpp"
	"src/bess_core/scene/layers/scratch_layer.cpp"
	"src/bess_core/scene/layers/hover_layer.cpp"
	"src/bess_core/scene/layers/scene_widgets_layer.cpp"
	"src/bess_core/scene/layers/ui_components_layer.cpp"
	"src/bess_core/scene/layers/overlay_layer.cpp"
	"src/bess_core/scene/layers/interaction_layer.cpp"
	"src/bess_core/scene/layers/grid_layer.cpp"
	"src/bess_core/scene/layers/screen_space_overlay_layer.cpp"
	
	"src/bess_core/scene/scene_ui/ui_scene_component.cpp"
	"src/bess_core/scene/scene_ui/text_box_context.cpp"
	"src/bess_core/scene/scene_ui/controls/button_comp.cpp"
	"src/bess_core/scene/scene_ui/controls/checkbox_comp.cpp"
	"src/bess_core/scene/scene_ui/controls/container_comp.cpp"
	"src/bess_core/scene/scene_ui/controls/context_menu_comp.cpp"
	"src/bess_core/scene/scene_ui/controls/dropdown_comp.cpp"
	"src/bess_core/scene/scene_ui/controls/editable_label_comp.cpp"
	"src/bess_core/scene/scene_ui/controls/float_text_box_comp.cpp"
	"src/bess_core/scene/scene_ui/controls/image_comp.cpp"
	"src/bess_core/scene/scene_ui/controls/int_text_box_comp.cpp"
	"src/bess_core/scene/scene_ui/controls/label_comp.cpp"
	"src/bess_core/scene/scene_ui/controls/list_box_comp.cpp"
	"src/bess_core/scene/scene_ui/controls/numeric_text_box_comp.cpp"
	"src/bess_core/scene/scene_ui/controls/panel_comp.cpp"
	"src/bess_core/scene/scene_ui/controls/progress_bar_comp.cpp"
	"src/bess_core/scene/scene_ui/controls/scalar_input_comp.cpp"
	"src/bess_core/scene/scene_ui/controls/selectable_button_comp.cpp"
	"src/bess_core/scene/scene_ui/controls/segmented_button_comp.cpp"
	"src/bess_core/scene/scene_ui/controls/slider_comp.cpp"
	"src/bess_core/scene/scene_ui/controls/spacer_comp.cpp"
	"src/bess_core/scene/scene_ui/controls/text_box_comp.cpp"
	"src/bess_core/scene/scene_ui/controls/toggle_btn_comp.cpp"
	"src/bess_core/scene/scene_ui/controls/tree_node_comp.cpp"
	"src/bess_core/scene_driver.cpp"
	"src/bess_core/project_session/edit_hooks.cpp"
	"src/bess_core/project_session/project_document.cpp"
	"src/bess_core/project_session/project_session.cpp"
	"src/bess_core/project_session/project_transaction.cpp"
	"src/bess_core/project_session/project_transaction_v2.cpp"
	"src/bess_core/project_session/project_archive_service.cpp"
	"src/bess_core/project_session/session_priv.h"
	"src/bess_core/scene_v2/scene_base.cpp"
	"src/bess_core/scene_v2/entt_components.cpp"
	"src/bess_core/scene_v2/components_scene.cpp"
	"src/bess_core/scene_v2/schematic_symbol_registry.cpp"
	"src/bess_core/scene_v2/schematic_scene.cpp"
	"src/bess_core/scene_v2/component_extension_registry.cpp"
	"src/bess_core/scene_v2/sim_sync_system.cpp"
	"src/bess_core/scene_v2/wire_router.cpp"
	"src/bess_core/scene_v2/connection_ops.cpp"
	"src/bess_core/scene_v2/slot_ops.cpp"
	"src/bess_core/scene_v2/module_ops.cpp"
	"src/bess_core/scene_v2/monitor_ops.cpp"
	"src/bess_core/scene_v2/layout_ops.cpp"
	"src/bess_core/scene_v2/node_ui_registry.cpp"
	"src/bess_core/scene_v2/scene_ui_system.cpp"
	"src/bess_core/scene_v2/scene_binary_serializer.cpp"
	"src/bess_core/scene_v2/scene_clipboard.cpp"
	"src/bess_core/g_app_context.cpp"
	
	"src/bess_core/renderer/font.cpp"
	"src/bess_core/renderer/renderer_path.cpp"
	"src/bess_core/renderer/shader.cpp"
	"src/bess_core/renderer/glyph_extractor.cpp"
	"src/bess_core/renderer/texture.cpp"
	"src/bess_core/renderer/renderer.cpp"
	"src/bess_core/renderer/renderer_types.cpp"
	
	"src/bess_core/settings/settings.cpp"
	"src/bess_core/settings/themes.cpp"
	"src/bess_core/settings/viewport_theme.cpp"
	
	"src/bess_core/sub_systems/input_sub_system.cpp"
	"src/bess_core/sub_systems/action_system/action_sub_system.cpp"
	"src/bess_core/sub_systems/action_system/actions/scene/add_comp.cpp"
	
	"src/bess_core/scene/scene_ui/layout.cpp"
	"src/bess_core/viewport_client/viewport_client.cpp"
)

source_group("src" FILES ${Source_Files})

set(ALL_FILES
	${Header_Files}
	${Source_Files}
)

add_library(${PROJECT_NAME} OBJECT ${ALL_FILES})

target_compile_definitions(${PROJECT_NAME} PRIVATE LOGGER_NAME="${PROJECT_NAME}")

target_link_libraries(${PROJECT_NAME} PUBLIC BessCoreApi)

target_include_directories(${PROJECT_NAME} PRIVATE
	"${CMAKE_SOURCE_DIR}/src/event_system/include"
	"${CMAKE_SOURCE_DIR}/external/freetype/include"
	"${CMAKE_SOURCE_DIR}/external/imgui"
	"${CMAKE_SOURCE_DIR}/src/sim_driver/include"
	"${CMAKE_SOURCE_DIR}/src/digital_sim_driver/include"
	"${CMAKE_SOURCE_DIR}/src/sim_engine/include"
)

if(MSVC)
	target_compile_options(${PROJECT_NAME} PRIVATE "/utf-8" "/Zc:__cplusplus")
endif()

set_target_properties(${PROJECT_NAME} PROPERTIES CXX_STANDARD 23)
