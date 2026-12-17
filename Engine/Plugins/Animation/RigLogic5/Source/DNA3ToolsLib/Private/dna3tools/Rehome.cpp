// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "dna3tools/Rehome.h"
#include "dna3tools/ReportAccess.h"

#include "dna3tools/Activity.h"
#include "dna3tools/Containers.h"
#include "dna3tools/DNAConversion.h"
#include "dna3tools/FormatOrder.h"
#include "dna3tools/GUIToRaw.h"
#include "dna3tools/Ids.h"
#include "dna3tools/PSDInputs.h"

#include <dna3tools/Report.h>

#include <dna3algo/Objects.h>

#include <dna3/DNA.h>
#include <dna3/Fragment.h>
#include <dna3/Views.h>
#include <dna3/views/AnimatedMapMappings.h>
#include <dna3/views/BlendShapeChannels.h>
#include <dna3/views/DeltaBlockProxy.h>
#include <dna3/views/DeltaBlocks.h>
#include <dna3/views/DeltaGroups.h>
#include <dna3/views/DirectionConstraints.h>
#include <dna3/views/ExtensionControls.h>
#include <dna3/views/GUIControls.h>
#include <dna3/views/GUIToRawMappings.h>
#include <dna3/views/Joints.h>
#include <dna3/views/MLControlScatters.h>
#include <dna3/views/MLControls.h>
#include <dna3/views/MLGathers.h>
#include <dna3/views/PSDControls.h>
#include <dna3/views/RBFControls.h>
#include <dna3/views/RBFPoses.h>
#include <dna3/views/RBFSolvers.h>
#include <dna3/views/RawControls.h>
#include <dna3/views/TransformConstraints.h>

#include <arrayview/ArrayView.h>

#include <n2io/Buffer.h>
#include <n2io/Macros.h>
#include <n2io/PersistentId.h>
#include <n2io/Schema.h>
#include <n2io/TypeDefs.h>
#include <n2io/Unit.h>

N2IO_IGNORE_STDLIB_WARNINGS_PUSH
#include <algorithm>
#include <cassert>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <string>
#include <unordered_map>
#include <vector>
N2IO_IGNORE_STDLIB_WARNINGS_POP

namespace dna3tools {
namespace impl {

namespace {

using ActivityMap = pma::UnorderedMap<n2io::PersistentId, std::int32_t>;

using impl::isNull;

// Consumer-activity accumulator mirroring how computeControlOwnerLods
// advances an owner, over the last LOD each consumer's chunk states
// (ChunkLODs::ownerOf): regular (on-axis) consumers raise the owner LOD
// monotonically; consumers whose chunk states no LOD only LIFT
// otherwise-unreferenced controls to no LOD (real activity from any
// on-axis consumer wins, whichever order the passes meet them), exactly like
// the DNA walk's unlisted-solver lift. A lifted control holds kLifted until
// an on-axis consumer names it.
struct Activity {
    enum : std::int32_t {
        kLifted = -1
    };

    // A raw control the mapping raised, with the LOD its consumers gave it.
    struct Raised {
        n2io::PersistentId control;
        std::int32_t from;
    };

    ActivityMap active;
    // The axis: a LOD at or past it is no LOD.
    std::uint16_t numLODs;
    pma::Vector<Raised> raised;

    explicit Activity(const pma::PolyAllocator<char>& alloc) :
        active{impl::makeHashed<ActivityMap>(alloc)},
        numLODs{0},
        raised{alloc} {
    }

    // True when the entry was inserted or raised, the fixpoint's change
    // signal.
    bool advance(n2io::PersistentId id, std::uint16_t lod) {
        if (isNull(id)) {
            return false;
        }
        if (lod >= numLODs) {
            const std::int32_t lifted = kLifted;
            return active.emplace(id, lifted).second;
        }
        const std::int32_t lowest = 0;
        const auto entry = active.emplace(id, lowest);
        auto& slot = entry.first->second;
        // A fresh entry starts at 0, below every on-axis LOD, so a plain
        // max works once a lifted entry gives way to its first on-axis
        // consumer.
        if (slot == kLifted || static_cast<std::int32_t>(lod) > slot) {
            slot = static_cast<std::int32_t>(lod);
            return true;
        }
        return entry.second;
    }

    // A control none of the modelled consumers names takes LOD 0, the DNA
    // walk's rule: the pass cannot tell such a control from one a consumer
    // it does not model reads (an RDF expression input), and those are read
    // at every LOD. Only a consumer whose chunk states no LOD lifts, to the
    // axis.
    std::uint16_t ownerOf(n2io::PersistentId id) const {
        const auto it = active.find(id);
        if (it == active.end()) {
            return static_cast<std::uint16_t>(0u);
        }
        return it->second == kLifted ? numLODs : static_cast<std::uint16_t>(it->second);
    }
};

impl::String bufferString(n2io::Buffer<const char> buf, const pma::PolyAllocator<char>& alloc) {
    N2IO_IGNORE_USELESS_CAST_PUSH
    return impl::makeString(buf.data(), static_cast<std::size_t>(buf.length()), alloc);
    N2IO_IGNORE_USELESS_CAST_POP
}

using PidSet = pma::UnorderedSet<n2io::PersistentId>;

// Every control the rows of one table name is live at `lod`, bar the
// controls of `stated`.
template<class TRows>
void advanceRows(Activity& activity, const TRows& rows, std::uint16_t lod, const PidSet& stated) {
    for (n2io::LengthType i = 0; i < rows.length(); ++i) {
        const auto row = rows[i];
        for (n2io::LengthType k = 0; k < row.length(); ++k) {
            if (stated.count(row[k]) == 0u) {
                activity.advance(row[k], lod);
            }
        }
    }
}

// Fragment-side twin of computeControlOwnerLods: every
// consumer table the imported data carries seeds the activity the DNA
// reader walk derives; joining a GUI control and the raw controls it
// drives at one chunk is this walk's alone. A GUI-to-raw entry naming a
// control of `unnumbered` (unnumberedObjects) is no entry of the
// importer's file and joins nothing.
Activity deriveControlActivity(const dna3::Fragment& cfrag,
                               std::uint16_t numLODs,
                               const pma::UnorderedMap<n2io::PersistentId, std::uint16_t>& listed,
                               bool held,
                               const PidIndexMap& unnumbered,
                               const pma::PolyAllocator<char>& alloc) {
    const std::uint32_t chunks = chunkSpanOf(cfrag);
    Activity activity{alloc};
    // A consumer stored in a chunk stating no LOD lifts, never raises.
    activity.numLODs = numLODs;

    // The controls whose placement states the LODs they exist at: a held
    // PSD control, and a scatter output which its own chunk and the
    // delta blocks, mappings, gathers and solvers reading it leave below
    // the LOD of an on-axis scatter naming it (`cutOff` holds the
    // coarsest such LOD) - the row prefix cuts it off there. A constraint
    // or a PSD control reading a stated control past those LODs is a data
    // error (dna3algo::validate's InactiveReferenceAtLOD), raising nothing.
    auto stated = impl::makeHashed<PidSet>(alloc);
    if (held) {
        for (auto it = listed.begin(); it != listed.end(); ++it) {
            stated.insert(it->first);
        }
    }
    auto cutOff = impl::makeHashed<pma::UnorderedMap<n2io::PersistentId, std::uint16_t>>(alloc);

    // Delta blocks: a block's columns are live at the block's LOD when it
    // has rows; the coarsest on-axis LOD among them is the control's, a
    // block in a chunk of no LOD alone lifts.
    {
        const auto groupIds = cfrag.deltaGroups().ids();
        const ChunkLODs blockChunks{cfrag, dna3::units::deltaBlock, alloc};
        for (std::uint32_t chunkAt = 0; chunkAt < chunks; ++chunkAt) {
            const auto L = blockChunks.ownerOf(chunkAt);
            const auto blocks = cfrag.deltaBlocks(chunkAt).blocks();
            for (n2io::LengthType b = 0; b < blocks.length(); ++b) {
                const auto slot = groupIds.slot(blocks[b].deltaGroupId());
                if (slot == n2io::kInvalidSlot || blocks[b].jointIds().length() == 0u) {
                    continue;
                }
                const auto columns = blocks[b].controlIds();
                for (n2io::LengthType c = 0; c < columns.length(); ++c) {
                    activity.advance(columns[c], L);
                }
            }
        }
    }

    // A channel's driver and an animated-map row's input control are live
    // at the LOD of the chunk holding the channel and the row.
    {
        const ChunkLODs channelChunks{cfrag, dna3::units::blendShapeChannelIdTable, alloc};
        const ChunkLODs mapChunks{cfrag, dna3::units::animatedMapMapping, alloc};
        for (std::uint32_t chunkAt = 0; chunkAt < chunks; ++chunkAt) {
            const auto drivers = cfrag.blendShapeChannels(chunkAt).controlIds();
            for (n2io::LengthType i = 0; i < drivers.length(); ++i) {
                activity.advance(drivers[i], channelChunks.ownerOf(chunkAt));
            }
            const auto am = cfrag.animatedMapMappings(chunkAt).mappings();
            for (n2io::LengthType i = 0; i < am.length(); ++i) {
                activity.advance(am[i].controlId, mapChunks.ownerOf(chunkAt));
            }
        }
    }

    // The LOD of the chunk each control sits in before the pass moves any.
    auto currentLOD = impl::makeHashed<pma::UnorderedMap<n2io::PersistentId, std::uint16_t>>(alloc);
    {
        const ChunkLODs rawChunks{cfrag, dna3::units::rawControlIdTable, alloc};
        const ChunkLODs psdChunks{cfrag, dna3::units::psdControlIdTable, alloc};
        const ChunkLODs mlChunks{cfrag, dna3::units::mlControlIdTable, alloc};
        const ChunkLODs rbfChunks{cfrag, dna3::units::rbfControlIdTable, alloc};
        const ChunkLODs extensionChunks{cfrag, dna3::units::extensionControlIdTable, alloc};
        for (std::uint32_t chunkAt = 0; chunkAt < chunks; ++chunkAt) {
            const auto rawIds = cfrag.rawControls(chunkAt).ids();
            const std::uint16_t rawLOD = rawChunks.ownerOf(chunkAt);
            for (n2io::LengthType i = 0; i < rawIds.length(); ++i) {
                currentLOD.emplace(rawIds[i], rawLOD);
            }
            const auto psdIds = cfrag.psdControls(chunkAt).ids();
            const std::uint16_t psdLOD = psdChunks.ownerOf(chunkAt);
            for (n2io::LengthType i = 0; i < psdIds.length(); ++i) {
                currentLOD.emplace(psdIds[i], psdLOD);
            }
            const auto mlIds = cfrag.mlControls(chunkAt).ids();
            const std::uint16_t mlLOD = mlChunks.ownerOf(chunkAt);
            for (n2io::LengthType i = 0; i < mlIds.length(); ++i) {
                currentLOD.emplace(mlIds[i], mlLOD);
            }
            const auto rbfIds = cfrag.rbfControls(chunkAt).ids();
            const std::uint16_t rbfLOD = rbfChunks.ownerOf(chunkAt);
            for (n2io::LengthType i = 0; i < rbfIds.length(); ++i) {
                currentLOD.emplace(rbfIds[i], rbfLOD);
            }
            const auto extensionIds = cfrag.extensionControls(chunkAt).ids();
            const std::uint16_t extensionLOD = extensionChunks.ownerOf(chunkAt);
            for (n2io::LengthType i = 0; i < extensionIds.length(); ++i) {
                currentLOD.emplace(extensionIds[i], extensionLOD);
            }
        }
    }

    // ML gather inputs: live at the op's LOD. Scatter outputs: live at the
    // op's LOD, capped at the LOD of the output's CURRENT chunk - an MLP
    // truncated to a row prefix at coarser LODs leaves its tail outputs
    // owned finer than the op, and for a scatter pairing no output that
    // placement is the only record of the truncation (the DNA export
    // re-derives the row counts from it).
    {
        const ChunkLODs gatherChunks{cfrag, dna3::units::mlGather, alloc};
        const ChunkLODs scatterChunks{cfrag, dna3::units::mlControlScatter, alloc};
        for (std::uint32_t chunkAt = 0; chunkAt < chunks; ++chunkAt) {
            const auto gathers = cfrag.mlGathers(chunkAt).gathers();
            for (n2io::LengthType i = 0; i < gathers.length(); ++i) {
                const auto row = gathers[i].inputControlIds();
                for (n2io::LengthType k = 0; k < row.length(); ++k) {
                    activity.advance(row[k], gatherChunks.ownerOf(chunkAt));
                }
            }
            const auto L = scatterChunks.ownerOf(chunkAt);
            const auto scatters = cfrag.mlControlScatters(chunkAt).controlScatters();
            for (n2io::LengthType i = 0; i < scatters.length(); ++i) {
                const auto row = scatters[i].outputMLControlIds();
                for (n2io::LengthType k = 0; k < row.length(); ++k) {
                    const auto cur = currentLOD.find(row[k]);
                    const bool cut = cur != currentLOD.end() && cur->second < L;
                    if (cut && L < activity.numLODs) {
                        auto& coarsest = cutOff.emplace(row[k], L).first->second;
                        coarsest = coarsest < L ? L : coarsest;
                    }
                    activity.advance(row[k], cut ? cur->second : L);
                }
            }
        }
    }

    // RBF: pose input/output controls are live at the LOD of each owning
    // solver's chunk; the solver's raw rotation drivers resolve by joint name, the
    // same remap the DNA exporter uses (rebuildJointRotationControlIndices).
    {
        struct PoseControls {
            pma::Vector<n2io::PersistentId> inputs;
            pma::Vector<n2io::PersistentId> outputs;

            explicit PoseControls(const pma::PolyAllocator<char>& a) :
                inputs{a},
                outputs{a} {
            }
        };
        auto poseControls = impl::makeHashed<pma::UnorderedMap<n2io::PersistentId, PoseControls>>(alloc);
        for (std::uint32_t chunkAt = 0; chunkAt < chunks; ++chunkAt) {
            const auto L = static_cast<std::uint16_t>(chunkAt);
            const auto poses = cfrag.rbfPoses(L);
            const auto ids = poses.ids();
            const auto ins = poses.inputControlIds();
            const auto outs = poses.outputRBFControlIds();
            for (n2io::LengthType i = 0; i < ids.length(); ++i) {
                PoseControls pc{alloc};
                if (i < ins.length()) {
                    const auto row = ins[i];
                    for (n2io::LengthType k = 0; k < row.length(); ++k) {
                        pc.inputs.push_back(row[k]);
                    }
                }
                if (i < outs.length()) {
                    const auto row = outs[i];
                    for (n2io::LengthType k = 0; k < row.length(); ++k) {
                        pc.outputs.push_back(row[k]);
                    }
                }
                poseControls.emplace(ids[i], pc);
            }
        }

        auto rawByName = impl::makeHashed<impl::Map<impl::String, n2io::PersistentId, impl::StringHash>>(alloc);
        for (std::uint32_t chunkAt = 0; chunkAt < chunks; ++chunkAt) {
            const auto L = static_cast<std::uint16_t>(chunkAt);
            const auto raws = cfrag.rawControls(L);
            const auto ids = raws.ids();
            const auto names = raws.names();
            for (n2io::LengthType i = 0; i < ids.length() && i < names.length(); ++i) {
                const auto name = bufferString(names[i], alloc);
                rawByName.emplace(name, ids[i]);
            }
        }
        auto jointName = impl::makeHashed<pma::UnorderedMap<n2io::PersistentId, impl::String>>(alloc);
        for (std::uint32_t chunkAt = 0; chunkAt < chunks; ++chunkAt) {
            const auto L = static_cast<std::uint16_t>(chunkAt);
            const auto joints = cfrag.joints(L);
            const auto ids = joints.ids();
            const auto names = joints.names();
            for (n2io::LengthType i = 0; i < ids.length() && i < names.length(); ++i) {
                const auto fresh = impl::makeString(alloc);
                const auto placed = jointName.emplace(ids[i], fresh);
                if (placed.second) {
                    placed.first->second = bufferString(names[i], alloc);
                }
            }
        }

        const ChunkLODs solverChunks{cfrag, dna3::units::rbfSolverIdTable, alloc};
        for (std::uint32_t chunkAt = 0; chunkAt < chunks; ++chunkAt) {
            const auto L = solverChunks.ownerOf(chunkAt);
            const auto solvers = cfrag.rbfSolvers(chunkAt);
            const auto ids = solvers.ids();
            const auto poseRefs = solvers.rbfPoseIds();
            const auto rowJoints = solvers.jointIds();
            const auto rowAttributes = solvers.attributes();
            for (n2io::LengthType s = 0; s < ids.length(); ++s) {
                if (s < poseRefs.length()) {
                    const auto row = poseRefs[s];
                    for (n2io::LengthType k = 0; k < row.length(); ++k) {
                        const auto pose = poseControls.find(row[k]);
                        if (pose == poseControls.end()) {
                            continue;
                        }
                        for (std::size_t c = 0; c < pose->second.inputs.size(); ++c) {
                            activity.advance(pose->second.inputs[c], L);
                        }
                        for (std::size_t c = 0; c < pose->second.outputs.size(); ++c) {
                            activity.advance(pose->second.outputs[c], L);
                        }
                    }
                }
                // The legacy export is dense per (joint, family): a driver row
                // pulls every control of its family the rig carries, in any
                // spelling - once per (joint, family), however many rows the
                // family has.
                if (s < rowJoints.length() && s < rowAttributes.length()) {
                    const auto joints = rowJoints[s];
                    const auto attributes = rowAttributes[s];
                    struct JointFamily {
                        n2io::PersistentId joint;
                        std::size_t family;
                    };
                    auto pulled = impl::makeVec<JointFamily>(alloc);
                    for (n2io::LengthType k = 0; k < joints.length() && k < attributes.length(); ++k) {
                        const auto jn = jointName.find(joints[k]);
                        if (jn == jointName.end() || jn->second.empty()) {
                            continue;
                        }
                        const char* suffixes[11] = {nullptr};
                        const std::size_t a = static_cast<std::uint8_t>(attributes[k]);
                        const std::size_t tx = static_cast<std::uint8_t>(dna3::JointAttribute::TranslationX);
                        const std::size_t ex = static_cast<std::uint8_t>(dna3::JointAttribute::EulerX);
                        const std::size_t qx = static_cast<std::uint8_t>(dna3::JointAttribute::QuaternionX);
                        const std::size_t sx = static_cast<std::uint8_t>(dna3::JointAttribute::ScaleX);
                        std::size_t family = 0;
                        if (a >= tx && a < tx + 3u) {
                            const auto translation = translationChannelSuffixes();
                            for (std::size_t c = 0; c < translation.size(); ++c) {
                                suffixes[c] = translation[c];
                            }
                            family = 1u;
                        } else if ((a >= ex && a < ex + 3u) || (a >= qx && a < qx + 4u)) {
                            const auto quat = rotationChannelSuffixesQuat();
                            const auto euler = rotationChannelSuffixesEuler();
                            const auto named = rotationChannelSuffixesEulerNamed();
                            for (std::size_t c = 0; c < quat.size(); ++c) {
                                suffixes[c] = quat[c];
                            }
                            for (std::size_t c = 0; c < euler.size(); ++c) {
                                suffixes[4u + c] = euler[c];
                            }
                            for (std::size_t c = 0; c < named.size(); ++c) {
                                suffixes[8u + c] = named[c];
                            }
                            family = 2u;
                        } else if (a >= sx && a < sx + 3u) {
                            const auto scale = scaleChannelSuffixes();
                            for (std::size_t c = 0; c < scale.size(); ++c) {
                                suffixes[c] = scale[c];
                            }
                            family = 3u;
                        }
                        bool seen = false;
                        for (const auto& entry : pulled) {
                            seen = seen || (entry.joint == joints[k] && entry.family == family);
                        }
                        if (seen) {
                            continue;
                        }
                        pulled.push_back(JointFamily{joints[k], family});
                        for (const auto* suf : suffixes) {
                            if (suf == nullptr) {
                                continue;
                            }
                            const auto it = rawByName.find(jn->second + suf);
                            if (it != rawByName.end()) {
                                activity.advance(it->second, L);
                            }
                        }
                    }
                }
            }
        }
    }

    for (auto it = cutOff.begin(); it != cutOff.end(); ++it) {
        const auto read = activity.active.find(it->first);
        if (read == activity.active.end() || read->second < static_cast<std::int32_t>(it->second)) {
            stated.insert(it->first);
        }
    }

    // Constraints: a target's weight control is live at the constraint's
    // LOD. A constraint in a chunk of no LOD is active at no LOD and places
    // nothing: a lift would take a control an unmodelled consumer reads off
    // the axis.
    {
        const ChunkLODs transformChunks{cfrag, dna3::units::transformConstraintIdTable, alloc};
        const ChunkLODs directionChunks{cfrag, dna3::units::directionConstraintIdTable, alloc};
        for (std::uint32_t chunkAt = 0; chunkAt < chunks; ++chunkAt) {
            const auto transformLOD = transformChunks.ownerOf(chunkAt);
            if (transformLOD < numLODs) {
                advanceRows(activity, cfrag.transformConstraints(chunkAt).targetWeightControlIds(), transformLOD, stated);
            }
            const auto directionLOD = directionChunks.ownerOf(chunkAt);
            if (directionLOD < numLODs) {
                advanceRows(activity, cfrag.directionConstraints(chunkAt).targetWeightControlIds(), directionLOD, stated);
            }
        }
    }

    // A PSD control RDF lists is active through the LOD RDF lists it at,
    // whatever its consumers say; held, no further than that LOD and the
    // LOD of the chunk it sits in: a consumer reading it past both raises
    // nothing the control's net reads.
    for (auto it = listed.begin(); it != listed.end(); ++it) {
        activity.advance(it->first, it->second);
        if (!held) {
            continue;
        }
        const auto sits = currentLOD.find(it->first);
        const auto live = activity.active.find(it->first);
        if (sits == currentLOD.end() || live == activity.active.end()) {
            continue;
        }
        const auto bound = static_cast<std::int32_t>(sits->second < it->second ? it->second : sits->second);
        if (live->second > bound) {
            live->second = bound;
        }
    }

    // PSD transitivity: a PSD output on the axis - one no consumer names
    // sits at LOD 0 (ownerOf's rule) - pulls its input controls, bar the
    // stated ones, to at least its LOD, and a lifted one lifts those
    // nothing on the axis names; fixpoint covers PSD->PSD chains.
    {
        struct NetLink {
            n2io::PersistentId output;
            pma::Vector<n2io::PersistentId> inputs;

            explicit NetLink(const pma::PolyAllocator<char>& a) :
                output{},
                inputs{a} {
            }
        };
        auto links = impl::makeVec<NetLink>(alloc);
        for (std::uint32_t chunkAt = 0; chunkAt < chunks; ++chunkAt) {
            const auto L = static_cast<std::uint16_t>(chunkAt);
            const auto controls = cfrag.psdControls(L);
            const auto ids = controls.ids();
            for (n2io::LengthType i = 0; i < ids.length(); ++i) {
                const auto ins = psdInputControlsOf(controls, i);
                if (isNull(ids[i]) || ins.length() == 0u) {
                    continue;
                }
                NetLink link{alloc};
                link.output = ids[i];
                for (n2io::LengthType k = 0; k < ins.length(); ++k) {
                    link.inputs.push_back(ins[k]);
                }
                links.push_back(link);
            }
        }
        bool changed = true;
        while (changed) {
            changed = false;
            for (std::size_t n = 0; n < links.size(); ++n) {
                const std::uint16_t L = activity.ownerOf(links[n].output);
                for (std::size_t c = 0; c < links[n].inputs.size(); ++c) {
                    if (stated.count(links[n].inputs[c]) == 0u && activity.advance(links[n].inputs[c], L)) {
                        changed = true;
                    }
                }
            }
        }
    }

    // GUI owners derive from the raw controls each GUI control drives: the
    // max over its on-axis raws' activity; a lifted raw lifts the gui
    // control only when no raw of it is on the axis (the DNA walk computes
    // gui AFTER its lift to no LOD, so a gui control whose raws
    // are all lifted follows them there). Every mapping's entries are read.
    for (std::uint32_t chunkAt = 0; chunkAt < chunks; ++chunkAt) {
        const auto L = static_cast<std::uint16_t>(chunkAt);
        const auto entries = cfrag.guiToRawMappings(L).mappings();
        for (n2io::LengthType i = 0; i < entries.length(); ++i) {
            const dna3::GUIToRawMapping entry = entries[i];
            if (isNull(entry.guiControlId) || namesUnnumberedControl(entry, unnumbered)) {
                continue;
            }
            const auto raw = activity.active.find(entry.rawControlId);
            // A raw no modelled consumer names is on the axis at LOD 0
            // (ownerOf's rule), so it holds its gui control there.
            const std::int32_t rawLOD = raw == activity.active.end() ? 0 : raw->second;
            if (rawLOD == Activity::kLifted) {
                const std::int32_t lifted = Activity::kLifted;
                activity.active.emplace(entry.guiControlId, lifted);
                continue;
            }
            auto& slot = activity.active[entry.guiControlId];
            if (slot == Activity::kLifted || rawLOD > slot) {
                slot = rawLOD;
            }
        }
    }

    // The legacy formats state no LOD for a control and evaluate the
    // mapping at every LOD, so a raw control its consumers leave finer
    // than its GUI control is still written there: the controls the
    // entries join take the coarsest LOD any of them has. A stated raw
    // control joins none and stays where its placement states it.
    {
        N2IO_IGNORE_USELESS_CAST_PUSH
        auto nodeOf = impl::makeHashed<pma::UnorderedMap<n2io::PersistentId, std::uint32_t>>(alloc);
        pma::Vector<std::uint32_t> parent{alloc};
        // Per root, the coarsest LOD among its controls; kLifted is below
        // every on-axis LOD.
        pma::Vector<std::int32_t> coarsest{alloc};
        const auto rootOf = [&activity, &nodeOf, &parent, &coarsest](n2io::PersistentId control) {
            const std::uint32_t index = static_cast<std::uint32_t>(parent.size());
            const auto added = nodeOf.emplace(control, index);
            if (added.second) {
                parent.push_back(added.first->second);
                const std::int32_t lowest = 0;
                coarsest.push_back(activity.active.emplace(control, lowest).first->second);
            }
            std::uint32_t node = added.first->second;
            while (parent[node] != node) {
                parent[node] = parent[parent[node]];
                node = parent[node];
            }
            return node;
        };
        const auto joins = [&stated, &unnumbered](const dna3::GUIToRawMapping& entry) {
            return !isNull(entry.guiControlId) && !isNull(entry.rawControlId) && stated.count(entry.rawControlId) == 0u &&
                   !namesUnnumberedControl(entry, unnumbered);
        };
        for (std::uint32_t chunkAt = 0; chunkAt < chunks; ++chunkAt) {
            const auto L = static_cast<std::uint16_t>(chunkAt);
            const auto entries = cfrag.guiToRawMappings(L).mappings();
            for (n2io::LengthType i = 0; i < entries.length(); ++i) {
                const dna3::GUIToRawMapping entry = entries[i];
                if (!joins(entry)) {
                    continue;
                }
                const std::uint32_t gui = rootOf(entry.guiControlId);
                const std::uint32_t raw = rootOf(entry.rawControlId);
                if (gui != raw) {
                    parent[raw] = gui;
                    coarsest[gui] = coarsest[gui] > coarsest[raw] ? coarsest[gui] : coarsest[raw];
                }
            }
        }
        for (std::uint32_t chunkAt = 0; chunkAt < chunks; ++chunkAt) {
            const auto L = static_cast<std::uint16_t>(chunkAt);
            const auto entries = cfrag.guiToRawMappings(L).mappings();
            for (n2io::LengthType i = 0; i < entries.length(); ++i) {
                const dna3::GUIToRawMapping entry = entries[i];
                if (!joins(entry)) {
                    continue;
                }
                const std::int32_t lod = coarsest[rootOf(entry.guiControlId)];
                auto& raw = activity.active[entry.rawControlId];
                if (raw != lod) {
                    activity.raised.push_back(Activity::Raised{entry.rawControlId, raw});
                    raw = lod;
                }
                activity.active[entry.guiControlId] = lod;
            }
        }
        N2IO_IGNORE_USELESS_CAST_POP
    }

    return activity;
}

// Move every entry of one control table whose canonical owner chunk - the
// chunk `tableChunks` states LODs 0 to its owner LOD in - differs from its
// current chunk; an entry in `held` keeps its placement. Slots are walked
// descending so the source shifts don't invalidate pending slots;
// destinations append. Handles refetch per move (structural edits
// invalidate them).
template<class ViewFn, class ConstViewFn>
RehomeOutcome rehomeTable(const char* table,
                          std::uint32_t chunks,
                          const ChunkLODs& tableChunks,
                          const Activity& activity,
                          const pma::UnorderedMap<n2io::PersistentId, std::uint16_t>* held,
                          ViewFn view,
                          ConstViewFn constView) {
    RehomeOutcome outcome;
    for (std::uint32_t chunkAt = 0; chunkAt < chunks; ++chunkAt) {
        const auto chunk = static_cast<std::uint16_t>(chunkAt);
        const auto length = constView(chunk).ids().length();
        for (n2io::LengthType s = length; s-- > 0u;) {
            const auto pid = constView(chunk).ids()[s];
            if (isNull(pid) || (held != nullptr && held->count(pid) != 0u)) {
                continue;
            }
            const n2io::UnitId ownerChunk = tableChunks.ownerChunkOf(activity.ownerOf(pid));
            assert(ownerChunk != ChunkLODs::kNoChunk && "rehomeTable: the pass is gated on everyLODHasOwnerChunk");
            if (ownerChunk == chunk) {
                continue;
            }
            const auto owner = static_cast<std::uint16_t>(ownerChunk);
            if (!moveToLod(view, chunk, s, 1u, owner)) {
                std::fprintf(
                    stderr,
                    "REHOME %s: move refused for ordinal %u (chunk %u -> %u; src ids/names %u/%u, dst ids/names %u/%u)\n",
                    table,
                    pid.ordinal(),
                    chunk,
                    owner,
                    static_cast<unsigned>(constView(chunk).ids().length()),
                    static_cast<unsigned>(constView(chunk).names().length()),
                    static_cast<unsigned>(constView(owner).ids().length()),
                    static_cast<unsigned>(constView(owner).names().length()));
                ++outcome.refused;
                continue;
            }
            ++outcome.moved;
        }
    }
    return outcome;
}

// An entry naming a control of `unnumbered` (unnumberedObjects) stays where
// it is and is never apart.
void placeGUIToRawEntries(dna3::Fragment& fragment,
                          const PidIndexMap& unnumbered,
                          const pma::PolyAllocator<char>& alloc,
                          RehomeOutcome& outcome) {
    N2IO_IGNORE_USELESS_CAST_PUSH
    const dna3::Fragment& cfrag = fragment;
    // The moves may have created the chunk of no LOD.
    const std::uint32_t chunks = chunkSpanOf(cfrag);
    auto unitOf = impl::makeHashed<pma::UnorderedMap<n2io::PersistentId, std::uint16_t>>(alloc);
    for (std::uint32_t chunkAt = 0; chunkAt < chunks; ++chunkAt) {
        const auto L = static_cast<std::uint16_t>(chunkAt);
        const auto rawIds = cfrag.rawControls(L).ids();
        for (n2io::LengthType i = 0; i < rawIds.length(); ++i) {
            if (!isNull(rawIds[i])) {
                unitOf.emplace(rawIds[i], L);
            }
        }
        const auto guiIds = cfrag.guiControls(L).ids();
        for (n2io::LengthType i = 0; i < guiIds.length(); ++i) {
            if (!isNull(guiIds[i])) {
                unitOf.emplace(guiIds[i], L);
            }
        }
    }
    struct Placed {
        dna3::GUIToRawMapping entry;
        std::uint16_t unit;
    };
    auto placed = impl::makeVec<Placed>(alloc);
    pma::Vector<n2io::LengthType> lengths{static_cast<std::size_t>(chunks), n2io::LengthType{0}, alloc};
    bool misplaced = false;
    for (std::uint32_t chunkAt = 0; chunkAt < chunks; ++chunkAt) {
        const auto L = static_cast<std::uint16_t>(chunkAt);
        const auto entries = cfrag.guiToRawMappings(L).mappings();
        for (n2io::LengthType i = 0; i < entries.length(); ++i) {
            const dna3::GUIToRawMapping entry = entries[i];
            if (namesUnnumberedControl(entry, unnumbered)) {
                ++lengths[L];
                placed.push_back(Placed{entry, L});
                continue;
            }
            const auto gui = unitOf.find(entry.guiControlId);
            const auto raw = unitOf.find(entry.rawControlId);
            if (gui != unitOf.end() && raw != unitOf.end() && gui->second != raw->second) {
                if (outcome.apartEntries == 0u) {
                    outcome.apartGuiControl = entry.guiControlId;
                    outcome.apartRawControl = entry.rawControlId;
                    outcome.apartGuiUnit = gui->second;
                    outcome.apartRawUnit = raw->second;
                }
                ++outcome.apartEntries;
            }
            const std::uint16_t unit =
                raw != unitOf.end() ? raw->second : (gui != unitOf.end() ? gui->second : static_cast<std::uint16_t>(0u));
            misplaced = misplaced || unit != L;
            ++lengths[unit];
            placed.push_back(Placed{entry, unit});
        }
    }
    for (std::uint32_t chunkAt = 0; chunkAt < chunks; ++chunkAt) {
        const auto L = static_cast<std::uint16_t>(chunkAt);
        if (lengths[L] == 0u) {
            // The unit a format stated its list in, or one every entry
            // left: an image holds no empty entry unit, whatever was
            // imported before.
            const n2io::Unit unit = cfrag.unit(dna3::units::guiToRawMapping, L);
            if (!unit) {
                continue;
            }
            if (!evictUnit(fragment, n2io::UnitKey{dna3::units::guiToRawMapping, unit.version(), L})) {
                std::fprintf(stderr, "REHOME guiToRawMappings: removing the emptied unit refused (LOD %u)\n", L);
                ++outcome.refused;
            }
            continue;
        }
        if (!misplaced) {
            continue;
        }
        auto entries = fragment.guiToRawMappings(L).mappings();
        if (!entries.resize(lengths[L])) {
            std::fprintf(stderr,
                         "REHOME guiToRawMappings: resize refused (LOD %u, %u entries)\n",
                         L,
                         static_cast<unsigned>(lengths[L]));
            ++outcome.refused;
            continue;
        }
        n2io::LengthType next = 0;
        for (std::size_t i = 0; i < placed.size(); ++i) {
            if (placed[i].unit == L) {
                entries[next++] = placed[i].entry;
            }
        }
    }
    N2IO_IGNORE_USELESS_CAST_POP
}

template<class TControls>
impl::String controlNameOf(const TControls& controls, n2io::PersistentId control, const pma::PolyAllocator<char>& alloc) {
    const auto slot = controls.ids().slot(control);
    const auto names = controls.names();
    return slot != n2io::kInvalidSlot && slot < names.length() ? bufferString(names[slot], alloc)
                                                               : impl::makeString("", 0u, alloc);
}

// A PSD control bound for chunk `owner` from slot `slot` of chunk `chunk`.
struct PSDControlMove {
    n2io::PersistentId control;
    std::uint16_t chunk;
    n2io::LengthType slot;
    std::uint16_t owner;
};

// The PSD controls `targets` - control to LOD - places elsewhere than the
// chunk stating LODs 0 to that LOD, chunk by chunk and highest slots first:
// moved in that order, no move shifts a pending slot.
pma::Vector<PSDControlMove> psdControlMovesOf(const dna3::Fragment& cfrag,
                                              const pma::UnorderedMap<n2io::PersistentId, std::uint16_t>& targets,
                                              const pma::PolyAllocator<char>& alloc) {
    auto moves = impl::makeVec<PSDControlMove>(alloc);
    const ChunkLODs psdChunks{cfrag, dna3::units::psdControlIdTable, alloc};
    const std::uint32_t chunks = chunkSpanOf(cfrag);
    for (std::uint32_t chunkAt = 0; chunkAt < chunks; ++chunkAt) {
        const auto chunk = static_cast<std::uint16_t>(chunkAt);
        const auto ids = cfrag.psdControls(chunk).ids();
        for (n2io::LengthType s = ids.length(); s-- > 0u;) {
            const auto target = targets.find(ids[s]);
            if (isNull(ids[s]) || target == targets.end()) {
                continue;
            }
            const n2io::UnitId owner = psdChunks.ownerChunkOf(target->second);
            assert(owner != ChunkLODs::kNoChunk && "psdControlMovesOf: its callers are gated on everyLODHasOwnerChunk");
            if (owner != chunk) {
                moves.push_back(PSDControlMove{ids[s], chunk, s, static_cast<std::uint16_t>(owner)});
            }
        }
    }
    return moves;
}

// Makes `moves`, counted in `moved`: adjacent source slots bound for one
// chunk as one block. False, reported under `importer`, when a move
// refuses.
bool movePSDControls(dna3::Fragment& fragment,
                     const pma::Vector<PSDControlMove>& moves,
                     const char* importer,
                     const pma::PolyAllocator<char>& alloc,
                     std::uint32_t& moved) {
    const dna3::Fragment& cfrag = fragment;
    for (std::size_t i = 0; i < moves.size();) {
        const std::uint16_t chunk = moves[i].chunk;
        const std::uint16_t owner = moves[i].owner;
        std::size_t j = i + 1u;
        while (j < moves.size() && moves[j].chunk == chunk && moves[j].owner == owner &&
               moves[j].slot + 1u == moves[j - 1u].slot) {
            ++j;
        }
        const n2io::LengthType low = moves[j - 1u].slot;
        const n2io::LengthType block = j - i;
        const auto psdControlsAt = [&fragment](std::uint16_t at) { return fragment.psdControls(at); };
        if (!shapePSDInputsColumns(fragment.psdControls(owner), cfrag.psdControls(owner), alloc) ||
            !shapePSDInputsColumns(fragment.psdControls(chunk), cfrag.psdControls(chunk), alloc)) {
            return false;
        }
        if (!moveToLod(psdControlsAt, chunk, low, block, owner)) {
            std::fprintf(stderr,
                         "%s: moving %u PSD control(s) (chunk %u -> %u) refused; the import refuses\n",
                         importer,
                         static_cast<unsigned>(block),
                         chunk,
                         owner);
            return false;
        }
        moved += static_cast<std::uint32_t>(block);
        i = j;
    }
    return true;
}

}  // namespace

pma::UnorderedMap<n2io::PersistentId, std::uint16_t> rdfListedPSDControls(const dna3::Fragment& cfrag,
                                                                          std::uint16_t numLODs,
                                                                          const pma::PolyAllocator<char>& alloc) {
    auto held = impl::makeHashed<pma::UnorderedMap<n2io::PersistentId, std::uint16_t>>(alloc);
    const auto recorded = readFormatOrder(cfrag, Format::RDF, objects::PSDNet, alloc);
    if (recorded.empty()) {
        return held;
    }
    const auto rdfLODSets = readFormatLODSets(cfrag, Format::RDF, alloc);
    const auto slots = objectSlots(cfrag, dna3::objects::PSDControl, alloc);
    const ChunkLODs psdChunks{cfrag, dna3::units::psdControlIdTable, alloc};
    for (std::size_t i = 0; i < recorded.size(); ++i) {
        const auto listed = rdfLODSets.find(recorded[i]);
        if (listed != rdfLODSets.end()) {
            if (!listed->second.empty()) {
                const std::uint16_t lod = static_cast<std::uint16_t>(listed->second.back());
                held.emplace(recorded[i], lod);
            }
            continue;
        }
        const auto at = slots.find(recorded[i]);
        if (at == slots.end()) {
            continue;
        }
        const std::uint16_t lod = psdChunks.ownerOf(at->second.unit);
        if (lod < numLODs) {
            held.emplace(recorded[i], lod);
        }
    }
    return held;
}

bool placeRDFListedPSDControls(dna3::Fragment& fragment,
                               const pma::UnorderedMap<n2io::PersistentId, std::uint16_t>& listed,
                               const char* importer,
                               const pma::PolyAllocator<char>& alloc) {
    if (listed.empty()) {
        return true;
    }
    const dna3::Fragment& cfrag = fragment;
    if (!ChunkLODs{cfrag, dna3::units::psdControlIdTable, alloc}.everyLODHasOwnerChunk()) {
        std::fprintf(stderr,
                     "%s: a LOD has no chunk stating LODs 0 to it for the PSD controls RDF lists; the import refuses\n",
                     importer);
        return false;
    }
    const auto moves = psdControlMovesOf(cfrag, listed, alloc);
    std::uint32_t moved = 0u;
    return movePSDControls(fragment, moves, importer, alloc, moved);
}

RehomeOutcome rehomeToCanonicalOwners(dna3::Fragment& fragment, Format importer, const pma::PolyAllocator<char>& alloc) {
    const dna3::Fragment& cfrag = fragment;
    // The stored chunks, the chunk of no LOD included when present, of each
    // table as far as the importer's list numbers its controls.
    const std::uint32_t stored = chunkSpanOf(cfrag);
    const auto chunksOf = [&](n2io::ObjectType type) {
        return std::min<std::uint32_t>(stored, numberedUnitIdSpan(cfrag, importer, type));
    };
    const auto numLODs = resolveNumLODs(cfrag);
    RehomeOutcome outcome;
    // The descriptor states one set per chunk for every table: a control read
    // at a LOD no chunk states LODs 0 to has no chunk to be placed in.
    const ChunkLODs psdChunks{cfrag, dna3::units::psdControlIdTable, alloc};
    if (!psdChunks.everyLODHasOwnerChunk()) {
        std::fprintf(stderr, "REHOME: a LOD has no chunk stating LODs 0 to it; the pass refuses, nothing moved\n");
        ++outcome.refused;
        return outcome;
    }
    const auto listed = rdfListedPSDControls(cfrag, numLODs, alloc);
    const bool held = !formatAuthored(cfrag, Format::DNA);
    const auto unnumbered = unnumberedObjects(cfrag, importer, kGUIToRawControlTypes, alloc);
    const auto activity = deriveControlActivity(cfrag, numLODs, listed, held, unnumbered, alloc);

    // Where a DNA's consumers and RDF's listing place each listed control.
    auto owners = impl::makeHashed<pma::UnorderedMap<n2io::PersistentId, std::uint16_t>>(alloc);
    if (!held && !listed.empty()) {
        for (auto it = listed.begin(); it != listed.end(); ++it) {
            const std::uint16_t owner = activity.ownerOf(it->first);
            owners.emplace(it->first, owner);
        }
    }
    auto add = [&outcome](const RehomeOutcome& part) {
        outcome.moved += part.moved;
        outcome.refused += part.refused;
    };
    const ChunkLODs rawChunks{cfrag, dna3::units::rawControlIdTable, alloc};
    add(rehomeTable(
        "rawControls",
        chunksOf(dna3::objects::RawControl),
        rawChunks,
        activity,
        nullptr,
        [&](std::uint16_t L) { return fragment.rawControls(L); },
        [&](std::uint16_t L) { return cfrag.rawControls(static_cast<std::uint32_t>(L)); }));
    add(rehomeTable(
        "guiControls",
        chunksOf(dna3::objects::GUIControl),
        ChunkLODs{cfrag, dna3::units::guiControlIdTable, alloc},
        activity,
        nullptr,
        [&](std::uint16_t L) { return fragment.guiControls(L); },
        [&](std::uint16_t L) { return cfrag.guiControls(static_cast<std::uint32_t>(L)); }));
    add(rehomeTable(
        "psdControls",
        chunksOf(dna3::objects::PSDControl),
        psdChunks,
        activity,
        &listed,
        [&](std::uint16_t L) { return fragment.psdControls(L); },
        [&](std::uint16_t L) { return cfrag.psdControls(static_cast<std::uint32_t>(L)); }));
    add(rehomeTable(
        "mlControls",
        chunksOf(dna3::objects::MLControl),
        ChunkLODs{cfrag, dna3::units::mlControlIdTable, alloc},
        activity,
        nullptr,
        [&](std::uint16_t L) { return fragment.mlControls(L); },
        [&](std::uint16_t L) { return cfrag.mlControls(static_cast<std::uint32_t>(L)); }));
    add(rehomeTable(
        "rbfControls",
        chunksOf(dna3::objects::RBFControl),
        ChunkLODs{cfrag, dna3::units::rbfControlIdTable, alloc},
        activity,
        nullptr,
        [&](std::uint16_t L) { return fragment.rbfControls(L); },
        [&](std::uint16_t L) { return cfrag.rbfControls(static_cast<std::uint32_t>(L)); }));
    add(rehomeTable(
        "extensionControls",
        stored,
        ChunkLODs{cfrag, dna3::units::extensionControlIdTable, alloc},
        activity,
        nullptr,
        [&](std::uint16_t L) { return fragment.extensionControls(L); },
        [&](std::uint16_t L) { return cfrag.extensionControls(static_cast<std::uint32_t>(L)); }));
    placeGUIToRawEntries(fragment, unnumbered, alloc, outcome);
    for (const auto& lifted : activity.raised) {
        if (outcome.raisedRawControls == 0u) {
            const std::uint16_t from = lifted.from == Activity::kLifted ? numLODs : static_cast<std::uint16_t>(lifted.from);
            outcome.raisedRawControl = lifted.control;
            outcome.raisedFromNoLOD = lifted.from == Activity::kLifted;
            outcome.raisedFrom = static_cast<std::uint16_t>(rawChunks.ownerChunkOf(from));
            outcome.raisedTo = static_cast<std::uint16_t>(rawChunks.ownerChunkOf(activity.ownerOf(lifted.control)));
        }
        ++outcome.raisedRawControls;
    }
    if (!owners.empty()) {
        // A control without an RDF LOD set sits where RDF lists it until it
        // moves: its listing is recorded first.
        const auto rdfLODSets = readFormatLODSets(cfrag, Format::RDF, alloc);
        const auto nets = readFormatOrder(cfrag, Format::RDF, objects::PSDNet, alloc);
        for (std::size_t net = 0; net < nets.size(); ++net) {
            const auto lists = listed.find(nets[net]);
            if (lists == listed.end() || owners[nets[net]] <= lists->second) {
                continue;
            }
            if (rdfLODSets.count(nets[net]) == 0u &&
                !recordListing(
                    fragment,
                    Format::RDF,
                    dna3::units::psdControlIdTable,
                    psdChunks.ownerChunkOf(owners[nets[net]]),
                    numLODs,
                    nets[net],
                    activityOf(cfrag, dna3::units::psdControlIdTable, psdChunks.ownerChunkOf(lists->second), numLODs, alloc))) {
                std::fprintf(stderr,
                             "REHOME psdControls: recording RDF's LOD listing of net %u as its control's LOD set refused\n",
                             static_cast<unsigned>(net));
                ++outcome.refused;
                return outcome;
            }
            if (outcome.raisedPSDControls == 0u) {
                outcome.raisedPSDFirstNet = static_cast<std::uint32_t>(net);
                outcome.raisedPSDFrom = lists->second;
                outcome.raisedPSDTo = static_cast<std::uint16_t>(psdChunks.ownerChunkOf(owners[nets[net]]));
            }
            outcome.raisedPSDLastNet = static_cast<std::uint32_t>(net);
            ++outcome.raisedPSDControls;
        }
        // The consumers of a pair read most listed controls past one
        // listing, from adjacent slots.
        if (!movePSDControls(fragment,
                             psdControlMovesOf(cfrag, owners, alloc),
                             "rehomeToCanonicalOwners",
                             alloc,
                             outcome.moved)) {
            outcome.raisedPSDControls = 0u;
            ++outcome.refused;
        }
    }
    return outcome;
}

bool reportApartGUIToRawEntries(const char* importer, const RehomeOutcome& outcome) {
    if (outcome.apartEntries == 0u) {
        return true;
    }
    std::fprintf(stderr,
                 "%s: %u GUI-to-raw entries name a GUI control and a raw control of different units, the first GUI "
                 "control %u (unit %u) and raw control %u, which stays in unit %u - the row prefix of the ML network "
                 "writing it states the LODs it is computed at, so nothing raises it; refusing to convert\n",
                 importer,
                 static_cast<unsigned>(outcome.apartEntries),
                 outcome.apartGuiControl.ordinal(),
                 static_cast<unsigned>(outcome.apartGuiUnit),
                 outcome.apartRawControl.ordinal(),
                 static_cast<unsigned>(outcome.apartRawUnit));
    return false;
}

void reportRaisedControls(Report& report,
                          const dna3::Fragment& fragment,
                          const RehomeOutcome& outcome,
                          const pma::PolyAllocator<char>& alloc) {
    if (outcome.raisedRawControls != 0u) {
        const auto name = controlNameOf(fragment.rawControls(outcome.raisedTo), outcome.raisedRawControl, alloc);
        char from[32];
        if (outcome.raisedFromNoLOD) {
            std::snprintf(from, sizeof(from), "the chunk of no LOD");
        } else {
            std::snprintf(from, sizeof(from), "unit %u", static_cast<unsigned>(outcome.raisedFrom));
        }
        char note[320];
        std::snprintf(note,
                      sizeof(note),
                      "GUI-to-raw: %u raw control(s) are stored in the unit of the GUI control driving them rather than "
                      "where their own consumers place them, so a mapping entry shares one unit with both its controls "
                      "(first: \"%s\", %s -> unit %u)",
                      static_cast<unsigned>(outcome.raisedRawControls),
                      name.c_str(),
                      from,
                      static_cast<unsigned>(outcome.raisedTo));
        addNote(report, Report::Code::RawControlsFinerThanDrivingGUIControl, note);
    }
    if (outcome.raisedPSDControls != 0u) {
        // RDF's spelling of the net: a control is named as the first importer spelt it.
        pma::Vector<impl::String> names{alloc};
        tryReadFormatOrderNames(fragment, Format::RDF, objects::PSDNet, names, alloc);
        const char* const name = outcome.raisedPSDFirstNet < names.size() ? names[outcome.raisedPSDFirstNet].c_str() : "";
        char note[480];
        std::snprintf(note,
                      sizeof(note),
                      "psdControls: %u PSD control(s), of RDF net(s) %u..%u, are read past the last LOD RDF lists their "
                      "nets at; each is stored in the unit of its coarsest consumer, not where RDF lists it, and RDF's "
                      "listing is kept for the RDF export (first: net %u \"%.96s\", RDF lists it down to LOD %u, stored in "
                      "unit %u)",
                      static_cast<unsigned>(outcome.raisedPSDControls),
                      static_cast<unsigned>(outcome.raisedPSDFirstNet),
                      static_cast<unsigned>(outcome.raisedPSDLastNet),
                      static_cast<unsigned>(outcome.raisedPSDFirstNet),
                      name,
                      static_cast<unsigned>(outcome.raisedPSDFrom),
                      static_cast<unsigned>(outcome.raisedPSDTo));
        addNote(report, Report::Code::PSDControlsReadPastNetListing, note);
    }
}

}  // namespace impl
}  // namespace dna3tools
