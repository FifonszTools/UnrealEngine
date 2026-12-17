// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
#pragma once

// dna3tools::RDFConversion
//
// Conversion helpers between the RDF binary format and dna3::Fragment
// (RDF splits into ~26 independent sub-reader / sub-writer interfaces).

#include <dna3tools/Report.h>

#include <rdf/AnimatedMapReader.h>
#include <rdf/AnimatedMapWriter.h>
#include <rdf/Control.h>
#include <rdf/ControlReader.h>
#include <rdf/ControlWriter.h>
#include <rdf/Descriptor.h>
#include <rdf/DescriptorReader.h>
#include <rdf/DescriptorWriter.h>
#include <rdf/ExpressionReader.h>
#include <rdf/ExpressionWriter.h>
#include <rdf/FunctionReader.h>
#include <rdf/FunctionWriter.h>
#include <rdf/JointGroupReader.h>
#include <rdf/JointGroupWriter.h>
#include <rdf/JointReader.h>
#include <rdf/JointWriter.h>
#include <rdf/LODReader.h>
#include <rdf/LODWriter.h>
#include <rdf/MeshReader.h>
#include <rdf/MeshWriter.h>
#include <rdf/PSDDefinitionReader.h>
#include <rdf/PSDDefinitionWriter.h>
#include <rdf/PSDNetReader.h>
#include <rdf/PSDNetWriter.h>
#include <rdf/RegionReader.h>
#include <rdf/RegionWriter.h>
#include <rdf/RigDefinitionBinaryStreamReader.h>
#include <rdf/RigDefinitionBinaryStreamWriter.h>
#include <rdf/RigDefinitionReader.h>
#include <rdf/RigDefinitionWriter.h>
#include <rdf/SplitJointsReader.h>
#include <rdf/SplitJointsWriter.h>
#include <rdf/SplitMapReader.h>
#include <rdf/SplitMapWriter.h>
#include <rdf/types/Aliases.h>
#include <rdf/types/Vector3.h>

#include "dna3tools/DNAConversion.h"
#include "dna3tools/Objects.h"
#include "dna3tools/ReportAccess.h"

#include <dna3/DNA.h>
#include <dna3/Fragment.h>
#include <dna3/Views.h>
#include <dna3/types/Aliases.h>
#include <dna3/views/Descriptor.h>

#include <dna3algo/Objects.h>

#include <n2io/Buffer.h>
#include <n2io/Macros.h>
#include <pma/MemoryResource.h>

N2IO_IGNORE_STDLIB_WARNINGS_PUSH
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <string>
#include <unordered_map>
#include <vector>
N2IO_IGNORE_STDLIB_WARNINGS_POP

namespace dna3tools {

tdm::axis_dir axisDirFromRDF(rdf::Direction d);

rdf::Direction axisDirToRDF(tdm::axis_dir d);

// Units and winding map by enumerator name; a value RDF's enumeration does
// not name arrives as DNA3's Invalid.
dna3::TranslationMeasure translationMeasureFromRDF(rdf::TranslationUnit u);

rdf::TranslationUnit translationMeasureToRDF(dna3::TranslationMeasure u);

dna3::RotationMeasure rotationMeasureFromRDF(rdf::RotationUnit u);

rdf::RotationUnit rotationMeasureToRDF(dna3::RotationMeasure u);

tdm::rot_seq rotationSequenceFromRDF(rdf::RotationSequence s);

rdf::RotationSequence rotationSequenceToRDF(tdm::rot_seq s);

tdm::rot_sign rotationSignsFromRDF(const rdf::RotationSign& s);

rdf::RotationSign rotationSignsToRDF(const tdm::rot_sign& s);

dna3::FaceWinding faceWindingFromRDF(rdf::FaceWindingOrder w);

rdf::FaceWindingOrder faceWindingToRDF(dna3::FaceWinding w);

const char* rdfDescriptorConventionUnknown(const rdf::DescriptorReader& reader);

// Enums are switch-mapped by enumerator name, never value-cast; RDF's
// Unspecified pairs with DNA3's Invalid.
//
// DNA3 stores whether an expression's phases own their data: RDF's Target
// imports Authored, Corrective Computed, and Main, Split, Complex and
// RBFPose by `computes` - whether a phase of the expression carries a
// Split, Subtract or Sum.
dna3::ExpressionType expressionTypeFromRDF(rdf::ExpressionType t, bool computes);

// RDF's type for `expression`, from its stored type cell, its phases'
// PSDDefinition membership and the phases' own facts. The membership that
// counts is the first listed phase the table holds that any column lists,
// complex before target before corrective when several list it. Target
// when that membership is a target list; Corrective when it is a
// corrective list, or a Split phase's source chain ends in a phase a
// corrective list holds, or no column lists a held phase and the
// expression is Computed with Combine phases that have inputs, every one
// two inputs with a negative second multiplier; Complex when Computed with
// a Combine phase that has inputs otherwise; Split when a phase splits;
// otherwise the leaf type of the kind of control driving every listed
// phase when the kinds agree (judged by the driving id's own object type,
// so the control's fragment need not be loaded), and Main when they
// differ, a listed phase is unheld or undriven, or none is listed. A
// listed phase the functionTypes column does not reach is the NoOperation
// leaf the export writes for it. An expression the table does not hold, or
// whose type cell is Invalid or outside the enum, writes Unspecified. View
// reads only: no allocation.
rdf::ExpressionType expressionTypeToRDF(const dna3::Fragment& fragment, const n2io::PersistentId& expression);

// Per expression slot, whether RDF derives affected joints from the regions
// of the own record of an expression listing several phases: a Main-typed
// expression's from its own, a Split-typed one's from the record its
// function splits, and a definition's from each input of its complex's
// Combine that is no Corrective - by the types expressionTypeToRDF gives. 0
// for an expression listing one phase or none.
pma::Vector<std::uint8_t> phasedOwnRecordsRDFReadsRegionsOf(const dna3::Fragment& fragment,
                                                            const pma::PolyAllocator<char>& alloc);

// RDF's type for a leaf by the kind of control driving it: a PSD net's
// output control (a PSDControl) is Corrective, as RDF requires of a net's
// output; an RBF pose's output control (an RBFControl) is RBFPose; any
// other kind, or no control, is Main.
rdf::ExpressionType leafTypeOf(n2io::ObjectType driver);

// Whether an RDF function computes its phase's value (a NoOperation leaf
// does not).
bool rdfFunctionComputes(rdf::ExpressionFunctionType t);

// NoOperation, Subtract and Sum are one Combine, as is a Phase record's own
// function (the record is a phase of another expression, or, when its row
// names none, a leaf); a Subtract imports with its subtrahend multiplier
// negated.
dna3::ExpressionFunctionType expressionFunctionTypeFromRDF(rdf::ExpressionFunctionType t);

// A Combine exports as NoOperation without inputs, as Subtract with two
// inputs and two multipliers when `expressionType`, the RDF type written
// for its expression, is Corrective (the subtrahend multiplier is the
// second one negated back), as Sum otherwise: RDF's derived data reads a
// corrective's function as Subtract and a complex's as Sum, so the table
// follows the type.
rdf::ExpressionFunctionType expressionFunctionTypeToRDF(dna3::ExpressionFunctionType type,
                                                        n2io::Buffer<const n2io::PersistentId> inputs,
                                                        n2io::Buffer<const float> multipliers,
                                                        rdf::ExpressionType expressionType);

dna3::DeformationType deformationTypeFromRDF(rdf::DeformationType d);

rdf::DeformationType deformationTypeToRDF(dna3::DeformationType d);

// One listing of an RDF expression record's mesh deformation lists.
struct RDFMeshDeformation {
    std::uint16_t mesh;
    rdf::DeformationType type;
};

inline bool operator==(const RDFMeshDeformation& a, const RDFMeshDeformation& b) {
    return a.mesh == b.mesh && a.type == b.type;
}

// Folds the listings of one phase, in RDF's mesh order, into `main`, what
// every record of an expression with phase records lists - RDF's evaluator
// reads one list per expression and requires each phase record's lists to
// be its expression's: every mesh a listing names, once, in RDF's mesh
// order, by the kinds its listings deform it by together (Unspecified adds
// none).
void foldMeshDeformations(pma::Vector<RDFMeshDeformation>& main, const pma::Vector<RDFMeshDeformation>& phase);

dna3::RBFSolverType rbfSolverTypeFromRDF(rdf::RBFSolverType t);
rdf::RBFSolverType rbfSolverTypeToRDF(dna3::RBFSolverType t);
dna3::RBFDistanceMethod rbfDistanceMethodFromRDF(rdf::RBFDistanceMethod m);
rdf::RBFDistanceMethod rbfDistanceMethodToRDF(dna3::RBFDistanceMethod m);
dna3::RBFFunctionType rbfFunctionTypeFromRDF(rdf::RBFFunctionType f);
rdf::RBFFunctionType rbfFunctionTypeToRDF(dna3::RBFFunctionType f);
// An RDF solver input's category and representation live in DNA3 as its
// driver-row family (EulerX..Z or QuaternionX..W for a rotation): Vector and
// Unspecified rotation representations read as Euler angles, a Translation /
// Scale input exports as Vector. A SplitJoint's rotationAttributes are the
// Euler record tags; RDF stores Euler triples only.
dna3::JointAttribute rotationRepresentationFromRDF(rdf::JointAttributeRepresentation r);
rdf::JointAttributeRepresentation rotationRepresentationToRDF(dna3::JointAttribute r);

// The RDF category of a driver row's attribute; Unspecified for Invalid.
rdf::JointAttributeType jointAttributeTypeOf(dna3::JointAttribute attribute);

// Store authored names for a non-raw control flavour (PSD / ML / RBF) into its
// identity table, `flat` the flavour's RDF flat indices in order.
// from/to/exported are constant for non-raw controls so no value columns
// are stored. False where the ids, the names' slots or a name refuse.
template<class ControlView>
inline bool storeFlavourNames(const rdf::RigDefinitionReader& reader, const pma::Vector<std::uint16_t>& flat, ControlView view) {
    N2IO_IGNORE_USELESS_CAST_PUSH
    if (flat.empty())
        return true;
    auto ids = view.ids();
    auto names = view.names();
    if (!ids.resize(static_cast<n2io::LengthType>(flat.size())) || !names.resize(static_cast<n2io::LengthType>(flat.size()))) {
        return false;
    }
    for (std::size_t k = 0; k < flat.size(); ++k) {
        const auto nm = reader.getControlName(flat[k]);
        if (!writeStringToBuffer(names[static_cast<std::uint32_t>(k)], nm.data(), nm.size())) {
            return false;
        }
    }
    N2IO_IGNORE_USELESS_CAST_POP
    return true;
}

// Rig-global RDF tables on the unit-id axis (the controls) live once in
// chunk numLODs - 1, which the import's LOD sets state active at every LOD
// (chunk c below numLODs states LODs 0 to c), so it is the one placement a
// LOD filter can never shed. The singleton tables (parts, expressions, split
// joints/maps, textures, shaders) have no chunk at all; PSD nets, twists,
// swings and the entries naming a mesh are placed per record, by what each
// one references.
inline std::uint32_t rdfGlobalChunk(const rdf::RigDefinitionReader& reader) {
    const std::uint16_t numLODs = reader.getLODCount();
    return (numLODs > 0u) ? (numLODs - 1u) : 0u;
}

// Snapshot a control flavour's PIDs (slot-map order) into a flat vector.
template<class ControlView>
inline PidVec snapControlPids(ControlView view, const pma::PolyAllocator<char>& alloc) {
    auto v = impl::makeVec<n2io::PersistentId>(alloc);
    const auto ids = view.ids();
    N2IO_IGNORE_USELESS_CAST_PUSH
    v.reserve(static_cast<std::size_t>(ids.length()));
    N2IO_IGNORE_USELESS_CAST_POP
    for (std::uint32_t i = 0; i < ids.length(); ++i)
        v.push_back(ids[i]);
    return v;
}

// A control as RDF's export states it; `pid` is null for a slot holding no
// control.
struct ControlRecord {
    n2io::PersistentId pid;
    impl::String name;
    float minValue;
    float maxValue;
    std::uint32_t flags;

    explicit ControlRecord(const pma::PolyAllocator<char>& alloc) :
        pid{},
        name{alloc},
        minValue{0.0f},
        maxValue{1.0f},
        flags{0u} {
    }
};

// One control flavour in RDF's order of `type`, a record per slot: a
// slot's control with its name and its value columns - `readCols(view)`
// reads those of one chunk and returns the `read(record, entry)` copying an
// entry's (raw has min/max/flags, GUI min/max, PSD/ML/RBF names only) - a
// slot holding none as a record of the slot's recorded name and no values.
template<class ViewFn, class ReadCols>
inline pma::Vector<ControlRecord> gatherControlRecords(const dna3::Fragment& fragment,
                                                       n2io::ObjectType type,
                                                       ViewFn viewFn,
                                                       const ChunkLODs& chunks,
                                                       ReadCols readCols,
                                                       const pma::PolyAllocator<char>& alloc) {
    auto slotNames = impl::makeVec<impl::String>(alloc);
    const auto order = formatListOrder(fragment, Format::RDF, type, alloc, &slotNames);
    auto out = impl::makeVec<ControlRecord>(alloc);
    out.reserve(order.size());
    for (std::size_t k = 0; k < order.size(); ++k) {
        out.push_back(ControlRecord{alloc});
    }
    const auto slotOf = pidToFormatIdx(order, alloc);
    impl::OrderSlotWalk walk{slotOf, order.size(), alloc};
    using View = decltype(viewFn(std::uint32_t{}));
    walk.forEachHeld(viewFn, chunks, [&](const View& v, std::uint32_t /*chunk*/) {
        const auto ids = v.ids();
        const auto names = v.names();
        const auto read = readCols(v);
        return [&out, ids, names, read](std::uint32_t i, std::uint16_t slot) {
            ControlRecord& r = out[slot];
            r.pid = ids[i];
            const auto nm = entryAt(names, i, n2io::Buffer<const char>{});
            N2IO_IGNORE_USELESS_CAST_PUSH
            r.name.assign(nm.data(), static_cast<std::size_t>(nm.length()));
            N2IO_IGNORE_USELESS_CAST_POP
            read(r, i);
        };
    });
    walk.forEachUnheld([&](std::uint16_t slot) {
        if (slot < slotNames.size()) {
            out[slot].name = slotNames[slot];
        }
    });
    return out;
}

// readCols of the names-only flavours (PSD / ML / RBF): no value column.
// Functor, not lambda: one instance must take every view type under C++11.
struct NoControlCols {
    struct Read {
        void operator()(ControlRecord&, std::uint32_t) const {
        }
    };

    template<class View>
    Read operator()(const View&) const {
        return Read{};
    }
};

// Names-only overload for flavours with no exportable value columns.
template<class ViewFn>
inline pma::Vector<ControlRecord> gatherControlRecords(const dna3::Fragment& fragment,
                                                       n2io::ObjectType type,
                                                       ViewFn viewFn,
                                                       const ChunkLODs& chunks,
                                                       const pma::PolyAllocator<char>& alloc) {
    return gatherControlRecords(fragment, type, viewFn, chunks, NoControlCols(), alloc);
}

// Emit a non-raw flavour's controls into the flat RDF control list, advancing
// the shared `rdfCtlIdx` cursor; from/to/exported are the constant 0 / 1 / true.
inline void emitFlavour(rdf::ControlWriter& writer,
                        std::uint16_t& rdfCtlIdx,
                        const pma::Vector<ControlRecord>& records,
                        rdf::ControlType type) {
    for (const ControlRecord& r : records) {
        writer.setControlName(rdfCtlIdx, r.name.c_str());
        writer.setControlType(rdfCtlIdx, type);
        writer.setControlExportedToRig(rdfCtlIdx, true);
        writer.setControlFromValue(rdfCtlIdx, 0.0f);
        writer.setControlToValue(rdfCtlIdx, 1.0f);
        ++rdfCtlIdx;
    }
}

// A domain's objects sorted by ordinal, each with its placement; the flat
// namespace matches Joint/Control export order.
inline pma::Vector<LODDomainEntry> buildDomainOrder(const dna3::Fragment& fragment,
                                                    n2io::ObjectType type,
                                                    const pma::PolyAllocator<char>& alloc) {
    auto entries = impl::makeVec<LODDomainEntry>(alloc);
    forEachDefinedObject(fragment, type, [&](const n2io::PersistentId& id, const dna3algo::ObjectSlot& at) {
        entries.push_back({id, static_cast<std::uint16_t>(at.unit), static_cast<std::uint32_t>(at.slot)});
        return true;
    });
    std::sort(entries.begin(), entries.end(), [](const LODDomainEntry& a, const LODDomainEntry& b) {
        return a.pid.ordinal() < b.pid.ordinal();
    });
    return entries;
}

// RDF's invalid-index convention (controlIndex default, the reader's
// migration stamp) for a phase that owns no function row; the validator
// bounds-checks the index only for Split / Subtract / Sum.
constexpr std::uint16_t kNoFunction = 0xFFFFu;
constexpr std::uint16_t kNoControl = 0xFFFFu;
constexpr std::uint16_t kNoExpression = 0xFFFFu;

// What the record of phase `phase` of a multi-phase expression appends to
// the expression's name.
struct PhaseRecordSuffix {
    char text[16];
};

inline PhaseRecordSuffix phaseRecordSuffix(std::uint16_t phase) {
    PhaseRecordSuffix suffix{};
    std::snprintf(suffix.text, sizeof(suffix.text), "_ph%u", static_cast<unsigned>(phase) + 1u);
    return suffix;
}

constexpr std::uint32_t kNoPhaseSlot = ~0u;

// Emit per-LOD activation index lists from the entries' placement in
// `table`: entry i is listed at every LOD it is active at, or at the LODs
// of its `lodSets` set where the format recorded one. Entries past RDF's
// count range (`kIndexListSpan`) are dropped from every list, and a set's
// activation at a LOD the export does not write is dropped;
// both are recorded.
template<class Setter>
inline void emitPerLod(const dna3::Fragment& fragment,
                       std::uint16_t numLODs,
                       const pma::Vector<LODDomainEntry>& entries,
                       const char* kind,
                       n2io::UnitType table,
                       Setter setter,
                       const pma::UnorderedMap<n2io::PersistentId, pma::Vector<n2io::UnitId>>* lodSets,
                       Report& report) {
    const pma::PolyAllocator<char> alloc{entries.get_allocator()};
    auto perLod = impl::makeVec<pma::Vector<std::uint16_t>>(alloc);
    perLod.resize(numLODs);
    std::size_t listed = entries.size();
    if (listed > kIndexListSpan) {
        char note[160];
        std::snprintf(note,
                      sizeof(note),
                      "%s: %u record(s) beyond RDF's count range; dropped from the LOD lists",
                      kind,
                      static_cast<unsigned>(listed - kIndexListSpan));
        addNote(report, Report::Code::RecordsBeyondRDFRange, note);
        listed = kIndexListSpan;
    }
    for (std::size_t i = 0; i < listed; ++i) {
        const pma::Vector<n2io::UnitId>* overridden = nullptr;
        if (lodSets != nullptr) {
            const auto it = lodSets->find(entries[i].pid);
            if (it != lodSets->end()) {
                overridden = &it->second;
            }
        }
        if (overridden == nullptr) {
            visitActiveLODs(fragment, table, entries[i].chunk, numLODs, [&perLod, i](n2io::UnitId L) {
                perLod[L].push_back(static_cast<std::uint16_t>(i));
                return true;
            });
            continue;
        }
        for (std::size_t k = 0; k < overridden->size(); ++k) {
            const auto lod = (*overridden)[k];
            if (lod < numLODs) {
                perLod[lod].push_back(static_cast<std::uint16_t>(i));
            } else {
                char note[160];
                std::snprintf(note,
                              sizeof(note),
                              "%s %u: active at LOD %u, beyond the %u LOD(s) exported; dropped from the LOD lists",
                              kind,
                              static_cast<unsigned>(i),
                              static_cast<unsigned>(lod),
                              static_cast<unsigned>(numLODs));
                addNote(report, Report::Code::ActivationBeyondExportedLODs, note);
            }
        }
    }
    for (std::uint16_t L = 0; L < numLODs; ++L) {
        setter(L, perLod[L].data(), static_cast<std::uint16_t>(perLod[L].size()));
    }
}

template<class Setter>
inline void emitPerLod(const dna3::Fragment& fragment,
                       std::uint16_t numLODs,
                       const pma::Vector<LODDomainEntry>& entries,
                       const char* kind,
                       n2io::UnitType table,
                       Setter setter,
                       Report& report) {
    emitPerLod(fragment, numLODs, entries, kind, table, setter, nullptr, report);
}

// The pairs two parallel lists of an RDF record both state, by position:
// as many as the shorter holds. It reads the lists whose pair is a datum
// of its own - a Sum's expression and multiplier, a PSD net's input and
// value, a mix region's joint and weight: the pairs are kept, the rest
// reported.
std::size_t pairsBothListsState(std::size_t length, std::size_t parallelLength);

// The same, under `report`: ONE entry of `code` naming the record when the
// two lengths differ.
std::size_t pairsBothListsState(const char* record,
                                std::uint16_t index,
                                const char* list,
                                std::size_t length,
                                const char* parallel,
                                std::size_t parallelLength,
                                Report::Code code,
                                Report& report);

// Descriptor layer; `numLODs` is the RDF's declared count, which its LOD
// layer states rather than its descriptor. False when the descriptor
// refuses a setter (reported; the first importer's declared LOD count is
// judged before anything is written) or a metadata append.
bool rdfDescriptorToDNA3(const rdf::DescriptorReader& reader, std::uint16_t numLODs, dna3::Fragment& fragment, bool merge);

// Populate JointIdTableUnit + JointVisualMetadataUnit from RDF. ownerLod(g)
// = highest LOD listing joint g (the chunk of no LOD, numLODs, if never listed);
// PIDs assigned in flat rdf-g order so pid.ordinal() == g. Pass 2 writes
// parents[]; pass 3 writes visual metadata parallel to slotMap.ids; pass 4
// records RDF's listing of a joint as its LOD set where it deviates from
// the joint's placement, as a merge does for each joint it pairs. False,
// reported, when the engine refuses a resize or that record.
bool rdfJointToDNA3(const rdf::RigDefinitionReader& reader, dna3::Fragment& fragment, const pma::PolyAllocator<char>& alloc);

// GUI + Raw controls are global in RDF; both populated in the chunk active
// at every LOD (rdfGlobalChunk). Each control flavour (Raw / PSD / ML / RBF) has its own IdTable unit.
// False, reported, when a merge pairs RDF's GUI-to-raw mapping onto a
// stored one that states other entries (none included).
bool rdfControlToDNA3(const rdf::RigDefinitionReader& reader,
                      dna3::Fragment& fragment,
                      Report& report,
                      const pma::PolyAllocator<char>& alloc);

// No-op on import: per-LOD activation lives on each domain's slot maps.
// The descriptor's declared numLODs tells the reverse direction how many
// LOD slot maps to walk.
void rdfLODToDNA3(const rdf::LODReader& /*reader*/, dna3::Fragment& /*fragment*/);

// Populate `MeshIdTableUnit` (name + exportedFlag) at each mesh's ownerLod:
// the LOD listing it (one at most: meshListingGate has passed), the chunk of
// no LOD for a mesh listed nowhere - but a mesh listed nowhere that a skin
// transfer reads (its target or source mesh) is stored with the mesh that
// transfer deforms, the one LOD the transfer is active at, RDF's empty
// listing kept as its LOD set. A mesh sits in one unit, so one read by
// transfers of meshes at several LODs follows the first of them in RDF's
// order.
// False, reported, when a merge finds a stored mesh of an RDF mesh's name
// stating another topology or LOD listing, none for a mesh RDF exports to
// the rig, or a stored mesh exported to the rig that no RDF mesh names.
// A paired mesh's cap storedInfluenceCap raises is reported in `report`.
bool rdfMeshToDNA3(const rdf::RigDefinitionReader& reader,
                   dna3::Fragment& fragment,
                   Report& report,
                   const pma::PolyAllocator<char>& alloc);

// Region - RDF's named joint partitions: one untyped part per region (no
// LOD axis; RDF has no per-LOD region activation), the parts recorded in
// RDF order as the format-order unit's RDF objects::RDFRegion entry.
bool rdfRegionToDNA3(const rdf::RigDefinitionReader& reader, dna3::Fragment& fragment, const pma::PolyAllocator<char>& alloc);

// SplitJoints - flat (multiplier, rotation) dedup table referenced by
// Split-typed expression functions. RDF's joint-group index g names the
// g-th part of the recorded RDF joint-group entry, which lists the split
// joint (an index past it or at a null slot leaves the split joint
// unlisted). SplitJointIdTableUnit is a singleton (no LOD axis).
bool rdfSplitJointsToDNA3(const rdf::RigDefinitionReader& reader,
                          dna3::Fragment& fragment,
                          const pma::PolyAllocator<char>& alloc);

// SplitMap - named per-mesh vertex-weight masks. One RDF SplitMap -> one
// SplitMapIdTableUnit entry + one SplitMapMaskUnit entry (splitMapId, meshId,
// weights[]); a mesh the rig does not store places its mask at chunk 0.
bool rdfSplitMapToDNA3(const rdf::RigDefinitionReader& reader, dna3::Fragment& fragment, const pma::PolyAllocator<char>& alloc);

// JointGroup - RDF's named joint groups (distinct from DNA's DeltaGroups):
// one untyped part per group, the parts recorded in RDF order as the
// format-order unit's RDF objects::RDFJointGroup entry.
bool rdfJointGroupToDNA3(const rdf::RigDefinitionReader& reader, dna3::Fragment& fragment, const pma::PolyAllocator<char>& alloc);

// RDF spells an expression of several phases as one record (the main: name,
// type, numPhases, the function row every phase computes by) followed by
// one Main-typed record per phase, named `<main>_ph<k+1>`, whose Phase row
// names (main, k) and which carries the phase's exported flag, driving
// control, animated maps and regions; a Phase-typed record is such a phase
// record when its row names an in-range record of another function type,
// and a record with no phase record carries its phase 0. Expression
// identity (name + type) is assigned in the order of the records that are
// not phase records, then one ExpressionPhase object per phase,
// expression-major, listed in `expressions().expressionPhaseIds()[g]` by phase number
// (rank, when the numbers are out of sequence): exported name (the
// record's name), exported flag, driving control (resolved through the flat
// control list) and the function row the expression's record holds, one
// per phase with its operands resolved to phase PIDs for that phase - a
// main operand holding one phase at it, any other main operand at the
// phase's own number, a phase record at its phase. An expression holds the
// phases its records spell and, past them, each phase up to its declared
// numPhases that a phase of another expression reads at its own number;
// such a phase has no record: named `<main>_ph<k+1>`, not exported, driven
// by no control, listing no region or animated map, deforming what the
// main lists. A reference to a main names its first phase; a record
// declaring numPhases 0 is its one phase, as a record is. Under `report`: a
// nonzero declared numPhases other than the phases held (the held ones are
// stored), an operand main holding no phase at the number read (the input
// is stored null), a main of several phases whose own record
// is exported, driven or lists animated maps (the phase records carry the
// phases'; its regions are what the export derives), phase numbers out of
// sequence, and a Sum function whose expressions and multipliers differ in
// length (the pairs both lists state are stored, by position).
bool rdfExpressionToDNA3(const rdf::RigDefinitionReader& reader,
                         dna3::Fragment& fragment,
                         Report& report,
                         const pma::PolyAllocator<char>& alloc);

// Per-phase affected regions: RDF's region index g names the g-th part of
// the recorded RDF region entry, which lists the phase - once, in phase
// order, a region the record repeats or an index past the entry recorded
// in `report` - as rdfSplitJointsToDNA3 lists split joints on joint groups.
// Runs after rdfExpressionToDNA3 and after regions exist.
bool rdfExpressionRegionsToDNA3(const rdf::RigDefinitionReader& reader,
                                dna3::Fragment& fragment,
                                Report& report,
                                const pma::PolyAllocator<char>& alloc);

// ExpressionPhaseMeshDeformation - one (phase, mesh, deformationType) entry
// per mesh the record the phase is read from lists, in the chunk of the
// mesh, by the kinds the record's listings of it state together (no type
// where it states none), and one with the null id per listing of a mesh
// the rig does not carry. The export lists a phase's held meshes in RDF's
// mesh order, so an unresolved listing, a mesh listed more than once, a
// list not in that order and mesh and type lists of unequal length are
// recorded under `report`. The own record of an expression with phase
// records is not stored, and the export writes what foldMeshDeformations
// gives of its phases on each of its records: an own record or a phase
// record listing anything else is recorded under `report`.
bool rdfExpressionMeshDeformationToDNA3(const rdf::RigDefinitionReader& reader,
                                        dna3::Fragment& fragment,
                                        Report& report,
                                        const pma::PolyAllocator<char>& alloc);

// PSDDefinition - static PSD topology (layer + complex/target/
// corrective phase triplet); a rig-global singleton table.
bool rdfPSDDefinitionToDNA3(const rdf::RigDefinitionReader& reader,
                            dna3::Fragment& fragment,
                            const pma::PolyAllocator<char>& alloc);

// PSD nets - each RDF net is the net of the PSD control driving its output
// corrective (RDF's PSD-typed control; one is authored per net when the
// corrective has none): the control's `inputControlIds` take the input
// phases' driving controls, its `multipliers` RDF's values, and the
// control is placed at the highest LOD of RDF's per-LOD net listing, for
// the control pass to hold or raise (a control RDF lists nowhere keeps its
// placement and row, the empty
// listing recorded as its RDF LOD set where the row lists any),
// and RDF's net order and net names are recorded as the RDF
// objects::PSDNet entry. Under `report`: an output phase a non-PSD control
// drives yields it to the authored control, an input phase with no
// driving control is stored null, a net stating more inputs than values
// or more values than inputs keeps the leading pairs, a net whose output
// names no phase is dropped, and a net naming a PSD definition other than
// the one its control's output derives (dna3algo::psdDefinitions) is
// recorded, the export writing the derived one. False, reported, when two
// nets compute one control, or a merge finds a net computing a control
// the stored rig does not hold or states no net for, the stored control
// stating other inputs or multipliers, a stored control carrying inputs
// no RDF net computes, or placeRDFListedPSDControls refusing the listings.
bool rdfPSDNetToDNA3(const rdf::RigDefinitionReader& reader,
                     dna3::Fragment& fragment,
                     Report& report,
                     const pma::PolyAllocator<char>& alloc);

// Twist / Swing: joint index lists stored as joint PIDs, each setup placed by
// its output joints' chunks. RDF carries no twist axis (stored Invalid) and
// no form; a twist's form is derived from swing sharing over input joint
// lists, a swing's is CounterRotation. False, reported, when authoring a
// setup refuses.
bool rdfTwistToDNA3(const rdf::RigDefinitionReader& reader,
                    dna3::Fragment& fragment,
                    Report& report,
                    const pma::PolyAllocator<char>& alloc);

bool rdfSwingToDNA3(const rdf::RigDefinitionReader& reader,
                    dna3::Fragment& fragment,
                    Report& report,
                    const pma::PolyAllocator<char>& alloc);

// RBFPose. Input raw controls + output expressions (stored as the control
// driving the phase the expression index names), in the chunk active at every LOD. RDF
// carries no per-pose scale or output weight. An input past the raw
// controls or an output naming a phase with no driving control, or one
// driven by no RBF control, is dropped under `report`. `poses` receives the id assigned to each pose, at the
// pose's index.
bool rdfRBFPoseToDNA3(const rdf::RigDefinitionReader& reader,
                      dna3::Fragment& fragment,
                      PidVec& poses,
                      Report& report,
                      const pma::PolyAllocator<char>& alloc);

// RBFSolver. Enums + joint inputs + output pose refs, in the chunk active at
// every LOD. RDF carries none of the DNA-only hyperparameters or driver values:
// the driver rows its input categories imply are authored with zero deltas.
// `poses` is the id of each RDF pose, at the pose's index; `solvers`
// receives the id assigned to each solver, at the solver's index.
bool rdfRBFSolverToDNA3(const rdf::RigDefinitionReader& reader,
                        dna3::Fragment& fragment,
                        const PidVec& poses,
                        PidVec& solvers,
                        const pma::PolyAllocator<char>& alloc);

dna3::ShaderType shaderTypeFromRDF(rdf::ShaderType t);
rdf::ShaderType shaderTypeToRDF(dna3::ShaderType t);

// Snapshot a singleton IdTable's PIDs in ordinal order (== rdf global index,
// since assigned in flat order).
template<class ViewFn>
inline PidVec gatherSingletonPids(ViewFn&& viewFn, const pma::PolyAllocator<char>& alloc) {
    auto out = impl::makeVec<n2io::PersistentId>(alloc);
    const auto ids = viewFn().ids();
    out.assign(ids.begin(), ids.end());
    return out;
}

// TextureMapType - names only (singleton).
bool rdfTextureMapTypeToDNA3(const rdf::RigDefinitionReader& reader, dna3::Fragment& fragment);

// TextureMap - name + textureMapType ref + isBase flag.
bool rdfTextureMapToDNA3(const rdf::RigDefinitionReader& reader, dna3::Fragment& fragment, const pma::PolyAllocator<char>& alloc);

// TextureMask - names only (singleton).
bool rdfTextureMaskToDNA3(const rdf::RigDefinitionReader& reader, dna3::Fragment& fragment);

// Shader. RDF pools parameters / inputs globally with per-shader indices;
// DNA3 nests them inline per shader. Reverse rebuilds the pool.
bool rdfShaderToDNA3(const rdf::RigDefinitionReader& reader, dna3::Fragment& fragment, const pma::PolyAllocator<char>& alloc);

// Animated maps from RDF's records. A record (texture map, masks) a phase
// activates is, per mask, the channel (texture map, mask): the stored
// channel of that binding (a DNA-first merge's channels are bound by their
// names first), else one authored at the lowest LOD whose listing names
// every channel the records spell, named "<texture map>.<mask>"; and the
// rows from the phase's driving control to it - the stored rows of that
// (control, channel), one per interval of its band, else one with the
// identity band (from 0, to 1, slope 1, cut 0). The activations are expression-major in RDF's
// phase and list order; the stored rows take mergeAnimatedMapRowOrder's
// order. RDF's view of a paired channel's LODs is its RDF LOD set
// where it differs from the stored row. Runs after the controls, the phases and the
// texture tables exist. Each kind of drop is one Loss entry.
bool rdfAnimatedMapToDNA3(const rdf::RigDefinitionReader& reader,
                          dna3::Fragment& fragment,
                          Report& report,
                          const pma::PolyAllocator<char>& alloc);

// Mesh -> Shader assignment: one `MeshShaderAssignmentUnit` entry per rdf
// mesh, in the mesh's chunk.
bool rdfMeshShaderToDNA3(const rdf::RigDefinitionReader& reader, dna3::Fragment& fragment, const pma::PolyAllocator<char>& alloc);

// SymmetrySide: the no-pair states (RDF NoSymmetry / Unspecified, DNA3
// NoSymmetry / Invalid) map to NoSymmetry.
dna3::SymmetrySide symmetrySideFromRDF(rdf::SymmetrySide s);
rdf::SymmetrySide symmetrySideToRDF(dna3::SymmetrySide s);

// Mesh symmetry - per-mesh vertex pairings + side flags. One
// `MeshSymmetryUnit` entry per rdf symmetry mesh, in the mesh's chunk, the
// record order kept as the RDF objects::RDFSymmetryMesh entry.
bool rdfMeshSymmetryToDNA3(const rdf::RigDefinitionReader& reader,
                           dna3::Fragment& fragment,
                           const pma::PolyAllocator<char>& alloc);

// Joint symmetry: RDF's flat global mirror table + per-joint side, split
// across per-LOD `JointSymmetryUnit` columns parallel to each LOD's joints,
// mirror index resolved to the mirror joint's PID.
bool rdfJointSymmetryToDNA3(const rdf::RigDefinitionReader& reader,
                            dna3::Fragment& fragment,
                            const pma::PolyAllocator<char>& alloc);

// SkinTransfer - per-transfer mesh routing + per-mapping
// (targetJoint, sourceJoints[]), each transfer in the chunk of the mesh it
// deforms, the record order kept as the RDF objects::RDFSkinTransfer entry.
bool rdfSkinTransferToDNA3(const rdf::RigDefinitionReader& reader,
                           dna3::Fragment& fragment,
                           const pma::PolyAllocator<char>& alloc);

// MixRegion - named regions with joint membership + weights
// + split-map refs at LOD 0. A joint or split map the rig does not carry
// is dropped under `report`, a joint with its weight; the joints and the
// joint weights stored are the pairs both lists state.
bool rdfMixRegionToDNA3(const rdf::RigDefinitionReader& reader,
                        dna3::Fragment& fragment,
                        Report& report,
                        const pma::PolyAllocator<char>& alloc);

void dna3DescriptorToRDF(const dna3::Fragment& fragment, rdf::DescriptorWriter& writer, const pma::PolyAllocator<char>& alloc);

// States RDF's joint order slot by slot: a joint under its name, radius,
// color and parent's slot, a slot of no joint under its recorded name
// beneath the lowest root. False, nothing written, where the order fails
// indexListSpanGate.
bool dna3JointToRDF(const dna3::Fragment& fragment, rdf::JointWriter& writer, const pma::PolyAllocator<char>& alloc);

bool dna3ControlToRDF(const dna3::Fragment& fragment,
                      rdf::ControlWriter& writer,
                      Report& report,
                      const pma::PolyAllocator<char>& alloc);

// Emit per-LOD activation index lists from the objects' placement (ordinal
// walk recovers the RDF-global flat index); the animated map listing is
// dna3AnimatedMapToRDF's.
bool dna3LODToRDF(const dna3::Fragment& fragment, rdf::LODWriter& writer, Report& report, const pma::PolyAllocator<char>& alloc);

// RDF's per-LOD listing of the fragment's blend shape channels, the one
// dna3LODToRDF writes: the import reads no RDF listing of them, so the
// channels are active at their placement's LODs under the companion DNA's listing
// where it recorded one; ordinal-ranked (the RDF channel order).
pma::Vector<pma::Vector<std::uint16_t>> rdfBlendShapeChannelListingOf(const dna3::Fragment& fragment,
                                                                      std::uint16_t numLODs,
                                                                      Report& report,
                                                                      const pma::PolyAllocator<char>& alloc);

// Mesh export: walk fragment.meshes(chunk) in ordinal order, emit name +
// exportedFlag + counts + face topology.
void dna3MeshToRDF(const dna3::Fragment& fragment,
                   rdf::MeshWriter& writer,
                   Report& report,
                   const pma::PolyAllocator<char>& alloc);

// An RDF kind the part forest carries: the kind whose RDF format-order
// entry lists its parts, and the name the conversion report calls it.
// `listed` is the object type a part of the kind lists beside its joints:
// the phases affecting a region, the split joints driving a joint group.
struct RDFPartKind {
    n2io::ObjectType kind;
    const char* name;
    n2io::ObjectType listed;
};

constexpr RDFPartKind kRegionKind{objects::RDFRegion, "region", dna3::objects::ExpressionPhase};
constexpr RDFPartKind kJointGroupKind{objects::RDFJointGroup, "joint group", dna3::objects::SplitJoint};

// What one RDF export holds of the part forest and the split joints, built
// once per export. RDF holds a region or joint group as a flat named joint
// list, so the parts RDF can hold are those the format-order unit's RDF
// region and joint-group entries list (a listed id naming no part of the
// table is skipped, a part both entries list is a region) that are a root,
// unpaired, unsided, without vocabulary, list members of Joint and of the
// kind's `listed` type only - an entry that is empty or holds the null id
// alone lists none - and tag no member roles; their slots in the
// entry's order are RDF's index space for the kind. A split joint is held
// when exactly one held joint group lists it, `splitJointGroupIndices` that
// group's RDF index per held entry. Each kind is capped at kIndexListSpan
// records. Everything else - a listed part failing a condition, a part
// neither entry lists whatever it holds, a split joint no held joint group
// or more than one lists, a split joint slot the id table or a value column
// holds no cell of, a record past the cap - is a Loss entry in `report`:
// RDF cannot hold it, and nothing is renumbered onto another record.
struct PartExport {
    pma::Vector<n2io::LengthType> regionSlots;
    pma::Vector<n2io::LengthType> jointGroupSlots;
    pma::Vector<n2io::LengthType> splitJointSlots;
    pma::Vector<std::uint16_t> splitJointGroupIndices;

    explicit PartExport(const pma::PolyAllocator<char>& alloc) :
        regionSlots{impl::makeVec<n2io::LengthType>(alloc)},
        jointGroupSlots{impl::makeVec<n2io::LengthType>(alloc)},
        splitJointSlots{impl::makeVec<n2io::LengthType>(alloc)},
        splitJointGroupIndices{impl::makeVec<std::uint16_t>(alloc)} {
    }
};
PartExport buildPartExport(const dna3::Fragment& fragment, Report& report, const pma::PolyAllocator<char>& alloc);

// Region / joint-group export of the parts `partExport` holds, each its own
// listing. A member naming no RDF joint, or past kIndexListSpan, is dropped
// and recorded per record.
void dna3RegionToRDF(const dna3::Fragment& fragment,
                     rdf::RegionWriter& writer,
                     const PartExport& partExport,
                     Report& report,
                     const pma::PolyAllocator<char>& alloc);

// Split-joint export of the entries `partExport` holds, in slot order.
void dna3SplitJointsToRDF(const dna3::Fragment& fragment, rdf::SplitJointsWriter& writer, const PartExport& partExport);

// Split maps export by identity slot; a slot past RDF's count range and a
// mask with an unresolvable mesh reference are dropped and recorded in `report`.
void dna3SplitMapToRDF(const dna3::Fragment& fragment,
                       rdf::SplitMapWriter& writer,
                       Report& report,
                       const pma::PolyAllocator<char>& alloc);

void dna3JointGroupToRDF(const dna3::Fragment& fragment,
                         rdf::JointGroupWriter& writer,
                         const PartExport& partExport,
                         Report& report,
                         const pma::PolyAllocator<char>& alloc);

// The expression record layout of one export: every consumer of a phase or
// driving-control reference resolves through the same instance to the RDF
// expression index naming the phase, so an unresolvable reference is
// recorded once per use and a shared driving control once per export.
struct PhaseExport;
PhaseExport buildPhaseExport(const dna3::Fragment& fragment, Report& report, const pma::PolyAllocator<char>& alloc);

// Walk expressions (ordinal order) and, per expression, its `expressionPhaseIds()` list
// (RDF phase number == list position). An expression of one phase is one
// record carrying the phase; one of several is a main (not exported, no
// control, numPhases, phase 0's function row - the row every phase
// computes by) followed by one Main-typed record per phase named
// `<main>_ph<k+1>`, its Phase row naming (main, k), carrying the phase's
// exported flag and driving control - or, where the RDF import reads the
// phases back from it alone, that one record carrying phase 0 and
// numPhases; one listing no phase is a record declaring numPhases 0 (read
// back as one phase). RDF's type-specific
// function tables are rebuilt by re-assigning per-type indices in record
// order (original indices not preserved; re-assigning is deterministic so
// RT->RT2 is stable); a reference to phase 0 names the main (a file naming
// the first phase record reads back as the main), to a later phase its
// record, or the main where it has none. A pure-DNA rig synthesises one-phase expressions from its
// RBF-pose control refs. Under `report`: a phase whose exported name is not
// its record's name (the record's is written), a later phase whose
// function row is not the one RDF derives from phase 0's (dropped), and a
// Split function's split-joint references naming no entry `partExport`
// holds (dropped, one entry per expression).
void dna3ExpressionToRDF(const dna3::Fragment& fragment,
                         rdf::RigDefinitionWriter& writer,
                         const PhaseExport& phaseExport,
                         const PartExport& partExport,
                         Report& report,
                         const pma::PolyAllocator<char>& alloc);

// AnimatedMap export: RDF's records derived from the rows - one record per
// (phase, texture map) a row drives, its masks in row order, the records
// in expression and phase order and first appearance within a phase, each
// phase's record list set on the record carrying the phase; the band is
// not RDF's. A row is attributed to the phase `phaseExport` resolves its
// control to. The per-LOD channel listing follows when a record was
// written (RDF's validator bounds it by the record count): the ranks of
// the channels active at each LOD, numbered by the DNA enumeration when
// recorded (RDF's listing indexes the companion DNA's channel table), else
// by the fragment's own order. Dropped, one Loss entry per kind: rows
// driving a channel without a texture binding RDF holds, rows whose
// control drives no exported phase, a (control, channel) pair's further
// interval rows and a recorded row's band other than the identity band
// (RDF holds no band), and a LOD listing a strict subset of a fragment's
// own channel order. False, no record written, when the rows
// take more records than RDF's 16-bit record index names. Runs after
// dna3LODToRDF and dna3ExpressionToRDF.
bool dna3AnimatedMapToRDF(const dna3::Fragment& fragment,
                          rdf::RigDefinitionWriter& writer,
                          const PhaseExport& phaseExport,
                          Report& report,
                          const pma::PolyAllocator<char>& alloc);

// Per-phase affected regions export, onto the record carrying the phase:
// the regions `partExport` holds that list the phase, ascending - a part's
// listing keeps no order per phase; the listings of the phase on a part
// RDF holds as no region are dropped and recorded in `report` as one entry
// per phase. The main of several phases lists every region a phase lists,
// in first-listing order, where phasedOwnRecordsRDFReadsRegionsOf holds for
// it, and none otherwise. Runs after dna3ExpressionToRDF (expressions +
// phases created).
void dna3ExpressionRegionsToRDF(const dna3::Fragment& fragment,
                                rdf::RigDefinitionWriter& writer,
                                const PhaseExport& phaseExport,
                                const PartExport& partExport,
                                Report& report,
                                const pma::PolyAllocator<char>& alloc);

// Emits RDF's parallel arrays onto every record of an expression - its own
// and its phase records - as what foldMeshDeformations gives of its
// phases' entries, each phase's in RDF's mesh order, the entries of one
// mesh in chunk and stored order; a phase listing anything else is
// recorded in `report`, and an entry naming no mesh RDF holds or no phase
// an expression lists is left out. Runs after dna3ExpressionToRDF so the
// expression slots are live.
void dna3ExpressionMeshDeformationToRDF(const dna3::Fragment& fragment,
                                        rdf::RigDefinitionWriter& writer,
                                        const PhaseExport& phaseExport,
                                        Report& report,
                                        const pma::PolyAllocator<char>& alloc);

void dna3PSDDefinitionToRDF(const dna3::Fragment& fragment,
                            std::uint16_t /*numLODs*/,
                            rdf::RigDefinitionWriter& writer,
                            const PhaseExport& phaseExport,
                            const pma::PolyAllocator<char>& alloc);

// One RDF net per PSD control of the RDF net order, named as RDF spelt
// it where the order records names and after its control otherwise, its
// definition the one the control's output derives
// (dna3algo::psdDefinitions); a control deriving none is recorded in
// `report`. RDF reads a definition per net and
// has no index meaning none, yet a definition is judged by the Sum,
// NoOperation and Subtract expressions it names and by its name being part
// of the net's - data a legacy rig never held - so a fragment without
// definitions cannot declare one: its nets are written with index 0 and
// the gap is one entry in `report`.
void dna3PSDNetToRDF(const dna3::Fragment& fragment,
                     rdf::RigDefinitionWriter& writer,
                     const PhaseExport& phaseExport,
                     Report& report,
                     const pma::PolyAllocator<char>& alloc);

// Emit RDF joint index lists from the joint-PID columns, the pieces of a
// split setup re-joined. An axis or weights a setup carries, a twist form
// other than the one RDF's consumer re-derives from swing sharing and a
// swing form other than CounterRotation have no RDF home: each is a Loss
// entry.
void dna3TwistToRDF(const dna3::Fragment& fragment,
                    rdf::RigDefinitionWriter& writer,
                    Report& report,
                    const pma::PolyAllocator<char>& alloc);

void dna3SwingToRDF(const dna3::Fragment& fragment,
                    rdf::RigDefinitionWriter& writer,
                    Report& report,
                    const pma::PolyAllocator<char>& alloc);

void dna3RBFPoseToRDF(const dna3::Fragment& fragment,
                      rdf::RigDefinitionWriter& writer,
                      const PhaseExport& phaseExport,
                      const pma::PolyAllocator<char>& alloc);

// Three kinds of Loss entry: one per fact RDF's solver record has no place
// for, over the solvers stating it; per solver, one counting its inputs
// whose joint RDF does not hold - inputs, not driver rows - and one
// counting its output poses RDF does not hold. A driver row that makes no
// input leaves unrecorded.
void dna3RBFSolverToRDF(const dna3::Fragment& fragment,
                        rdf::RigDefinitionWriter& writer,
                        Report& report,
                        const pma::PolyAllocator<char>& alloc);

// Build a PID -> index map for a singleton IdTable (index == slot order).
template<class ViewFn>
inline impl::PidIndexMap buildSingletonPidToIdx(ViewFn&& viewFn, const pma::PolyAllocator<char>& alloc) {
    auto out = impl::makeHashed<impl::PidIndexMap>(alloc);
    const auto ids = viewFn().ids();
    N2IO_IGNORE_USELESS_CAST_PUSH
    out.reserve(static_cast<std::size_t>(ids.length()));
    N2IO_IGNORE_USELESS_CAST_POP
    for (std::uint32_t i = 0; i < ids.length(); ++i)
        out.emplace(ids[i], i);
    return out;
}

void dna3TextureMapTypeToRDF(const dna3::Fragment& fragment,
                             rdf::RigDefinitionWriter& writer,
                             const pma::PolyAllocator<char>& alloc);

void dna3TextureMapToRDF(const dna3::Fragment& fragment,
                         rdf::RigDefinitionWriter& writer,
                         Report& report,
                         const pma::PolyAllocator<char>& alloc);

void dna3TextureMaskToRDF(const dna3::Fragment& fragment,
                          rdf::RigDefinitionWriter& writer,
                          const pma::PolyAllocator<char>& alloc);

// Rebuild RDF's global shader parameter / input pools from the inline
// per-shader arrays, deduping to reconstruct sharing. First-appearance order:
// deterministic (RT->RT2 stable) though original ordering isn't kept. RDF
// reads a shader per mesh and has no index meaning none: a fragment without
// shaders that exports meshes declares the one shader "shader0" of
// rdf::ShaderType::Unspecified with no inputs or parameters, which every such
// mesh then names, and records it in `report` once.
void dna3ShaderToRDF(const dna3::Fragment& fragment,
                     rdf::RigDefinitionWriter& writer,
                     Report& report,
                     const pma::PolyAllocator<char>& alloc);

void dna3MeshShaderToRDF(const dna3::Fragment& fragment,
                         rdf::RigDefinitionWriter& writer,
                         Report& report,
                         const pma::PolyAllocator<char>& alloc);

void dna3MeshSymmetryToRDF(const dna3::Fragment& fragment,
                           rdf::RigDefinitionWriter& writer,
                           Report& report,
                           const pma::PolyAllocator<char>& alloc);

// Rebuild RDF's flat global joint mirror table + sides from the per-LOD
// `JointSymmetryUnit` columns, numbered by the recorded RDF joint order.
// RDF reads a mapping and a side per joint, and a joint without symmetry is
// its own mirror with SymmetrySide::NoSymmetry - RDF's own value for none -
// so that entry is the default of every joint of that order.
void dna3JointSymmetryToRDF(const dna3::Fragment& fragment,
                            rdf::RigDefinitionWriter& writer,
                            Report& report,
                            const pma::PolyAllocator<char>& alloc);

void dna3SkinTransferToRDF(const dna3::Fragment& fragment,
                           rdf::RigDefinitionWriter& writer,
                           Report& report,
                           const pma::PolyAllocator<char>& alloc);

void dna3MixRegionToRDF(const dna3::Fragment& fragment,
                        rdf::RigDefinitionWriter& writer,
                        Report& report,
                        const pma::PolyAllocator<char>& alloc);

}  // namespace dna3tools
