//
// Created by William on 2026-11-05.
//

#include "physics_layer_config.h"

#include "core/containers/vector.h"
#include "core/serialization/text_reader.h"
#include "core/serialization/text_writer.h"
#include "physics/physics_world.h"
#include "platform/file_utils.h"
#include "platform/paths.h"

namespace Engine
{
static Core::Path GetPhysicsLayerConfigPath()
{
    return Platform::GetConfigPath() / "physics.wconfig";
}

bool IsEngineLayer(uint16_t layer)
{
    return layer == Physics::Layers::NON_MOVING || layer == Physics::Layers::MOVING || layer == Physics::Layers::SENSOR;
}

PhysicsLayerConfig ReadPhysicsLayerConfig()
{
    PhysicsLayerConfig config{};
    config.names[Physics::Layers::NON_MOVING] = Core::InlineString<32>("NonMoving");
    config.names[Physics::Layers::MOVING] = Core::InlineString<32>("Moving");
    config.names[Physics::Layers::SENSOR] = Core::InlineString<32>("Sensor");
    config.layers[Physics::Layers::NON_MOVING].bStatic = true;

    Platform::ScopedFileMapping map(GetPhysicsLayerConfigPath());
    if (!map.data) { return config; }

    const Core::TextReader r(map.data, map.size);
    r.ForEachRecord("layers", [&](const Core::TextReader& e) {
        const uint32_t id = e.UInt("id", Physics::Layers::MAX_LAYERS);
        if (id >= Physics::Layers::MAX_LAYERS) { return; }
        if (!IsEngineLayer(static_cast<uint16_t>(id))) {
            e.Str("name", config.names[id]);
            config.layers[id].bStatic = e.Bool("bStatic");
        }
        config.layers[id].collidesWith = e.UInt("collidesWith", Physics::Layers::ALL);
    });
    return config;
}

bool WritePhysicsLayerConfig(const PhysicsLayerConfig& config, Core::TlsfAllocator* alloc)
{
    uint32_t count = 0;
    for (const auto& name : config.names) {
        count += name.IsEmpty() ? 0 : 1;
    }

    Core::Vector<std::byte> body(alloc, Core::AllocTag::EngineState);
    Core::TextWriter w(body);
    w.Count("layers", count);
    for (uint32_t i = 0; i < Physics::Layers::MAX_LAYERS; ++i) {
        if (config.names[i].IsEmpty()) { continue; }
        w.BeginBlock("l");
        w.Key("id", i);
        w.KeyStr("name", config.names[i].c_str());
        w.Key("bStatic", config.layers[i].bStatic);
        w.Key("collidesWith", config.layers[i].collidesWith);
        w.EndBlock();
    }
    return Platform::WriteFile(GetPhysicsLayerConfigPath(), body.Data(), body.Size());
}

void ApplyPhysicsLayerConfig(Physics::PhysicsWorld& world, const PhysicsLayerConfig& config)
{
    world.SetLayers(config.layers);
}
} // Engine
