// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

// Canonical control placement (the placement-convergence pass).
//
// Controls live on per-LOD id tables, but neither legacy format stores a
// control's LOD directly: DNA derives it from consumers (see
// computeControlOwnerLods), RDF has no per-control LOD data beyond its PSD
// net listing and its import parks every other control in the coarsest
// chunk. Merges pair identities wherever the first importer put them, so
// without a convergence pass the same rig merged in different orders
// places controls at different owner chunks.
//
// rehomeToCanonicalOwners is the convergence point: it derives each
// control's canonical owner chunk from the FRAGMENT's own consumer tables
// (the fragment-side twin of the DNA reader walk - delta-group columns,
// blend-shape / animated-map mappings, ML gather/scatter rows, RBF
// solvers and poses, the PSD controls' input fixpoint - and the
// constraints' target weight controls, which no legacy format carries)
// and MOVES any misplaced control row there (identity-preserving
// cross-unit move; the whole row travels); a PSD control RDF lists at
// explicit LODs is held where that listing put it, and a consumer
// reading it past that raises nothing its net reads, until a DNA authors
// the fragment too: the DNA states no LOD for a PSD control and reads it
// wherever a stored consumer names it, so the control then takes the
// coarser of RDF's listing and its coarsest consumer, RDF's listing kept
// as its RDF LOD set - but where the stored ML scatters would
// compute a listed control at other LODs in that chunk than where it sits
// the pass refuses, nothing moved; neither a constraint,
// the net of a PSD control nor a GUI control raises an ML output its row
// prefix cuts off. A GUI control takes the coarsest unit among the raw
// controls it drives (the chunk of no LOD only when every one of them is
// there, unit 0 when it drives none), and the raw controls it drives are
// raised to that unit: an import's chunk c below the number of LODs states
// LODs 0 to c, so a control stored coarser is active at a superset of LODs
// and its consumers stay active. Every GUI-to-raw mapping
// entry then moves into the unit holding its raw control (its GUI
// control's where no unit holds the raw control, unit 0 where none holds
// either), the entries keeping the order they are read in - unit by unit,
// lowest first, each in stored order - and a unit left without an entry
// is removed. Runs as the epilogue of EVERY import - fresh or merge,
// either format - so placement converges on the same state regardless of
// import order; on data whose placement is already canonical it is a
// no-op.
//
// The outcome carries the counts; a refused move is reported on stderr,
// same channel as the merge-abort diagnostics.

#include <dna3tools/Format.h>
#include <dna3tools/Report.h>

#include <dna3/Fragment.h>
#include <dna3/Views.h>

#include <n2io/Macros.h>
#include <n2io/PersistentId.h>
#include <pma/PolyAllocator.h>
#include <pma/TypeDefs.h>

N2IO_IGNORE_STDLIB_WARNINGS_PUSH
#include <cstdint>
N2IO_IGNORE_STDLIB_WARNINGS_POP

namespace dna3tools {
namespace impl {

// `moved` controls reached their canonical chunk; `refused` edits (the
// raise of a PSD control RDF lists to a chunk where an ML scatter computes
// it at other LODs, which leaves the fragment as it was, a
// control's move, which leaves the control where it was, the record of
// RDF's listing of a PSD control about to be raised, which leaves every
// listed control where it was, or the rewrite or removal of a unit's
// mapping entries, which leaves the mapping half placed: the fragment is
// to be discarded or restored) did not happen.
// Placement is canonical only when refused == 0. `raisedRawControls` raw
// controls are stored coarser than their own consumers place them, at the
// chunk of a GUI control driving them; `raisedRawControl` is the first, its
// consumers' unit `raisedFrom` (the chunk of no LOD's with
// `raisedFromNoLOD`) and its unit `raisedTo`. `apartEntries` mapping
// entries name a GUI control and a raw control of different units, a raw
// control nothing raises keeping its own; the first names
// `apartGuiControl` of unit `apartGuiUnit` and `apartRawControl` of unit
// `apartRawUnit`. `raisedPSDControls` PSD controls are stored coarser than
// RDF lists their nets, at their coarsest consumer; their nets span
// `raisedPSDFirstNet` to `raisedPSDLastNet` of the RDF net order (RDF's
// net indices but for a net the import dropped), and RDF lists the first
// down to LOD `raisedPSDFrom`, its control's unit `raisedPSDTo`.
struct RehomeOutcome {
    std::uint32_t moved;
    std::uint32_t refused;
    std::uint32_t raisedRawControls;
    n2io::PersistentId raisedRawControl;
    std::uint16_t raisedFrom;
    std::uint16_t raisedTo;
    bool raisedFromNoLOD;
    std::uint32_t apartEntries;
    n2io::PersistentId apartGuiControl;
    n2io::PersistentId apartRawControl;
    std::uint16_t apartGuiUnit;
    std::uint16_t apartRawUnit;
    std::uint32_t raisedPSDControls;
    std::uint32_t raisedPSDFirstNet;
    std::uint32_t raisedPSDLastNet;
    std::uint16_t raisedPSDFrom;
    std::uint16_t raisedPSDTo;

    RehomeOutcome() :
        moved(0u),
        refused(0u),
        raisedRawControls(0u),
        raisedRawControl(),
        raisedFrom(0u),
        raisedTo(0u),
        raisedFromNoLOD(false),
        apartEntries(0u),
        apartGuiControl(),
        apartRawControl(),
        apartGuiUnit(0u),
        apartRawUnit(0u),
        raisedPSDControls(0u),
        raisedPSDFirstNet(0u),
        raisedPSDLastNet(0u),
        raisedPSDFrom(0u),
        raisedPSDTo(0u) {
    }
};

// `importer` is the format whose import runs the pass: a control its list
// of the control's type does not number stays where it is.
RehomeOutcome rehomeToCanonicalOwners(dna3::Fragment& fragment, Format importer, const pma::PolyAllocator<char>& alloc);

// False, reported on stderr under `importer`, when the pass left mapping
// entries apart from a control: the unit of a raw control an ML network's
// row prefix cuts off is stated data, which no import moves.
bool reportApartGUIToRawEntries(const char* importer, const RehomeOutcome& outcome);

// One Repair entry per kind of control an import's pass raised. Raw
// controls: as their consumers alone place them the mapping would be a
// GUIToRawMappingUnitMismatch, a legacy rig stating no unit for a control.
// PSD controls: where RDF lists their nets every consumer reading one past
// that listing would be an InactiveReferenceAtLOD.
void reportRaisedControls(Report& report,
                          const dna3::Fragment& fragment,
                          const RehomeOutcome& outcome,
                          const pma::PolyAllocator<char>& alloc);

// The PSD controls RDF lists at explicit LODs, each with the highest LOD
// listed: the RDF net order's controls whose RDF view (the LOD set where
// recorded, else the placement) lists any.
pma::UnorderedMap<n2io::PersistentId, std::uint16_t> rdfListedPSDControls(const dna3::Fragment& fragment,
                                                                          std::uint16_t numLODs,
                                                                          const pma::PolyAllocator<char>& alloc);

// Moves each PSD control of `listed` - control to the LOD RDF lists its net
// down to - that sits elsewhere to that LOD, adjacent slots bound for one
// LOD as one block. An ML scatter computes an output at the LODs both are
// active at, so the chunk of a control a scatter names states those LODs:
// false, reported under `importer`, nothing moved, when the stored scatters
// compute one of the controls at other LODs there than where it sits -
// RDF's listing and DNA's networks place it differently, and no rig shows
// a placement of it correct. False, reported, too when a move refuses.
bool placeRDFListedPSDControls(dna3::Fragment& fragment,
                               const pma::UnorderedMap<n2io::PersistentId, std::uint16_t>& listed,
                               std::uint16_t numLODs,
                               const char* importer,
                               const pma::PolyAllocator<char>& alloc);

}  // namespace impl
}  // namespace dna3tools
