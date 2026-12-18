//
// Created by William on 2026-03-21.
//

#include "procedural_mesh_component.h"

#include "mesh_source_exclusion.h"
#include "engine/core/registry.h"
#include "spline_mesh_component.h"
#include "static_mesh_component.h"
#include "text3d_component.h"
#include "core/math/constants.h"
#include "core/math/euler.h"
#include "engine/include/engine_context.h"
#include "engine/asset_manager.h"
#include "engine/engine_api.h"
#include "engine/editor/editor_gizmo_helpers.h"
#include "engine/components/common_components.h"
#include "engine/components/core_components.h"
#include "engine/editor/editor_materials.h"
#include "engine/editor/editor_systems.h"
#include "engine/systems/scene_system.h"

namespace Engine::Component
{
void ProceduralMeshComponent::OnConstruct(Engine::EngineContext* ctx, Engine::EngineState* state, Engine::SystemRegistry& registry, entt::entity entity)
{
    registry.GetOrAdd<RenderFlagsComponent>(entity);
    auto& component = registry.GetMut<ProceduralMeshComponent>(entity);
    RecreateProceduralMesh(component, registry, entity);
}

void ProceduralMeshComponent::OnDestroy(Engine::EngineContext* ctx, Engine::EngineState* state, Engine::SystemRegistry& registry, entt::entity entity)
{
    registry.Remove<MeshRuntime>(entity);
    registry.Remove<ProceduralMeshLoadRequest>(entity);
    registry.Remove<ProceduralMeshLoadingFlag>(entity);
    registry.Remove<RenderTransformRuntime>(entity);
}

void RecreateProceduralMesh(ProceduralMeshComponent& component, Engine::SystemRegistry& registry, entt::entity entity)
{
    registry.Remove<ProceduralMeshLoadingFlag>(entity);
    if (!std::holds_alternative<std::monostate>(component.params)) {
        registry.Set<ProceduralMeshLoadRequest>(entity);
    }
    else {
        registry.Remove<MeshRuntime>(entity);
        registry.Remove<ProceduralMeshLoadRequest>(entity);
    }

    auto* transform = registry.TryGet<TransformComponent>(entity);
    glm::mat4 m = transform ? GetMatrix(*transform) : glm::mat4(1.0f);
    registry.Set<RenderTransformRuntime>(entity, RenderTransformRuntime{.modelMatrix = m, .previousMatrix = m, .renderOffset = component.renderOffset, .renderRotation = component.renderRotation});
    registry.Set<MultiframeDirtyRequest>(entity);
}
}

namespace Engine
{
bool Component::ProceduralMeshComponent::CanAdd(const Engine::EngineContext* ctx, const Engine::EngineState* state, const Engine::SystemRegistry& registry, entt::entity entity)
{
    return Component::MeshSources::NoneOtherThan<Component::ProceduralMeshComponent>(registry, entity);
}

/**
 * Samples the staircase helix into a control-point spline at the given radius, railHeight above the (continuous) nosing line.
 * Points are in stair-local space; capped at Spline::MaxPoints (subsamples evenly only past that many steps).
 */
static Core::Spline BuildSpiralRailingSpline(const Assets::SpiralStaircaseParams& p, float radius, float railHeight)
{
    Core::Spline spline;
    spline.mode = Core::SplineMode::CatmullRom;
    spline.bClosed = false;

    const int steps = std::max(1, p.stepCount);
    const float stepH = p.bSpecifyStepHeight ? p.stepHeight : p.totalHeight / static_cast<float>(steps);
    const float dStep = glm::radians(p.bSpecifyDegreesPerStep ? p.degreesPerStep : p.totalSweep / static_cast<float>(steps));
    const float heightPerRad = (dStep > DIVISION_EPSILON) ? stepH / dStep : 0.0f;
    const float totalAngle = static_cast<float>(steps) * dStep;

    // Sample by angular resolution (~1 control point per 6 deg of sweep) so the Catmull-Rom hugs the helix, at least one per step, capped at the spline budget.
    const float totalDeg = glm::degrees(totalAngle);
    const int desired = std::max(steps + 1, static_cast<int>(totalDeg / 6.0f) + 1);
    const int count = std::min(desired, static_cast<int>(Core::Spline::MaxPoints));
    for (int k = 0; k < count; k++) {
        const float f = (count <= 1) ? 0.0f : static_cast<float>(k) / static_cast<float>(count - 1);
        const float a = f * totalAngle;
        const float h = a * heightPerRad + railHeight;
        spline.points.PushBack({glm::vec3{radius * cosf(a), h, radius * sinf(a)}});
    }
    return spline;
}

/** Spawns a child entity (parented to the stair) carrying a railing-mode SplineMeshComponent that traces the helix at `radius`. */
static void CreateSpiralRailingEntity(Engine::EngineState* state, Engine::SystemRegistry& registry, entt::entity stairEntity,
                                      const Assets::SpiralStaircaseParams& p, float radius, float railHeight, const char* suffix)
{
    const entt::entity child = CreateSceneEntity(state, registry);

    if (auto* nm = registry.TryGetMut<Component::NameComponent>(child)) {
        Core::InlineString<128> base("Railing");
        if (const auto* parentName = registry.TryGet<Component::NameComponent>(stairEntity)) { base = parentName->name; }
        nm->name = Core::InlineString<128>::Format("%s Railing (%s)", base.c_str(), suffix);
    }

    SetParent(state, child, stairEntity, registry);

    // Child sits at the stair's local origin so the local-space railing spline aligns with the stair geometry.
    auto& ct = registry.GetMut<Component::TransformComponent>(child);
    ct.translation = glm::vec3{0.0f};
    ct.rotation = glm::quat{1.0f, 0.0f, 0.0f, 0.0f};
    ct.scale = glm::vec3{1.0f};
    registry.Set<Component::DirtyTransformRequest>(child);

    Component::SplineMeshComponent rc{};
    rc.spline = BuildSpiralRailingSpline(p, radius, railHeight);
    rc.radius = 0.04f;
    rc.sides = 8;
    rc.segmentsPerSpan = 8;
    rc.bCaps = true;
    rc.profile.type = Assets::SplineProfileType::Tube;
    rc.railing.bEnabled = true;
    rc.railing.lanes.Clear();
    rc.railing.lanes.PushBack(glm::vec2{0.0f, 0.0f});
    rc.railing.bPosts = true;
    rc.railing.postBottom = -railHeight;
    rc.railing.postTop = 0.0f;
    rc.railing.postSize = glm::vec2{0.03f, 0.03f};
    rc.railing.postInterval = rc.segmentsPerSpan;
    registry.Add<Component::SplineMeshComponent>(child, std::move(rc));

    MarkSceneModified(state, state->scene.currentSceneId);
}

void Component::ProceduralMeshComponent::OnEditPreview(Engine::EngineContext* ctx, Engine::EngineState* state, Engine::SystemRegistry& registry, entt::entity entity)
{
    const auto& component = registry.Get<ProceduralMeshComponent>(entity);
    if (auto* rt = registry.TryGetMut<RenderTransformRuntime>(entity)) {
        rt->renderOffset = component.renderOffset;
        rt->renderRotation = component.renderRotation;
        registry.Set<MultiframeDirtyRequest>(entity);
    }
}

void Component::ProceduralMeshComponent::OnEditCommit(Engine::EngineContext* ctx, Engine::EngineState* state, Engine::SystemRegistry& registry, entt::entity entity)
{
    RecreateProceduralMesh(registry.GetMut<ProceduralMeshComponent>(entity), registry, entity);
}

static constexpr const char* gShapeNames[] = {
    "", "Staircase", "Box", "Cylinder", "Capsule", "Torus", "Arch", "Wedge", "Cone", "Door", "Plane", "Sphere", "Subdivided Sphere", "Hemisphere", "Pipe", "Tetrahedron", "Octahedron",
    "Icosahedron", "Dodecahedron", "Klein Bottle", "Trefoil Knot", "Curved Ramp", "Bowl", "Spiral Staircase", "Ring", "Wall", "Lattice", "Corrugated Panel", "Terrace", "Pyramid",
    "Slanted Beam", "Pilaster", "Coffered Slab", "Tube"
};
static_assert(std::size(gShapeNames) == std::variant_size_v<Assets::ProceduralParams>);

const char* Component::ProceduralShapeName(size_t index)
{
    return index < std::size(gShapeNames) ? gShapeNames[index] : "";
}

template<size_t... I>
static Assets::ProceduralParams DefaultProceduralParams(size_t index, std::index_sequence<I...>)
{
    Assets::ProceduralParams params;
    ((I == index ? (params.emplace<I>(), 0) : 0), ...);
    return params;
}

static bool DrawChamferEditor(float* chamferX, float* chamferY, float* chamferZ, int32_t* segments)
{
    bool dirty = false;
    float* edges[3] = {chamferX, chamferY, chamferZ};
    float depth = 0.0f;
    for (int32_t c = 0; c < 3; c++) {
        for (int32_t i = 0; i < 4; i++) { depth = glm::max(depth, edges[c][i]); }
    }
    const bool bAnyChamfered = depth > 0.0f;
    if (ImGui::DragFloat("Chamfer", &depth, 0.002f, 0.0f, 10.0f, "%.3f")) {
        for (int32_t c = 0; c < 3; c++) {
            for (int32_t i = 0; i < 4; i++) {
                if (!bAnyChamfered || edges[c][i] > 0.0f) { edges[c][i] = depth; }
            }
        }
    }
    dirty |= ImGui::IsItemDeactivatedAfterEdit();
    ImGui::DragInt("Chamfer Segments", segments, 0.1f, 1, Assets::MAX_CHAMFER_SEGMENTS, "%d", ImGuiSliderFlags_AlwaysClamp);
    dirty |= ImGui::IsItemDeactivatedAfterEdit();
    if (ImGui::IsItemHovered()) { ImGui::SetTooltip("1 is a flat bevel; more rounds each chamfered edge into an arc"); }

    auto applyPreset = [&](uint32_t mask) {
        const float presetDepth = depth > 0.0f ? depth : 0.02f;
        for (int32_t c = 0; c < 3; c++) {
            for (int32_t i = 0; i < 4; i++) { edges[c][i] = (mask >> (c * 4 + i)) & 1u ? presetDepth : 0.0f; }
        }
        dirty = true;
    };
    if (ImGui::SmallButton("All")) { applyPreset(0xFFFu); }
    ImGui::SameLine();
    if (ImGui::SmallButton("Top")) { applyPreset(0xAu | (0xCu << 8)); }
    ImGui::SameLine();
    if (ImGui::SmallButton("Bottom")) { applyPreset(0x5u | (0x3u << 8)); }
    ImGui::SameLine();
    if (ImGui::SmallButton("Vertical")) { applyPreset(0xFu << 4); }
    ImGui::SameLine();
    if (ImGui::SmallButton("Clear")) { applyPreset(0u); }

    if (ImGui::TreeNode("Chamfer Per Edge")) {
        ImGui::DragFloat4("X Edges", chamferX, 0.002f, 0.0f, 10.0f, "%.3f");
        dirty |= ImGui::IsItemDeactivatedAfterEdit();
        ImGui::DragFloat4("Y Edges", chamferY, 0.002f, 0.0f, 10.0f, "%.3f");
        dirty |= ImGui::IsItemDeactivatedAfterEdit();
        ImGui::DragFloat4("Z Edges", chamferZ, 0.002f, 0.0f, 10.0f, "%.3f");
        dirty |= ImGui::IsItemDeactivatedAfterEdit();
        ImGui::TreePop();
    }
    return dirty;
}

/**
 * Dot handle per face of a corner-pivot shape's [0, size] extent; the opposite face stays put, so low faces move the entity (without undo, the caller records it on release).
 * @param setSize called as setSize(axis, newSize)
 * @return true when the size changed this frame
 */
template<typename SetSize>
static bool DrawExtentFaceHandles(Engine::EngineContext* ctx, Engine::EngineState* state, Engine::SystemRegistry& registry, Engine::EditContext& edit, const Component::ProceduralMeshComponent& component, Vec3 size, SetSize&& setSize,
                                  bool& bOutMovedEntity)
{
    const entt::entity entity = edit.Primary();
    auto* transform = registry.TryGetMut<Component::TransformComponent>(entity);
    if (!transform) { return false; }

    const auto& vd = registry.Frame<Render::RenderView>().currentViewData;
    const Vec4 viewport{
        static_cast<float>(ctx->windowContext.viewportOffsetX),
        static_cast<float>(ctx->windowContext.viewportOffsetY),
        static_cast<float>(ctx->windowContext.viewportWidth),
        static_cast<float>(ctx->windowContext.viewportHeight),
    };

    Mat4 parentWorld{1.0f};
    if (auto* h = registry.TryGet<Component::HierarchyComponent>(entity); h && registry.Valid(h->parent)) {
        parentWorld = Component::ComputeWorldTransform(registry, h->parent).GetMatrix();
    }
    const Mat4 meshToWorld = Component::ComputeWorldTransform(registry, entity).GetMatrix() * glm::translate(Mat4(1.0f), component.renderOffset) * glm::mat4_cast(component.renderRotation);

    const ImU32 colors[3] = {Editor::COLOR_AXIS_X, Editor::COLOR_AXIS_Y, Editor::COLOR_AXIS_Z};
    const bool bSnap = state->editor.bSnapEnabled && state->editor.snapTranslation > 0.0f;
    bool bResized = false;
    for (int i = 0; i < 3; ++i) {
        Vec3 unit{0.0f};
        unit[i] = 1.0f;
        const Vec3 axisWorld = Vec3(meshToWorld * Vec4(unit, 0.0f));
        const float axisScale = glm::length(axisWorld);
        if (axisScale < DIVISION_EPSILON) { continue; }
        for (int s = 0; s < 2; ++s) {
            const bool bHigh = s == 0;
            const Vec3 outward = axisWorld / axisScale * (bHigh ? 1.0f : -1.0f);
            Vec3 center = size * 0.5f;
            center[i] = bHigh ? size[i] : 0.0f;
            const Vec3 handlePos = Vec3(meshToWorld * Vec4(center, 1.0f));
            Editor::AxisDotHandle(Editor::DotHandleId::PROCEDURAL_FACE_BASE + i * 2 + s, handlePos, outward, vd.view, vd.proj, viewport, vd.cameraPos, state,
                                  [&](Vec3 newPt) {
                                      const Vec3 opposite = handlePos - outward * (size[i] * axisScale);
                                      float newSize = glm::dot(newPt - opposite, outward) / axisScale;
                                      if (bSnap) { newSize = glm::round(newSize / state->editor.snapTranslation) * state->editor.snapTranslation; }
                                      newSize = glm::max(newSize, bSnap ? state->editor.snapTranslation : 0.01f);
                                      const float delta = newSize - size[i];
                                      if (glm::abs(delta) < GEOMETRY_EPSILON) { return; }
                                      setSize(i, newSize);
                                      bResized = true;
                                      if (!bHigh) {
                                          transform->translation += Vec3(glm::inverse(parentWorld) * Vec4(-axisWorld * delta, 0.0f));
                                          Component::TransformComponent::OnEditPreview(ctx, state, registry, entity);
                                          bOutMovedEntity = true;
                                      }
                                  },
                                  colors[i]);
        }
    }
    return bResized;
}

static bool HasFaceHandles(const Assets::ProceduralParams& params)
{
    return std::holds_alternative<Assets::BoxParams>(params) || std::holds_alternative<Assets::StaircaseParams>(params) || std::holds_alternative<Assets::WedgeParams>(params);
}

static bool DrawShapeFaceHandles(Engine::EngineContext* ctx, Engine::EngineState* state, Engine::SystemRegistry& registry, Engine::EditContext& edit, Component::ProceduralMeshComponent& component, bool& bOutMovedEntity)
{
    if (auto* box = std::get_if<Assets::BoxParams>(&component.params)) {
        float* sizes[3] = {&box->sizeX, &box->sizeY, &box->sizeZ};
        return DrawExtentFaceHandles(ctx, state, registry, edit, component, {box->sizeX, box->sizeY, box->sizeZ}, [&](int axis, float v) { *sizes[axis] = v; }, bOutMovedEntity);
    }
    if (auto* wedge = std::get_if<Assets::WedgeParams>(&component.params)) {
        const float base = glm::max(wedge->baseHeight, 0.0f);
        return DrawExtentFaceHandles(ctx, state, registry, edit, component, {wedge->sizeX, base + wedge->sizeY, wedge->sizeZ}, [&](int axis, float v) {
            if (axis == 0) { wedge->sizeX = v; }
            else if (axis == 1) { wedge->sizeY = glm::max(v - base, 0.01f); }
            else { wedge->sizeZ = v; }
        }, bOutMovedEntity);
    }
    if (auto* stairs = std::get_if<Assets::StaircaseParams>(&component.params)) {
        const int32_t steps = std::max(stairs->stepCount, 1);
        return DrawExtentFaceHandles(ctx, state, registry, edit, component, {stairs->width, stairs->totalHeight, Assets::StaircaseTotalDepth(*stairs)}, [&](int axis, float v) {
            if (axis == 0) {
                stairs->width = v;
            }
            else if (axis == 1) {
                stairs->totalHeight = v;
                if (stairs->bSpecifyStepHeight) { stairs->stepCount = std::max(1, static_cast<int32_t>(std::ceil(v / std::max(stairs->stepHeight, 0.001f)))); }
            }
            else if (stairs->bSpecifyStepDepth) {
                stairs->stepDepth = v / static_cast<float>(steps);
            }
            else {
                stairs->totalDepth = v;
            }
        }, bOutMovedEntity);
    }
    return false;
}

Engine::ComponentEditorResult Component::ProceduralMeshComponent::DrawEditor(Engine::EngineContext* ctx, Engine::EngineState* state, Engine::SystemRegistry& registry, Engine::EditContext& edit, const char* name)
{
    const entt::entity entity = edit.Primary();
    static entt::entity editEntity = entt::null;
    static bool bEditingOffset = false;
    static bool bFaceHandles = true;
    static bool bFaceDragging = false;
    static bool bFaceMovedEntity = false;
    static glm::vec3 faceDragStartTranslation{0.0f};

    if (editEntity != entity || edit.IsMulti()) {
        editEntity = entity;
        bEditingOffset = false;
        bFaceDragging = false;
        bFaceMovedEntity = false;
    }

    const ProceduralMeshComponent before = edit.Get<ProceduralMeshComponent>();
    ProceduralMeshComponent component = before;
    bool bCommit = false;

    if (bEditingOffset) { state->editor.bExclusiveGizmoActive = true; }

    bool open = ImGui::CollapsingHeader("Procedural Mesh", ImGuiTreeNodeFlags_DefaultOpen | ImGuiTreeNodeFlags_AllowOverlap);
    ImGui::SameLine(ImGui::GetContentRegionAvail().x - 10.f);
    ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0, 0, 0, 0));
    bool remove = ImGui::SmallButton("X##deleteproceduralmesh");
    ImGui::PopStyleColor();

    if (open) {
        if (DrawRenderFlagToggles(edit, RENDER_TOGGLE_ALL)) {
            edit.ForEachTarget<ProceduralMeshComponent>([&registry](entt::entity e) { registry.Set<ProceduralMeshLoadingFlag>(e); });
        }

        const size_t shapeIndex = component.params.index();
        if (ImGui::BeginCombo("Shape", gShapeNames[shapeIndex])) {
            for (size_t i = 1; i < std::size(gShapeNames); ++i) {
                if (ImGui::Selectable(gShapeNames[i], i == shapeIndex) && i != shapeIndex) {
                    component.params = DefaultProceduralParams(i, std::make_index_sequence<std::variant_size_v<Assets::ProceduralParams>>{});
                    bCommit = true;
                }
            }
            ImGui::EndCombo();
        }

        if (!std::holds_alternative<std::monostate>(component.params)) {
            bool dirty = false;
            std::visit([&dirty, state, &registry, entity]<typename Shape>(Shape& p) {
                using T = std::decay_t<Shape>;
                if constexpr (std::is_same_v<T, Assets::StaircaseParams>) {
                    ImGui::DragFloat("Width", &p.width, 0.01f, 0.01f, 100.0f);
                    dirty |= ImGui::IsItemDeactivatedAfterEdit();
                    if (p.bSpecifyStepDepth) {
                        float derivedDepth = Assets::StaircaseTotalDepth(p);
                        ImGui::BeginDisabled(true);
                        ImGui::DragFloat("Total Depth", &derivedDepth, 0.01f, 0.01f, 100.0f);
                        ImGui::EndDisabled();
                    }
                    else {
                        ImGui::DragFloat("Total Depth", &p.totalDepth, 0.01f, 0.01f, 100.0f);
                        dirty |= ImGui::IsItemDeactivatedAfterEdit();
                    }
                    if (ImGui::Checkbox("Specify Step Depth", &p.bSpecifyStepDepth)) {
                        if (p.bSpecifyStepDepth) {
                            p.stepDepth = p.totalDepth / static_cast<float>(std::max(p.stepCount, 1));
                        }
                        else {
                            p.totalDepth = p.stepDepth * static_cast<float>(std::max(p.stepCount, 1));
                        }
                        dirty = true;
                    }
                    if (p.bSpecifyStepDepth) {
                        ImGui::DragFloat("Step Depth", &p.stepDepth, 0.001f, 0.001f, 10.0f);
                        dirty |= ImGui::IsItemDeactivatedAfterEdit();
                    }
                    else {
                        float derivedStepDepth = p.totalDepth / static_cast<float>(std::max(p.stepCount, 1));
                        ImGui::BeginDisabled(true);
                        ImGui::DragFloat("Step Depth", &derivedStepDepth, 0.001f, 0.001f, 10.0f);
                        ImGui::EndDisabled();
                    }

                    // Total Height — always editable; drives stepCount when bSpecifyStepHeight
                    ImGui::DragFloat("Total Height", &p.totalHeight, 0.01f, 0.01f, 100.0f);
                    if (ImGui::IsItemDeactivatedAfterEdit()) {
                        if (p.bSpecifyStepHeight) {
                            p.stepCount = std::max(1, (int32_t) std::ceil(p.totalHeight / std::max(p.stepHeight, 0.001f)));
                        }
                        dirty = true;
                    }

                    if (ImGui::Checkbox("Specify Step Height", &p.bSpecifyStepHeight)) {
                        if (p.bSpecifyStepHeight) {
                            p.stepHeight = p.totalHeight / static_cast<float>(std::max(p.stepCount, 1));
                        }
                    }

                    // Step Count — editable when !bSpecifyStepHeight, greyed float when derived
                    if (p.bSpecifyStepHeight) {
                        float derivedCount = p.totalHeight / std::max(p.stepHeight, 0.001f);
                        ImGui::BeginDisabled(true);
                        ImGui::DragFloat("Step Count", &derivedCount, 1.0f, 1.0f, 256.0f, "%.2f");
                        ImGui::EndDisabled();
                    }
                    else {
                        ImGui::DragInt("Step Count", &p.stepCount, 1, 1, 256);
                        dirty |= ImGui::IsItemDeactivatedAfterEdit();
                    }

                    // Step Height — editable when bSpecifyStepHeight, greyed derived otherwise
                    if (p.bSpecifyStepHeight) {
                        ImGui::DragFloat("Step Height", &p.stepHeight, 0.001f, 0.001f, 10.0f);
                        if (ImGui::IsItemDeactivatedAfterEdit()) {
                            p.stepCount = std::max(1, (int32_t) std::ceil(p.totalHeight / std::max(p.stepHeight, 0.001f)));
                            dirty = true;
                        }
                    }
                    else {
                        float derivedHeight = p.totalHeight / static_cast<float>(std::max(p.stepCount, 1));
                        ImGui::BeginDisabled(true);
                        ImGui::DragFloat("Step Height", &derivedHeight, 0.001f, 0.001f, 10.0f);
                        ImGui::EndDisabled();
                    }

                    ImGui::DragFloat("Underside Thickness", &p.slabThickness, 0.005f, 0.0f, 100.0f);
                    dirty |= ImGui::IsItemDeactivatedAfterEdit();
                    if (ImGui::IsItemHovered()) { ImGui::SetTooltip("0 fills solid to the floor; above 0 the stair is a slab this thick with a sloped underside"); }

                    ImGui::DragFloat("Step Chamfer", &p.stepChamfer, 0.001f, 0.0f, 1.0f, "%.3f");
                    dirty |= ImGui::IsItemDeactivatedAfterEdit();
                    if (ImGui::IsItemHovered()) { ImGui::SetTooltip("Bevel on each step's front edge; mesh only, the collider stays square"); }

                    ImGui::DragFloat("Step Shift", &p.stepShift, 0.005f, -100.0f, 100.0f, "%.3f m");
                    dirty |= ImGui::IsItemDeactivatedAfterEdit();
                    if (ImGui::IsItemHovered()) { ImGui::SetTooltip("Sideways slide per step, so the flight runs on a diagonal; equal to the step depth follows a 45 degree edge"); }
                    ImGui::DragFloat("End Width", &p.endWidth, 0.005f, 0.0f, 100.0f, "%.3f m");
                    dirty |= ImGui::IsItemDeactivatedAfterEdit();
                    if (ImGui::IsItemHovered()) { ImGui::SetTooltip("Width at the top step, blending from Width; 0 keeps Width"); }

                    if (ImGui::Checkbox("Closed", &p.bIsClosed)) { dirty = true; }

                    ImGui::SeparatorText("Side Walls");
                    ImGui::DragFloat("Wall Height", &p.sideWallHeight, 0.005f, 0.0f, 100.0f);
                    dirty |= ImGui::IsItemDeactivatedAfterEdit();
                    if (ImGui::IsItemHovered()) { ImGui::SetTooltip("0 is off. Measured above the line through the riser feet, so a flat railing of the same height meets the wall at the top and bottom"); }
                    ImGui::DragFloat("Wall Thickness", &p.sideWallThickness, 0.005f, 0.0f, 100.0f);
                    dirty |= ImGui::IsItemDeactivatedAfterEdit();
                    if (ImGui::IsItemHovered()) { ImGui::SetTooltip("Added outside the treads; Width stays the walkable width"); }
                    ImGui::DragFloat("Wall Start", &p.sideWallStart, 0.005f, 0.0f, 100.0f);
                    dirty |= ImGui::IsItemDeactivatedAfterEdit();
                    if (ImGui::IsItemHovered()) { ImGui::SetTooltip("Distance in from the first riser where the walls begin, to leave room for a newel or pillar"); }
                    ImGui::DragFloat("Wall Chamfer", &p.sideWallChamfer, 0.001f, 0.0f, 1.0f, "%.3f");
                    dirty |= ImGui::IsItemDeactivatedAfterEdit();
                    if (ImGui::IsItemHovered()) { ImGui::SetTooltip("Bevel on both top edges of each wall; mesh only"); }
                    ImGui::TextUnformatted("Walls on");
                    ImGui::SameLine();
                    if (ImGui::Checkbox("-X##sidewall", &p.bSideWallNegX)) { dirty = true; }
                    ImGui::SameLine();
                    if (ImGui::Checkbox("+X##sidewall", &p.bSideWallPosX)) { dirty = true; }
                }
                else if constexpr (std::is_same_v<T, Assets::BoxParams>) {
                    const float innerSpacing = ImGui::GetStyle().ItemInnerSpacing.x;
                    const float outerSpacing = ImGui::GetStyle().ItemSpacing.x;
                    const float frameRounding = ImGui::GetStyle().FrameRounding;
                    const float fieldH = ImGui::GetFrameHeight();
                    const float labelColW = ImGui::CalcTextSize("Size").x + outerSpacing * 3.0f;
                    const float fieldW = (ImGui::GetContentRegionAvail().x - labelColW - innerSpacing * 2.0f) / 3.0f;
                    constexpr float stripW = 4.0f;
                    ImDrawList* dl = ImGui::GetWindowDrawList();

                    auto drawSizeField = [&](const char* id, float* val, ImU32 strip) {
                        ImGui::SetNextItemWidth(fieldW);
                        ImGui::DragFloat(id, val, 0.01f, 0.01f, 100.0f, "%.2f");
                        dirty |= ImGui::IsItemDeactivatedAfterEdit();
                        ImVec2 p = ImGui::GetItemRectMin();
                        dl->AddRectFilled(p, {p.x + stripW, p.y + fieldH}, strip, frameRounding, ImDrawFlags_RoundCornersLeft);
                    };

                    ImGui::AlignTextToFramePadding();
                    ImGui::TextUnformatted("Size");
                    ImGui::SameLine(labelColW);
                    drawSizeField("##bsx", &p.sizeX, Editor::COLOR_AXIS_X); ImGui::SameLine(0, innerSpacing);
                    drawSizeField("##bsy", &p.sizeY, Editor::COLOR_AXIS_Y); ImGui::SameLine(0, innerSpacing);
                    drawSizeField("##bsz", &p.sizeZ, Editor::COLOR_AXIS_Z);

                    dirty |= DrawChamferEditor(p.chamferX, p.chamferY, p.chamferZ, &p.chamferSegments);
                    ImGui::DragFloat("Fracture Top", &p.fractureTop, 0.005f, 0.0f, 10.0f, "%.3f");
                    dirty |= ImGui::IsItemDeactivatedAfterEdit();
                    ImGui::DragFloat("Fracture Bottom", &p.fractureBottom, 0.005f, 0.0f, 10.0f, "%.3f");
                    dirty |= ImGui::IsItemDeactivatedAfterEdit();
                    if (ImGui::IsItemHovered()) { ImGui::SetTooltip("Jagged broken end this deep instead of a flat face; chamfers are ignored. A bottom at seed s - 1 interlocks with a top at seed s"); }
                    int seed = static_cast<int>(p.fractureSeed);
                    if (ImGui::DragInt("Fracture Seed", &seed, 1.0f, 0, 1 << 30)) { p.fractureSeed = static_cast<uint32_t>(seed); }
                    dirty |= ImGui::IsItemDeactivatedAfterEdit();
                }
                else if constexpr (std::is_same_v<T, Assets::CylinderParams>) {
                    ImGui::DragFloat("Radius", &p.radius, 0.01f, 0.01f, 50.0f);
                    dirty |= ImGui::IsItemDeactivatedAfterEdit();
                    ImGui::DragFloat("Height", &p.height, 0.01f, 0.01f, 100.0f);
                    dirty |= ImGui::IsItemDeactivatedAfterEdit();
                    ImGui::DragInt("Slices", &p.slices, 1, 3, 1024);
                    dirty |= ImGui::IsItemDeactivatedAfterEdit();
                    if (ImGui::Checkbox("Capped", &p.bCapped)) { dirty = true; }
                }
                else if constexpr (std::is_same_v<T, Assets::CapsuleParams>) {
                    ImGui::DragFloat("Radius", &p.radius, 0.01f, 0.01f, 50.0f);
                    dirty |= ImGui::IsItemDeactivatedAfterEdit();
                    ImGui::DragFloat("Height", &p.height, 0.01f, 0.01f, 100.0f);
                    dirty |= ImGui::IsItemDeactivatedAfterEdit();
                    ImGui::DragInt("Slices", &p.slices, 1, 3, 128);
                    dirty |= ImGui::IsItemDeactivatedAfterEdit();
                    ImGui::DragInt("Rings", &p.rings, 1, 2, 64);
                    dirty |= ImGui::IsItemDeactivatedAfterEdit();
                }
                else if constexpr (std::is_same_v<T, Assets::TorusParams>) {
                    ImGui::DragFloat("Ring Radius", &p.ringRadius, 0.01f, 0.01f, 50.0f);
                    if (ImGui::IsItemDeactivatedAfterEdit()) {
                        p.tubeRadius = glm::clamp(p.tubeRadius, p.ringRadius * 0.1f, p.ringRadius * 0.99f);
                        dirty = true;
                    }
                    ImGui::DragFloat("Tube Radius", &p.tubeRadius, 0.01f, 0.001f, p.ringRadius * 0.99f);
                    if (ImGui::IsItemDeactivatedAfterEdit()) {
                        p.tubeRadius = glm::clamp(p.tubeRadius, p.ringRadius * 0.1f, p.ringRadius * 0.99f);
                        dirty = true;
                    }
                    ImGui::DragInt("Slices", &p.slices, 1, 3, 128);
                    dirty |= ImGui::IsItemDeactivatedAfterEdit();
                    ImGui::DragInt("Stacks", &p.stacks, 1, 3, 128);
                    dirty |= ImGui::IsItemDeactivatedAfterEdit();
                }
                else if constexpr (std::is_same_v<T, Assets::ArchParams>) {
                    ImGui::DragFloat("Width", &p.width, 0.01f, 0.01f, 100.0f);
                    dirty |= ImGui::IsItemDeactivatedAfterEdit();
                    ImGui::DragFloat("Height", &p.height, 0.01f, 0.01f, 100.0f);
                    dirty |= ImGui::IsItemDeactivatedAfterEdit();
                    ImGui::DragFloat("Depth", &p.depth, 0.01f, 0.01f, 100.0f);
                    dirty |= ImGui::IsItemDeactivatedAfterEdit();
                    ImGui::DragFloat("Thickness", &p.thickness, 0.01f, 0.01f, 50.0f);
                    dirty |= ImGui::IsItemDeactivatedAfterEdit();
                    ImGui::DragInt("Sides", &p.sides, 1, 1, 64);
                    dirty |= ImGui::IsItemDeactivatedAfterEdit();
                    if (ImGui::Checkbox("Fill Corners", &p.bFillCorners)) { dirty = true; }
                }
                else if constexpr (std::is_same_v<T, Assets::WedgeParams>) {
                    ImGui::DragFloat("Size X", &p.sizeX, 0.01f, 0.01f, 100.0f);
                    dirty |= ImGui::IsItemDeactivatedAfterEdit();
                    ImGui::DragFloat("Size Y", &p.sizeY, 0.01f, 0.01f, 100.0f);
                    dirty |= ImGui::IsItemDeactivatedAfterEdit();
                    ImGui::DragFloat("Size Z", &p.sizeZ, 0.01f, 0.01f, 100.0f);
                    dirty |= ImGui::IsItemDeactivatedAfterEdit();
                    ImGui::DragFloat("Base Height", &p.baseHeight, 0.005f, 0.0f, 100.0f);
                    dirty |= ImGui::IsItemDeactivatedAfterEdit();
                    if (ImGui::IsItemHovered()) { ImGui::SetTooltip("Block under the whole wedge; Size Y is the rise above it"); }
                    ImGui::DragFloat("Underside Thickness", &p.slabThickness, 0.005f, 0.0f, 100.0f);
                    dirty |= ImGui::IsItemDeactivatedAfterEdit();
                    if (ImGui::IsItemHovered()) { ImGui::SetTooltip("0 fills solid to the floor; above 0 the wedge is a slab this thick with a sloped underside"); }
                    dirty |= DrawChamferEditor(p.chamferX, p.chamferY, p.chamferZ, &p.chamferSegments);
                }
                else if constexpr (std::is_same_v<T, Assets::ConeParams>) {
                    ImGui::DragFloat("Radius", &p.radius, 0.01f, 0.01f, 50.0f);
                    dirty |= ImGui::IsItemDeactivatedAfterEdit();
                    ImGui::DragFloat("Height", &p.height, 0.01f, 0.01f, 100.0f);
                    dirty |= ImGui::IsItemDeactivatedAfterEdit();
                    ImGui::DragFloat("Top Radius", &p.topRadius, 0.01f, 0.0f, p.radius, "%.3f", ImGuiSliderFlags_AlwaysClamp);
                    dirty |= ImGui::IsItemDeactivatedAfterEdit();
                    if (ImGui::IsItemHovered()) { ImGui::SetTooltip("0 is a pointed tip; above 0 cuts the tip flat"); }
                    ImGui::DragInt("Slices", &p.slices, 1, 3, 1024);
                    dirty |= ImGui::IsItemDeactivatedAfterEdit();
                    if (ImGui::Checkbox("Bottom Cap", &p.bCapped)) { dirty = true; }
                    ImGui::SameLine();
                    ImGui::BeginDisabled(p.topRadius <= 0.0f);
                    if (ImGui::Checkbox("Top Cap", &p.bTopCapped)) { dirty = true; }
                    ImGui::EndDisabled();
                }
                else if constexpr (std::is_same_v<T, Assets::DoorParams>) {
                    ImGui::DragFloat("Width", &p.width, 0.01f, 0.01f, 100.0f);
                    dirty |= ImGui::IsItemDeactivatedAfterEdit();
                    ImGui::DragFloat("Height", &p.height, 0.01f, 0.01f, 100.0f);
                    dirty |= ImGui::IsItemDeactivatedAfterEdit();
                    ImGui::DragFloat("Depth", &p.depth, 0.001f, 0.001f, 1.0f);
                    dirty |= ImGui::IsItemDeactivatedAfterEdit();
                    ImGui::DragFloat("Arch Height", &p.archHeight, 0.01f, 0.0f, 100.0f);
                    dirty |= ImGui::IsItemDeactivatedAfterEdit();
                    ImGui::DragFloat("Gap", &p.gap, 0.001f, 0.0f, 1.0f);
                    dirty |= ImGui::IsItemDeactivatedAfterEdit();
                    ImGui::DragInt("Sides", &p.sides, 1, 2, 64);
                    dirty |= ImGui::IsItemDeactivatedAfterEdit();
                    if (ImGui::Checkbox("Half", &p.bHalf)) { dirty = true; }
                    ImGui::SameLine();
                    if (ImGui::Checkbox("Flip (right-side hinge)", &p.bFlip)) { dirty = true; }
                }
                else if constexpr (std::is_same_v<T, Assets::PlaneParams>) {
                    ImGui::DragFloat("Size X", &p.sizeX, 0.01f, 0.01f, 1000.0f);
                    dirty |= ImGui::IsItemDeactivatedAfterEdit();
                    ImGui::DragFloat("Size Z", &p.sizeZ, 0.01f, 0.01f, 1000.0f);
                    dirty |= ImGui::IsItemDeactivatedAfterEdit();
                    ImGui::DragInt("Tiles X", &p.tilesX, 1, 1, 128);
                    dirty |= ImGui::IsItemDeactivatedAfterEdit();
                    ImGui::DragInt("Tiles Z", &p.tilesZ, 1, 1, 128);
                    dirty |= ImGui::IsItemDeactivatedAfterEdit();
                }
                else if constexpr (std::is_same_v<T, Assets::SphereParams>) {
                    ImGui::DragFloat("Radius", &p.radius, 0.01f, 0.01f, 50.0f);
                    dirty |= ImGui::IsItemDeactivatedAfterEdit();
                    ImGui::DragInt("Slices", &p.slices, 1, 3, 64);
                    dirty |= ImGui::IsItemDeactivatedAfterEdit();
                    ImGui::DragInt("Stacks", &p.stacks, 1, 3, 64);
                    dirty |= ImGui::IsItemDeactivatedAfterEdit();
                }
                else if constexpr (std::is_same_v<T, Assets::SubdividedSphereParams>) {
                    ImGui::DragFloat("Radius", &p.radius, 0.01f, 0.01f, 50.0f);
                    dirty |= ImGui::IsItemDeactivatedAfterEdit();
                    ImGui::DragInt("Subdivisions", &p.subdivisions, 1, 0, 4);
                    dirty |= ImGui::IsItemDeactivatedAfterEdit();
                }
                else if constexpr (std::is_same_v<T, Assets::HemisphereParams>) {
                    ImGui::DragFloat("Radius", &p.radius, 0.01f, 0.01f, 50.0f);
                    dirty |= ImGui::IsItemDeactivatedAfterEdit();
                    ImGui::DragFloat("Inner Radius", &p.innerRadius, 0.01f, 0.0f, p.radius, "%.3f", ImGuiSliderFlags_AlwaysClamp);
                    dirty |= ImGui::IsItemDeactivatedAfterEdit();
                    if (ImGui::IsItemHovered()) { ImGui::SetTooltip("0 is a solid dome; above 0 a hollow shell (match a Pipe's radii and slices to cap it). Hollow colliders are static-only"); }
                    ImGui::DragFloat("Height Scale", &p.heightScale, 0.01f, 0.05f, 4.0f, "%.2f", ImGuiSliderFlags_AlwaysClamp);
                    dirty |= ImGui::IsItemDeactivatedAfterEdit();
                    ImGui::DragInt("Slices", &p.slices, 1, 3, 1024);
                    dirty |= ImGui::IsItemDeactivatedAfterEdit();
                    ImGui::DragInt("Stacks", &p.stacks, 1, 2, 64);
                    dirty |= ImGui::IsItemDeactivatedAfterEdit();
                }
                else if constexpr (std::is_same_v<T, Assets::PipeParams>) {
                    ImGui::DragFloat("Outer Radius", &p.outerRadius, 0.01f, 0.01f, 50.0f);
                    dirty |= ImGui::IsItemDeactivatedAfterEdit();
                    ImGui::DragFloat("Inner Radius", &p.innerRadius, 0.01f, 0.001f, 50.0f);
                    dirty |= ImGui::IsItemDeactivatedAfterEdit();
                    ImGui::DragFloat("Height", &p.height, 0.01f, 0.01f, 100.0f);
                    dirty |= ImGui::IsItemDeactivatedAfterEdit();
                    ImGui::DragInt("Slices", &p.slices, 1, 3, 1024);
                    dirty |= ImGui::IsItemDeactivatedAfterEdit();
                    ImGui::DragFloat("Sweep", &p.sweepDegrees, 0.5f, 1.0f, 360.0f, "%.1f deg", ImGuiSliderFlags_AlwaysClamp);
                    dirty |= ImGui::IsItemDeactivatedAfterEdit();
                    if (ImGui::IsItemHovered()) { ImGui::SetTooltip("Arc from +X toward +Z; below 360 the ends are capped. Slices are per full circle"); }
                    ImGui::DragFloat("Start", &p.startDegrees, 0.5f, -360.0f, 360.0f, "%.2f deg");
                    dirty |= ImGui::IsItemDeactivatedAfterEdit();
                    if (ImGui::IsItemHovered()) { ImGui::SetTooltip("Where the arc starts; facets stay on the full circle, so arcs cut from one ring meet flush"); }
                    if (ImGui::Checkbox("Flat Shaded", &p.bFlatShaded)) { dirty = true; }
                    if (ImGui::IsItemHovered()) { ImGui::SetTooltip("One normal per facet instead of a smooth round surface"); }
                    ImGui::SameLine();
                    if (ImGui::Checkbox("Facet UVs", &p.bFacetUVs)) { dirty = true; }
                    if (ImGui::IsItemHovered()) { ImGui::SetTooltip("Top and bottom texture follows each facet, so a grating runs straight along every panel"); }
                    if (ImGui::Checkbox("Cap Top", &p.bCapTop)) { dirty = true; }
                    ImGui::SameLine();
                    if (ImGui::Checkbox("Cap Bottom", &p.bCapBottom)) { dirty = true; }
                    if (p.bCapTop || p.bCapBottom) {
                        ImGui::DragFloat("Cap Thickness", &p.capThickness, 0.005f, 0.0f, 100.0f, p.capThickness > 0.0f ? "%.3f" : "full");
                        dirty |= ImGui::IsItemDeactivatedAfterEdit();
                        if (ImGui::IsItemHovered()) { ImGui::SetTooltip("Depth of the plug closing the bore; 0 fills the whole height. Two caps meeting make the pipe solid"); }
                    }
                    ImGui::DragFloat("Inner Drop", &p.innerDrop, 0.01f, -100.0f, 100.0f);
                    dirty |= ImGui::IsItemDeactivatedAfterEdit();
                    if (ImGui::IsItemHovered()) { ImGui::SetTooltip("Inner edge sits this far below the outer edge; top and bottom slope straight between them. Sloped colliders are static-only"); }
                    ImGui::BeginDisabled(!p.IsSloped());
                    ImGui::DragFloat("Lip Width", &p.lipWidth, 0.01f, 0.0f, p.outerRadius, "%.3f", ImGuiSliderFlags_AlwaysClamp);
                    dirty |= ImGui::IsItemDeactivatedAfterEdit();
                    if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) { ImGui::SetTooltip("Flat band in from the outer edge before the slope starts"); }
                    ImGui::EndDisabled();
                }
                else if constexpr (std::is_same_v<T, Assets::TetrahedronParams> ||
                                   std::is_same_v<T, Assets::OctahedronParams> ||
                                   std::is_same_v<T, Assets::IcosahedronParams> ||
                                   std::is_same_v<T, Assets::DodecahedronParams>) {
                    ImGui::DragFloat("Radius", &p.radius, 0.01f, 0.01f, 50.0f);
                    dirty |= ImGui::IsItemDeactivatedAfterEdit();
                }
                else if constexpr (std::is_same_v<T, Assets::KleinBottleParams>) {
                    ImGui::TextDisabled("Requires double-sided material");
                    ImGui::DragFloat("Scale", &p.scale, 0.01f, 0.001f, 100.0f);
                    dirty |= ImGui::IsItemDeactivatedAfterEdit();
                    ImGui::DragInt("Slices", &p.slices, 1, 3, 64);
                    dirty |= ImGui::IsItemDeactivatedAfterEdit();
                    ImGui::DragInt("Stacks", &p.stacks, 1, 3, 64);
                    dirty |= ImGui::IsItemDeactivatedAfterEdit();
                }
                else if constexpr (std::is_same_v<T, Assets::TrefoilKnotParams>) {
                    ImGui::DragFloat("Scale", &p.scale, 0.01f, 0.001f, 100.0f);
                    dirty |= ImGui::IsItemDeactivatedAfterEdit();
                    ImGui::DragFloat("Tube Radius", &p.tubeRadius, 0.1f, 0.5f, 3.0f);
                    dirty |= ImGui::IsItemDeactivatedAfterEdit();
                    ImGui::DragInt("Slices", &p.slices, 1, 3, 64);
                    dirty |= ImGui::IsItemDeactivatedAfterEdit();
                    ImGui::DragInt("Stacks", &p.stacks, 1, 3, 512);
                    dirty |= ImGui::IsItemDeactivatedAfterEdit();
                }
                else if constexpr (std::is_same_v<T, Assets::CurvedRampParams>) {
                    ImGui::DragFloat("Width", &p.width, 0.01f, 0.01f, 100.0f);
                    dirty |= ImGui::IsItemDeactivatedAfterEdit();
                    ImGui::DragFloat("Height", &p.height, 0.01f, 0.01f, 100.0f);
                    dirty |= ImGui::IsItemDeactivatedAfterEdit();
                    ImGui::DragFloat("Radius", &p.radius, 0.01f, 0.01f, 100.0f);
                    dirty |= ImGui::IsItemDeactivatedAfterEdit();
                    ImGui::DragInt("Segments", &p.segments, 1, 2, 64);
                    dirty |= ImGui::IsItemDeactivatedAfterEdit();
                    if (ImGui::Checkbox("Half-Pipe", &p.bHalfPipe)) { dirty = true; }
                    if (p.bHalfPipe) {
                        ImGui::DragFloat("Flat Length", &p.flatLength, 0.01f, 0.0f, 100.0f);
                        dirty |= ImGui::IsItemDeactivatedAfterEdit();
                    }
                    ImGui::DragFloat("Lip Height", &p.lipHeight, 0.005f, 0.0f, 1.0f);
                    dirty |= ImGui::IsItemDeactivatedAfterEdit();
                }
                else if constexpr (std::is_same_v<T, Assets::BowlParams>) {
                    ImGui::DragFloat("Radius", &p.radius, 0.01f, 0.01f, 100.0f);
                    dirty |= ImGui::IsItemDeactivatedAfterEdit();
                    ImGui::DragFloat("Height", &p.height, 0.01f, 0.01f, 100.0f);
                    dirty |= ImGui::IsItemDeactivatedAfterEdit();
                    ImGui::DragFloat("Curve Radius", &p.curveRadius, 0.01f, 0.01f, 100.0f);
                    dirty |= ImGui::IsItemDeactivatedAfterEdit();
                    ImGui::DragFloat("Flat Radius", &p.flatRadius, 0.01f, 0.0f, 100.0f);
                    dirty |= ImGui::IsItemDeactivatedAfterEdit();
                    ImGui::DragFloat("Lip Height", &p.lipHeight, 0.005f, 0.0f, 1.0f);
                    dirty |= ImGui::IsItemDeactivatedAfterEdit();
                    ImGui::DragInt("Slices", &p.slices, 1, 3, 128);
                    dirty |= ImGui::IsItemDeactivatedAfterEdit();
                    ImGui::DragInt("Segments", &p.segments, 1, 2, 64);
                    dirty |= ImGui::IsItemDeactivatedAfterEdit();
                }
                else if constexpr (std::is_same_v<T, Assets::SpiralStaircaseParams>) {
                    if (ImGui::Checkbox("Ramp (continuous helix)", &p.bRamp)) { dirty = true; }

                    // Total Height — always editable; drives stepCount when bSpecifyStepHeight
                    ImGui::DragFloat("Total Height", &p.totalHeight, 0.01f, 0.01f, 100.0f);
                    if (ImGui::IsItemDeactivatedAfterEdit()) {
                        if (p.bSpecifyStepHeight) {
                            p.stepCount = std::max(1, (int32_t) std::ceil(p.totalHeight / std::max(p.stepHeight, 0.001f)));
                        }
                        dirty = true;
                    }

                    if (ImGui::Checkbox("Specify Step Height", &p.bSpecifyStepHeight)) {
                        if (p.bSpecifyStepHeight) {
                            p.stepHeight = p.totalHeight / static_cast<float>(std::max(p.stepCount, 1));
                        }
                        dirty = true;
                    }

                    if (p.bSpecifyStepHeight) {
                        float derivedCount = p.totalHeight / std::max(p.stepHeight, 0.001f);
                        ImGui::BeginDisabled(true);
                        ImGui::DragFloat("Step Count", &derivedCount, 1.0f, 1.0f, 256.0f, "%.2f");
                        ImGui::EndDisabled();
                    }
                    else {
                        ImGui::DragInt("Step Count", &p.stepCount, 1, 1, 256);
                        dirty |= ImGui::IsItemDeactivatedAfterEdit();
                    }

                    if (p.bSpecifyStepHeight) {
                        ImGui::DragFloat("Step Height", &p.stepHeight, 0.001f, 0.001f, 10.0f);
                        if (ImGui::IsItemDeactivatedAfterEdit()) {
                            p.stepCount = std::max(1, (int32_t) std::ceil(p.totalHeight / std::max(p.stepHeight, 0.001f)));
                            dirty = true;
                        }
                    }
                    else {
                        float derivedHeight = p.totalHeight / static_cast<float>(std::max(p.stepCount, 1));
                        ImGui::BeginDisabled(true);
                        ImGui::DragFloat("Step Height", &derivedHeight, 0.001f, 0.001f, 10.0f);
                        ImGui::EndDisabled();
                    }

                    const float effStepH = p.bSpecifyStepHeight ? p.stepHeight : p.totalHeight / static_cast<float>(std::max(p.stepCount, 1));

                    // Rotation: Total Sweep vs Degrees Per Step. stepCount is owned by the height section, so the toggle only swaps which one is typed.
                    if (ImGui::Checkbox("Specify Degrees Per Step", &p.bSpecifyDegreesPerStep)) {
                        if (p.bSpecifyDegreesPerStep) {
                            p.degreesPerStep = p.totalSweep / static_cast<float>(std::max(p.stepCount, 1));
                        }
                        else {
                            p.totalSweep = p.degreesPerStep * static_cast<float>(std::max(p.stepCount, 1));
                        }
                        dirty = true;
                    }
                    if (p.bSpecifyDegreesPerStep) {
                        ImGui::DragFloat("Degrees Per Step", &p.degreesPerStep, 0.5f, 1.0f, 180.0f);
                        dirty |= ImGui::IsItemDeactivatedAfterEdit();
                        float derivedSweep = p.degreesPerStep * static_cast<float>(std::max(p.stepCount, 1));
                        ImGui::BeginDisabled(true);
                        ImGui::DragFloat("Total Sweep (deg)", &derivedSweep, 1.0f, 1.0f, 100000.0f, "%.1f");
                        ImGui::EndDisabled();
                    }
                    else {
                        ImGui::DragFloat("Total Sweep (deg)", &p.totalSweep, 1.0f, 1.0f, 100000.0f);
                        dirty |= ImGui::IsItemDeactivatedAfterEdit();
                        float derivedDeg = p.totalSweep / static_cast<float>(std::max(p.stepCount, 1));
                        ImGui::BeginDisabled(true);
                        ImGui::DragFloat("Degrees Per Step", &derivedDeg, 0.5f, 1.0f, 180.0f, "%.2f");
                        ImGui::EndDisabled();
                    }

                    ImGui::DragFloat("Outer Radius", &p.outerRadius, 0.01f, 0.05f, 100.0f);
                    dirty |= ImGui::IsItemDeactivatedAfterEdit();
                    ImGui::DragFloat("Center Column Radius", &p.centerColumnRadius, 0.01f, 0.0f, p.outerRadius - 0.01f);
                    dirty |= ImGui::IsItemDeactivatedAfterEdit();
                    ImGui::DragFloat("Tread Thickness", &p.treadThickness, 0.005f, 0.001f, effStepH);
                    dirty |= ImGui::IsItemDeactivatedAfterEdit();
                    ImGui::DragInt("Arc Segments", &p.arcSegments, 1, 1, 64);
                    dirty |= ImGui::IsItemDeactivatedAfterEdit();
                    if (ImGui::Checkbox("Show Center Column", &p.bShowCenterColumn)) { dirty = true; }

                    ImGui::SeparatorText("Railing");
                    static int railingSide = 0;
                    static float railingHeight = 1.0f;
                    const char* railingSideNames[] = {"Outer", "Inner", "Both"};
                    ImGui::Combo("Railing Side", &railingSide, railingSideNames, 3);
                    ImGui::DragFloat("Railing Height", &railingHeight, 0.01f, 0.1f, 5.0f);
                    if (ImGui::Button("Create Railing (child entity)")) {
                        if (railingSide == 0 || railingSide == 2) {
                            CreateSpiralRailingEntity(state, registry, entity, p, p.outerRadius, railingHeight, "Outer");
                        }
                        if (railingSide == 1 || railingSide == 2) {
                            CreateSpiralRailingEntity(state, registry, entity, p, std::max(0.02f, p.centerColumnRadius), railingHeight, "Inner");
                        }
                    }
                }
                else if constexpr (std::is_same_v<T, Assets::RingParams>) {
                    ImGui::DragFloat("Outer Radius", &p.outerRadius, 0.01f, 0.01f, 50.0f);
                    if (ImGui::IsItemDeactivatedAfterEdit()) {
                        p.innerRadius = glm::clamp(p.innerRadius, 0.0f, p.outerRadius - 0.001f);
                        dirty = true;
                    }
                    ImGui::DragFloat("Inner Radius", &p.innerRadius, 0.01f, 0.0f, p.outerRadius - 0.001f);
                    if (ImGui::IsItemDeactivatedAfterEdit()) {
                        p.innerRadius = glm::clamp(p.innerRadius, 0.0f, p.outerRadius - 0.001f);
                        dirty = true;
                    }
                    ImGui::DragInt("Slices", &p.slices, 1, 3, 256);
                    dirty |= ImGui::IsItemDeactivatedAfterEdit();
                    if (ImGui::Checkbox("Double Sided", &p.bDoubleSided)) { dirty = true; }
                    if (p.innerRadius <= POSITION_EPSILON) { ImGui::TextDisabled("Inner radius 0 -> solid disc"); }
                }
                else if constexpr (std::is_same_v<T, Assets::WallParams>) {
                    ImGui::DragFloat("Size X", &p.sizeX, 0.01f, 0.01f, 100.0f);
                    dirty |= ImGui::IsItemDeactivatedAfterEdit();
                    ImGui::DragFloat("Size Y", &p.sizeY, 0.01f, 0.01f, 100.0f);
                    dirty |= ImGui::IsItemDeactivatedAfterEdit();
                    ImGui::DragFloat("Size Z", &p.sizeZ, 0.01f, 0.01f, 100.0f);
                    dirty |= ImGui::IsItemDeactivatedAfterEdit();

                    ImGui::SeparatorText("Openings");
                    int removeIdx = -1;
                    for (int32_t i = 0; i < p.openingCount; i++) {
                        ImGui::PushID(i);
                        ImGui::DragFloat4("##opening", &p.openings[i].x, 0.01f, 0.0f, 100.0f, "%.2f");
                        dirty |= ImGui::IsItemDeactivatedAfterEdit();
                        ImGui::SameLine();
                        if (ImGui::SmallButton("X")) { removeIdx = i; }
                        ImGui::PopID();
                    }
                    if (removeIdx >= 0) {
                        for (int32_t i = removeIdx; i < p.openingCount - 1; i++) { p.openings[i] = p.openings[i + 1]; }
                        p.openings[p.openingCount - 1] = {};
                        p.openingCount--;
                        dirty = true;
                    }
                    if (p.openingCount < Assets::WallParams::MAX_OPENINGS) {
                        if (ImGui::Button("Add Opening")) {
                            p.openings[p.openingCount++] = {p.sizeX * 0.25f, p.sizeY * 0.25f, p.sizeX * 0.5f, p.sizeY * 0.5f};
                            dirty = true;
                        }
                    }
                    ImGui::TextDisabled("x, y, w, h in face plane (X along Size X, Y along Size Y)");
                }
                else if constexpr (std::is_same_v<T, Assets::LatticeParams>) {
                    ImGui::DragFloat("Size X", &p.sizeX, 0.01f, 0.01f, 100.0f);
                    dirty |= ImGui::IsItemDeactivatedAfterEdit();
                    ImGui::DragFloat("Size Y", &p.sizeY, 0.01f, 0.01f, 100.0f);
                    dirty |= ImGui::IsItemDeactivatedAfterEdit();
                    ImGui::DragFloat("Size Z", &p.sizeZ, 0.01f, 0.01f, 100.0f);
                    dirty |= ImGui::IsItemDeactivatedAfterEdit();
                    ImGui::DragFloat("Chord Size", &p.chordSize, 0.005f, 0.005f, 2.0f);
                    dirty |= ImGui::IsItemDeactivatedAfterEdit();
                    ImGui::DragFloat("Brace Size", &p.braceSize, 0.005f, 0.005f, 2.0f);
                    dirty |= ImGui::IsItemDeactivatedAfterEdit();
                    ImGui::DragInt("Bay Count", &p.bayCount, 1, 1, 64);
                    dirty |= ImGui::IsItemDeactivatedAfterEdit();
                    const char* patterns[] = {"X-Brace", "Single Diagonal"};
                    if (ImGui::Combo("Pattern", &p.pattern, patterns, 2)) { dirty = true; }
                }
                else if constexpr (std::is_same_v<T, Assets::CorrugatedPanelParams>) {
                    ImGui::DragFloat("Size X", &p.sizeX, 0.01f, 0.01f, 100.0f);
                    dirty |= ImGui::IsItemDeactivatedAfterEdit();
                    ImGui::DragFloat("Size Y", &p.sizeY, 0.01f, 0.01f, 100.0f);
                    dirty |= ImGui::IsItemDeactivatedAfterEdit();
                    ImGui::DragFloat("Size Z", &p.sizeZ, 0.005f, 0.005f, 10.0f);
                    dirty |= ImGui::IsItemDeactivatedAfterEdit();
                    ImGui::DragFloat("Rib Depth", &p.ribDepth, 0.005f, 0.0f, 5.0f);
                    dirty |= ImGui::IsItemDeactivatedAfterEdit();
                    ImGui::DragFloat("Rib Width", &p.ribWidth, 0.005f, 0.0f, 10.0f);
                    dirty |= ImGui::IsItemDeactivatedAfterEdit();
                    ImGui::DragInt("Rib Count", &p.ribCount, 1, 1, 256);
                    dirty |= ImGui::IsItemDeactivatedAfterEdit();
                    ImGui::DragFloat("Flank Angle", &p.flankAngle, 0.5f, 0.0f, 89.0f, "%.1f deg");
                    dirty |= ImGui::IsItemDeactivatedAfterEdit();
                    if (ImGui::IsItemHovered()) { ImGui::SetTooltip("Rib side angle from vertical; 0 = square fins"); }
                    ImGui::DragInt("Alternate Every", &p.alternateEvery, 1, 0, 16);
                    dirty |= ImGui::IsItemDeactivatedAfterEdit();
                    if (ImGui::IsItemHovered()) { ImGui::SetTooltip("Every Nth rib uses Alternate Depth; 0 or 1 = off"); }
                    ImGui::BeginDisabled(p.alternateEvery < 2);
                    ImGui::DragFloat("Alternate Depth", &p.alternateDepth, 0.005f, 0.0f, 5.0f);
                    dirty |= ImGui::IsItemDeactivatedAfterEdit();
                    ImGui::EndDisabled();
                }
                else if constexpr (std::is_same_v<T, Assets::TerraceParams>) {
                    int direction = static_cast<int>(p.direction);
                    const char* directions[] = {"Up", "Down"};
                    if (ImGui::Combo("Direction", &direction, directions, 2)) {
                        p.direction = static_cast<Assets::TerraceDirection>(direction);
                        dirty = true;
                    }
                    int profile = static_cast<int>(p.profile);
                    const char* profiles[] = {"Steps", "Ramp"};
                    if (ImGui::Combo("Profile", &profile, profiles, 2)) {
                        p.profile = static_cast<Assets::TerraceProfile>(profile);
                        dirty = true;
                    }
                    if (ImGui::IsItemHovered()) { ImGui::SetTooltip("Ramp slopes through the step nosings; the physics collider keeps its own profile"); }
                    ImGui::TextUnformatted("Steps on");
                    auto sideToggle = [&](const char* label, int32_t bit) {
                        ImGui::SameLine();
                        bool bOn = (p.sides & bit) != 0;
                        if (ImGui::Checkbox(label, &bOn)) {
                            p.sides = bOn ? (p.sides | bit) : (p.sides & ~bit);
                            dirty = true;
                        }
                    };
                    sideToggle("-X", Assets::TERRACE_SIDE_NEG_X);
                    sideToggle("+X", Assets::TERRACE_SIDE_POS_X);
                    sideToggle("-Z", Assets::TERRACE_SIDE_NEG_Z);
                    sideToggle("+Z", Assets::TERRACE_SIDE_POS_Z);
                    ImGui::DragFloat("Size X", &p.sizeX, 0.01f, 0.01f, 100.0f);
                    dirty |= ImGui::IsItemDeactivatedAfterEdit();
                    ImGui::DragFloat("Size Z", &p.sizeZ, 0.01f, 0.01f, 100.0f);
                    dirty |= ImGui::IsItemDeactivatedAfterEdit();
                    ImGui::DragInt("Step Count", &p.stepCount, 1, 1, Assets::TerraceParams::MAX_STEPS);
                    dirty |= ImGui::IsItemDeactivatedAfterEdit();
                    ImGui::DragFloat("Step Rise", &p.stepRise, 0.005f, 0.0f, 10.0f);
                    dirty |= ImGui::IsItemDeactivatedAfterEdit();
                    ImGui::DragFloat("Step Run", &p.stepRun, 0.005f, 0.0f, 10.0f);
                    dirty |= ImGui::IsItemDeactivatedAfterEdit();
                    ImGui::DragFloat("Base Height", &p.baseHeight, 0.005f, 0.0f, 10.0f);
                    dirty |= ImGui::IsItemDeactivatedAfterEdit();
                    if (ImGui::IsItemHovered()) { ImGui::SetTooltip("Solid under every step; 0 with Down leaves a hole through the middle"); }
                    ImGui::DragFloat("Lip Width", &p.lipWidth, 0.005f, 0.0f, 10.0f);
                    dirty |= ImGui::IsItemDeactivatedAfterEdit();
                    if (ImGui::IsItemHovered()) { ImGui::SetTooltip("Extends the outermost level past the footprint on the stepped sides"); }
                    ImGui::DragFloat("Step Chamfer", &p.stepChamfer, 0.001f, 0.0f, 1.0f, "%.3f");
                    dirty |= ImGui::IsItemDeactivatedAfterEdit();
                    if (ImGui::IsItemHovered()) { ImGui::SetTooltip("Bevel on each step's front edge (Steps profile only); mesh only, the collider stays square"); }
                    dirty |= ImGui::Checkbox("Floor", &p.bFloor);
                    if (ImGui::IsItemHovered()) { ImGui::SetTooltip("Off removes the innermost level, leaving an open-ended tube"); }
                }
                else if constexpr (std::is_same_v<T, Assets::PyramidParams>) {
                    ImGui::DragFloat("Size X", &p.sizeX, 0.01f, 0.01f, 100.0f);
                    dirty |= ImGui::IsItemDeactivatedAfterEdit();
                    ImGui::DragFloat("Size Z", &p.sizeZ, 0.01f, 0.01f, 100.0f);
                    dirty |= ImGui::IsItemDeactivatedAfterEdit();
                    ImGui::DragFloat("Height", &p.height, 0.01f, 0.01f, 100.0f);
                    dirty |= ImGui::IsItemDeactivatedAfterEdit();
                    ImGui::DragFloat("Top Scale", &p.topScale, 0.005f, 0.0f, 1.0f);
                    dirty |= ImGui::IsItemDeactivatedAfterEdit();
                    if (ImGui::IsItemHovered()) { ImGui::SetTooltip("0 is a pointed apex; above 0 a flat top that fraction of the base"); }
                    if (ImGui::Checkbox("Capped", &p.bCapped)) { dirty = true; }
                }
                else if constexpr (std::is_same_v<T, Assets::SlantedBeamParams>) {
                    ImGui::DragFloat("Size X", &p.sizeX, 0.01f, 0.01f, 100.0f);
                    dirty |= ImGui::IsItemDeactivatedAfterEdit();
                    ImGui::DragFloat("Length", &p.length, 0.01f, 0.01f, 100.0f);
                    dirty |= ImGui::IsItemDeactivatedAfterEdit();
                    if (ImGui::IsItemHovered()) { ImGui::SetTooltip("Horizontal run along Z"); }
                    ImGui::DragFloat("Rise", &p.rise, 0.01f, -100.0f, 100.0f);
                    dirty |= ImGui::IsItemDeactivatedAfterEdit();
                    ImGui::DragFloat("Thickness", &p.thickness, 0.005f, 0.01f, 100.0f);
                    dirty |= ImGui::IsItemDeactivatedAfterEdit();
                    if (ImGui::IsItemHovered()) { ImGui::SetTooltip("Measured vertically; the end faces are this tall"); }
                    dirty |= DrawChamferEditor(p.chamferX, p.chamferY, p.chamferZ, &p.chamferSegments);
                }
                else if constexpr (std::is_same_v<T, Assets::PilasterParams>) {
                    ImGui::DragInt("Segments", &p.segmentCount, 0.05f, 1, Assets::MAX_PILASTER_SEGMENTS);
                    dirty |= ImGui::IsItemDeactivatedAfterEdit();
                    if (ImGui::Checkbox("Loft", &p.bLoft)) { dirty = true; }
                    if (ImGui::IsItemHovered()) { ImGui::SetTooltip("Each segment tapers to the next one's size; end with a zero-height, zero-depth segment for a sliver"); }
                    const int32_t segmentCount = glm::clamp(p.segmentCount, 1, Assets::MAX_PILASTER_SEGMENTS);
                    for (int32_t i = 0; i < segmentCount; ++i) {
                        ImGui::PushID(i);
                        ImGui::SeparatorText(Core::InlineString<32>::Format("Segment %d", i + 1).c_str());
                        ImGui::DragFloat("Height", &p.segments[i].height, 0.01f, 0.0f, 100.0f);
                        dirty |= ImGui::IsItemDeactivatedAfterEdit();
                        ImGui::DragFloat("Width", &p.segments[i].width, 0.005f, 0.0f, 100.0f);
                        dirty |= ImGui::IsItemDeactivatedAfterEdit();
                        ImGui::DragFloat("Depth", &p.segments[i].depth, 0.005f, 0.0f, 100.0f);
                        dirty |= ImGui::IsItemDeactivatedAfterEdit();
                        if (ImGui::IsItemHovered()) { ImGui::SetTooltip("How far it sticks out of the wall (+Z)"); }
                        ImGui::PopID();
                    }
                }
                else if constexpr (std::is_same_v<T, Assets::CofferedSlabParams>) {
                    if (ImGui::Checkbox("Polar", &p.bPolar)) { dirty = true; }
                    if (ImGui::IsItemHovered()) { ImGui::SetTooltip("Annulus around the origin: radial beams and ring beams around a hole. Triangle-mesh collider, static only"); }
                    if (p.bPolar) {
                        ImGui::DragFloat("Inner Radius", &p.innerRadius, 0.01f, 0.0f, 500.0f);
                        dirty |= ImGui::IsItemDeactivatedAfterEdit();
                        ImGui::DragFloat("Outer Radius", &p.outerRadius, 0.01f, 0.01f, 500.0f);
                        dirty |= ImGui::IsItemDeactivatedAfterEdit();
                        ImGui::DragInt("Sides", &p.polygonSides, 0.1f, 0, 256);
                        dirty |= ImGui::IsItemDeactivatedAfterEdit();
                        if (ImGui::IsItemHovered()) { ImGui::SetTooltip("Facets around the circle, radii on the vertices (16 matches a 16-slice pipe); 0 = round"); }
                        ImGui::DragInt("Sectors", &p.cellsX, 0.05f, 1, 64);
                        dirty |= ImGui::IsItemDeactivatedAfterEdit();
                        ImGui::DragInt("Rings", &p.cellsZ, 0.05f, 1, 64);
                        dirty |= ImGui::IsItemDeactivatedAfterEdit();
                        if (ImGui::Checkbox("Geometric Rings", &p.bGeometricRings)) { dirty = true; }
                        if (ImGui::IsItemHovered()) { ImGui::SetTooltip("Ring spacing grows with radius so coffers stay roughly square; off = even spacing"); }
                    }
                    else {
                        ImGui::DragFloat("Size X", &p.sizeX, 0.01f, 0.01f, 200.0f);
                        dirty |= ImGui::IsItemDeactivatedAfterEdit();
                        ImGui::DragFloat("Size Z", &p.sizeZ, 0.01f, 0.01f, 200.0f);
                        dirty |= ImGui::IsItemDeactivatedAfterEdit();
                        ImGui::DragInt("Cells X", &p.cellsX, 0.05f, 1, 64);
                        dirty |= ImGui::IsItemDeactivatedAfterEdit();
                        ImGui::DragInt("Cells Z", &p.cellsZ, 0.05f, 1, 64);
                        dirty |= ImGui::IsItemDeactivatedAfterEdit();
                    }
                    ImGui::DragFloat("Slab Thickness", &p.slabThickness, 0.005f, 0.001f, 10.0f);
                    dirty |= ImGui::IsItemDeactivatedAfterEdit();
                    ImGui::DragFloat("Beam Depth", &p.beamDepth, 0.005f, 0.0f, 10.0f);
                    dirty |= ImGui::IsItemDeactivatedAfterEdit();
                    if (ImGui::IsItemHovered()) { ImGui::SetTooltip("How far the beams hang below the slab; 0 = flat slab"); }
                    ImGui::DragFloat("Beam Width", &p.beamWidth, 0.005f, 0.001f, 10.0f);
                    dirty |= ImGui::IsItemDeactivatedAfterEdit();
                    ImGui::DragFloat("Twin Gap", &p.twinGap, 0.005f, 0.0f, 10.0f);
                    dirty |= ImGui::IsItemDeactivatedAfterEdit();
                    if (ImGui::IsItemHovered()) { ImGui::SetTooltip("Splits every beam into two with a slot this wide; 0 = single beams"); }
                    if (p.bPolar && p.twinGap > 0.0f) {
                        ImGui::DragFloat("Crossing Fill", &p.crossingFill, 0.01f, 0.0f, 1.0f);
                        dirty |= ImGui::IsItemDeactivatedAfterEdit();
                        if (ImGui::IsItemHovered()) { ImGui::SetTooltip("Fraction of the small square holes where two slots cross that are filled solid"); }
                        int seed = static_cast<int>(p.crossingSeed);
                        if (ImGui::DragInt("Crossing Seed", &seed, 0.2f, 0, 100000)) { p.crossingSeed = static_cast<uint32_t>(seed); }
                        dirty |= ImGui::IsItemDeactivatedAfterEdit();
                    }
                    if (ImGui::Checkbox("Edge Beams", &p.bEdgeBeams)) { dirty = true; }
                    if (ImGui::IsItemHovered()) { ImGui::SetTooltip("Beams along the slab's outer edges; off leaves the outer coffers open"); }
                    if (!p.bPolar) {
                        ImGui::DragFloat("Arc (deg)", &p.arcDegrees, 0.5f, 0.0f, 180.0f);
                        dirty |= ImGui::IsItemDeactivatedAfterEdit();
                        if (ImGui::IsItemHovered()) { ImGui::SetTooltip("Bends the slab across X into a barrel vault, beams inside; 0 = flat, 180 = half cylinder. Springing edges stay on y = 0"); }
                    }
                }
                else if constexpr (std::is_same_v<T, Assets::TubeParams>) {
                    ImGui::DragInt("Links", &p.linkCount, 0.1f, 1, Assets::MAX_TUBE_LINKS);
                    ImGui::DragInt("Sides", &p.sides, 0.1f, 4, 16);
                    ImGui::DragInt("Rings Per Link", &p.ringsPerLink, 0.1f, 2, 8);
                    dirty |= ImGui::IsItemDeactivatedAfterEdit();
                }
            }, component.params);

            ImGui::SeparatorText("Repeat");
            const struct
            {
                const char* countLabel;
                const char* offsetLabel;
                int32_t* count;
                Vec3* offset;
            } axes[3] = {
                {"Count 1##repeat", "Offset 1##repeat", &component.repeat.count, &component.repeat.offset},
                {"Count 2##repeat", "Offset 2##repeat", &component.repeat.count2, &component.repeat.offset2},
                {"Count 3##repeat", "Offset 3##repeat", &component.repeat.count3, &component.repeat.offset3},
            };
            for (const auto& axis : axes) {
                ImGui::DragInt(axis.countLabel, axis.count, 0.05f, 1, Assets::MAX_PROCEDURAL_REPEAT);
                dirty |= ImGui::IsItemDeactivatedAfterEdit();
                if (ImGui::IsItemHovered()) { ImGui::SetTooltip("Copies along this axis, all in one mesh and one collider; 1 = off"); }
                ImGui::BeginDisabled(*axis.count <= 1);
                ImGui::DragFloat3(axis.offsetLabel, &axis.offset->x, 0.01f);
                dirty |= ImGui::IsItemDeactivatedAfterEdit();
                if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) { ImGui::SetTooltip("Step from one copy to the next, in the shape's local space"); }
                ImGui::EndDisabled();
            }
            if (component.repeat.IsActive()) {
                ImGui::TextDisabled("%d copies (max %d)", component.repeat.Total(), Assets::MAX_PROCEDURAL_REPEAT_TOTAL);
            }

            bCommit |= dirty;
            if (HasFaceHandles(component.params)) {
                ImGui::Checkbox("Face Handles", &bFaceHandles);
                if (ImGui::IsItemHovered()) { ImGui::SetTooltip("Drag the dots on the shape's faces in the viewport to resize; the opposite face stays put"); }
            }
        }

        // Material selector
        {
            if (Engine::BeginMaterialCombo(ctx, state, registry, "Material", component.material, "(none)", edit.IsMixed(&ProceduralMeshComponent::material))) {
                if (ImGui::Selectable("(none)", !component.material.IsValid())) {
                    component.material = Assets::MaterialID{};
                    bCommit = true;
                }
                const Assets::MaterialID picked = Engine::DrawMaterialSelector(ctx, state, registry, state->editor.materialSelector, component.material);
                if (picked.IsValid() && picked != component.material) {
                    component.material = picked;
                    bCommit = true;
                }
                ImGui::EndCombo();
            }
        }

        ImGui::SeparatorText("Render Transform");

        const float innerSpacing = ImGui::GetStyle().ItemInnerSpacing.x;
        const float outerSpacing = ImGui::GetStyle().ItemSpacing.x;
        const float frameRounding = ImGui::GetStyle().FrameRounding;
        const float labelColW = ImGui::CalcTextSize("Rotation").x + outerSpacing * 3.0f;
        const float fieldW = (ImGui::GetContentRegionAvail().x - labelColW - innerSpacing * 2.0f) / 3.0f;
        const float fieldH = ImGui::GetFrameHeight();
        constexpr float stripW = 4.0f;

        ImDrawList* dl = ImGui::GetWindowDrawList();
        auto drawField = [&](const char* id, float* val, ImU32 strip, float speed, bool editable) -> bool {
            ImGui::SetNextItemWidth(fieldW);
            ImGui::BeginDisabled(!editable);
            bool changed = ImGui::DragFloat(id, val, speed, 0, 0, "%.2f");
            bCommit |= ImGui::IsItemDeactivatedAfterEdit();
            ImGui::EndDisabled();
            ImVec2 p = ImGui::GetItemRectMin();
            dl->AddRectFilled(p, {p.x + stripW, p.y + fieldH}, strip, frameRounding, ImDrawFlags_RoundCornersLeft);
            return changed;
        };
        auto drawXYZ = [&](const char* idX, const char* idY, const char* idZ, float* v, float speed, bool editable) -> bool {
            bool c = false;
            c |= drawField(idX, v + 0, Editor::COLOR_AXIS_X, speed, editable);
            ImGui::SameLine(0, innerSpacing);
            c |= drawField(idY, v + 1, Editor::COLOR_AXIS_Y, speed, editable);
            ImGui::SameLine(0, innerSpacing);
            c |= drawField(idZ, v + 2, Editor::COLOR_AXIS_Z, speed, editable);
            return c;
        };

        // Offset row
        ImGui::AlignTextToFramePadding();
        ImGui::TextUnformatted("Offset");
        ImGui::SameLine(labelColW);
        drawXYZ("##rox", "##roy", "##roz", &component.renderOffset.x, 0.1f, bEditingOffset);

        // Rotation row
        glm::vec3 renderEuler = Core::Math::EulerDegrees(component.renderRotation);
        ImGui::AlignTextToFramePadding();
        ImGui::TextUnformatted("Rotation");
        ImGui::SameLine(labelColW);
        if (drawXYZ("##rrx", "##rry", "##rrz", &renderEuler.x, 0.5f, bEditingOffset)) {
            component.renderRotation = glm::quat(glm::radians(renderEuler));
        }

        ImGui::BeginDisabled(edit.IsMulti());
        bCommit |= Editor::MeshPivotPresets(ctx, registry, entity, component.renderRotation, component.renderOffset);
        ImGui::EndDisabled();

        ImGui::PushStyleColor(ImGuiCol_Button, bEditingOffset ? Editor::BUTTON_EDITING : Editor::BUTTON_IDLE);
        ImGui::BeginDisabled(edit.IsMulti() || ((state->editor.bExclusiveGizmoActive || state->editor.bExclusiveGizmoActivePrev) && !bEditingOffset));
        if (ImGui::Button(bEditingOffset ? "Done##offsetedit" : "Edit##offsetedit")) {
            bEditingOffset = !bEditingOffset;
        }
        ImGui::EndDisabled();
        ImGui::PopStyleColor();
    }

    if (bEditingOffset) {
        auto* transform = registry.TryGet<TransformComponent>(entity);
        if (transform) {
            const auto& world = registry.Get<WorldTransformRuntime>(entity);
            const Mat4 entityMat = GetMatrix(world);
            const Mat4 entityMatInv = glm::inverse(entityMat);
            const Vec3 pivotWorld = Vec3(entityMat * Vec4(component.renderOffset, 1.0f));

            const Mat4 view = registry.Frame<Render::RenderView>().currentViewData.view;
            const Mat4 proj = registry.Frame<Render::RenderView>().currentViewData.proj;

            float snapArr[3] = {};
            float* snap = nullptr;
            if (state->editor.bSnapEnabled) {
                if (state->editor.currentGizmoOperation == ImGuizmo::TRANSLATE) {
                    snapArr[0] = snapArr[1] = snapArr[2] = state->editor.snapTranslation;
                } else if (state->editor.currentGizmoOperation == ImGuizmo::ROTATE) {
                    snapArr[0] = snapArr[1] = snapArr[2] = state->editor.snapRotation;
                } else {
                    snapArr[0] = snapArr[1] = snapArr[2] = state->editor.snapScale;
                }
                snap = snapArr;
            }

            ImGuizmo::SetGizmoSizeClipSpace(0.10f);
            ImGuizmo::PushID(Editor::GizmoId::PROCEDURAL_MESH_TRANSFORM);
            const Quat worldRenderRot = world.rotation * component.renderRotation;
            Mat4 gizmoMat = glm::translate(Mat4(1.0f), pivotWorld) * glm::mat4_cast(worldRenderRot);
            if (ImGuizmo::Manipulate(glm::value_ptr(view), glm::value_ptr(proj), state->editor.currentGizmoOperation, state->editor.currentGizmoMode, glm::value_ptr(gizmoMat), nullptr, snap)) {
                component.renderOffset = Vec3(entityMatInv * Vec4(Vec3(gizmoMat[3]), 1.0f));
                component.renderRotation = glm::inverse(world.rotation) * glm::quat_cast(Mat3(gizmoMat));
            }
            if (ImGuizmo::IsOver() || ImGuizmo::IsUsing()) { state->editor.bExclusiveGizmoActive = true; }
            ImGuizmo::PopID();
            ImGuizmo::SetGizmoSizeClipSpace(0.1f);
        }
    }

    bool bFaceResized = false;
    bool bFaceReleased = false;
    if (bFaceHandles && !bEditingOffset && !edit.IsMulti() && HasFaceHandles(component.params)) {
        const auto* transform = registry.TryGet<TransformComponent>(entity);
        if (!bFaceDragging && transform) { faceDragStartTranslation = transform->translation; }
        bFaceResized = DrawShapeFaceHandles(ctx, state, registry, edit, component, bFaceMovedEntity);
        bFaceDragging |= bFaceResized;
        const int32_t activeDot = state->editor.activeDotHandleId;
        const bool bFaceActive = activeDot >= Editor::DotHandleId::PROCEDURAL_FACE_BASE && activeDot < Editor::DotHandleId::PROCEDURAL_FACE_BASE + 6;
        bFaceReleased = bFaceDragging && !bFaceActive;
    }

    edit.PreviewDiff(before, component);
    // Only once the previous build has landed, so a fast drag cannot starve the mesh of updates.
    if (bFaceResized && !registry.HasAny<ProceduralMeshLoadRequest, ProceduralMeshLoadingFlag>(entity)) {
        registry.Add<ProceduralMeshLoadRequest>(entity);
    }
    if (bCommit || bFaceReleased) {
        edit.Commit<ProceduralMeshComponent>();
    }
    if (bFaceReleased) {
        if (bFaceMovedEntity) {
            if (auto* transform = registry.TryGetMut<TransformComponent>(entity)) {
                const glm::vec3 moved = transform->translation;
                transform->translation = faceDragStartTranslation;
                edit.Modify<TransformComponent>([&moved](TransformComponent& t) { t.translation = moved; });
            }
        }
        bFaceDragging = false;
        bFaceMovedEntity = false;
    }

    return {.bRequestRemoval = remove};
}

} // Engine