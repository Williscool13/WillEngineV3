//
// Created by William on 2026-03-21.
//

#include "spline_mesh_component.h"

#include <algorithm>
#include <glm/gtc/type_ptr.hpp>

#include "imgui.h"
#include "ImGuizmo.h"

#include "mesh_source_exclusion.h"
#include "static_mesh_component.h"
#include "text3d_component.h"
#include "engine/core/registry.h"
#include "engine/include/engine_context.h"
#include "engine/asset_manager.h"
#include "engine/engine_api.h"
#include "core/containers/inline_string.h"
#include "engine/components/physics/physics_body_desc.h"
#include "engine/components/physics/physics_shape_helpers.h"
#include "core/math/spline.h"
#include "engine/editor/editor_materials.h"
#include "engine/editor/editor_gizmo_helpers.h"
#include "engine/components/component_types.h"
#include "engine/components/core_components.h"
#include "engine/editor/edit_context.h"

namespace Engine::Component
{
Assets::SplineParams ToSplineParams(const SplineMeshComponent& component)
{
    Assets::SplineParams params{};
    params.spline = component.spline;
    params.radius = component.radius;
    params.rollAngle = component.rollAngle;
    params.sides = component.sides;
    params.segmentsPerSpan = component.segmentsPerSpan;
    params.bCaps = component.bCaps;
    params.bCrossPlanks = component.bCrossPlanks;
    params.crossPlankInterval = component.crossPlankInterval;
    params.crossPlankHeight = component.crossPlankHeight;
    params.crossPlankThickness = component.crossPlankThickness;
    params.crossPlankLength = component.crossPlankLength;
    params.profile = component.profile;
    params.railing = component.railing;
    params.tubeThickness = component.tubeThickness;
    params.bFacetNormals = component.bFacetNormals;
    params.fractureStart = component.fractureStart;
    params.fractureEnd = component.fractureEnd;
    params.fractureSeed = component.fractureSeed;
    params.shardCount = component.shardCount;
    params.shardSeed = component.shardSeed;
    params.shardMask = component.shardMask;
    return params;
}

void SplineMeshComponent::OnConstruct(Engine::EngineContext* ctx, Engine::EngineState* state, Engine::SystemRegistry& registry, entt::entity entity)
{
    registry.GetOrAdd<RenderFlagsComponent>(entity);
    auto& component = registry.GetMut<SplineMeshComponent>(entity);

    Sanitize(component);

    registry.Set<SplineMeshLoadRequest>(entity);

    auto* transform = registry.TryGet<TransformComponent>(entity);
    glm::mat4 m = transform ? GetMatrix(*transform) : glm::mat4(1.0f);
    registry.Set<RenderTransformRuntime>(entity, RenderTransformRuntime{.modelMatrix = m, .previousMatrix = m, .renderOffset = component.renderOffset});
    registry.Set<MultiframeDirtyRequest>(entity);
}

void SplineMeshComponent::OnDestroy(Engine::EngineContext* ctx, Engine::EngineState* state, Engine::SystemRegistry& registry, entt::entity entity)
{
    registry.Remove<MeshRuntime>(entity);
    registry.Remove<SplineMeshLoadRequest>(entity);
    registry.Remove<SplineMeshLoadingFlag>(entity);
    registry.Remove<RenderTransformRuntime>(entity);
}
} // Engine::Component

namespace Engine
{
bool Component::SplineMeshComponent::CanAdd(const Engine::EngineContext* ctx, const Engine::EngineState* state, const Engine::SystemRegistry& registry, entt::entity entity)
{
    return Component::MeshSources::NoneOtherThan<Component::SplineMeshComponent>(registry, entity);
}

void Component::SplineMeshComponent::Sanitize(SplineMeshComponent& comp)
{
    if (comp.spline.points.Size() >= 2) { return; }
    comp.spline.points.Clear();
    for (int32_t i = 0; i < 4; i++) {
        comp.spline.points.PushBack({glm::vec3(0.0f, 0.0f, static_cast<float>(i))});
    }
}

void Component::SplineMeshComponent::OnEditCommit(Engine::EngineContext* ctx, Engine::EngineState* state, Engine::SystemRegistry& registry, entt::entity entity)
{
    registry.Remove<SplineMeshLoadingFlag>(entity);
    registry.Set<SplineMeshLoadRequest>(entity);

    // Spline colliders carry a copy of the mesh's spline; keep it in step so the collider follows edits.
    auto* body = registry.TryGetMut<PhysicsBodyDesc>(entity);
    if (body == nullptr) { return; }
    const auto& component = registry.Get<SplineMeshComponent>(entity);
    bool bResynced = false;
    for (PhysicsShapeDesc& shape : body->shapes) {
        auto* collider = std::get_if<ColliderShape>(&shape.geometry);
        if (collider == nullptr || collider->splineParams.spline.points.IsEmpty()) { continue; }
        FillSplineParams(collider->splineParams, component);
        bResynced = true;
    }
    if (bResynced) { PhysicsBodyDesc::RequestRebuild(registry, entity); }
}

Engine::ComponentEditorResult Component::SplineMeshComponent::DrawEditor(Engine::EngineContext* ctx, Engine::EngineState* state, Engine::SystemRegistry& registry, Engine::EditContext& edit, const char* name)
{
    Render::ViewFamilyDebugDraws& debugDraws = registry.FrameMut<Render::ViewFamilyDebugDraws>();
    const entt::entity entity = edit.Primary();
    const SplineMeshComponent before = edit.Get<SplineMeshComponent>();
    SplineMeshComponent component = before;
    static int editPointIdx = -1;
    static entt::entity editEntity = entt::null;
    static bool wasUsingGizmo = false;


    if (editEntity != entity || edit.IsMulti()) {
        editPointIdx = -1;
        editEntity = entity;
        wasUsingGizmo = false;
    }

    bool hasGizmoClaim = editPointIdx != -1;

    bool open = ImGui::CollapsingHeader("Spline Mesh", ImGuiTreeNodeFlags_DefaultOpen | ImGuiTreeNodeFlags_AllowOverlap);
    ImGui::SameLine(ImGui::GetContentRegionAvail().x - 10.f);
    ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0, 0, 0, 0));
    bool remove = ImGui::SmallButton("X##deletesplinemesh");
    ImGui::PopStyleColor();

    bool dirty = false;
    if (open) {
        if (DrawRenderFlagToggles(edit, RENDER_TOGGLE_VISIBLE | RENDER_TOGGLE_EMISSIVE)) {
            edit.ForEachTarget<SplineMeshComponent>([&registry](entt::entity e) { registry.Set<SplineMeshLoadingFlag>(e); });
        }


        int splineModeInt = static_cast<int>(component.spline.mode);
        ImGui::SetNextItemWidth(140.0f);
        if (ImGui::Combo("Spline Mode##sm", &splineModeInt, Core::SplineModeNames, static_cast<int>(Core::SplineMode::COUNT))) {
            component.spline.mode = static_cast<Core::SplineMode>(splineModeInt);
            dirty = true;
        }

        const char* splineProfileNames[] = {"Tube", "Rectangle", "Rounded Rect", "I-Beam", "U-Channel", "L-Angle", "Rail Head", "Handrail", "Wall"};
        int profileTypeInt = static_cast<int>(component.profile.type);
        ImGui::SetNextItemWidth(140.0f);
        if (ImGui::Combo("Profile##sm", &profileTypeInt, splineProfileNames, IM_ARRAYSIZE(splineProfileNames))) {
            component.profile.type = static_cast<Assets::SplineProfileType>(profileTypeInt);
            dirty = true;
        }

        const Assets::SplineProfileType pt = component.profile.type;
        if (pt == Assets::SplineProfileType::Tube) {
            ImGui::DragFloat("Radius", &component.radius, 0.01f, 0.001f, 50.0f);
            dirty |= ImGui::IsItemDeactivatedAfterEdit();
            ImGui::DragInt("Sides", &component.sides, 1, 3, 64);
            dirty |= ImGui::IsItemDeactivatedAfterEdit();
            dirty |= ImGui::Checkbox("Facet Normals", &component.bFacetNormals);
            ImGui::BeginDisabled(component.railing.bEnabled);
            ImGui::DragFloat("Wall Thickness", &component.tubeThickness, 0.005f, 0.0f, 10.0f, "%.3f m");
            dirty |= ImGui::IsItemDeactivatedAfterEdit();
            if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) { ImGui::SetTooltip("Grown outward from Radius, so the bore stays Radius; open ends get rims. A hollow collider uses the same wall. 0 = a single surface"); }
            ImGui::DragFloat("Torn Start", &component.fractureStart, 0.01f, 0.0f, 5.0f, "%.2f m");
            dirty |= ImGui::IsItemDeactivatedAfterEdit();
            if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) { ImGui::SetTooltip("An open end of a thick tube without caps tears back along the path by up to this much"); }
            ImGui::DragFloat("Torn End", &component.fractureEnd, 0.01f, 0.0f, 5.0f, "%.2f m");
            dirty |= ImGui::IsItemDeactivatedAfterEdit();
            int seed = static_cast<int>(component.fractureSeed);
            if (ImGui::DragInt("Tear Seed", &seed, 1.0f, 0, 100000)) { component.fractureSeed = static_cast<uint32_t>(seed); }
            dirty |= ImGui::IsItemDeactivatedAfterEdit();
            ImGui::DragInt("Shards", &component.shardCount, 1.0f, 0, 16);
            dirty |= ImGui::IsItemDeactivatedAfterEdit();
            if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) { ImGui::SetTooltip("Above 1, the tube is cut into this many shards and only those in Shard Mask are built: a thick open tube of at most 8 sides without caps"); }
            int shardMask = static_cast<int>(component.shardMask);
            if (ImGui::InputInt("Shard Mask", &shardMask, 1, 16, ImGuiInputTextFlags_CharsHexadecimal)) { component.shardMask = static_cast<uint32_t>(shardMask); }
            dirty |= ImGui::IsItemDeactivatedAfterEdit();
            if (ImGui::IsItemHovered()) { ImGui::SetTooltip("One bit per shard to build"); }
            int shardSeed = static_cast<int>(component.shardSeed);
            if (ImGui::DragInt("Shard Seed", &shardSeed, 1.0f, 0, 100000)) { component.shardSeed = static_cast<uint32_t>(shardSeed); }
            dirty |= ImGui::IsItemDeactivatedAfterEdit();
            ImGui::EndDisabled();
        }
        else {
            ImGui::DragFloat("Width", &component.profile.width, 0.01f, 0.001f, 50.0f);
            dirty |= ImGui::IsItemDeactivatedAfterEdit();
            ImGui::DragFloat("Height", &component.profile.height, 0.01f, 0.001f, 50.0f);
            dirty |= ImGui::IsItemDeactivatedAfterEdit();
            if (pt == Assets::SplineProfileType::RoundedRect) {
                ImGui::DragFloat("Corner Radius", &component.profile.cornerRadius, 0.005f, 0.0f, 25.0f);
                dirty |= ImGui::IsItemDeactivatedAfterEdit();
            }
            if (pt == Assets::SplineProfileType::Wall) {
                ImGui::DragFloat("Chamfer", &component.profile.cornerRadius, 0.005f, 0.0f, 25.0f);
                dirty |= ImGui::IsItemDeactivatedAfterEdit();
                if (ImGui::IsItemHovered()) { ImGui::SetTooltip("The wall stands on the path"); }
                const char* chamferSides[] = {"Both", "Left", "Right"};
                int sides = static_cast<int>(component.profile.wallChamfer);
                if (ImGui::Combo("Chamfer Sides", &sides, chamferSides, IM_ARRAYSIZE(chamferSides))) {
                    component.profile.wallChamfer = static_cast<Assets::SplineWallChamfer>(sides);
                    dirty = true;
                }
                const char* chamferEdges[] = {"Top", "Bottom", "Both"};
                int edges = static_cast<int>(component.profile.wallChamferEdge);
                if (ImGui::Combo("Chamfer Edges", &edges, chamferEdges, IM_ARRAYSIZE(chamferEdges))) {
                    component.profile.wallChamferEdge = static_cast<Assets::SplineWallChamferEdge>(edges);
                    dirty = true;
                }
            }
            if (pt == Assets::SplineProfileType::RoundedRect || pt == Assets::SplineProfileType::Handrail || pt == Assets::SplineProfileType::Wall) {
                ImGui::DragInt("Corner Segments", &component.profile.cornerSegments, 1, 1, 16);
                dirty |= ImGui::IsItemDeactivatedAfterEdit();
            }
            if (pt == Assets::SplineProfileType::IBeam || pt == Assets::SplineProfileType::UChannel
                || pt == Assets::SplineProfileType::LAngle || pt == Assets::SplineProfileType::RailHead) {
                ImGui::DragFloat("Thickness", &component.profile.thickness, 0.005f, 0.001f, 25.0f);
                dirty |= ImGui::IsItemDeactivatedAfterEdit();
            }
        }

        ImGui::DragFloat("Roll Angle", &component.rollAngle, 1.0f, -180.0f, 180.0f, "%.1f deg");
        dirty |= ImGui::IsItemDeactivatedAfterEdit();
        ImGui::DragInt("Segments/Span", &component.segmentsPerSpan, 1, 1, 32);
        dirty |= ImGui::IsItemDeactivatedAfterEdit();
        ImGui::BeginDisabled(component.spline.bClosed);
        if (ImGui::Checkbox("Caps", &component.bCaps)) { dirty = true; }
        ImGui::EndDisabled();
        ImGui::SameLine();
        if (ImGui::Checkbox("Closed", &component.spline.bClosed)) { dirty = true; }

        if (ImGui::Checkbox("Railing", &component.railing.bEnabled)) { dirty = true; }
        if (component.railing.bEnabled) {
            auto& rail = component.railing;
            ImGui::DragFloat("Lateral Offset", &rail.lateralOffset, 0.01f, -50.0f, 50.0f);
            dirty |= ImGui::IsItemDeactivatedAfterEdit();
            ImGui::SeparatorText("Lanes (lateral, vertical | width x, height x)");
            auto setLanes = [&rail](std::initializer_list<Vec2> lanes, std::initializer_list<Vec2> scales) {
                rail.lanes.Clear();
                rail.laneScales.Clear();
                for (const Vec2& lane : lanes) { rail.lanes.PushBack(lane); }
                for (const Vec2& scale : scales) { rail.laneScales.PushBack(scale); }
            };
            if (ImGui::SmallButton("2-Rail")) {
                setLanes({{0.0f, 1.0f}, {0.0f, 0.5f}}, {{1.0f, 1.0f}, {0.6f, 0.6f}});
                dirty = true;
            }
            ImGui::SameLine();
            if (ImGui::SmallButton("3-Rail")) {
                setLanes({{0.0f, 1.0f}, {0.0f, 0.66f}, {0.0f, 0.33f}}, {{1.0f, 1.0f}, {0.6f, 0.6f}, {0.6f, 0.6f}});
                dirty = true;
            }
            ImGui::SameLine();
            if (ImGui::SmallButton("Dual")) {
                setLanes({{-0.5f, 0.0f}, {0.5f, 0.0f}}, {{1.0f, 1.0f}, {1.0f, 1.0f}});
                dirty = true;
            }

            auto padLaneScales = [&rail] {
                while (rail.laneScales.Size() < rail.lanes.Size()) { rail.laneScales.PushBack(Vec2{1.0f, 1.0f}); }
            };
            const float laneFieldWidth = (ImGui::GetContentRegionAvail().x - ImGui::GetFrameHeight() - ImGui::GetStyle().ItemSpacing.x * 2.0f) * 0.5f;
            int laneToRemove = -1;
            for (int li = 0; li < static_cast<int>(rail.lanes.Size()); li++) {
                ImGui::PushID(2000 + li);
                float lane2[2] = {rail.lanes[li].x, rail.lanes[li].y};
                ImGui::SetNextItemWidth(laneFieldWidth);
                if (ImGui::DragFloat2("##lane", lane2, 0.01f, -50.0f, 50.0f)) {
                    rail.lanes[li] = Vec2{lane2[0], lane2[1]};
                }
                dirty |= ImGui::IsItemDeactivatedAfterEdit();
                ImGui::SameLine();
                const Vec2 laneScale = rail.LaneScale(static_cast<size_t>(li));
                float scale2[2] = {laneScale.x, laneScale.y};
                ImGui::SetNextItemWidth(laneFieldWidth);
                if (ImGui::DragFloat2("##lanescale", scale2, 0.01f, 0.01f, 10.0f, "%.2fx", ImGuiSliderFlags_AlwaysClamp)) {
                    padLaneScales();
                    rail.laneScales[li] = Vec2{scale2[0], scale2[1]};
                }
                dirty |= ImGui::IsItemDeactivatedAfterEdit();
                ImGui::SameLine();
                if (ImGui::SmallButton("X")) { laneToRemove = li; }
                ImGui::PopID();
            }
            if (laneToRemove >= 0) {
                padLaneScales();
                rail.lanes.RemoveAt(static_cast<size_t>(laneToRemove));
                rail.laneScales.RemoveAt(static_cast<size_t>(laneToRemove));
                dirty = true;
            }
            if (rail.lanes.Size() < 8 && ImGui::SmallButton("Add Lane")) {
                padLaneScales();
                const Vec2 scale = rail.lanes.IsEmpty() ? Vec2{1.0f, 1.0f} : rail.LaneScale(rail.lanes.Size() - 1);
                rail.lanes.PushBack(Vec2{0.0f, 0.0f});
                rail.laneScales.PushBack(scale);
                dirty = true;
            }

            ImGui::BeginDisabled(rail.lanes.Size() != 2);
            if (ImGui::Checkbox("Cross Planks", &component.bCrossPlanks)) { dirty = true; }
            if (component.bCrossPlanks && rail.lanes.Size() == 2) {
                ImGui::DragInt("Plank Interval", &component.crossPlankInterval, 1, 1, 32);
                dirty |= ImGui::IsItemDeactivatedAfterEdit();
                ImGui::DragFloat("Plank Height", &component.crossPlankHeight, 0.01f, -10.0f, 10.0f);
                dirty |= ImGui::IsItemDeactivatedAfterEdit();
                ImGui::DragFloat("Plank Thickness", &component.crossPlankThickness, 0.005f, 0.001f, 10.0f);
                dirty |= ImGui::IsItemDeactivatedAfterEdit();
                ImGui::DragFloat("Plank Length", &component.crossPlankLength, 0.005f, 0.001f, 50.0f);
                dirty |= ImGui::IsItemDeactivatedAfterEdit();
            }
            ImGui::EndDisabled();

            if (ImGui::Checkbox("Posts", &rail.bPosts)) { dirty = true; }
            if (rail.bPosts) {
                ImGui::DragInt("Post Interval", &rail.postInterval, 1, 1, 64);
                dirty |= ImGui::IsItemDeactivatedAfterEdit();
                ImGui::DragInt("Posts Per Interval", &rail.postsPerInterval, 1, 1, 64);
                dirty |= ImGui::IsItemDeactivatedAfterEdit();
                if (ImGui::IsItemHovered()) { ImGui::SetTooltip("Posts every Post Interval / Posts Per Interval rings; above 1 places posts between rings"); }
                ImGui::DragFloat("Post Bottom", &rail.postBottom, 0.01f, -10.0f, 10.0f);
                dirty |= ImGui::IsItemDeactivatedAfterEdit();
                ImGui::DragFloat("Post Top", &rail.postTop, 0.01f, -10.0f, 10.0f);
                dirty |= ImGui::IsItemDeactivatedAfterEdit();
                // Cap post cross-section at the rail width so the post never pokes out from under the rail it meets.
                const float railWidth = ((component.profile.type == Assets::SplineProfileType::Tube)
                                             ? 2.0f * component.radius
                                             : std::max(component.profile.width, component.profile.height)) * rail.MinLaneScale();
                const char* postShapeNames[] = {"Box", "Cylinder", "Capsule"};
                int postShapeInt = static_cast<int>(rail.postShape);
                if (ImGui::Combo("Post Shape", &postShapeInt, postShapeNames, IM_ARRAYSIZE(postShapeNames))) {
                    rail.postShape = static_cast<Assets::SplinePostShape>(postShapeInt);
                    dirty = true;
                }
                if (rail.postShape == Assets::SplinePostShape::Box) {
                    float postSize[2] = {std::min(rail.postSize.x, railWidth), std::min(rail.postSize.y, railWidth)};
                    if (ImGui::DragFloat2("Post Size", postSize, 0.005f, 0.001f, railWidth, "%.3f", ImGuiSliderFlags_AlwaysClamp)) {
                        rail.postSize = Vec2{postSize[0], postSize[1]};
                    }
                    dirty |= ImGui::IsItemDeactivatedAfterEdit();
                }
                else {
                    float diameter = std::min(rail.postSize.x, railWidth);
                    if (ImGui::DragFloat("Post Diameter", &diameter, 0.005f, 0.001f, railWidth, "%.3f", ImGuiSliderFlags_AlwaysClamp)) {
                        rail.postSize.x = diameter;
                    }
                    dirty |= ImGui::IsItemDeactivatedAfterEdit();
                    ImGui::DragInt("Post Sides", &rail.postSides, 1, 3, 64);
                    dirty |= ImGui::IsItemDeactivatedAfterEdit();
                }
                ImGui::DragFloat("Post Lateral", &rail.postLateral, 0.01f, -50.0f, 50.0f);
                dirty |= ImGui::IsItemDeactivatedAfterEdit();
            }
        }

        int pointToRemove = -1;
        int pointToSwap = -1;
        const int cpCount = static_cast<int>(component.spline.points.Size());
        const auto pointsHeader = Core::InlineString<64>::Format("Control Points (%d)###splinecps", cpCount);
        const bool bShowPoints = ImGui::CollapsingHeader(pointsHeader.c_str());
        if (!bShowPoints) {
            editPointIdx = -1;
            hasGizmoClaim = false;
        }
        for (int i = 0; bShowPoints && i < cpCount; i++) {
            ImGui::PushID(i);
            const bool isEditing = (editPointIdx == i);

            ImGui::BeginDisabled(i == 0);
            if (ImGui::ArrowButton("##up", ImGuiDir_Up)) { pointToSwap = i - 1; }
            ImGui::EndDisabled();
            ImGui::SameLine();
            ImGui::BeginDisabled(i == cpCount - 1);
            if (ImGui::ArrowButton("##dn", ImGuiDir_Down)) { pointToSwap = i; }
            ImGui::EndDisabled();
            ImGui::SameLine();

            ImGui::PushStyleColor(ImGuiCol_Button, isEditing ? Editor::BUTTON_EDITING : Editor::BUTTON_IDLE);
            ImGui::BeginDisabled(edit.IsMulti() || ((state->editor.bExclusiveGizmoActive || state->editor.bExclusiveGizmoActivePrev) && !isEditing));
            if (ImGui::SmallButton(isEditing ? "D##edit" : "E##edit")) {
                editPointIdx = isEditing ? -1 : i;
                if (editPointIdx == -1) { hasGizmoClaim = false; }
            }
            ImGui::EndDisabled();
            ImGui::PopStyleColor();
            ImGui::SameLine();

            char label[16];
            snprintf(label, sizeof(label), "##cp%d", i);
            if (ImGui::DragFloat3(label, &component.spline.points[i].pos.x, 0.01f)) {}
            dirty |= ImGui::IsItemDeactivatedAfterEdit();
            ImGui::SameLine();

            ImGui::BeginDisabled(cpCount <= 2);
            ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0, 0, 0, 0));
            if (ImGui::SmallButton("X##rmpt")) {
                pointToRemove = i;
                if (editPointIdx == i) { editPointIdx = -1; }
                else if (editPointIdx > i) { editPointIdx--; }
            }
            ImGui::PopStyleColor();
            ImGui::EndDisabled();

            {
                char rollLabel[16];
                snprintf(rollLabel, sizeof(rollLabel), "##roll%d", i);
                ImGui::SetCursorPosX(ImGui::GetCursorPosX() + 24.0f);
                ImGui::SetNextItemWidth(80.0f);
                ImGui::DragFloat(rollLabel, &component.spline.points[i].roll, 1.0f, -360.0f, 360.0f, "%.1f\xC2\xB0");
                dirty |= ImGui::IsItemDeactivatedAfterEdit();
            }

            ImGui::PopID();
        }

        if (pointToRemove >= 0) {
            component.spline.points.RemoveAt(static_cast<size_t>(pointToRemove));
            dirty = true;
        }
        if (pointToSwap >= 0 && pointToSwap + 1 < cpCount) {
            std::swap(component.spline.points[pointToSwap], component.spline.points[pointToSwap + 1]);
            if (editPointIdx == pointToSwap) { editPointIdx = pointToSwap + 1; }
            else if (editPointIdx == pointToSwap + 1) { editPointIdx = pointToSwap; }
            dirty = true;
        }

        ImGui::BeginDisabled(component.spline.points.IsFull());
        if (bShowPoints && ImGui::Button("Add Point")) {
            const Core::SplinePoint last = component.spline.points.Back();
            const glm::vec3 prev = component.spline.points.Size() >= 2
                                       ? component.spline.points[component.spline.points.Size() - 2].pos
                                       : last.pos - glm::vec3(0, 0, 1);
            component.spline.points.PushBack({last.pos + glm::normalize(last.pos - prev), last.roll});
            dirty = true;
        }
        ImGui::EndDisabled();


        const int liveCpCount = static_cast<int>(component.spline.points.Size());

        auto* transform = registry.TryGet<TransformComponent>(entity);
        glm::mat4 entityMat(1.0f);
        if (transform) {
            const auto* world = registry.TryGet<WorldTransformRuntime>(entity);
            const auto* rt = registry.TryGet<RenderTransformRuntime>(entity);
            const glm::vec3 renderOffset = rt ? rt->renderOffset : glm::vec3(0.0f);
            const glm::quat renderRotation = rt ? rt->renderRotation : glm::quat(1.0f, 0.0f, 0.0f, 0.0f);
            entityMat = glm::translate(world ? GetMatrix(*world) : glm::mat4(1.0f), renderOffset) * glm::mat4_cast(renderRotation);
        }
        const glm::mat4 entityMatInv = glm::inverse(entityMat);

        if (editPointIdx == -1) { hasGizmoClaim = false; }
        if (hasGizmoClaim && transform && editPointIdx < liveCpCount) {
            const glm::mat4 view = registry.Frame<Render::RenderView>().currentViewData.view;
            const glm::mat4 proj = registry.Frame<Render::RenderView>().currentViewData.proj;
            const int idx = editPointIdx;

            const auto& points = component.spline.points;
            glm::vec3 worldPt = glm::vec3(entityMat * glm::vec4(points[idx].pos, 1.0f));

            glm::vec3 localTangent;
            if (liveCpCount < 2) { localTangent = glm::vec3(0, 0, 1); }
            else if (idx == 0) { localTangent = glm::normalize(points[1].pos - points[0].pos); }
            else if (idx == liveCpCount - 1) { localTangent = glm::normalize(points[liveCpCount - 1].pos - points[liveCpCount - 2].pos); }
            else { localTangent = glm::normalize(points[idx + 1].pos - points[idx - 1].pos); }

            glm::vec3 worldTangent = glm::normalize(glm::vec3(entityMat * glm::vec4(localTangent, 0.0f)));

            glm::vec3 refUp = {0, 1, 0};
            if (glm::abs(glm::dot(worldTangent, refUp)) > 0.99f) { refUp = {1, 0, 0}; }
            glm::vec3 baseRight = glm::normalize(glm::cross(refUp, worldTangent));
            glm::vec3 baseUp = glm::normalize(glm::cross(worldTangent, baseRight));

            float currentRoll = glm::radians(points[idx].roll);
            glm::vec3 rRight = glm::cos(currentRoll) * baseRight + glm::sin(currentRoll) * baseUp;
            glm::vec3 rUp = -glm::sin(currentRoll) * baseRight + glm::cos(currentRoll) * baseUp;

            glm::mat4 mat(1.0f);
            mat[0] = glm::vec4(rRight, 0);
            mat[1] = glm::vec4(rUp, 0);
            mat[2] = glm::vec4(worldTangent, 0);
            mat[3] = glm::vec4(worldPt, 1);

            const auto gizmoOp = (state->editor.currentGizmoOperation == ImGuizmo::SCALE)
                ? ImGuizmo::TRANSLATE
                : state->editor.currentGizmoOperation;

            ImGuizmo::PushID(Editor::GizmoId::SPLINE_POINT_BASE + editPointIdx);
            if (ImGuizmo::Manipulate(
                glm::value_ptr(view), glm::value_ptr(proj),
                gizmoOp, ImGuizmo::LOCAL,
                glm::value_ptr(mat))) {
                component.spline.points[idx].pos = glm::vec3(entityMatInv * glm::vec4(glm::vec3(mat[3]), 1.0f));
                if (gizmoOp == ImGuizmo::ROTATE) {
                    glm::vec3 newRight = glm::normalize(glm::vec3(mat[0]));
                    component.spline.points[idx].roll = glm::degrees(glm::atan(glm::dot(newRight, baseUp), glm::dot(newRight, baseRight)));
                }
            }
            const bool usingGizmo = ImGuizmo::IsUsing();
            ImGuizmo::PopID();
            if (!usingGizmo && wasUsingGizmo) {
                dirty = true;
            }
            wasUsingGizmo = usingGizmo;
        }

        // Debug: draw control polygon and point spheres
        if (bShowPoints) {
            constexpr glm::vec4 LINE_COLOR{0.3f, 0.7f, 1.0f, 1.0f};
            constexpr glm::vec4 POINT_COLOR{0.5f, 0.9f, 1.0f, 1.0f};
            constexpr glm::vec4 EDIT_COLOR{1.0f, 0.7f, 0.1f, 1.0f};
            constexpr float POINT_RADIUS = 0.08f;

            for (int i = 0; i < liveCpCount; i++) {
                glm::vec3 wp = glm::vec3(entityMat * glm::vec4(component.spline.points[i].pos, 1.0f));
                DEBUG_ADD_SPHERE(debugDraws.debugSpheres, {wp, POINT_RADIUS, (i == editPointIdx) ? EDIT_COLOR : POINT_COLOR});
                const int nextI = component.spline.bClosed ? (i + 1) % liveCpCount : i + 1;
                if (nextI < liveCpCount || component.spline.bClosed) {
                    glm::vec3 wp2 = glm::vec3(entityMat * glm::vec4(component.spline.points[nextI].pos, 1.0f));
                    DEBUG_ADD_LINE(debugDraws.debugLines, {wp, wp2, LINE_COLOR});
                }
            }
        }

        // Material selector
        {
            if (Engine::BeginMaterialCombo(ctx, state, registry, "Material##spline", component.material, "(none)", edit.IsMixed(&SplineMeshComponent::material))) {
                if (ImGui::Selectable("(none)", !component.material.IsValid())) {
                    component.material = Assets::MaterialID{};
                    dirty = true;
                }
                const Assets::MaterialID picked = Engine::DrawMaterialSelector(ctx, state, registry, state->editor.materialSelector, component.material);
                if (picked.IsValid() && picked != component.material) {
                    component.material = picked;
                    dirty = true;
                }
                ImGui::EndCombo();
            }
        }
    }

    edit.PreviewDiff(before, component);
    if (dirty) {
        edit.Commit<SplineMeshComponent>();
    }

    if (hasGizmoClaim) { state->editor.bExclusiveGizmoActive = true; }

    return {.bRequestRemoval = remove};
}
} // Engine
