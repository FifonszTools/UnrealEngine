// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "riglogic5/TypeDefs.h"
#include "riglogic5/modules/ML.h"
#include "riglogic5/sources/ResidentUnits.h"
#include "riglogic5/types/AddressSpace.h"
#include "riglogic5/types/Aliases.h"

#include <dna3/DNA.h>
#include <dna3/Types.h>
#include <dna3/Views.h>
#include <dna3algo/Characterization.h>
#include <n2io/Buffer.h>
#include <n2io/Macros.h>
#include <n2io/TypeDefs.h>
#include <n2io/Unit.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <iterator>

namespace rl5 {

class ComputeUnit;

namespace ml {

bool operationWidths(const Fragment& fragment,
                     const ResidentUnits& loaded,
                     const ModuleUnits& published,
                     std::uint32_t lod,
                     Vector<std::uint32_t>* widths);

}  // namespace ml

// The width each object of a table's unit `lod` takes, parallel to its ids, by the module whose
// objects they are, `published` the rig's published units of that module of the fragment. False, with `widths` as it
// was, where a unit the widths are read from is listed, held by no published unit and not loaded: the table then waits,
// assigned by no reserve.
using WidthsOf = bool (*)(const Fragment& fragment,
                          const ResidentUnits& loaded,
                          const ModuleUnits& published,
                          std::uint32_t lod,
                          Vector<std::uint32_t>* widths);

// The widths of a table's objects as one module reads them: `read`, handed the published units of the module the
// create function `creator` returns made, the one that made them of the subclass it reads. A rig hands `read` the units
// of the module it made with that function alone, under whatever unit type it is registered, and none of a module
// another function made. A module wrapping that one under its unit type is another module to the rig: `read` is handed
// none of its units and reads the Ready unit, else answers NotResident - the price of never reading a unit of a
// subclass it does not know. `sources` are the unit types `read` reads the widths from, `numSources` of them: a table
// no base holds is reserved once they are read, or by the length its fragment's compiled form lists.
struct TableWidths {
    WidthsOf read;
    ComputeModuleCreator (*creator)();
    const UnitType* sources;
    std::size_t numSources;
};

inline ComputeModuleCreator mlCreator() {
    return &modules::ML::create;
}

constexpr UnitType kMLOperationWidthSources[] = {dna3::units::mlOperationIdTable,
                                                 dna3::units::mlGather,
                                                 dna3::units::mlNetwork,
                                                 dna3::units::mlWeightedSum};

constexpr TableWidths kMLOperationWidths{ml::operationWidths,
                                         mlCreator,
                                         kMLOperationWidthSources,
                                         sizeof(kMLOperationWidthSources) / sizeof(kMLOperationWidthSources[0])};

// The id tables slots are assigned from, each with the unit it lives in and the space its objects
// take their slots in; a Transform table's objects take a WorldTransform block and a RestGeometry
// table's a SkinnedGeometry block beside. `widths` is null where every object takes the space's stride.
struct IdTable {
    UnitType unitType;
    ObjectType kind;
    AddressSpace space;
    const TableWidths* widths;
};

constexpr IdTable kIdTables[] = {
    {dna3::units::rawControlIdTable, dna3::objects::RawControl, AddressSpace::Control, nullptr},
    {dna3::units::guiControlIdTable, dna3::objects::GUIControl, AddressSpace::Control, nullptr},
    {dna3::units::psdControlIdTable, dna3::objects::PSDControl, AddressSpace::Control, nullptr},
    {dna3::units::mlControlIdTable, dna3::objects::MLControl, AddressSpace::Control, nullptr},
    {dna3::units::rbfControlIdTable, dna3::objects::RBFControl, AddressSpace::Control, nullptr},
    {dna3::units::extensionControlIdTable, dna3::objects::ExtensionControl, AddressSpace::Control, nullptr},
    {dna3::units::jointIdTable, dna3::objects::Joint, AddressSpace::Transform, nullptr},
    {dna3::units::blendShapeChannelIdTable, dna3::objects::BlendShapeChannel, AddressSpace::BlendShapeWeight, nullptr},
    {dna3::units::animatedMapIdTable, dna3::objects::AnimatedMap, AddressSpace::AnimatedMap, nullptr},
    {dna3::units::meshRegionIdTable, dna3::objects::MeshRegion, AddressSpace::Mask, nullptr},
    {dna3::units::meshIdTable, dna3::objects::Mesh, AddressSpace::RestGeometry, nullptr},
    {dna3::units::mlOperationIdTable, dna3::objects::MLOperation, AddressSpace::Intermediate, &kMLOperationWidths},
};

constexpr std::size_t kNumIdTables = sizeof(kIdTables) / sizeof(kIdTables[0]);

// Whether the unit types of kIdTables from `at` on are each below 64, a bit of kIdTableTypeBits.
constexpr bool idTableTypesBelow64(std::size_t at) {
    return (at == kNumIdTables) || ((kIdTables[at].unitType < 64u) && idTableTypesBelow64(at + 1u));
}

static_assert(idTableTypesBelow64(0u), "every id table's unit type is a bit of kIdTableTypeBits");

// The unit types of kIdTables from `at` on, a bit each.
constexpr std::uint64_t idTableTypeBits(std::size_t at) {
    return (at == kNumIdTables) ? std::uint64_t{0u}
                                : ((std::uint64_t{1u} << (kIdTables[at].unitType & 63u)) | idTableTypeBits(at + 1u));
}

constexpr std::uint64_t kIdTableTypeBits = idTableTypeBits(0u);

// The table of kIdTables in a unit of `unitType`, null where none: one bit tells a unit type no table lives in.
inline const IdTable* idTableOf(UnitType unitType) {
    if ((unitType >= 64u) || (((kIdTableTypeBits >> unitType) & 1u) == 0u)) {
        return nullptr;
    }
    return std::find_if(std::begin(kIdTables), std::end(kIdTables), [unitType](const IdTable& table) {
        return table.unitType == unitType;
    });
}

// The space a table of `space` takes a block of an object in beside, as kIdTables states; `space` itself beside none.
inline AddressSpace companionOf(AddressSpace space) {
    if (space == AddressSpace::Transform) {
        return AddressSpace::WorldTransform;
    }
    return (space == AddressSpace::RestGeometry) ? AddressSpace::SkinnedGeometry : space;
}

// A column in place, valid while its unit stays resident.
template<typename T>
ConstArrayView<T> viewOf(n2io::Buffer<const T> buffer) {
    N2IO_IGNORE_USELESS_CAST_PUSH
    return ConstArrayView<T>{buffer.data(), static_cast<std::size_t>(buffer.length())};
    N2IO_IGNORE_USELESS_CAST_POP
}

inline n2io::Buffer<const PersistentId> idsOf(const Fragment& fragment, ObjectType kind, std::uint32_t lod) {
    if (kind == dna3::objects::RawControl) {
        return fragment.rawControls(lod).ids();
    }
    if (kind == dna3::objects::GUIControl) {
        return fragment.guiControls(lod).ids();
    }
    if (kind == dna3::objects::PSDControl) {
        return fragment.psdControls(lod).ids();
    }
    if (kind == dna3::objects::MLControl) {
        return fragment.mlControls(lod).ids();
    }
    if (kind == dna3::objects::RBFControl) {
        return fragment.rbfControls(lod).ids();
    }
    if (kind == dna3::objects::ExtensionControl) {
        return fragment.extensionControls(lod).ids();
    }
    if (kind == dna3::objects::Joint) {
        return fragment.joints(lod).ids();
    }
    if (kind == dna3::objects::BlendShapeChannel) {
        return fragment.blendShapeChannels(lod).ids();
    }
    if (kind == dna3::objects::AnimatedMap) {
        return fragment.animatedMaps(lod).ids();
    }
    if (kind == dna3::objects::MeshRegion) {
        return fragment.meshRegions(lod).ids();
    }
    if (kind == dna3::objects::MLOperation) {
        return fragment.mlOperations(lod).ids();
    }
    return fragment.meshes(lod).ids();
}

// How the composition a Configuration names stands in the resident fragments: a null id names none;
// Held, the compositions table of the fragment the id names is loaded and keys it; Pending, the pairing it stores is
// not read yet: a compositions table that fragment lists is not loaded, or namesADescriptorEndingAheadOfNumLODs holds;
// Absent, the fragment is not resident, its lookup finds no table or the table keys no such id.
enum class CompositionState : std::uint8_t {
    None,
    Held,
    Pending,
    Absent
};

// Whether a fragment of `asset` is on the rig's LOD axis, read at the rig's LODs themselves with no LOD map of a
// composition: every fragment with no composition, the composing asset's under one.
inline bool onRigAxis(PersistentId composition, AssetId asset) {
    return (composition == PersistentId{}) || (asset == composition.assetId());
}

// Visits the asset of every part the attachments and correspondences of the composition `holder` keys name and every
// asset it stores a LOD map of, of its own database, the composing one included, an asset as often as it is named.
template<typename TVisit>
void visitNamedAssets(const Fragment& holder, PersistentId composition, TVisit&& visit) {
    const auto compositions = holder.compositions();
    const n2io::LengthType slot = compositions.ids().slot(composition);
    const n2io::Buffer<n2io::Buffer<const PersistentId>> parts[] = {compositions.attachmentParentPartIds(),
                                                                    compositions.attachmentChildPartIds(),
                                                                    compositions.followerPartIds(),
                                                                    compositions.providerPartIds()};
    for (const auto& column : parts) {
        if (slot >= column.length()) {
            continue;
        }
        const n2io::Buffer<const PersistentId> cells = column[slot];
        for (n2io::LengthType c = 0u; c < cells.length(); ++c) {
            const PersistentId part = cells[c];
            if ((part != PersistentId{}) && (part.databaseId() == composition.databaseId())) {
                visit(part.assetId());
            }
        }
    }
    const auto listed = compositions.memberAssetIds();
    if (slot < listed.length()) {
        const n2io::Buffer<const AssetId> assets = listed[slot];
        for (n2io::LengthType a = 0u; a < assets.length(); ++a) {
            visit(assets[a]);
        }
    }
}

// The member assets the composition `holder` keys names, each once: the assets visitNamedAssets visits but the composing
// one.
inline void memberAssetsOf(const Fragment& holder, PersistentId composition, Vector<AssetId>* members) {
    visitNamedAssets(holder, composition, [composition, members](AssetId asset) {
        if ((asset != composition.assetId()) && (std::find(members->begin(), members->end(), asset) == members->end())) {
            members->push_back(asset);
        }
    });
}

// Whether `composition`, which `holder` keys, names the asset of a fragment off the rig's axis whose descriptor ends ahead
// of its number of LODs (descriptorEndsAheadOfNumLODs): a member's LOD map lacking a cell falls back to the number of LODs the
// Ready descriptors of the member's fragments state (dna3algo::memberLodOf), read past the bytes of that one. A descriptor not
// loaded states none, and its fragment waits.
inline bool namesADescriptorEndingAheadOfNumLODs(const DNA& dna, const Fragment& holder, PersistentId composition) {
    for (const Fragment* fragment : dna.fragments()) {
        if (onRigAxis(composition, fragment->assetId()) || !descriptorEndsAheadOfNumLODs(*fragment)) {
            continue;
        }
        bool named = false;
        visitNamedAssets(holder, composition, [fragment, &named](AssetId asset) {
            named = named || (asset == fragment->assetId());
        });
        if (named) {
            return true;
        }
    }
    return false;
}

inline CompositionState compositionStateOf(const DNA& dna, PersistentId composition) {
    if (composition == PersistentId{}) {
        return CompositionState::None;
    }
    const Fragment* holder = dna.find(composition.assetId(), composition.fragmentId());
    if (holder == nullptr) {
        return CompositionState::Absent;
    }
    n2io::Unit table;
    if (!unitReadable(*holder, dna3::units::compositionIdTable, &table)) {
        return CompositionState::Pending;
    }
    if (!table || (holder->compositions().ids().slot(composition) == n2io::kInvalidSlot)) {
        return CompositionState::Absent;
    }
    return namesADescriptorEndingAheadOfNumLODs(dna, *holder, composition) ? CompositionState::Pending : CompositionState::Held;
}

// The LOD count a descriptor declares, held to the ceiling DNA3 holds a declared LOD axis to: a bound on what the
// rig and its modules size, index or scan by a number of LODs - its pairings, its plans and every span a chunk states -
// and no verdict on the file. The one read of the stored number of LODs, for a caller that has asked
// `descriptorReadable`.
inline std::uint32_t numDeclaredLODsOf(dna3::Descriptor<dna3::ReadOnly> descriptor) {
    return std::min<std::uint32_t>(descriptor.numLODs(), dna3::kMaxNumLODs);
}

// The LOD count a fragment declares, zero where its descriptor is not readable.
inline std::uint32_t numDeclaredLODsOf(const Fragment& fragment) {
    return descriptorReadable(fragment) ? numDeclaredLODsOf(fragment.descriptor()) : 0u;
}

// The largest LOD count a resident fragment declares, among those of `asset` or, with `any`, among all.
inline std::uint32_t numDeclaredLODsOf(const DNA& dna, bool any, AssetId asset) {
    std::uint32_t declared = 0u;
    for (const Fragment* fragment : dna.fragments()) {
        if (any || (fragment->assetId() == asset)) {
            declared = std::max(declared, numDeclaredLODsOf(*fragment));
        }
    }
    return declared;
}

// The rig's LOD count is the largest one a resident fragment on its axis declares, so no LOD of one is out
// of the rig's reach whatever the order they were attached in: a fragment may leave the declaration to
// another.
inline std::uint32_t numLODsOf(const DNA& dna, PersistentId composition) {
    return numDeclaredLODsOf(dna, composition == PersistentId{}, composition.assetId());
}

namespace impl {

// The member asset's source LOD at each LOD of a rig made under `composition` (numLODsOf), read once, at the rig's create:
// dna3algo::memberLodOf's answer where it is Ok, a stored cell answering Ok with no fragment of the asset attached; the
// rig's LOD at any other answer, which sourceLODOf holds to the last LOD of the asset's fragments as they arrive: where
// the answer was Incomplete, memberLodOf's own answer once one of them declares.
inline Vector<std::uint32_t> memberLodsOf(const DNA& dna, PersistentId composition, AssetId asset, MemoryResource* memRes) {
    const std::uint32_t numLODs = numLODsOf(dna, composition);
    Vector<std::uint32_t> memberLods{memRes};
    memberLods.resize(numLODs);
    for (std::uint32_t lod = 0u; lod < numLODs; ++lod) {
        const dna3algo::Result paired = dna3algo::memberLodOf(dna, composition, asset, lod);
        memberLods[lod] = (paired.status == dna3algo::Status::Ok) ? static_cast<std::uint32_t>(paired.data) : lod;
    }
    return memberLods;
}

// One member asset of the composition, read whether or not a fragment of the asset is attached: `memberLods` its
// cells (memberLodsOf), a stored cell past a fragment's last LOD being dna3algo's to report; a cell is compared with a
// unit's LOD and indexes nothing. `numLODs` is the LOD count the asset's fragments declare, the largest among those
// the rig was shown and zero while none of them declared one: the axis the units of a fragment of the asset declaring
// none are stored on.
struct LODPairing {
    AssetId assetId;
    std::uint32_t numLODs;
    Vector<std::uint32_t> memberLods;
};

// An entry for every member asset `composition`, held in `dna`, names (memberAssetsOf).
inline Vector<LODPairing> lodPairingsOf(const DNA& dna, PersistentId composition, MemoryResource* memRes) {
    Vector<AssetId> members{memRes};
    memberAssetsOf(*dna.find(composition.assetId(), composition.fragmentId()), composition, &members);
    Vector<LODPairing> pairings{memRes};
    pairings.reserve(members.size());
    for (const AssetId asset : members) {
        pairings.push_back(
            LODPairing{asset, numDeclaredLODsOf(dna, false, asset), memberLodsOf(dna, composition, asset, memRes)});
    }
    return pairings;
}

// A fragment's standing to the rig's LODs: it is on the rig's axis, the rig's LOD its source LOD held to its last; or it is
// not paired and no LOD of the rig evaluates it; any other value is the entry of the rig's pairings (lodPairingsOf) its
// asset has.
constexpr std::uint32_t kSourceLODs = ~std::uint32_t{0u};
constexpr std::uint32_t kPairingPending = kSourceLODs - 1u;

// The standing of a fragment of `asset` to a rig made under `composition` with `pairings`: kPairingPending where the
// rig is not made of the asset's fragments.
inline std::uint32_t pairingOf(PersistentId composition, const Vector<LODPairing>& pairings, AssetId asset) {
    if (onRigAxis(composition, asset)) {
        return kSourceLODs;
    }
    const auto member = std::find_if(pairings.begin(), pairings.end(), [asset](const LODPairing& candidate) {
        return candidate.assetId == asset;
    });
    return (member == pairings.end()) ? kPairingPending : static_cast<std::uint32_t>(member - pairings.begin());
}

// The cells of the member entry `pairing` names of `pairings`, null on the axis and unpaired.
inline const std::uint32_t* memberLodsAt(const Vector<LODPairing>& pairings, std::uint32_t pairing) {
    return (pairing >= kPairingPending) ? nullptr : pairings[pairing].memberLods.data();
}

// A fragment's standing `pairing` to the `numRigLODs` LODs of a rig, its LOD count `numLODs` read where it is paired;
// `memberLods`, the cells of its member entry (memberLodsAt). The one reading of which source LODs a rig evaluates a
// fragment at.
struct FragmentLODMap {
    std::uint32_t numRigLODs;
    std::uint32_t numLODs;
    std::uint32_t pairing;
    const std::uint32_t* memberLods;
};

// Whether the fragment's LODs are the rig's, one for one.
inline bool sourceLODsAreRigLODs(const FragmentLODMap& map) {
    return (map.pairing == kSourceLODs) && (map.numLODs == map.numRigLODs);
}

// The fragment's source LOD the rig's LOD `lod` evaluates it at, UINT32_MAX where it evaluates it at none.
inline std::uint32_t sourceLODOf(const FragmentLODMap& map, std::uint32_t lod) {
    if (sourceLODsAreRigLODs(map)) {
        return lod;
    }
    if ((map.pairing == kPairingPending) || (lod >= map.numRigLODs) || (map.numLODs == 0u)) {
        return UINT32_MAX;
    }
    const std::uint32_t paired = (map.pairing == kSourceLODs) ? lod : map.memberLods[lod];
    return std::min(paired, map.numLODs - 1u);
}

// The number of the rig's LODs from LOD 0 through the last evaluating the fragment at a source LOD the set `own` holds, a
// LOD of a gap none; zero where none does.
inline std::uint32_t lodsOf(const FragmentLODMap& map, const dna3::LODSet& own) {
    if (!holdsALOD(own)) {
        return 0u;
    }
    if (sourceLODsAreRigLODs(map)) {
        return static_cast<std::uint32_t>(lodsThrough(own.span).length());
    }
    std::uint32_t lods = 0u;
    for (std::uint32_t lod = 0u; lod < map.numRigLODs; ++lod) {
        if (own.activeAt(sourceLODOf(map, lod))) {
            lods = lod + 1u;
        }
    }
    return lods;
}

// The rig LOD a rig lays the tables of a chunk stating `own` out at: the coarsest evaluating the fragment at a source LOD
// the set holds (lodsOf), the rig's coarsest for a set holding no LOD; UINT32_MAX for a set no LOD of the rig evaluates, a
// chunk the rig does not hold: no table of it is laid out and no unit of it reserved, compiled, kept or dumped.
inline std::uint32_t layoutLodOf(const FragmentLODMap& map, const dna3::LODSet& own) {
    if (!holdsALOD(own)) {
        return std::max<std::uint32_t>(map.numRigLODs, 1u) - 1u;
    }
    const std::uint32_t lods = lodsOf(map, own);
    return (lods == 0u) ? UINT32_MAX : lods - 1u;
}

// Calls `visit` with each source LOD at which the rig's LODs `lods` evaluate the fragment, in the order of those LODs: a LOD
// of the rig past its LOD count, or evaluating the fragment at none, visits none.
template<typename TVisit>
inline void forEachSourceLOD(const FragmentLODMap& map, dna3::LODRange lods, TVisit visit) {
    for (std::uint32_t lod = lods.first; (lod <= lods.last) && (lod < map.numRigLODs); ++lod) {
        const std::uint32_t own = sourceLODOf(map, lod);
        if (own != UINT32_MAX) {
            visit(own);
        }
    }
}

}  // namespace impl

}  // namespace rl5
