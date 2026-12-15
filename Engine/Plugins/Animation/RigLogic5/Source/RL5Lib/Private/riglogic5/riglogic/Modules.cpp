// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "riglogic5/riglogic/Modules.h"

#include "riglogic5/TypeDefs.h"
#include "riglogic5/compiledunits/CompiledMetadataCheck.h"
#include "riglogic5/riglogic/ModuleTable.h"
#include "riglogic5/riglogic/Slots.h"
#include "riglogic5/sources/ResidentUnits.h"

#include <cstddef>
#include <cstdint>

namespace rl5 {

namespace {

// Chunks are numbered 0..N-1 by the module, so a declaration may extend the list by one chunk at a
// time; a jump past that is a misdeclared chunk, refused like any other module defect, as is an
// `after` the declaration may not state or a list grown past `kPortListCeiling` slots. All or nothing: a refused declaration
// leaves the chunks as they were.
Result declare(UnitPorts* ports,
               std::uint32_t chunk,
               AddressSpace addressSpace,
               bool write,
               const Vector<Slot>& slots,
               const After& after) {
    const bool stated = (after.length != 0u);
    const std::size_t held = (chunk < ports->chunks.size()) ? ports->declared(chunk, addressSpace, write).length() : 0ul;
    if ((chunk > ports->chunks.size()) || (stated && (!composes(addressSpace) || (after.length > After::capacity))) ||
        (held + slots.size() > kPortListCeiling)) {
        return Status::ModuleRefused;
    }
    const std::uint32_t first = ports->declare(chunk, addressSpace, write, slots);
    if (stated) {
        ports->state(chunk, write, first, first + static_cast<std::uint32_t>(slots.size()), after);
    }
    return Status::Ok;
}

Result resolve(const ObjectSlots* objectSlots,
               AddressSpace addressSpace,
               ConstArrayView<PersistentId> objects,
               Vector<Slot>* slots,
               PersistentId* unresolved) {
    *unresolved = PersistentId{};
    if (objectSlots == nullptr) {
        return Status::NullArgument;
    }
    if (spaceIndex(addressSpace) >= kNumAddressSpaces) {
        return Status::UnknownObject;
    }
    if ((addressSpace == AddressSpace::Transform) && (objects.size() != 0ul)) {
        *unresolved = objects[0];
        return Status::UnknownObject;
    }
    slots->reserve(objects.size());
    const SlotPage* page = nullptr;
    for (const auto object : objects) {
        const SlotRange span = objectSlots->spanOf(addressSpace, object, &page);
        if (span.first == kInvalidSlot) {
            *unresolved = object;
            return Status::UnknownObject;
        }
        for (Slot slot = span.first; slot < span.last; ++slot) {
            slots->push_back(slot);
        }
    }
    return Status::Ok;
}

Result resolve(const ObjectSlots* objectSlots,
               AddressSpace addressSpace,
               ConstArrayView<PersistentId> joints,
               ConstArrayView<JointAttribute> attributes,
               Vector<Slot>* slots,
               PersistentId* unresolved) {
    *unresolved = PersistentId{};
    if (objectSlots == nullptr) {
        return Status::NullArgument;
    }
    if ((addressSpace != AddressSpace::Transform) || (joints.size() != attributes.size())) {
        return Status::UnknownObject;
    }
    slots->reserve(joints.size());
    Slot base = kInvalidSlot;
    const SlotPage* page = nullptr;
    for (std::size_t i = 0ul; i < joints.size(); ++i) {
        if ((i == 0ul) || (joints[i] != joints[i - 1ul])) {
            base = objectSlots->jointBase(joints[i], &page);
        }
        const Slot offset = objectSlots->transformLayout.attributeOffset(attributes[i]);
        if ((base == kInvalidSlot) || (offset == kInvalidSlot)) {
            if (base == kInvalidSlot) {
                *unresolved = joints[i];
            }
            return Status::UnknownObject;
        }
        slots->push_back(static_cast<Slot>(base + offset));
    }
    return Status::Ok;
}

}  // namespace

Result Ports::Impl::declareSlots(std::uint32_t chunk,
                                 AddressSpace addressSpace,
                                 bool write,
                                 ConstArrayView<Slot> declared,
                                 After after) {
    if (!declarable() || (spaceIndex(addressSpace) >= kNumAddressSpaces)) {
        return Status::ModuleRefused;
    }
    const Slot ceiling = frame->ceilings[spaceIndex(addressSpace)];
    for (const Slot slot : declared) {
        if (slot >= ceiling) {
            return Status::ModuleRefused;
        }
    }
    // By way of `resolved`: the slots may be the declarations' own, which the append moves.
    resolved.assign(declared.begin(), declared.end());
    return declare(&ports, chunk, addressSpace, write, resolved, after);
}

Ports::Ports(MemoryResource* memRes) :
    pImpl{makeScoped(PolyAllocatorCreate<Impl>{memRes}, PolyAllocatorDestroy<Impl>{memRes}, memRes)} {
}

Ports::~Ports() = default;

Result Ports::read(std::uint32_t chunk, AddressSpace addressSpace, ConstArrayView<PersistentId> objects, After after) {
    if (!pImpl->declarable()) {
        return Status::ModuleRefused;
    }
    Vector<Slot>& slots = pImpl->resolved;
    slots.clear();
    const Result resolved = resolve(pImpl->objectSlots(), addressSpace, objects, &slots, &pImpl->unresolved);
    if (!resolved) {
        return resolved;
    }
    return declare(&pImpl->ports, chunk, addressSpace, false, slots, after);
}

Result Ports::read(std::uint32_t chunk,
                   AddressSpace addressSpace,
                   ConstArrayView<PersistentId> joints,
                   ConstArrayView<JointAttribute> attributes,
                   After after) {
    if (!pImpl->declarable()) {
        return Status::ModuleRefused;
    }
    Vector<Slot>& slots = pImpl->resolved;
    slots.clear();
    const Result resolved = resolve(pImpl->objectSlots(), addressSpace, joints, attributes, &slots, &pImpl->unresolved);
    if (!resolved) {
        return resolved;
    }
    return declare(&pImpl->ports, chunk, addressSpace, false, slots, after);
}

Result Ports::write(std::uint32_t chunk, AddressSpace addressSpace, ConstArrayView<PersistentId> objects, After after) {
    if (!pImpl->declarable()) {
        return Status::ModuleRefused;
    }
    Vector<Slot>& slots = pImpl->resolved;
    slots.clear();
    const Result resolved = resolve(pImpl->objectSlots(), addressSpace, objects, &slots, &pImpl->unresolved);
    if (!resolved) {
        return resolved;
    }
    return declare(&pImpl->ports, chunk, addressSpace, true, slots, after);
}

Result Ports::write(std::uint32_t chunk,
                    AddressSpace addressSpace,
                    ConstArrayView<PersistentId> joints,
                    ConstArrayView<JointAttribute> attributes,
                    After after) {
    if (!pImpl->declarable()) {
        return Status::ModuleRefused;
    }
    Vector<Slot>& slots = pImpl->resolved;
    slots.clear();
    const Result resolved = resolve(pImpl->objectSlots(), addressSpace, joints, attributes, &slots, &pImpl->unresolved);
    if (!resolved) {
        return resolved;
    }
    return declare(&pImpl->ports, chunk, addressSpace, true, slots, after);
}

Result Ports::read(std::uint32_t chunk, AddressSpace addressSpace, ConstArrayView<Slot> slots, After after) {
    return pImpl->declareSlots(chunk, addressSpace, false, slots, after);
}

Result Ports::write(std::uint32_t chunk, AddressSpace addressSpace, ConstArrayView<Slot> slots, After after) {
    return pImpl->declareSlots(chunk, addressSpace, true, slots, after);
}

Result Ports::configure(std::uint32_t chunk, const ChunkConfig& config) {
    if (!pImpl->declarable() || (pImpl->context == nullptr)) {
        return Status::ModuleRefused;
    }
    const LODRange span = pImpl->context->lods();
    if ((chunk > pImpl->ports.chunks.size()) || ((config.type == ChunkType::Prepare) && (config.store != StorePolicy::Compose)) ||
        (config.lods.first < span.first) || (config.lods.first >= config.lods.end) || (config.lods.end > span.end)) {
        return Status::ModuleRefused;
    }
    pImpl->ports.configure(chunk, config);
    return Status::Ok;
}

std::uint32_t Ports::chunks() const {
    return static_cast<std::uint32_t>(pImpl->declarations().chunks.size());
}

Result Ports::commit() {
    if ((pImpl->frame != nullptr) && (pImpl->published == nullptr) && !pImpl->frame->committed) {
        if (!pImpl->ports.configured()) {
            return Status::ModuleRefused;
        }
        pImpl->ports.commit();
        pImpl->frame->committed = true;
    }
    return Status::Ok;
}

SlotList Ports::readSlots(std::uint32_t chunk, AddressSpace addressSpace) const {
    const UnitPorts& declarations = pImpl->declarations();
    if ((chunk >= declarations.chunks.size()) || (spaceIndex(addressSpace) >= kNumAddressSpaces)) {
        return {};
    }
    return declarations.declared(chunk, addressSpace, false);
}

SlotList Ports::writeSlots(std::uint32_t chunk, AddressSpace addressSpace) const {
    const UnitPorts& declarations = pImpl->declarations();
    if ((chunk >= declarations.chunks.size()) || (spaceIndex(addressSpace) >= kNumAddressSpaces)) {
        return {};
    }
    return declarations.declared(chunk, addressSpace, true);
}

ChunkConfig Ports::configuration(std::uint32_t chunk) const {
    const UnitPorts& declarations = pImpl->declarations();
    ChunkConfig config{kNoLOD};
    if (chunk < declarations.chunks.size()) {
        const ChunkPorts& declared = declarations.chunks[chunk];
        config.lods = declared.lods();
        config.size = declared.size;
        config.store = declared.store;
        config.type = declared.type;
    }
    return config;
}

Slot Ports::slotOf(AddressSpace addressSpace, PersistentId object) const {
    if (pImpl->objectSlots() == nullptr) {
        return kInvalidSlot;
    }
    return pImpl->objectSlots()->slotOf(addressSpace, object);
}

Slot Ports::slotBaseOf(AddressSpace addressSpace, ObjectType kind, n2io::UnitId unitId) const {
    if ((pImpl->frame == nullptr) || (pImpl->context == nullptr)) {
        return kInvalidSlot;
    }
    const Fragment& fragment = pImpl->context->fragment();
    const FragmentKey key{fragment.assetId(), fragment.fragmentId()};
    const SlotBase* table = reservedTable(*pImpl->frame->bases, key, unitId, kind, addressSpace);
    return ((table == nullptr) || (table->length == 0u)) ? kInvalidSlot : table->base;
}

CompileContext::CompileContext(const Fragment& fragment,
                               n2io::UnitId unitId,
                               const CompilationMetadata& metadata,
                               Ports* ports,
                               ConstArrayView<const ComputeUnit*> publishedRow,
                               UnitRepresentation singletonRepresentation,
                               const ResidentUnits& units) :
    fragment_{&fragment},
    unitId_{unitId},
    metadata_{&metadata},
    ports_{ports},
    publishedRow_{publishedRow},
    singletonRepresentation_{singletonRepresentation},
    units_{&units} {
}

const Fragment& CompileContext::fragment() const {
    return *fragment_;
}

n2io::UnitId CompileContext::unitId() const {
    return unitId_;
}

LODRange CompileContext::lods() const {
    return spanOf(units_->setOf(unitId_));
}

const CompilationMetadata& CompileContext::metadata() const {
    return *metadata_;
}

Ports* CompileContext::ports() {
    return ports_;
}
ConstArrayView<const ComputeUnit*> CompileContext::published() const {
    return (publishedRow_.size() == 0u) ? publishedRow_
                                        : ConstArrayView<const ComputeUnit*>{publishedRow_.data(), publishedRow_.size() - 1u};
}

const ComputeUnit* CompileContext::singleton() const {
    return (publishedRow_.size() == 0u) ? nullptr : publishedRow_[publishedRow_.size() - 1u];
}

bool CompileContext::loaded(ConstArrayView<UnitType> unitTypes) const {
    return units_->unitsReadable(unitTypes, unitId_);
}

const ResidentUnits& CompileContextAccess::units(const CompileContext& context) {
    return *context.units_;
}

UnitRepresentation CompileContextAccess::singletonRepresentation(const CompileContext& context) {
    return context.singletonRepresentation_;
}

ComputeUnitMetadata ComputeUnit::metadata() const {
    return ComputeUnitMetadata{ComputeUnitFlags::None, PoolBufferSize{0ul, 0ul, 0ul, 0ul, 0ul, 0ul}, 0ul};
}

ComputeUnit::~ComputeUnit() = default;

ComputeState::~ComputeState() = default;

bool ComputeState::compatible(const ComputeUnit* /*unused*/, Lane /*unused*/) const {
    return false;
}

ComputeModule::~ComputeModule() = default;

Result ComputeModule::dump(const ComputeUnit* /*unused*/,
                           const Ports& /*unused*/,
                           Fragment* fragment,
                           n2io::UnitId /*unused*/) const {
    return (fragment == nullptr) ? Status::NullArgument : Status::Ok;
}

Result ComputeModule::restore(CompileContext* /*unused*/, ComputeUnit* /*unused*/) const {
    return Status::ModuleRefused;
}

CompilationStatus ComputeModule::validate(const Configuration& stated, const CompiledModuleMetadata& listed) const {
    const ModuleMetadata own = metadata();
    return impl::compiledModuleStatus(own, impl::ModuleReading{own.blockLayout, 0u, stated.cpu.floatingPointType, false}, listed);
}

LocalJacobian* ComputeModule::createLocalJacobian(const ComputeUnit* /*unused*/, MemoryResource* memRes) const {
    PolyAllocator<LocalJacobian> alloc{memRes};
    LocalJacobian* jacobian = alloc.allocateObject(1);
    new (jacobian) LocalJacobian(alloc.getMemoryResource());
    return jacobian;
}

void ComputeModule::destroyLocalJacobian(LocalJacobian* jacobian, MemoryResource* memRes) const {
    PolyAllocator<LocalJacobian>{memRes}.deleteObject(jacobian);
}

Result ComputeModule::differentiate(const RigInstance& /*unused*/,
                                    const ComputeUnit* /*unused*/,
                                    const ComputeState* /*unused*/,
                                    std::uint32_t /*unused*/,
                                    Lane /*unused*/,
                                    LocalJacobian* /*unused*/) const {
    return Status::NotDifferentiable;
}

Modules::Modules(MemoryResource* memRes) :
    pImpl{makeScoped(PolyAllocatorCreate<Impl>{memRes}, PolyAllocatorDestroy<Impl>{memRes}, memRes)} {
}

Modules::~Modules() = default;

Modules* Modules::create(MemoryResource* memRes) {
    PolyAllocator<Modules> alloc{memRes};
    Modules* instance = alloc.allocateObject(1);
    new (instance) Modules(alloc.getMemoryResource());
    return instance;
}

void Modules::destroy(const Modules* instance) {
    if (instance == nullptr) {
        return;
    }
    auto* mutableInstance = const_cast<Modules*>(instance);
    PolyAllocator<Modules> alloc{mutableInstance->pImpl->memRes};
    alloc.deleteObject(mutableInstance);
}

Result Modules::add(UnitType unitType,
                    Backend backend,
                    ComputeModuleCreator creator,
                    ComputeModuleDestroyer destroyer,
                    const void* context) {
    if ((unitType == UnitType{}) || (creator == nullptr) || (destroyer == nullptr)) {
        return Status::NullArgument;
    }
    const ModuleRegistration registration{unitType, backend, creator, destroyer, context};
    for (auto& existing : pImpl->registrations) {
        if ((existing.unitType == unitType) && (existing.backend == backend)) {
            existing = registration;
            return Status::Ok;
        }
    }
    pImpl->registrations.push_back(registration);
    return Status::Ok;
}

void Modules::remove(UnitType unitType, Backend backend) {
    auto& registrations = pImpl->registrations;
    for (auto it = registrations.begin(); it != registrations.end(); ++it) {
        if ((it->unitType == unitType) && (it->backend == backend)) {
            registrations.erase(it);
            return;
        }
    }
}

std::uint32_t Modules::length() const {
    return static_cast<std::uint32_t>(pImpl->registrations.size());
}

void Modules::setBackend(Backend backend) {
    pImpl->backend = backend;
}

void Modules::setBackend(UnitType unitType, Backend backend) {
    for (auto& selection : pImpl->selections) {
        if (selection.unitType == unitType) {
            selection.backend = backend;
            return;
        }
    }
    pImpl->selections.push_back(BackendSelection{unitType, backend});
}

Backend Modules::backend(UnitType unitType) const {
    for (const auto& selection : pImpl->selections) {
        if (selection.unitType == unitType) {
            return selection.backend;
        }
    }
    return pImpl->backend;
}

}  // namespace rl5
