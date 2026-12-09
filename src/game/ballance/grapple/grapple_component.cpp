//
// Created by William on 2026-12-10.
//

#include "grapple_component.h"

#include "render/interface/render_interface.h"
#include "engine/components/component_editor.h"
#include "engine/components/core_components.h"
#include "engine/editor/reflected_inspector.h"
#include "engine/engine_api.h"

namespace Ballance::Component
{
static constexpr Vec4 RANGE_COLOR{0.2f, 0.7f, 1.0f, 0.08f};

Engine::ComponentEditorResult GrapplePointComponent::DrawEditor(Engine::EngineContext* ctx, Engine::EngineState* state, Engine::SystemRegistry& registry, Engine::EditContext& edit,
                                                                const char* name)
{
    const Engine::ComponentEditorResult result = Engine::DrawReflectedComponentEditor<GrapplePointComponent>(ctx, state, registry, edit, name);
    Render::ViewFamilyDebugDraws& draws = registry.FrameMut<Render::ViewFamilyDebugDraws>();
    edit.ForEachTarget<GrapplePointComponent>([&](entt::entity entity) {
        DEBUG_ADD_SOLID_SPHERE(draws.debugSolidSpheres, Render::DebugSolidSphere{
            .center = Engine::Component::ComputeWorldTransform(registry, entity).translation, .radius = registry.Get<GrapplePointComponent>(entity).range, .color = RANGE_COLOR});
    });
    return result;
}
} // Ballance::Component
