//
// Created by William on 2026-12-12.
//

#ifndef WILL_ENGINE_CONTACT_INDEX_H
#define WILL_ENGINE_CONTACT_INDEX_H

#include <cstdint>

#include <entt/entt.hpp>

#include "core/containers/span.h"
#include "core/containers/virtual_array.h"
#include "core/types/math.h"
#include "physics/physics_config.h"

namespace Engine
{
/** One side of a physics contact, as its owner sees it. */
struct Contact
{
    entt::entity other{entt::null};
    Vec3 normal{0.0f};
    Vec3 point{0.0f};
    float penetrationDepth{0.0f};
    float closingSpeed{0.0f};
    bool bNew{false};
    bool bSensor{false};
};

/** This frame's physics contacts, both sides of each, grouped by entity. */
class ContactIndex
{
public:
    static constexpr const char* COMPONENT_NAME = "ContactIndex";
    static constexpr uint32_t MAX_CONTACTS = 4 * Physics::MAX_COLLISION_EVENTS;

    void Init(Core::VirtualMemoryManager* vm);

    [[nodiscard]] Core::Span<const Contact> ContactsOf(entt::entity entity) const;

    void Clear();

    void Begin();

    void Add(entt::entity owner, const Contact& contact);

    void End();

private:
    struct Slot
    {
        entt::entity entity{entt::null};
        uint32_t first{0};
        uint32_t count{0};
        uint32_t generation{0};
    };

    struct StagedContact
    {
        uint32_t slot{0};
        Contact contact{};
    };

    Core::VirtualArray<Slot> slots;
    Core::VirtualArray<StagedContact> staged;
    Core::VirtualArray<Contact> contacts;
    Core::VirtualArray<uint32_t> owners;
    uint32_t stagedCount{0};
    uint32_t ownerCount{0};
    uint32_t generation{1};
    bool bWarnedFull{false};
};
} // Engine

#endif //WILL_ENGINE_CONTACT_INDEX_H
