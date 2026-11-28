add_library(engine STATIC
        will_engine.cpp
        will_engine.h
        engine_api.cpp
        engine_api.h
        engine_tick.cpp
        engine_tick.h
        vsync_frame_planner.cpp
        vsync_frame_planner.h
        frame_stage_breakdown.cpp
        frame_stage_breakdown.h
        frame_pacing_monitor.cpp
        frame_pacing_monitor.h
        frame_cadence.h
        frame_pacing.cpp
        frame_pacing.h
        window_host.cpp
        window_host.h
        engine_lifecycle.cpp
        engine_lifecycle.h
        asset_loader.h
        asset_manager.cpp
        asset_manager.h
        asset_manager_config.h
        builtin_assets.cpp
        builtin_assets.h
        project_config.cpp
        project_config.h
        material_manager.cpp
        material_manager.h
        material_store.h
        core/entity_ref.cpp
        core/entity_ref.h
        core/registry.h
        core/access_check.cpp
        core/access_check.h
        core/access_set.h
        core/deferred_commands.cpp
        core/deferred_commands.h
        core/system_registry.cpp
        core/system_registry.h
        resources/shadow_map/shadow_map_format.cpp
        resources/shadow_map/shadow_map_format.h
        core/action_handle.h
        memory/alloc_tags.h
        memory/alloc_tags.cpp
        input/input_resolve.cpp
        input/input_resolve.h
        input/input_rebinding.cpp
        input/input_rebinding.h
        input/input_frame.h
        input/action_state.h
        input/input_utils.h
        input/input_manager.cpp
        input/input_manager.h
        input/input_names.cpp
        input/input_names.h
        input_config.cpp
        input_config.h
        physics_layer_config.cpp
        physics_layer_config.h
        include/game_interface.cpp
        include/game_interface.h
        include/engine_context.h
        resources/material/material_format.cpp
        resources/material/material_format.h
        resources/text_material/text_material_format.cpp
        resources/text_material/text_material_format.h
        resources/scene/scene_format.cpp
        resources/scene/scene_format.h
        resources/scene/play_format.cpp
        resources/scene/play_format.h
        resources/scene/scene.h
        resources/prefab/prefab_format.cpp
        resources/prefab/prefab_format.h
        resources/model/instance_store.h
        resources/model/instance_store.cpp
        resources/model/model_store.h
        resources/model/model_store.cpp
        resources/model/deform_store.h
        resources/model/deform_store.cpp
        resources/light/analytic_light_store.h
        resources/light/analytic_light_store.cpp
        resources/light/tri_light_store.h
        resources/light/tri_light_store.cpp
        serialization/config_serialization.cpp
        serialization/config_serialization.h
        profiles/profile_library.cpp
        profiles/profile_library.h
        mcp/mcp_server.cpp
        mcp/mcp_server.h
        mcp/mcp_tool.h
        mcp/mcp_call_internal.h
        mcp/mcp_call.cpp
        mcp/mcp_json.cpp
        mcp/mcp_json.h
        mcp/mcp_registry.cpp
        mcp/mcp_tools_engine.cpp
        mcp/mcp_tools_engine.h
        input/engine_actions.h
        input/input_action_registry.cpp
        input/input_action_registry.h
        core/origin.h

        console/console.cpp
        console/console.h
        toast/toast.cpp
        toast/toast.h
        launch/engine_args.cpp
        launch/launch_args.cpp
        launch/launch_args.h
        ui/ui.cpp
        ui/ui.h
        ui/ui_zindex.h

        components/fwd_components.h
        components/component_types.h
        components/component_identity.h
        components/component_editor.h
        components/component_registration.cpp
        components/component_registration.h
        components/component_traits.h
        components/camera_components.h
        components/common_components.cpp
        components/common_components.h
        components/core_components.cpp
        components/core_components.h
        components/debug_gizmo_component.cpp
        components/debug_gizmo_component.h
        components/editor_components.cpp
        components/editor_components.h
        components/render_components.cpp
        components/render_components.h
        components/scene_components.h
        components/common/stable_id_component.cpp
        components/common/stable_id_component.h
        components/motion/path_mover_component.cpp
        components/motion/path_mover_component.h
        components/motion/rotate_in_place_component.cpp
        components/motion/rotate_in_place_component.h
        components/physics/constraint_component.cpp
        components/physics/constraint_component.h
        components/physics/physics_body_component.cpp
        components/physics/physics_body_component.h
        components/physics/physics_body_desc.cpp
        components/physics/physics_body_desc.h
        components/physics/physics_components.cpp
        components/physics/physics_components.h
        components/physics/rope_component.cpp
        components/physics/rope_component.h
        components/physics/physics_shape_helpers.cpp
        components/physics/physics_shape_helpers.h
        components/physics/physics_shape_runtime.h
        components/render/light_components.cpp
        components/render/light_components.h
        components/render/local_ddgi_volume_component.cpp
        components/render/local_ddgi_volume_component.h
        components/render/mesh_source_exclusion.h
        components/render/module_mesh_component.cpp
        components/render/module_mesh_component.h
        components/render/post_process_volume_component.cpp
        components/render/post_process_volume_component.h
        components/render/procedural_mesh_component.cpp
        components/render/procedural_mesh_component.h
        components/render/reflection_probe_component.cpp
        components/render/reflection_probe_component.h
        components/render/spline_mesh_component.cpp
        components/render/spline_mesh_component.h
        components/render/static_mesh_component.cpp
        components/render/static_mesh_component.h
        components/render/skinned_mesh_component.cpp
        components/render/skinned_mesh_component.h
        components/render/static_mesh_primitive_component.cpp
        components/render/static_mesh_primitive_component.h
        components/render/text3d_component.cpp
        components/render/text3d_component.h
        components/render/text_component.cpp
        components/render/text_component.h

        systems/camera_system.cpp
        systems/camera_system.h
        systems/command_queue.cpp
        systems/command_queue.h
        systems/constraint_system.cpp
        systems/constraint_system.h
        systems/common_systems.cpp
        systems/common_systems.h
        systems/motion_systems.cpp
        systems/motion_systems.h
        systems/physics_system.cpp
        systems/physics_system.h
        systems/rope_system.cpp
        systems/rope_system.h
        systems/skinned_mesh_system.cpp
        systems/skinned_mesh_system.h
        systems/render_systems.cpp
        systems/render_systems.h
        systems/render_systems_assets.cpp
        systems/render_systems_helpers.cpp
        systems/render_systems_helpers.h
        systems/physics_integration.h
        systems/runtime_save.cpp
        systems/runtime_save.h
        systems/scene_system.cpp
        systems/transform_systems.cpp
        systems/scene_system.h
        systems/transform_systems.h
        systems/system_graph.h

        editor/editor_systems.cpp
        editor/editor_systems.h
        editor/editor_outliner.cpp
        editor/editor_scene_panels.h
        editor/editor_scenes_panel.cpp
        editor/editor_spawn_panel.cpp
        editor/editor_windows.cpp
        editor/editor_windows.h
        editor/editor_materials.cpp
        editor/editor_materials.h
        editor/editor_multi_edit.cpp
        editor/editor_multi_edit.h
        editor/edit_context.cpp
        editor/edit_context.h
        editor/edit_widgets.cpp
        editor/edit_widgets.h
        editor/reflected_inspector.h
        editor/undo_stack.cpp
        editor/undo_stack.h

        reflection/reflection_diff.h
        reflection/reflection_serialize.h
        editor/editor_widgets.cpp
        editor/editor_widgets.h
        editor/editor_gizmo_helpers.cpp
        editor/editor_gizmo_helpers.h
        editor/playtest_system.cpp
        editor/playtest_system.h
        editor/game_build.cpp
        editor/game_build.h
        editor/open_assets.cpp
        editor/open_assets.h
        editor/probe_bake_system.cpp
        editor/probe_bake_system.h
        editor/shadow_bake_system.cpp
        editor/shadow_bake_system.h
        editor/mobility_assign.cpp
        editor/mobility_assign.h
        editor/core_systems.cpp
        editor/core_systems.h
        editor/ddgi_converge_boost.h
        editor/debug_hotkeys.h
        editor/settings/graphics_settings.cpp
        editor/settings/graphics_settings.h
        editor/settings/input_settings.cpp
        editor/settings/input_settings.h
        editor/settings/physics_layer_settings.cpp
        editor/settings/physics_layer_settings.h
)

target_include_directories(engine PRIVATE
        ${CMAKE_SOURCE_DIR}/src
        ${CMAKE_SOURCE_DIR}/extern
)

target_link_libraries(engine PRIVATE Jolt)

target_link_libraries(engine PUBLIC
        core
        render
        physics
        audio
        assets
        utils
        platform
        SDL3::SDL3
        enkiTS
        tracy_interface
        imgui
        imguizmo
)

if(WILL_ENGINE_BUILD_EDITOR)
    target_link_libraries(engine PUBLIC editor)
endif()

if(WILL_ENGINE_GAME_STATIC)
    target_link_libraries(engine PUBLIC game)
endif()

target_compile_definitions(engine PRIVATE ENGINE_EXPORTS)
if (MSVC)
    set_source_files_properties(components/component_registration.cpp PROPERTIES COMPILE_OPTIONS /bigobj)
endif ()

# w.build_game console command
if(MSVC AND NOT WILL_ENGINE_GAME_STATIC AND CMAKE_GENERATOR MATCHES "^Ninja$")
    string(REGEX REPLACE "/Tools/MSVC/.*$" "" WILL_MSVC_VC_DIR "${CMAKE_CXX_COMPILER}")
    set(WILL_VCVARS64 "${WILL_MSVC_VC_DIR}/Auxiliary/Build/vcvars64.bat")
    if(EXISTS "${WILL_VCVARS64}")
        set_source_files_properties(editor/game_build.cpp PROPERTIES COMPILE_DEFINITIONS
                "WILL_GAME_BUILD_DIR=\"${CMAKE_BINARY_DIR}\";WILL_GAME_BUILD_CMAKE=\"${CMAKE_COMMAND}\";WILL_GAME_BUILD_VCVARS=\"${WILL_VCVARS64}\"")
    endif()
endif()

if(WILL_ENGINE_BUILD_EDITOR)
    target_link_libraries(engine PUBLIC editor)
endif()