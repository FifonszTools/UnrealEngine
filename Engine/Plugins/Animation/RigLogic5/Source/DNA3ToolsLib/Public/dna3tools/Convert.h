// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
#pragma once

// dna3tools conversion API, in two tiers:
//   * Low-level: import legacy bytes into a caller-owned dna3::Fragment, or
//     serialize one back out. Importers augment the fragment they are handed,
//     so sources compose: import a base rig (DNA or RDF), then layer RAF overlays.
//   * High-level: one-call transcoders that author a throwaway fragment internally.

#include <dna3tools/Defs.h>
#include <dna3tools/Report.h>
#include <dna3tools/ValidationVerdict.h>

#include <dna3/DNA.h>
#include <dna3/types/Aliases.h>

#include <arrayview/ArrayView.h>

#include <pma/MemoryResource.h>

#include <n2io/Macros.h>

N2IO_IGNORE_STDLIB_WARNINGS_PUSH
#include <cstdint>
N2IO_IGNORE_STDLIB_WARNINGS_POP

namespace dna3tools {

// Every converter takes its source, its destination, a report, the
// configuration of its direction and a memory resource, and returns false
// where it refuses. It allocates through the supplied MemoryResource. A null
// `report` means the caller does not want the entries: the call runs as it
// would with one, and no entry is kept or printed anywhere. A refused call
// keeps no entry: what it had recorded before refusing is withdrawn, but
// for the entries of the validation gate an export refuses by.
// Every import and export over a caller's fragment, and a DNA3-to-legacy
// transcoder over the fragment it loads, refuses, ahead of its reads of
// that fragment's units, one whose conversion units (FormatExtension's) the
// tools' gate refuses and one whose LODs dna3algo::lodsOf cannot read
// (a descriptor held and not loaded), naming the refusal on stderr. An
// import states the LOD sets of the fragment it authors
// (dna3algo::setLODRanges).

// An export or a transcoder writes into `output`, a stream the caller owns
// and hands over open: its payload goes in at the stream's position, which
// is left behind the last byte written, and the call neither seeks, opens,
// closes nor resizes the stream otherwise. A null `output` is a refused
// call, judged first. A refusal writes nothing to `output`: every gate and
// every refusing pass runs before the one write, which fails only where the
// stream does and then leaves in it what it took.

// The caller owns the fragment; construct an empty one with dna3's own API.
// A populated fragment an import writes into - its target - MUST pass
// Fragment::validate at ValidationTier::Structural. No import runs that
// gate: the caller does, on every target it loaded or edited. On a
// target the gate refuses an import's reads and writes are unbounded.
// An import refuses a target holding a unit at unit id 65536 or past
// it: the imports name a chunk in 16 bits.
// An import refuses (false, the fragment as it was) a target stating LOD
// sets other than the standard sets dna3algo::setLODRanges states.
// A null fragment on an import is a refused call (false).
// A DNA or an RDF imported into an empty fragment - one of unit-id span
// 0, holding no LOD unit - gives it the identity the authoring convention
// derives from the rig: the fragment is remapped to `n2io::databaseIdOf` of
// the file's database name (a nameless rig DatabaseId{0}) ahead of the first
// id assigned, AssetId / FragmentId staying the caller's, so equal inputs
// convert to equal bytes. A populated fragment keeps its identity. An empty
// fragment a dna3::DNA holds keeps its database id: an import whose file
// derives another one is refused with the fragment as it was. Detached, it
// takes the import and the file's database id, which an aggregate of another
// database id refuses (DNA::attach, IncompatibleDatabase).

// The tolerance the tools apply when the caller names none.
constexpr float kDefaultHalfRotationTolerance = 0.05f;

// Settings of the passes an import runs once its file is merged, in the
// order rewrite, prune, inside the import's transaction; every import and
// every legacy-to-DNA3 transcoder takes one, null meaning the defaults: no
// pass, the import alone.
// `rewriteHalfRotationsAsTwists` rewrites every RBF solver of the fragment,
// whichever import authored it, that encodes a half rotation into one twist
// entry of form CounterRotation with the per-sign weights its poses state.
// The rewrite is lossy and one-way: it removes the solver, the poses and
// pose controls only it used, the delta-group columns they fed and the
// expressions, with their phases, those controls alone drove, and a twist
// holds none of them. The RDF export of the fragment states the twist and
// none of what was removed; its DNA export refuses a twist whose per-sign
// weights differ, as a half rotation's do unless its fractions are equal
// on both signs, and states that one as a legacy twist setup; and the
// fragment refuses a further file of the rig stating the solver under the
// twist's name, so of the files of a rig the last import alone asks for
// the rewrite.
// Each TwistAngle solver judged is one Report::Type::Rewrite entry - the
// rewrite with what it removed, or the reason the solver was left alone,
// anything else referencing what the rewrite would remove (a PSD net or
// another phase reading such a phase, a mesh such an expression deforms,
// an expression listing such a phase beside another) being one -, a rest
// pose the rewritten solvers shared is one more, and each expression
// removed is one Report::Type::Loss entry naming it.
// `halfRotationTolerance` bounds, in the rig's own units, every other row a
// pose may drive; an import asked for the rewrite under one that is not
// finite and non-negative refuses before it reads its file. `pruneDeltas`
// runs dna3algo's PruneDeltas at zero thresholds, erasing from every delta
// block, each judged by itself, the columns and rows with no non-zero cell
// and from every blend shape target record the entries whose delta is
// zero, so the legacy export of the result is semantically equal to the
// source DNA but need not be byte-identical to it.
struct ImportConfig {
    bool pruneDeltas = false;
    bool rewriteHalfRotationsAsTwists = false;
    float halfRotationTolerance = kDefaultHalfRotationTolerance;
};

// Settings of an export; every export and every DNA3-to-legacy transcoder
// takes one, null meaning these defaults. exportRAFStream and
// convertDNA3ToRAFStream read `setIndex`, the MixRegionSet they write, by
// position (0 = first authored); the DNA and RDF exports read no field.
struct ExportConfig {
    std::uint16_t setIndex = 0;
};

// Populate a fragment from a legacy DNA byte blob. A fragment takes one DNA
// and one RDF: an import of either into a fragment its format authored
// (the source entry an import records first) is refused for now, right
// behind the read - past the gates ahead of the read (the config's, the
// conversion units', the unit span's), bytes that are no file of the format
// and a convention
// naming no known value are refused as that, every other file as its
// format's second, whatever it states - the merge of a second file of one
// format is a feature not built, not a forbidden one. A populated fragment
// (e.g. RDF imported first) is MERGED into, a file stating another database
// name than the fragment's - the empty name included - refusing the merge:
// shared anchors (joints, controls, RBF/expression graph) are reused, a joint
// the formats give another parent refusing the merge, the objects both formats
// describe in full (meshes by name, PSD nets by the control they feed, the
// GUI-to-raw mapping) are paired onto the first importer's rows and must agree
// with them, an animated map pairs by the texture map and mask it is the
// channel of (its name otherwise) and a (control, map) pair's rows are DNA's
// band, replacing RDF's identity row, with an unpaired map or pair authored,
// DNA layers only its exclusive subsystems. Once both sides hold an RBF pose
// or solver their poses and solvers pair by name, then in order, and a merge
// refuses one left unpaired, a name the formats give to unequal counts, a
// paired solver stating another type, distance method, function type, pose
// list or driver rows and a paired pose stating other inputs or outputs; a
// pair the formats name differently keeps the first importer's name under one
// Report::Type::Loss entry. Once both sides state a twist or swing setup the
// setups of each type pair in order, and a merge refuses unequal counts of a
// type and a pair stating another form, input list, output list, axis or
// weight list, a setup stating no axis or weights taking the other's. A merge
// refuses a file stating an RBF solver of a non-empty name that the fragment
// holds as a twist of that name and as no solver - the twist ImportConfig's
// rewrite writes in a solver's place. Every other datum the import leaves out
// or stores in another form than the source states (a reference to an object
// the rig does not carry, a malformed listing repaired, a value re-encoded)
// is APPENDED to `report` as a Report::Type::Loss entry, one per kind, and
// every legacy construct invalid as stated that it re-expresses as a valid one
// (a pose output control more than one solver writes, nothing reads and the
// fragment does not carry, emptied; a PSD control a merge finds read past the LODs RDF lists its net
// at, stored at its coarsest consumer with RDF's listing kept for the RDF
// export; channels listed past the name table, kept unnamed; neutral
// translations or rotations stated at another length than the joints named,
// a joint's missing one filled with zero and one past the joints dropped; a
// blend-shape channel that rows of its LOD prefix table drive from several
// controls, driven by its last row's; a row of that table naming a channel
// its LOD does not list, imported, the channel driven at the LODs it is
// listed at; a channel listed at a LOD its rows of that table stop short of,
// driven there; a blend-shape channel or animated map LOD prefix table whose
// length is not the LOD count, whose entries are all 0 and whose section
// holds no row, read as absent under one entry per table; a type key an ML
// joints module with paired entries omits, read as the evaluator reads an
// absent one) as a Report::Type::Repair entry naming the construct and the
// repair; the fragment is authored as if the source had stated the kept data
// alone.
// Two statements of the DNA that do not hold together are both kept as
// stated under Report::Type::Contradiction entries, a datum the import
// re-expresses in where or how it is stored is recorded under
// Report::Type::Rewrite entries, and what the DNA export will not write back
// as imported (the order of the GUI-to-raw list across the LOD units its
// entries land in) under a Report::Type::Coverage entry. The passes of `config`
// run last, their entries behind the import's. False on failure, with the
// fragment as it was: the gates refuse before the first
// write, and a pass refusing after it (a pair that disagrees, an object
// without a twin, a mesh whose faces, skin weights or blend shape deltas
// state more elements than a 32-bit offset holds, a name a list refuses,
// a GUI-to-raw list whose spans the LOD units would join, a
// GUI control driving a raw control an ML network's row prefix holds in
// another unit, a pass of `config`) restores the capture taken there.
DNA3TOOLS_API bool importDNABytes(av::ConstArrayView<char> dnaBytes,
                                  dna3::Fragment* fragment,
                                  Report* report,
                                  const ImportConfig* config = nullptr,
                                  pma::MemoryResource* memRes = nullptr);

// Populate a fragment from a legacy RDF byte blob. Same merge, loss, pass
// and refusal contract as importDNABytes (whichever importer runs first
// authors the shared anchors).
DNA3TOOLS_API bool importRDFBytes(av::ConstArrayView<char> rdfBytes,
                                  dna3::Fragment* fragment,
                                  Report* report,
                                  const ImportConfig* config = nullptr,
                                  pma::MemoryResource* memRes = nullptr);

// Append one legacy RAF (region-affiliation) byte blob as an additional
// MixRegionSet; call once per RAF file (a RAF naming no region appends
// nothing, whatever its vertex tables state). The import authors the set's
// name: "raf<N>", N the smallest decimal number, from 0, that no mix region
// set of the fragment is named by - a function of the names present alone,
// so one import history gives one image. The fragment must already carry the
// joints and meshes the RAF indices reference; the joint and mesh tables are
// never widened, but a joint a region weights that sits below the LOD the
// region is active at - one no format lists - moves there. An affiliation
// of a joint or a mesh past the rig's
// (a body-and-head RAF over a head rig) is dropped and the set authored as
// if the RAF named the rig's objects alone: the dropped joints are one
// Report::Type::Loss entry, the dropped meshes one more, each naming the
// set. Each (region, mesh) pair a vertex affiliation names is
// one split map whose mask holds one weight per vertex of the mesh - the sum
// of the weights the vertex lists the region with: the fragment grows by that
// product, and beside its capture of the fragment as it was the import's own
// working memory grows with the affiliations alone. Refused: a RAF whose
// mesh, joint or region table holds more entries than RAF's 16-bit count
// names, whose bytes end inside those tables or whose three bytes behind
// them are not RAF's end signature, each before the RAF's reader allocates
// for what the tables state, and a RAF whose vertex table for a mesh the rig
// carries is longer than the vertex count the mesh's entry declares, or
// shorter and affiliating a region where the positions the fragment holds
// for the mesh, or its skin where it holds none, are not of that count, or
// absent - a RAF of another
// topology, and every RAF stating vertices for a mesh that declares none.
// A table shorter than the count, an empty one included, leaves the
// vertices past its end affiliated with no region, as RAF's writer leaves
// out the trailing vertices no region affiliates, the masks of its regions
// sized to the count, one Report::Code::RAFVertexTableShortOfMesh entry
// recording the tables that affiliate a region; a table that affiliates
// none is taken with no entry, as no affiliation of it is lost. A mesh
// behind the RAF's last has no table and is affiliated with no region. The import's entries are APPENDED to `report`,
// of the types Report documents; the passes of `config` run last, their
// entries behind the import's. False on failure, with the fragment as it was.
DNA3TOOLS_API bool importRAFBytes(av::ConstArrayView<char> rafBytes,
                                  dna3::Fragment* fragment,
                                  Report* report,
                                  const ImportConfig* config = nullptr,
                                  pma::MemoryResource* memRes = nullptr);

// Serialize a DNA3 fragment to a legacy DNA stream, a fragment the
// validation gate refuses written nothing of. Every datum the legacy
// format cannot hold and the export therefore drops or re-encodes is
// APPENDED to `report` as a Report::Type::Loss entry - the unit types and
// columns it writes nothing of under the one Report::Code::UnitsUnheld
// entry every export records ahead of its own, a column the target
// format's import restores by the records that differ from what it
// restores, so that of a fragment the DNA import alone authored the DNA
// export records none but the source's own metadata pairs whose keys lie in
// the reserved dna.* namespace, which no export states - and a per-LOD list
// stated from the loaded units alone, a LOD of it evaluating a unit that is
// not loaded, as a Report::Type::Coverage entry; a composed export
// accumulates one report. The
// stream states every RBF pose and solver of the rig, whichever format's
// import authored it: a merged fragment is one rig.
// The stream states the objects the fragment holds, over the LODs it holds
// a unit for - a best effort at what the legacy library saves under its
// LOD constraint, since a load through dna3::filters::LODFilter leaves no mark: a
// fragment whose held units' sets (dna3algo::lodsOf) end at LOD k at the
// earliest is written with LODs k and coarser numbered from 0, the number of
// LODs reduced by k and DBMaxLOD advanced by k, its objects numbered densely,
// whether a load left its k finest LODs out or it was authored with nothing
// there (the two are the same bytes; an import leaves a joints unit at every
// LOD, so a converted rig loaded whole keeps its number of LODs). A load
// keeps every unit whose set states a LOD it selects, and an import states
// LODs 0 to c for chunk c below the number of LODs, so a load of LODs 2..3 of
// 8 holds no unit whose set ends before LOD 2 and holds those of chunk 2: it
// is written with six LODs and DBMaxLOD advanced by 2, where the legacy
// library saves two, and one of LOD 0 alone with all eight, a mesh of a LOD
// not selected stated without its geometry. The legacy constraint drops no control
// and no RBF pose; a fragment stores each with the LODs that read it, so
// the stream of a filtered load can state fewer of them than the legacy
// save. A behaviour row names its blend shape channel or animated map at
// its index among those stated, where the legacy save keeps the index of
// the unfiltered file; and an object the fragment holds is stated also
// where no LOD written lists it, where the legacy save leaves a mesh, a
// blend shape channel or an animated map of no kept LOD out.
// An export reads a column by an index its own length does not give - a
// slot of its table, of another column - as far as the column's stated
// length reaches and as holding no entry past it: columns sized apart are a
// fragment every load takes and Fragment::validate refuses at the
// Structural tier. A length the image states past a unit of the DNA schema
// is the UnitLayout gate's subject, which no load and no export runs over
// those units.
DNA3TOOLS_API bool exportDNAStream(const dna3::Fragment& fragment,
                                   dna3::BoundedIOStream* output,
                                   Report* report,
                                   const ExportConfig* config = nullptr,
                                   pma::MemoryResource* memRes = nullptr);

// Serialize a DNA3 fragment to a legacy RDF stream; the validation gate's
// refusal, `report` and the RBF poses and solvers as for exportDNAStream. Of a fragment holding no unit of
// a LOD-partitioned type below unit id k the stream states the objects held
// over the fragment's whole LOD axis, the LODs below k included. A joint is
// stated at its slot of RDF's joint order, the index every list of the
// stream names it by; a slot holding no joint - one dna3algo::Remove nulled,
// an id a second time - is stated as a joint of the slot's recorded name,
// mirroring itself, under the first root or, where the joints held state
// none, as a root, so the joints behind it keep their index and a hierarchy
// of one root keeps one; a joint of a Left or Right side that mirrors no
// other joint of the stream is stated NoSymmetry under a Loss entry.
// A control is stated at its slot of RDF's order of its kind alike, a slot
// holding none as a control of the slot's recorded name - a PSD control so
// stated has no net, which RDF's own validation refuses, and is recorded as
// a Loss entry. RDF's joint order, its GUI control order, or its raw, PSD,
// ML and RBF control orders together, holding more slots than the 65535 a
// 16-bit count states refuse the export.
DNA3TOOLS_API bool exportRDFStream(const dna3::Fragment& fragment,
                                   dna3::BoundedIOStream* output,
                                   Report* report,
                                   const ExportConfig* config = nullptr,
                                   pma::MemoryResource* memRes = nullptr);

// Serialize the MixRegionSet of a fragment that `config` picks to a legacy
// RAF stream (inverse of importRAFBytes); one set per call, a `setIndex`
// past the fragment's sets refused, as is a fragment the validation gate
// refuses. The joint and mesh tables span the
// fragment's joints and meshes, one no region of the set affiliates being
// an empty entry. A mesh's vertex table spans the vertex count its entry
// declares where the positions list the fragment holds for the mesh, or its
// skin list where it holds none, states that length, as RAF's consumers
// require, the vertices past its masks affiliated with no region, and the
// length of its longest mask of the set where neither list states the
// count; a longer mask of the set widens a table past the count. A set of more regions,
// a fragment of more joints or meshes, or a joint or vertex of more region
// affiliations, than RAF's 16-bit count names is refused, as is a fragment holding a unit at unit id 65536 or past it. Each
// vertex a table holds, affiliated or not, costs 8 bytes of the stream and
// about 100 bytes of the export's working memory. It appends to `report` the one
// Report::Code::UnitsUnheld entry of every export, the set's name, the count
// of every mesh whose table is of another length, the regions past unit 0
// and the masks no region of unit 0 naming a held set lists among what it
// names; per region of unit 0 naming no held set one Report::Code::MixRegionNamesNoSet
// entry, the region dropped; and per region of the set one
// ParallelColumnsSizedApart entry where its joints and joint weights differ
// in length, the common pairs written, one ReferencesNameNoExportedObject
// entry for its joints naming no joint of the fragment, dropped with their
// weights, one more for its split map references reaching no mask, dropped,
// and one SplitMapMaskNamesNoExportedMesh entry per mask it reaches
// naming no mesh of the fragment, null included, the mask dropped. The sets
// the caller did not pick, and their regions, are not the subject.
DNA3TOOLS_API bool exportRAFStream(const dna3::Fragment& fragment,
                                   dna3::BoundedIOStream* output,
                                   Report* report,
                                   const ExportConfig* config = nullptr,
                                   pma::MemoryResource* memRes = nullptr);

// Each authors a throwaway fragment internally, so the caller never touches
// dna3::Fragment. A legacy-to-DNA3 transcoder is an empty fragment, the
// fragment importer under `report` and `config`, the save into `output` and
// the validation gate over what was saved under a non-null `report`, written
// whatever the verdict; a DNA3-to-legacy one is the load, Fragment::validate
// at ValidationTier::Structural - refused where the image fails it - and the
// fragment export under `report` and `config`, the validation gate judging the
// fragment with the conversion extension attached. It reads `dna3Bytes`
// where they lie, or a copy where they sit at an address no image header is
// aligned at, and writes none of them; the load in place runs no
// ordinal-counter gate, so an image whose counter is behind its ids is
// read - an export assigns no id. Every export refuses a fragment stating a
// file version above dna3::FileVersion::latest, the version stated on
// stderr under the export's name, nothing recorded. No RAF-to-DNA3 transcoder
// exists: RAF is an overlay, not a whole rig - import it onto an existing
// fragment with importRAFBytes instead.

DNA3TOOLS_API bool convertDNAToDNA3Stream(av::ConstArrayView<char> dnaBytes,
                                          dna3::BoundedIOStream* output,
                                          Report* report,
                                          const ImportConfig* config = nullptr,
                                          pma::MemoryResource* memRes = nullptr);

DNA3TOOLS_API bool convertRDFToDNA3Stream(av::ConstArrayView<char> rdfBytes,
                                          dna3::BoundedIOStream* output,
                                          Report* report,
                                          const ImportConfig* config = nullptr,
                                          pma::MemoryResource* memRes = nullptr);

DNA3TOOLS_API bool convertDNA3ToDNAStream(av::ConstArrayView<char> dna3Bytes,
                                          dna3::BoundedIOStream* output,
                                          Report* report,
                                          const ExportConfig* config = nullptr,
                                          pma::MemoryResource* memRes = nullptr);

DNA3TOOLS_API bool convertDNA3ToRDFStream(av::ConstArrayView<char> dna3Bytes,
                                          dna3::BoundedIOStream* output,
                                          Report* report,
                                          const ExportConfig* config = nullptr,
                                          pma::MemoryResource* memRes = nullptr);

DNA3TOOLS_API bool convertDNA3ToRAFStream(av::ConstArrayView<char> dna3Bytes,
                                          dna3::BoundedIOStream* output,
                                          Report* report,
                                          const ExportConfig* config = nullptr,
                                          pma::MemoryResource* memRes = nullptr);

}  // namespace dna3tools
