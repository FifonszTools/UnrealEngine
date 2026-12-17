// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "riglogic5/Defs.h"
#include "riglogic5/types/Aliases.h"

#include <cstdint>

namespace rl5 {

// The CPU backend's kernel variant, a ceiling: `Any` picks the widest one the build and the machine
// support, a set the build or the machine lacks runs the widest one below it that both support, or
// Scalar when no set they both support is at or below it (NEON and the x86 sets are two families: a
// set of the other family runs the widest one of this machine's family), and Scalar names the
// scalar kernels outright.
enum class InstructionSet : std::uint8_t {
    Any = 0,
    Scalar = 1,
    SSE = 2,
    AVX = 3,
    AVX512 = 4,
    NEON = 5
};

enum class FloatingPointType : std::uint8_t {
    Float,
    HalfFloat
};

// Which arm of the kernels a rig evaluates with and answers its local Jacobians with: Joints, Twist and
// Swing, Constraints and the ML network have both arms, RBF and the conditional table (GUI to raw,
// animated maps) the Precise one alone, under either request. `Precise` is the kernel's own
// arithmetic in a fixed order without contraction, bit-reproducible across machines of equal libm
// for one number of lanes; `Fast` fuses `a * b + c` where the hardware fuses and relaxes nothing
// else, which products fuse being the compiler's choice in each kernel, so its values reproduce for
// one build and one number of lanes. Across numbers of lanes, under Precise, a lane holds the bits a one-lane
// instance holds over the same inputs in GUI to raw, PSD, RBF, the blend shape channels, the animated maps and
// Constraints, and differs in the last bits in four places, and so does what is computed from them: where the
// instruction set has a lane tile, a lane vector crowded enough to run it sums a Joints linear row's and an ML
// network row's columns in storage order where one lane sums the residue classes of its unrolling, the two within
// 2 (n + 2) 2^-23 (sum |w x| + |b|) for a row of n columns, a later ML layer adding sum |w| times its inputs'
// difference, a LeakyReLU of parameter a multiplying a row's difference by at most max(1, |a|) and every other
// activation by at most 1; from two lanes, under every instruction set, Twist takes tdm's
// atan2 polynomial and rotation about its axis where one lane takes libm's atan2, sin and cos, an output within
// 1.6e-6 rad of rotation (3.6e-6 on a quaternion component); from two lanes, under every instruction set, Swing's
// power takes libm's sine and cosine of one angle one value at a time where one lane evaluates and element by element
// where two or more do, one sincos call on one side and two calls on the other, so the two hold the same bits only
// where the libm's sincos returns its sin's and cos's (glibc 2.28 on hardware with fused multiply-add does not), an
// output within 5.7e-6 on a quaternion component (2.3e-5 rad of rotation on an Euler slot). Fast instances of
// different numbers of lanes may differ besides in which products fuse;
// on hardware without fused multiply-add the two arms compute the same bits, and a local Jacobian,
// one lane of scalar code, fuses where the build's own target has one. The shared helpers a kernel calls (the tdm
// conversions) and the rest of the evaluation compile as the build environment sets, on every
// compiler. The arms are pinned with the toolchain's scoped floating point pragmas, and a build
// with those regions carries both. `Default` asks for no model by name: with the regions on it
// selects Precise, which `Configuration::active` answers; with the regions off (RL5_BUILD_WITH_FP_REGIONS off, and
// every MSVC before VS 2022) the kernels compile as the build's compiler flags set, neither
// promise above is the library's, and every request evaluates with that model and `Configuration::active`
// answers `Default`.
enum class FloatingPointModel : std::uint8_t {
    Default,
    Precise,
    Fast
};

// Representation the Transform space stores joint rotations in; a module whose kernel works in
// the other family converts on write, so every read, by PID, Binding or view, sees this one.
enum class RotationType : std::uint8_t {
    EulerAngles,
    Quaternions
};

// Read by the CPU built-ins only: the context their creators receive.
struct CPUOptions {
    InstructionSet instructionSet = InstructionSet::Any;
    // HalfFloat, named here, holds Joints and ML values in halves where the build has half floats and the processor
    // converts them (F16C on x86); otherwise Float runs, on the same instruction set.
    FloatingPointType floatingPointType = FloatingPointType::Float;
    FloatingPointModel floatingPointModel = FloatingPointModel::Precise;
    // Whether the kernels issue software prefetches: the one-lane Joints and ML network kernels for their weights
    // ahead of their loads, at the distance the kernels' constant sets per instruction set and value type, and the
    // RBF kernels for the next solver's record; off runs them as written, for a platform where the prefetch costs. The
    // one-lane Joints kernels' float-weight prefetch is compiled in by RL5_BUILD_WITH_PREFETCH alone: in a
    // build without it the flag is accepted and does nothing for them.
    bool prefetch = true;
};

// The set, storage type and model the kernels of a rig run.
struct ActiveFeatures {
    InstructionSet instructionSet;
    FloatingPointType floatingPointType;
    FloatingPointModel floatingPointModel;
};

// Plain data, read once by RigLogic::create and RigLogic::validate. Which modules a rig holds, built-in or not, and
// where each runs is the Modules table, not configuration.
struct RL5API_TYPE Configuration {
    // What every module of a rig made under this Configuration on this machine runs: no rig is made. It reads `cpu` alone.
    RL5API_MEMBER ActiveFeatures active() const;

    RotationType rotationType = RotationType::Quaternions;  // the representation the engine consumes
    // The runtime contract: an unpruned file is valid input, and dna3algo::PruneDeltas erases the
    // same rows and columns from a file at conversion time for a converter pipeline that runs it.
    // The pruning thresholds are inputs of a compile from source; a restored unit is taken as it was compiled. So a rig
    // whose thresholds differ from a cook's may hold restored units beside units it compiled from source, pruned at
    // different thresholds. A dump records the dumping rig's thresholds, for the units it restored too: the Content check
    // under them reports those of a cook made at others, which they do not compile to.
    float translationPruningThreshold = 0.0f;
    float rotationPruningThreshold = 0.0f;
    float scalePruningThreshold = 0.0f;
    // Default-constructed: raw controls are the inputs and the GUIToRaw built-in registers nothing.
    // The id (object kind GUI) of one of a resident fragment's GUI-to-raw mapping sets: the set's entries
    // are compiled from every resident fragment storing some, GUI controls are the inputs, and the raw
    // controls the entries name, with those of each unit whose fragment stores an entry of the set at its
    // id or coarser, are module-owned, a control so owned from two fragments refusing the rig
    // (SlotWrittenByModule); the raw controls of any other unit, every unit under a set with no
    // entries, stay the inputs; an id of another kind is an invalid Configuration.
    PersistentId guiMapping;
    // Default-constructed: the resident fragments are on one LOD axis, the rig's LOD count the largest one declares,
    // and a fragment declaring a smaller one is evaluated at the rig's LOD held to its own last.
    // The id (object kind Composition) of a composition a resident fragment holds, its compositions table loaded:
    // the rig's LOD axis is the composing asset's, the asset of that fragment, and the rig is made of the fragments
    // of that asset and of the member assets the composition names - the asset of every part its attachments and
    // correspondences name and every asset it stores a LOD map of. A member's fragment is evaluated at the rig's
    // LOD k as at its source LOD dna3algo::memberLodOf gives its asset there, held to the fragment's last LOD: a
    // composition storing no LOD map for it pairs it as no composition does. A fragment declaring no LOD count is
    // evaluated at no LOD. The members and their pairing are all the rig reads of the composition: its bindings
    // (attachments, followers) are not evaluated. An id of another kind, or one no resident fragment holds, is an
    // invalid Configuration.
    PersistentId composition;
    // Typed here, where an extension backend's options arrive as the context of `Modules::add`:
    // the built-ins are the library's, so their options live where the library can see them.
    CPUOptions cpu;
};

}  // namespace rl5
