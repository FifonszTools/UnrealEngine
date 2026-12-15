// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include <dna3tools/Report.h>

#include <dna3/Fragment.h>

#include <pma/MemoryResource.h>

namespace dna3tools {

// The tolerance the pass can judge with: finite and non-negative.
bool halfRotationToleranceValid(float tolerance);

// Rewrite every RBF solver that encodes a half rotation into one twist entry
// of form CounterRotation, deleting the solver, the poses and pose controls
// only it used, the delta-group columns (and the rows they alone drove)
// those controls fed and the expression phases those controls drive with
// the expressions every phase of which is one of them (what an RDF states
// of a pose's outputs); the twist entry lives in the solver's chunk, active
// over the same LOD prefix. The pattern: an Interpolative, always-normalizing
// TwistAngle solver driven by one joint's quaternion, its Linear kernels
// unclamped over the driver's range, whose every non-rest pose drives only
// the rotation of one co-located, co-oriented child of that joint about the
// solver's twist axis, by a fraction of the driver's twist that is
// consistent per sign of the twist angle and meets at the origin, a rest
// pose driving the output by no more than the law has at its target - such a
// solver evaluates as the twist does between its poses (a quaternion-authored
// output's rows through the legacy evaluator's normalized lerp, bending off
// the law between them, and a pose's weight under the weight threshold cut
// beside its neighbour) and holds its extreme pose beyond them, where the
// twist applies the fraction on; a pose driving more than one control, shared
// with another solver other than as the rest pose, listed twice, at another
// pose's twist angle, driving one row or one joint's rotation from two delta
// blocks, cut at the solver's weight threshold at its own target (the
// evaluator does not produce it there; a rest pose the solver alone lists, so
// cut under a threshold that is not negative, is cut throughout and judged as
// driving nothing; the scale itself is compared, so a pose within a float
// step above the threshold, which the evaluator's float weight may fall
// under, counts as produced), holding a target, scale, weight or row that is
// not finite or a scale times control weight, or a row times that, float does
// not hold, or whose control, or an expression phase it drives, anything
// else references (a PSD definition or another phase reading the phase, an
// expression listing it beside a phase of other drivers, a mesh the
// expression deforms) leaves the solver alone, as does a solver active off
// its chunk's prefix, a weight threshold that is not finite, a kernel radius,
// or two poses so close under it, that the condition of the evaluator's
// interpolation matrix of float kernels reaches the reciprocal of the square
// root of float's epsilon (a float inversion then keeps fewer than half its
// digits), poses driving the output's rotation from two delta blocks (the
// evaluator keeps the last written) or one joint's rotation in two families,
// an output joint or a driven row leaving the LOD axis before the solver, a
// swing reading the driver about another axis (the legacy evaluator lends
// such a twist the swing's axis) and an output joint whose rotation anything
// else drives - a twist or swing entry, another TwistAngle solver, a row of a
// control the solver does not own (the legacy evaluator summed them; a twist
// entry overwrites). The per-sign weights are the fractions the poses state,
// never snapped, so a source rig's authoring residue survives in them: a hand
// whose poses sit at -59.64 / 119.28 degrees yields 0.50301 / 0.00601 where a
// tool authoring the twist directly writes 0.5 / 0.0. `tolerance` bounds, in
// the rig's own units (translation unit, rotation unit, unit scale), every
// other row a pose may drive and what those rows make of a joint at every
// driver twist - Euler rows, which add between the poses, by the sum of their
// components' turns at the pose's weight; quaternion rows, which compose, by
// the sum over the solver's poses of each pose's rotation of the joint (its
// swing where the pose drives the output), a lerp past the cancellation
// counting as a half turn - and each pose's deviation from its sign's
// fraction; it must be finite and non-negative or the call refuses with
// nothing appended. A fragment without the pattern is left byte for byte as
// it was. Every TwistAngle solver appends one Report::Type::Rewrite entry to
// `report`: the rewrite with the driver, output, axis, derived weights, the
// largest residue it dropped and how far the solver is from the twist, or the
// reason the solver was left alone; a rest pose the rewritten solvers shared
// appends one more - removed with the residue its rows carried, or kept
// (still referenced) with the residue they keep - and each expression
// removed, or phase no expression lists, one Report::Type::Loss entry naming
// it; the joints the driver pass then moves to the LODs the twists are active at are
// one entry behind those (Report::Code::JointsRehomedToDriverLOD). An entry
// names the unit of each residue, measure and angle, a scale
// having none. How far the solver is from the twist, which the tolerance does
// not bound, is the largest angle between the two about the twist axis over
// the driver twists between the solver's extreme poses, and the angle at each
// half turn, the solver evaluated as the legacy evaluator evaluates it. False
// when the tolerance is invalid, conversionGated refuses the fragment or a
// rewrite step refuses; the fragment is
// then as it was (a rewrite runs as one transaction over every accepted
// candidate, restored from a capture taken before the first write; should
// that restore itself refuse - a defect - the fragment is unusable and must
// be discarded, and one further entry says so). A refused candidate is not a
// failure.
bool rewriteHalfRotations(dna3::Fragment& fragment, float tolerance, Report& report, pma::MemoryResource* memRes);

// rewriteHalfRotations, recording into a report of its own under a null
// `report`; false, reported, on a null `fragment`.
bool rewriteHalfRotationsAsTwists(dna3::Fragment* fragment,
                                  float tolerance,
                                  Report* report,
                                  pma::MemoryResource* memRes = nullptr);

}  // namespace dna3tools
