// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
#pragma once

// dna3tools::compareRDFReaders: reader-API equality check over
// rdf::RigDefinitionReader across every sub-reader, accumulating every
// divergence into a categorized Report.

#include "dna3tools/ReaderCompareCommon.h"

#include <rdf/AnimatedMapReader.h>
#include <rdf/Control.h>
#include <rdf/ControlReader.h>
#include <rdf/DNAJointGroupReader.h>
#include <rdf/Descriptor.h>
#include <rdf/DescriptorReader.h>
#include <rdf/FunctionReader.h>
#include <rdf/JointGroupReader.h>
#include <rdf/JointReader.h>
#include <rdf/LODReader.h>
#include <rdf/MeshReader.h>
#include <rdf/RegionReader.h>
#include <rdf/RigDefinitionReader.h>
#include <rdf/SplitJointsReader.h>
#include <rdf/SplitMapReader.h>
#include <rdf/types/Aliases.h>

#include <n2io/Macros.h>

N2IO_IGNORE_STDLIB_WARNINGS_PUSH
#include <algorithm>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>
N2IO_IGNORE_STDLIB_WARNINGS_POP

namespace dna3tools {
namespace detail {

void compareRDFDescriptor(Report& report, const rdf::DescriptorReader& a, const rdf::DescriptorReader& b);

void compareRDFJoint(Report& report, const rdf::JointReader& a, const rdf::JointReader& b);

void compareRDFControl(Report& report, const rdf::ControlReader& a, const rdf::ControlReader& b);

void compareRDFLOD(Report& report, const rdf::LODReader& a, const rdf::LODReader& b);

void compareRDFMesh(Report& report, const rdf::MeshReader& a, const rdf::MeshReader& b);

void compareRDFAnimatedMap(Report& report, const rdf::AnimatedMapReader& a, const rdf::AnimatedMapReader& b);

// Per expression record. A record's function index is a handle into its
// type's pool, which the export re-assigns in record order: a Split /
// Subtract / Sum / Phase record compares by the record its index resolves
// to - a differing index over the same record is Order on the index getter,
// a differing record Content on the getter that differs, an index outside
// its pool Content on the index getter unless both sides carry the same
// unresolvable index.
void compareRDFExpression(Report& report, const rdf::RigDefinitionReader& a, const rdf::RigDefinitionReader& b);

void compareRDFPSDDefinition(Report& report, const rdf::RigDefinitionReader& a, const rdf::RigDefinitionReader& b);

void compareRDFPSDNet(Report& report, const rdf::RigDefinitionReader& a, const rdf::RigDefinitionReader& b);

void compareRDFTwistSwing(Report& report, const rdf::RigDefinitionReader& a, const rdf::RigDefinitionReader& b);

void compareRDFRBF(Report& report, const rdf::RigDefinitionReader& a, const rdf::RigDefinitionReader& b);

// Joint groups / regions (index-exact), plus the region-derived DNA-joint-group
// view.
void compareRDFGroups(Report& report, const rdf::RigDefinitionReader& a, const rdf::RigDefinitionReader& b);

// Split joints / split maps (index-exact - schema-native).
void compareRDFSplits(Report& report, const rdf::RigDefinitionReader& a, const rdf::RigDefinitionReader& b);

// Split / subtract / sum / phase expression-function pools, each a multiset
// of records (operands as expression indices): the same records permuted is
// Order on the pool, a record on one side only is Content, so a dropped or
// duplicated record never passes.
void compareRDFFunctions(Report& report, const rdf::RigDefinitionReader& a, const rdf::RigDefinitionReader& b);

void compareRDFMaterials(Report& report, const rdf::RigDefinitionReader& a, const rdf::RigDefinitionReader& b);

void compareRDFAux(Report& report, const rdf::RigDefinitionReader& a, const rdf::RigDefinitionReader& b);

}  // namespace detail

// compareRDFReaders() itself is defined in src/dna3tools/Compare.cpp.

}  // namespace dna3tools
