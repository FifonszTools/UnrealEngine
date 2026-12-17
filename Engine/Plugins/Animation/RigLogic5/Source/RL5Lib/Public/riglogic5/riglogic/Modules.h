// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "riglogic5/Defs.h"
#include "riglogic5/riglogic/Compilation.h"
#include "riglogic5/riglogic/Configuration.h"
#include "riglogic5/types/AddressSpace.h"
#include "riglogic5/types/Aliases.h"
#include "riglogic5/types/Status.h"

#include <n2io/TypeDefs.h>

#include <cassert>
#include <cstddef>
#include <cstdint>
#include <limits>

namespace rl5 {

class ComputeUnit;
class ResidentUnits;
struct ModuleUnits;
class RigInstance;

// The unit types a declared read or write stands after, at most `capacity`; none where default-made,
// as every declaration without one is. It is stated of Transform slots alone: a declaration stating
// one elsewhere, or one longer than its capacity, is refused (ModuleRefused). A named type the rig
// holds no unit of has no writer to stand after and states no order; the named types the rig has
// hold, so a declaration names every type of the chain it stands after and holds on a rig lacking
// some of them. By value: `after(...)` hands a temporary.
struct After {
    static constexpr std::uint32_t capacity = 8u;

    UnitType unitTypes[capacity];
    std::uint32_t length;

    After() :
        unitTypes{},
        length{0u} {
    }

    // Reads no further than `capacity`, whatever `length` was set to.
    bool names(UnitType unitType) const {
        for (std::uint32_t i = 0u; (i < length) && (i < capacity); ++i) {
            if (unitTypes[i] == unitType) {
                return true;
            }
        }
        return false;
    }
};

// At least one unit type, so a declaration states an order or none.
template<typename... TUnitTypes>
After after(UnitType first, TUnitTypes... others) {
    static_assert(sizeof...(others) < After::capacity, "after names at most After::capacity unit types");
    const UnitType named[] = {first, others...};
    After stated;
    for (const UnitType unitType : named) {
        stated.unitTypes[stated.length++] = unitType;
    }
    return stated;
}

// `after<modules::Joints, modules::Twist>()`: the same, of the unit types module triples name.
template<class... TModules>
After after() {
    static_assert(sizeof...(TModules) != 0ul, "after names at least one unit type");
    return after(TModules::unitType()...);
}

// How a chunk writes its slots. OverwriteIfExclusive and Overwrite commit the chunk to writing every slot it
// declares, for every lane it evaluates, on every evaluate.
enum class StorePolicy : std::uint8_t {
    // Always composing: onto what the writers ahead of it left, or onto the cleared slot where none wrote it (Twist,
    // Swing, ML).
    Compose,
    // Outright where the plan finds the chunk, in plan order, the first writer at the LOD of every slot it writes
    // (`Chunk::exclusive`): the rig does not clear those slots, so a slot it stores holds no earlier value of the
    // frame, and a writer behind it composes onto what it stored. Composing onto the cleared slots otherwise. A chunk
    // reading a slot it writes stores outright only where its unit does: every chunk of it that writes declared a
    // policy other than Compose and shares no slot with another unit's writer. Nothing follows for the unit's other
    // chunks, which the plan finds apart, nor for another LOD's plan (Joints, and the modules whose spaces admit one
    // writer).
    OverwriteIfExclusive,
    // Always outright: over what the writers before it composed onto the cleared slot, and onto a slot the rig does
    // not clear where it is the first writer (`Chunk::exclusive`). The slot's Jacobian is the chunk's from
    // there on (Constraints).
    Overwrite
};

// What a chunk is to the plan.
enum class ChunkType : std::uint8_t {
    // A Compute step (`StepType::Compute`).
    Compute,
    // A Prepare step (`StepType::Prepare`): what the unit's chunks declared behind it at a LOD share is formed by it
    // and left in the state for them. At each LOD a chunk follows the nearest Prepare chunk declared ahead of it whose
    // LODs hold that LOD, a Prepare chunk included. It writes no slot: one declaring a write refuses the rig
    // (ModuleRefused) when the plan is built. One declaring reads whose writers it would follow on a cycle is placed
    // apart from them and dispatched again ahead of a chunk following it that reads a slot both read written behind
    // its latest dispatch, so it may run more than once a frame: what it forms is formed again from what it reads. A
    // chunk following it uses what it formed from a slot only where it declares a read of that slot itself.
    Prepare
};

// The authored settings of one chunk beside its ports.
struct ChunkConfig {
    explicit ChunkConfig(dna3::LODRange lods_) :
        lods{lods_} {
    }

    // The source LODs the chunk evaluates the unit at: a chunk the same at several of them is
    // declared once, stating them all. Where the rig's plans list the compilation the chunk is in the plan of every LOD
    // of the rig at which the rig evaluates the fragment at one of its LODs (`Configuration::composition`) that the
    // set its chunk states holds: at none inside a gap of that set, and in no plan where no LOD of the rig is such.
    // dna3::kNoLOD: the chunk is not configured.
    dna3::LODRange lods;
    // The module's measure of the chunk's work (`Step::size`), comparable within one unit and LOD only.
    std::uint32_t size = 1u;
    StorePolicy store = StorePolicy::Compose;
    ChunkType type = ChunkType::Compute;
};

// What the rig knows about the (fragment, LOD) a compile is of, beside the fragment's data.
struct CompilationMetadata {
    // The id of the unit the compile fills (`CompilationId::unitId`): a chunk, or 0 for the Singleton unit.
    UnitId unitId;
    // The span of the set the fragment states for the chunk `unitId`, in its source LODs; dna3::kNoLOD for a chunk stating
    // none and for the Singleton unit.
    dna3::LODRange lods;
    // A count of the rig's LODs, not of the source LODs in `lods`: every dispatch of the unit names a LOD of the rig below it
    // (`Chunk::lod`): the number of the rig's LODs from LOD 0 through the last at which the rig evaluates the fragment at a LOD
    // of the span of the chunk's stated set, zero for a chunk holding none, at any LOD of the fragment for the Singleton unit.
    // Lanes at several of those LODs are evaluated in one frame, on as many threads, on the unit's one state: what a state keeps
    // per LOD - the lanes of a dispatch, what a Prepare chunk leaves - it keeps per LOD of the rig, `numLODs` of them, found by
    // `Chunk::lod`.
    std::uint32_t numLODs;
};

// Everything a module tells the plan about one (fragment, LOD), per chunk: its reads and writes by
// PersistentId, resolved to slots as they are declared so the module bakes them into its unit or, behind
// `commit`, keeps views of their lists for the unit's life, and its ChunkConfig. The chunks are the smallest pieces the module
// evaluates on its own, numbered 0..N-1 by the module in evaluation order, each a step of the plan of every LOD it is active
// at: a chunk may read what an earlier one writes, which it then follows, and two of one LOD may write one Transform slot,
// the later composing after the earlier; one reading what a later one writes, or two of one LOD writing one slot of
// another space, refuse the unit (ModuleRefused). Another unit's step may run between two chunks no such read or write
// ties. A declaration names a chunk already declared or the next one. The plan is built from these
// declarations alone: it calls no module and reads no unit. Joints are addressed per attribute. Made
// by the rig for each compile and handed to the module.
class RL5API_TYPE Ports {
private:
    explicit Ports(MemoryResource* memRes);

public:
    RL5API_MEMBER ~Ports();
    // Declares the objects `chunk` reads from `addressSpace`. The slot's value is an input of the
    // chunk, which runs after EVERY writer of the slot. With `after` it reads the slot at the stage of
    // the named unit types, as their writers left it with all they compose onto. Where a unit type
    // stands is what the writes of the rig's units of that type state through `after`, of any slot: the
    // chunk runs after every writer of the slot of a named type or of a type a named one stands after,
    // through any number of such statements, and before every writer of a type standing so after the
    // latest of the named ones, which composes onto what it read; where every writer of the slot is
    // past the stage it reads the neutral. The stage is that of the latest named type the rig has, a
    // writer whose own write names one it lacks staying past it: `after<Joints, Twist>` reads at
    // Twist's stage, and at Joints' on a rig without a twist. A writer of a type those statements do
    // not place on either side leaves the chunk's place undecided and the plan is refused (PortCycle),
    // as a joint group does under `after<Twist>` alone on a rig without a twist. So is a place the
    // writers' own order contradicts: a read never reorders writers. The types a rig has are those of its
    // published units: while the rig lists a unit of a named type that is not published and holds none, a unit whose
    // read's place is undecided is held back (`RigLogic::schedule`), and it is placed once
    // one is published, in whichever order the two were amended.
    RL5API_MEMBER Result read(std::uint32_t chunk,
                              AddressSpace addressSpace,
                              ConstArrayView<PersistentId> objects,
                              After after = After{});
    RL5API_MEMBER Result read(std::uint32_t chunk,
                              AddressSpace addressSpace,
                              ConstArrayView<PersistentId> joints,
                              ConstArrayView<JointAttribute> attributes,
                              After after = After{});
    // Declares slots `chunk` reads (`read`) or writes (`write`) in `addressSpace` that a declaration of this compile
    // resolved (`readSlots`, `writeSlots`, read into a table of the module's), or a `restore` read from its compiled
    // unit: slots the unit holds already, declared without resolving objects. A slot the space does not hold is refused
    // (ModuleRefused). `after` orders the read or the write as it orders one of objects.
    RL5API_MEMBER Result read(std::uint32_t chunk, AddressSpace addressSpace, ConstArrayView<Slot> slots, After after = After{});
    RL5API_MEMBER Result write(std::uint32_t chunk, AddressSpace addressSpace, ConstArrayView<Slot> slots, After after = After{});
    // Declares the objects `chunk` writes in `addressSpace`: an expander port into Control, a deformer
    // port into any other space, a module may declare both kinds. Outside Transform a slot has exactly
    // one writer, a second refused when the plan is built (SlotWrittenByModule). A Transform slot's
    // writers compose in an order no read decides: with `after` this write composes after every
    // write of the slot by a unit of the named types, in any fragment; two writers neither naming the
    // other's type run in the order the data fixes - the unit in the fragment whose table holds the
    // slot's object first, then by the unit's asset, fragment, LOD and unit type. The orders hold chunk by
    // chunk, so that first rule can order two chunks one way on one slot and the other way on another,
    // directly or through other co-writers; it then gives way to the rest of the data order. Two
    // writers each naming the other's type, or any other cycle of these orders, refuse the rig
    // (PortCycle). It makes nothing an input: `after` on a write says where the writer stands AMONG
    // the writers of the slots it declares.
    RL5API_MEMBER Result write(std::uint32_t chunk,
                               AddressSpace addressSpace,
                               ConstArrayView<PersistentId> objects,
                               After after = After{});
    RL5API_MEMBER Result write(std::uint32_t chunk,
                               AddressSpace addressSpace,
                               ConstArrayView<PersistentId> joints,
                               ConstArrayView<JointAttribute> attributes,
                               After after = After{});
    // Declares `chunk`'s settings, the whole ChunkConfig at once: a second call replaces the first. It is refused
    // (ModuleRefused) and declares nothing unless `lods.first <= config.lods.first <= config.lods.last <= lods.last`,
    // `lods` the compile's (`CompilationMetadata::lods`), and where `chunk` is past the next one or a
    // Prepare chunk states a store policy other than Compose.
    RL5API_MEMBER Result configure(std::uint32_t chunk, const ChunkConfig& config);
    // Packs every list of this compile to its final place, once: a read, a write or a configure behind it is refused
    // (ModuleRefused) whatever it names and declares nothing, a second call does nothing. A chunk declared and never
    // configured refuses it (ModuleRefused), and the refused call packs nothing. A compile that returns Ok without it is
    // committed as it returns, and refused (ModuleRefused) where it would be.
    RL5API_MEMBER Result commit();
    // The declarations so far, in declaration order; `chunks` is one past the highest chunk declared. A view of
    // slots taken ahead of `commit` is valid until the compile's next declaration or its commit; one taken behind
    // `commit` stands for the unit's life.
    RL5API_MEMBER std::uint32_t chunks() const;
    RL5API_MEMBER SlotList readSlots(std::uint32_t chunk, AddressSpace addressSpace) const;
    RL5API_MEMBER SlotList writeSlots(std::uint32_t chunk, AddressSpace addressSpace) const;
    // `chunk`'s settings as `configure` took them; past `chunks()` and of a chunk never configured, `lods` empty.
    RL5API_MEMBER ChunkConfig configuration(std::uint32_t chunk) const;
    // The first slot the reservation holds of `object`, kInvalidSlot where none: a lookup, no declaration.
    RL5API_MEMBER Slot slotOf(AddressSpace addressSpace, PersistentId object) const;
    // The first slot the reservation holds of the id table of `kind` in `addressSpace` at `unitId` of the compile's
    // fragment, kInvalidSlot where it holds none or an empty one: the table's entries follow it in table order, a
    // repeated id's slots too, which `slotOf` never answers. A base a reservation answers, every reservation of the
    // rig filled after it answers too.
    RL5API_MEMBER Slot slotBaseOf(AddressSpace addressSpace, ObjectType kind, UnitId unitId) const;

private:
    friend class RigLogic;
    friend struct PortsAccess;
    struct Impl;
    ScopedPtr<Impl, PolyAllocatorDestroy<Impl>> pImpl;
};

// What one `ComputeModule::compile` is handed, made by the rig for that call and valid only inside it: a module keeps
// no view and no pointer of it past the call but the views of its ports' lists taken behind `Ports::commit`. It holds what the
// call hands it and nothing else; `loaded` reads the one enumeration of the fragment the rig made for the call. Its
// members sit in this header, with no Impl: made on the rig's stack per call, it allocates nothing, and it is neither copied nor
// assigned.
class RL5API_TYPE CompileContext {
public:
    CompileContext(const CompileContext&) = delete;
    CompileContext& operator=(const CompileContext&) = delete;
    RL5API_MEMBER const Fragment& fragment() const;
    // The type of the unit the compile fills (`CompilationId`): the module's registered type at a chunk, or its
    // `ModuleMetadata::compiledSingletonUnitType` at id 0, its Singleton unit. The type alone tells the Singleton unit from
    // chunk 0, both at id 0 (`CompilationMetadata::unitId`).
    RL5API_MEMBER UnitType unitType() const;
    RL5API_MEMBER CompilationMetadata metadata() const;
    RL5API_MEMBER Ports* ports();
    // The unit of this compile's module the rig held published at (`unitType`, `unitId`) of the fragment when the
    // reservation was filled (`CompilationId`), its Singleton unit also where a compile of the same call made it ahead of the
    // fragment's chunks; null where it holds none, past the fragment's chunks and of any type but the two the module's units
    // are named by. The units at the compile's own `CompilationMetadata::unitId` and at the chunks whose sets hold no LOD
    // outside its set are the units this compile and theirs replace, never read. Read in place: the rig drops no unit of the
    // fragment while the reservation is open (`RigLogic::discard`).
    RL5API_MEMBER const ComputeUnit* published(UnitType unitType, UnitId unitId) const;
    // Whether every unit of `unitTypes` the fragment lists at `CompilationMetadata::unitId` is loaded; true where it lists none.
    RL5API_MEMBER bool loaded(ConstArrayView<UnitType> unitTypes) const;

private:
    friend class RigLogic;
    friend struct CompileContextAccess;

    CompileContext(const Fragment& fragment,
                   UnitType unitType,
                   const CompilationMetadata& metadata,
                   Ports* ports,
                   const ModuleUnits& published,
                   const ResidentUnits& units);

    const Fragment* fragment_;
    UnitType unitType_;
    const CompilationMetadata* metadata_;
    Ports* ports_;
    const ModuleUnits* published_;
    const ResidentUnits* units_;
};

// What the rig tells a module about one dispatch: the unit's consecutive chunks [begin, end) to evaluate in ascending
// order - one step of the plan, or steps standing directly behind one another, which the one call hands whole -, the
// LOD of the rig whose plan the dispatch is of, `lod`: the lanes to evaluate are those at it (`RigInstance::lod(lane) == lod`),
// `exclusive`, the plan's answer that each of the chunks, declaring a `StorePolicy` other than Compose, is in plan
// order the first writer at the LOD of every slot it writes (one writing none answers as the chunks beside it), so no slot it
// writes holds an earlier value of the frame: the same of every chunk of the call, telling nothing of the unit's chunks outside
// it or of writers behind them.
struct Chunk {
    std::uint32_t begin;
    std::uint32_t end;
    std::uint32_t lod;
    bool exclusive;
    // The LOD on the axis of the unit's source fragment, one of the LODs the chunks declared (`ChunkConfig::lods`).
    std::uint32_t sourceLOD;
};

// What one caller of an instance evaluates with, formed by the rig once an evaluate call: the `instance`, the
// caller's `buffer` - cache-line aligned, the unit's `poolBufferSize` floats at least, its content unspecified; where
// the unit states no pool buffer it may be NULL (Debug and sanitizer builds hand NULL) and is never read - and the
// caller's `thread` (`RigInstance::create`), whose part of the state the dispatch has to itself, and `lods`, the LODs
// of the instance's lanes as the call starts, the values `RigInstance::lod` gives, there so a dispatch reads them
// without a call. `lod(lane)` takes a lane of the instance (`lane < RigInstance::lanes()`); one past them is a caller
// defect, asserted, where `RigInstance::lod` gives 0. `carried()` is the dispatched unit's carried bytes
// (`ComputeUnitMetadata::carriedSize`), or NULL where the instance lays it none. A module keeps nothing of the pool
// past its evaluate.
class ComputePoolState {
public:
    ComputePoolState(RigInstance* instance_,
                     float* buffer_,
                     std::uint32_t thread_,
                     ConstArrayView<std::uint32_t> lods_,
                     char* carried_ = nullptr) :
        instanceOf{instance_},
        bufferBase{buffer_},
        threadIndex{thread_},
        lodOfLane{lods_},
        carriedBuffer{carried_} {
    }

    RigInstance* instance() {
        return instanceOf;
    }

    float* buffer() {
        return bufferBase;
    }

    std::uint32_t thread() const {
        return threadIndex;
    }

    std::uint32_t lod(std::uint32_t lane) const {
        assert(lane < lodOfLane.size());
        return lodOfLane[lane];
    }

    char* carried() {
        return carriedBuffer;
    }

private:
    friend class RigLogic;

    RigInstance* instanceOf;
    float* bufferBase;
    std::uint32_t threadIndex;
    ConstArrayView<std::uint32_t> lodOfLane;
    char* carriedBuffer;
};

// A compute unit's flags (combinable bits); a new flag is a bit.
enum class ComputeUnitFlags : std::uint32_t {
    None = 0,
    // Holds data its module's other compiles read: the rig publishes the unit though it declares no chunk. The kernels
    // evaluate slots; what a unit keeps for a later compile names an object by its PersistentId (an object with no slot,
    // a pose or a delta group, can only be an id).
    Kept = 1 << 0,
};

constexpr ComputeUnitFlags operator|(ComputeUnitFlags a, ComputeUnitFlags b) {
    return static_cast<ComputeUnitFlags>(static_cast<std::uint32_t>(a) | static_cast<std::uint32_t>(b));
}

constexpr bool anyOf(ComputeUnitFlags flags, ComputeUnitFlags query) {
    return (static_cast<std::uint32_t>(flags) & static_cast<std::uint32_t>(query)) != 0u;
}

// Floats of pool buffer one dispatch works in: `oneLane` at an instance of one lane; at several, at most
// `fixed + perLane x RigInstance::laneStride() + perVectorLane x` the lanes of the instance's whole vectors (its lane
// stride where the instruction set's lane kernels fit a vector to its lanes, none where they fit none: what a lane
// kernel's lane-indexed rows need) `+` where a vector fits, the longer of `tiled` (the rows a dispatch's tiled
// vectors add) and `perPanelLane x` the lanes a lane kernel's panel holds a column at (a pair of whole vectors, or the
// stride where shorter): one place, which a dispatch reads as its tile rows or as its panel, never as both at once.
// Never short of what the dispatch writes; all zero: none. A unit that writes past what it states is its author's defect: Debug,
// RL5_POISON_STATE_BUFFERS and address-sanitizer builds end the process at its dispatch where the write lands in the cache line
// behind the stated buffer; Release does not check, and the write lands in the next caller's block or past the last.
struct PoolBufferSize {
    std::size_t oneLane;
    std::size_t fixed;
    std::size_t perLane;
    std::size_t perVectorLane;
    std::size_t perPanelLane;
    std::size_t tiled;
};

// What a compiled unit states of itself.
// `carriedSize`: the bytes the unit keeps across the module calls of one evaluation (`ComputePoolState::carried`),
// raw storage the instance lays out at one lane alone, for a unit holding no state there, a place opening on a cache
// line and padded to whole cache lines; a place that would open past cache line 65,534 less the number of states the
// instance holds is not laid, its unit handed none. The bytes are the instance's and the place's, not the unit's: on
// an instance of one caller every unit's bytes open at one place, on one of several callers every unit has its own.
// So within one evaluation they hold what the unit wrote last until another unit's step writes the place, and
// nothing a unit may rely on from one evaluation to the next; after a rebind every byte is zero. A unit starts the
// lifetime of what it keeps there where it writes it and reads nothing there as a type it did not write it as. The
// first 16 bytes of a place are the name of whoever wrote any of it last, written and read as bytes: a unit writes
// its own name there with what it writes, and touches what lies behind them only under its own name. A unit writes
// within what it states, unchecked.
struct ComputeUnitMetadata {
    ComputeUnitFlags flags;
    PoolBufferSize poolBufferSize;
    std::size_t carriedSize;
};

// A module's compiled data for one (fragment, LOD), immutable from the end of `compile`: every later
// call takes it const. Each module defines its own subclass; the library never looks inside, asks it its `metadata`
// alone and hands the pointer back to its module. A finer compile of its module reads it in place, on any thread
// (`CompileContext::published`).
class RL5API_TYPE ComputeUnit {
public:
    // No flag and no pool buffer unless the module's subclass states otherwise; the same value from the end of the
    // unit's compile on, however often it is asked.
    RL5API_MEMBER virtual ComputeUnitMetadata metadata() const;

protected:
    RL5API_MEMBER virtual ~ComputeUnit();
};

// A module's mutable working state for one unit in one RigInstance, sized for its lanes and its threads. Each
// module defines its own subclass; the instance owns it, one per unit, and the rig hands it to `evaluate`.
// `compatible` answers whether the state could be kept for `unit` at `numLanes` as it is: a rebind keeps a
// compatible state, with everything it holds, for the unit that replaces the one it was made for,
// and remakes an incompatible one. It is asked only about a unit of the state's own (fragment, LOD)
// and unit type compiled by a module of the registration that made the state's module, so the state
// casts the unit to its module's own type, and with the lane count it was made for: `RigLogic::reconfigure`
// onto another lane count or thread count asks none and remakes every state. The default answers false:
// remade always.
class RL5API_TYPE ComputeState {
public:
    RL5API_MEMBER virtual bool compatible(const ComputeUnit* unit, Lane numLanes) const;

protected:
    RL5API_MEMBER virtual ~ComputeState();
};

// Derivative of a value a clamp holds (a PSD input or product, the [0, 1] of a raw control GUIToRaw
// writes, of an animated map or of an Interpolative RBF solver's pose weight) or a cut holds at zero (an
// RBF kernel's weight at or past its radius, an RBF pose weight at or below its threshold): zero as the
// forward value is held, or the slope of the value before it was held so an external solver keeps moving. A
// clamp holds a value past its bound and passes one on it, its slope with it, under either: a solve resting
// on a bound can leave it. A band of a conditional table its input lies outside, as the Differentiator's `BandEnd`
// reads the band, is zero under either.
// Chosen per Differentiator; a module reads it from the LocalJacobian it is handed.
enum class ClampSlope : std::uint8_t {
    Zero,
    Keep
};

// Which entry of a conditional table (GUIToRaw's, AnimatedMaps') passes its slope where the table's own input lies on
// the end of a band. The evaluation holds a band closed, from its lower end to its upper end with both, and takes the
// first entry holding the input of an interval group, the entries in a span on one input and one output: Taken reads
// the table so. UpperOpen reads a band without its upper end and LowerOpen without its lower end, the first entry of a
// group so holding the input passing its slope: the entry the evaluation takes for an input of the table just above
// the end under UpperOpen, just below it under LowerOpen, and a zero where it takes none there. A clamp judges the sum
// of the entries so read and passes one on its bound. So an output's row of a table's local Jacobian is the
// evaluation's next to the point with every input of that table moved that way together, where that output does not
// jump and its sum stands neither on a clamp's bound nor, under ClampSlope::Keep, past one; one input moved alone
// leaves the others on the entries the evaluation took. The reading is each table's, at the value of its own input,
// and never looks at a request's variables: it is no one-sided derivative with respect to a variable an earlier step
// passes on with a negative slope. Where GUIToRaw writes r = 1 - g and r stands on the end of a map's band, g rising
// moves r down, UpperOpen still reads the map's entry above r, and the Jacobian over g is the evaluation's next below
// g for that map. The evaluation is untouched and off a band's end the three agree.
enum class BandEnd : std::uint8_t {
    Taken,
    UpperOpen,
    LowerOpen
};

// A Differentiator made with a value outside either enumeration holds Zero or Taken in its place.
struct DerivativeOptions {
    ClampSlope clampSlope = ClampSlope::Zero;
    BandEnd bandEnd = BandEnd::Taken;
};

// The derivative path's counterpart of ComputeState: one per unit in one DifferentiationInstance,
// owned by the instance, handed to `differentiate` per declared chunk. The library part is the sink: one
// chunk's local Jacobian, d(write)/d(read), written entry by entry into its instance and composed into
// `DifferentiationInstance::jacobian`. A module derives to add the derivative's working memory.
// Derivable and pimpl at once, on purpose: the
// base stays one pointer wide so an integrator's derived classes survive library changes, and the entry
// storage never appears in a public header.
class RL5API_TYPE LocalJacobian {
protected:
    RL5API_MEMBER explicit LocalJacobian(MemoryResource* memRes);

public:
    RL5API_MEMBER virtual ~LocalJacobian();
    // An entry's `row` and `column` are its places in the chunk's write and read lists flattened to scalars,
    // which is what the rows and the columns of a local Jacobian are: spaces in AddressSpace order, slots in
    // declaration order, the components of a block in storage order (12 per joint of WorldTransform, 3 per
    // vertex of a geometry block); a scalar slot is one. A row or a column outside its list is a module defect,
    // refused with ModuleRefused; entries of one (row, column) add. A chunk adds the same entries in the same
    // order at every call, a zero where the lane's values give none, so the structure of a Jacobian is no
    // function of them: a call adding another entry than the first call of its request added at that place, one
    // more or one fewer, is refused the same way.
    RL5API_MEMBER Result add(std::uint32_t row, std::uint32_t column, float value);
    // The rotation the chunk multiplies into the quaternion slot whose x it writes at row `row` and whose y, z and w, the
    // three slots after it, at rows of its write list wherever it states them, as x, y, z, w at the lane's values: the
    // entries it adds on those rows are that rotation's, and the Differentiator composes them
    // with the slot's other writers by the product rule, in plan order. A chunk composing onto its slots states it of
    // every quad, in the same order at every call and whether or not its reads follow a variable; one storing its
    // quads outright (`overwrites`) states the rotation it stores, at which the slot's product starts anew, or none
    // where no step writes them after it. A stated zero, which a rotation that is no number is stated as, leaves
    // the slot's rows zero through every later writer. A request through a quad several steps write into, from the
    // last one storing it outright on, is refused with NotDifferentiable and the unit type of the one of them that
    // states no rotation of it. Module defects, their request refused with ModuleRefused: a row whose slot is not a
    // quaternion's x or whose three slots after it the chunk does not write, a quad one chunk states twice, and a call stating
    // another quad than the first call of its request did at that place, one more or one fewer. A null `rotation` is
    // NullArgument.
    RL5API_MEMBER Result multiply(std::uint32_t row, const float* rotation);
    // Where `slot` of `addressSpace` stands in the chunk being differentiated: `row` the place of a slot the chunk
    // writes, `column` of a slot the chunk reads. What a module asks whose unit keeps its slots and not their places
    // in its ports. All ones, as kInvalidSlot is of a slot, for a slot the chunk does not write, or does not read;
    // `add` refuses it. A slot the chunk's ports hold twice stands at one of its places.
    RL5API_MEMBER std::uint32_t row(AddressSpace addressSpace, Slot slot) const;
    RL5API_MEMBER std::uint32_t column(AddressSpace addressSpace, Slot slot) const;
    // Whether the chunk being differentiated stores the slots it writes outright: the plan's answer its `evaluate`
    // receives (`Chunk::exclusive`), or its own `StorePolicy::Overwrite`.
    RL5API_MEMBER bool overwrites() const;
    // The policy of the Differentiator this LocalJacobian serves, set when its instance made it.
    RL5API_MEMBER const DerivativeOptions& options() const;

private:
    friend class ComputeModule;
    friend class Differentiator;
    friend class DifferentiationInstance;
    struct Impl;
    ScopedPtr<Impl, PolyAllocatorDestroy<Impl>> pImpl;
};

// What a module states of itself, the same at every call.
struct ModuleMetadata {
    // The DNA3 unit types whose unit at a chunk gives `compile` there something to declare, the module's own ComputeUnit,
    // to decide, or to keep (`ComputeUnitFlags::Kept`) for its finer compiles, Constraints' jointIdTable: at a chunk where
    // the fragment lists no unit of any of them, loaded or not, `compile` declares nothing. A type read beside that unit and
    // never kept from (an id table its ports name) is not among them. The rig asks `compile` of a (fragment, chunk) only
    // where the fragment lists one of them at that chunk, so a type declared in excess costs a compile that declares nothing
    // and one left out loses the unit or what a finer compile reads.
    ConstArrayView<UnitType> unitTypes;
    // The unit type the module dumps and restores; zero: none, and neither `dump` nor `restore` is called.
    UnitType compiledUnitType;
    // The version of the module's compile output and of the records it dumps: a unit dumped at another number is refused
    // and compiles from source. It steps once between two engine submissions: a number that reached the engine in a
    // submitted changelist is never declared again with another record, and until then a changed declaration replaces the
    // record at the same number.
    std::uint32_t compiledFormat;
    // The block layout the module lays its units' blocks for under the Configuration the module was created with; zero:
    // none. Under the default `validate` a unit dumped under another word compiles from source; a module whose restore
    // lays a unit of another word again states that in its own `validate`.
    std::uint16_t blockLayout;
    // The DNA3 Singleton unit types the module reads into its Singleton unit of a fragment, what its compiles there read
    // of them, the same at every LOD; empty: it reads none so.
    ConstArrayView<UnitType> singletonUnitTypes;
    // The unit type naming the module's Singleton unit of a fragment, at unit id 0 (`CompilationId`), and the one it dumps and
    // restores that unit under, at `compiledFormat`; zero: none. A module stating `singletonUnitTypes` states one, the type
    // of no registered module and of no other module's Singleton unit: a rig over one that does not is refused at create
    // (`RigLogic::validate`: ModuleRefused, `data` = the module's unit type).
    UnitType compiledSingletonUnitType;
};

// What a fragment's compiled-metadata unit records of one module's dump: the compiledFormat and block layout its
// units were dumped at, and the storage type their typed values, where they hold any, were written in.
struct CompiledModuleMetadata {
    std::uint32_t compiledFormat;
    std::uint16_t blockLayout;
    FloatingPointType floatingPointType;
};

// The one contract every built-in and every extension implements, one instance per registered unit
// type and rig. All const: a module is shared code, every per-(fragment, LOD) byte lives in the
// unit and every per-instance byte in the state; a module compiles units of one fragment, or of
// several, on any number of threads at once, each into a unit of its own. A port names objects
// of any kind by id, the compiled fragment's or another's, and is UnknownObject for one in no id
// table the rig had reserved when the reservation was filled, a table not loaded or reserved since
// among them, as for a request no slot answers. What a module may write is its own declaration, the plan
// refusing only a conflict. A refused `compile` names its reason in the Result, a port's refusal as
// the port gave it.
class RL5API_TYPE ComputeModule {
public:
    RL5API_MEMBER virtual ~ComputeModule();

    // Makes and frees the unit `compile` fills, one per (fragment, LOD) of the module's unit type. A unit may be
    // destroyed on another thread than the one that compiled it - the one holding the plan it was amended into or
    // left into at a `RigLogic::schedule`, or the one destroying the rig - while the rig evaluates and reserves:
    // `destroyUnit` touches nothing but the unit.
    virtual ComputeUnit* createUnit(MemoryResource* memRes) const = 0;
    virtual void destroyUnit(ComputeUnit* unit, MemoryResource* memRes) const = 0;
    // Makes and frees `unit`'s ComputeState for an instance of `numLanes` and `numThreads`, `numThreads` at least 1: what
    // a chunk works in beyond `pool->buffer()` of `evaluate` is held once per thread, whatever the unit's chunks, and
    // what a Prepare chunk leaves for the chunks behind it once per LOD of the rig the unit is dispatched at
    // (`CompilationMetadata::numLODs`). RigInstance calls them at its create, rebind and reconfigure, never at evaluate. A module
    // that needs no working state returns null.
    virtual ComputeState* createState(const ComputeUnit* unit,
                                      Lane numLanes,
                                      std::uint32_t numThreads,
                                      MemoryResource* memRes) const = 0;
    virtual void destroyState(ComputeState* state, MemoryResource* memRes) const = 0;

    virtual ModuleMetadata metadata() const = 0;
    // Whether units this module dumped as `listed` records restore under `stated`, read as stated: Ok, or Adapted
    // where its restore lays them again at `stated`'s block layout or in `stated`'s storage type (the Joints and ML modules
    // either way, a Float `stated` and Half Float values or the reverse where this build holds half floats); else Damaged
    // (another compiledFormat), Configuration or Build (typed values in
    // another storage type than `stated` states that the module does not lay again in it; Build where this build lacks
    // the one `listed` states) or BlockLayout. A function of its two arguments
    // alone, whatever Configuration the module was created with: it reads no unit and makes nothing. The default holds `listed`
    // to `metadata()`, its block layout by the rule `ModuleMetadata::blockLayout` states, and its storage type where the compiled
    // unit type the module dumps holds typed values: a module whose block layout follows the Configuration overrides it.
    RL5API_MEMBER virtual CompilationStatus validate(const Configuration& stated, const CompiledModuleMetadata& listed) const;
    // Fills `unit` from the fragment's views, valid only inside the call, and declares its chunks: what
    // the plan is built from. A compile that reads a unit that is not Ready, at the context's `unitId` or at any
    // other id, answers NotResident: its unit stays uncompiled and is asked again once that unit arrives. A chunk's
    // ModuleRefused whose `data` names one of `ModuleMetadata::singletonUnitTypes` states that the module's Singleton unit it
    // read (`CompileContext::published`) lacks what the chunk names; any other refusal states nothing of that unit.
    virtual Result compile(CompileContext* context, ComputeUnit* unit) const = 0;
    // Writes the module's compiled unit `unit` into `fragment` as the compiled unit `key`, at unit version 0 (its
    // `compiledUnitType` at the chunk, or its `compiledSingletonUnitType` at id 0), replacing one held. `ports` holds what the
    // unit's compile declared, read through the same Ports a `restore` declares through: restore's mirror; it declares
    // nothing (each declaration refused as the call states it). Null `fragment` is NullArgument. A refusal may leave the
    // unit inserted and part written; `RigLogic::dump`, its caller, then reverts the fragment's image. The default
    // writes nothing and returns Ok.
    RL5API_MEMBER virtual Result dump(const ComputeUnit* unit, const Ports& ports, Fragment* fragment, n2io::UnitKey key) const;
    // Fills `unit` from the compiled unit Ready at `context->metadata().unitId` (of `compiledSingletonUnitType` where
    // `context->unitType()` is it, else of `compiledUnitType`), copied out of it, and declares its chunks as its
    // `compile` does, by slot; it reads no other unit, and the unit equals, byte for byte, the one `compile` of the
    // library that dumped it fills under the Configuration the compiled unit was compiled under, an Adapted unit at the
    // rig's block layout and storage type. The rig asks it in place of `compile` where the
    // fragment's compiled-metadata unit passes the Metadata check (`CompiledUnits::validate`) and `validate` states Ok
    // or Adapted of the module's listing under the rig's
    // Configuration; any refusal of it is followed by `compile`. A restored unit's slots are bounded to the id tables and objects
    // its compiled unit's slot lists name, where the rig reserves them, not to their writers: a slot another unit also writes is
    // refused when the plan is built, and the rig with it. Nor does a restore check that a unit's chunks read none of their
    // own writes: that a compiled unit equals the cook of its source is the Content check's (`CompiledUnits::validate`). The
    // default fills nothing and returns ModuleRefused.
    RL5API_MEMBER virtual Result restore(CompileContext* context, ComputeUnit* unit) const;
    // Runs the unit's chunks [chunk.begin, chunk.end), one or more consecutive chunks of one plan, over the lanes at
    // the rig's LOD `chunk.lod` with `state`, resolved by the rig per dispatch, never looked up by the module.
    // Dispatches of one unit run at once on several threads, each chunk once a frame per state and LOD of the rig it
    // serves there, and behind its
    // Prepare chunk: a chunk writes
    // into the state its `pool->thread()`'s part alone, and a Prepare chunk what the chunks behind it read.
    // Under `chunk.exclusive` they store outright. Transform has co-writers, composing in plan order onto what the
    // first writer stored, or onto the neutral a composing first writer finds the slot cleared to: a writer multiplies its
    // rotation into a quaternion rotation slot and adds its delta onto any other attribute. `pool`, never NULL, is the caller's.
    virtual void evaluate(const ComputeUnit* unit, ComputePoolState* pool, ComputeState* state, const Chunk& chunk) const = 0;
    // Makes and frees the LocalJacobian `differentiate` fills for `unit` in one DifferentiationInstance,
    // which calls them at its create and rebind, never at evaluate; the default makes the plain sink.
    RL5API_MEMBER virtual LocalJacobian* createLocalJacobian(const ComputeUnit* unit, MemoryResource* memRes) const;
    RL5API_MEMBER virtual void destroyLocalJacobian(LocalJacobian* jacobian, MemoryResource* memRes) const;
    // Writes `chunk`'s local Jacobian, d(writes)/d(reads) at `lane`'s current values, into `out`: of a
    // slot it composes onto, the derivative of the delta it adds, the writers' rows adding as their
    // deltas do, of a quaternion slot it multiplies a rotation into, that rotation's, stated through
    // `LocalJacobian::multiply`, and of a slot it stores outright (`LocalJacobian::overwrites`), the stored value's,
    // which replaces the rows the slot held. The default refuses with NotDifferentiable, so a module
    // that never differentiates overrides nothing.
    RL5API_MEMBER virtual Result differentiate(const RigInstance& instance,
                                               const ComputeUnit* unit,
                                               const ComputeState* state,
                                               std::uint32_t chunk,
                                               Lane lane,
                                               LocalJacobian* out) const;
};

// The rig instantiates an author's module at `RigLogic::create`, a type it cannot name, so the
// author supplies the two operations it cannot write. `context` is what was registered beside
// them (an extension backend's options, device and queue; the built-ins carry none and read
// `Configuration::cpu`); a creator returning null registers nothing. `config` is the caller's Configuration resolved: its
// `cpu` states the set, storage type and model `Configuration::active()` answers for the caller's, every other field
// as the caller handed it.
using ComputeModuleCreator = ComputeModule* (*)(const Configuration& config, const void* context, MemoryResource* memRes);
using ComputeModuleDestroyer = void (*)(ComputeModule* computeModule, MemoryResource* memRes);

// The module table a rig is built from: compute modules keyed by the DNA3 unit type each
// consumes and the backend it runs on, and the backend selection - one default for every unit
// type and the exceptions by unit type, CPU everywhere unless set. `create` makes an empty table,
// `builtins` one holding RigLogic 4's nine (GUIToRaw, PSD, ML, RBF, Joints, Twist, Swing,
// BlendShapeChannels, AnimatedMaps) and Constraints on the CPU backend with a null context, a rig built
// from it evaluating as RigLogic 4 does over the units RigLogic 4 has. Every module the library ships is a
// public triple under `rl5::modules` (`unitType`, `create`, `destroy`) the integrator adds, replaces or
// removes like any extension: the ten, and the mesh deformation three (JointHierarchy, BlendShapeTargets, Skinning) that
// `builtins` leaves out. A second registration of one (unit type, backend), or a second selection for one unit type, replaces the
// first; a unit type without a module on its selected backend runs its CPU module, and without one there is not compiled. Read
// and copied by RigLogic::create; the object need outlive only that call, each context must outlive the rig.
class RL5API_TYPE Modules {
private:
    explicit Modules(MemoryResource* memRes);

public:
    RL5API_MEMBER ~Modules();
    RL5API_MEMBER static Modules* create(MemoryResource* memRes = nullptr);
    RL5API_MEMBER static Modules* builtins(MemoryResource* memRes = nullptr);
    RL5API_MEMBER static void destroy(const Modules* instance);

    // Refuses with NullArgument a null creator or destroyer and the null unit type `UnitType{}`, which keys no module: no
    // unit's CompilationId is then the null id. A refusal leaves the table as it was.
    RL5API_MEMBER Result add(UnitType unitType,
                             Backend backend,
                             ComputeModuleCreator creator,
                             ComputeModuleDestroyer destroyer,
                             const void* context = nullptr);
    RL5API_MEMBER void remove(UnitType unitType, Backend backend);
    RL5API_MEMBER std::uint32_t length() const;

    RL5API_MEMBER void setBackend(Backend backend);
    RL5API_MEMBER void setBackend(UnitType unitType, Backend backend);
    RL5API_MEMBER Backend backend(UnitType unitType) const;
    // The representation a rig created over the table makes the units of `unitType`'s module in, for the rig's life:
    // Compiled, restored where the fragment's compiled form stands (`ComputeModule::restore`), else compiled from source;
    // Source, every unit compiled from source, a unit Ready only in its compiled form waiting (NotResident) for its source,
    // which the host fetches. A second call replaces the first; a type never set is Compiled.
    RL5API_MEMBER void setRepresentation(UnitType unitType, UnitRepresentation representation);
    RL5API_MEMBER UnitRepresentation representation(UnitType unitType) const;

private:
    friend class RigLogic;
    friend struct ModuleInstances;

    struct Impl;
    ScopedPtr<Impl, PolyAllocatorDestroy<Impl>> pImpl;
};

}  // namespace rl5

namespace pma {

template<>
struct DefaultInstanceCreator<rl5::Modules> {
    using type = FactoryCreate<rl5::Modules>;
};

template<>
struct DefaultInstanceDestroyer<rl5::Modules> {
    using type = FactoryDestroy<rl5::Modules>;
};

}  // namespace pma
