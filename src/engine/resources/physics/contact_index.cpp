//
// Created by William on 2026-12-12.
//

#include "contact_index.h"

#include "utils/logging/log.h"

namespace Engine
{
static constexpr size_t MAX_ENTITY_INDEX = size_t{entt::entt_traits<entt::entity>::entity_mask} + 1;

void ContactIndex::Init(Core::VirtualMemoryManager* vm)
{
    slots = Core::VirtualArray<Slot>(vm, Core::AllocTag::Physics, MAX_ENTITY_INDEX, "ContactIndex slots");
    staged = Core::VirtualArray<StagedContact>(vm, Core::AllocTag::Physics, MAX_CONTACTS, "ContactIndex staged");
    contacts = Core::VirtualArray<Contact>(vm, Core::AllocTag::Physics, MAX_CONTACTS, "ContactIndex contacts");
    owners = Core::VirtualArray<uint32_t>(vm, Core::AllocTag::Physics, MAX_CONTACTS, "ContactIndex owners");
}

Core::Span<const Contact> ContactIndex::ContactsOf(entt::entity entity) const
{
    if (entity == entt::null) { return {}; }
    const uint32_t index = entt::to_entity(entity);
    if (index >= slots.Committed()) { return {}; }
    const Slot& slot = slots[index];
    if (slot.entity != entity || slot.generation != generation) { return {}; }
    return {contacts.Data() + slot.first, slot.count};
}

void ContactIndex::Clear()
{
    ++generation;
}

void ContactIndex::Begin()
{
    ++generation;
    stagedCount = 0;
    ownerCount = 0;
}

void ContactIndex::Add(entt::entity owner, const Contact& contact)
{
    if (owner == entt::null) { return; }
    if (stagedCount >= MAX_CONTACTS) {
        if (!bWarnedFull) {
            LOG_WARN(Physics, "ContactIndex: more than {} contacts this frame; the rest are dropped", MAX_CONTACTS);
            bWarnedFull = true;
        }
        return;
    }
    const uint32_t index = entt::to_entity(owner);
    slots.EnsureCommitted(index + 1);
    Slot& slot = slots[index];
    if (slot.entity != owner || slot.generation != generation) {
        slot = Slot{.entity = owner, .first = 0, .count = 0, .generation = generation};
        owners.EnsureCommitted(ownerCount + 1);
        owners[ownerCount++] = index;
    }
    ++slot.count;
    staged.EnsureCommitted(stagedCount + 1);
    staged[stagedCount++] = StagedContact{.slot = index, .contact = contact};
}

void ContactIndex::End()
{
    uint32_t first = 0;
    for (uint32_t i = 0; i < ownerCount; ++i) {
        Slot& slot = slots[owners[i]];
        slot.first = first;
        first += slot.count;
        slot.count = 0;
    }
    contacts.EnsureCommitted(stagedCount);
    for (uint32_t i = 0; i < stagedCount; ++i) {
        Slot& slot = slots[staged[i].slot];
        contacts[slot.first + slot.count++] = staged[i].contact;
    }
}
} // Engine
