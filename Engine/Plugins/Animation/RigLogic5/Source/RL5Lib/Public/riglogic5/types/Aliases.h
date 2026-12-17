// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include <arrayview/ArrayView.h>
#include <arrayview/StringView.h>
#include <dna3/DNA.h>
#include <dna3/Fragment.h>
#include <dna3/Types.h>
#include <n2io/PersistentId.h>
#include <n2io/TypeDefs.h>
#include <pma/MemoryResource.h>
#include <pma/ScopedPtr.h>
#include <pma/resources/AlignedMemoryResource.h>
#include <pma/resources/ArenaMemoryResource.h>
#include <pma/resources/DefaultMemoryResource.h>
#include <tdm/TDM.h>

namespace rl5 {

// Explicit using-declarations only: a header-wide `using namespace` once broke a licensee whose
// own global names collided with a re-exported one.
using av::ArrayView;
using av::ConstArrayView;
using av::StringView;

using n2io::AssetId;
using n2io::DatabaseId;
using n2io::FragmentId;
using n2io::ObjectType;
using n2io::PersistentId;
using n2io::UnitId;
using n2io::UnitType;

using dna3::DNA;
using dna3::Fragment;
using dna3::JointAttribute;

using tdm::fquat;
using tdm::fvec3;
using tdm::fvec4;

using pma::AlignedMemoryResource;
using pma::ArenaMemoryResource;
using pma::DefaultInstanceCreator;
using pma::DefaultInstanceDestroyer;
using pma::DefaultMemoryResource;
using pma::Delete;
using pma::FactoryCreate;
using pma::FactoryDestroy;
using pma::makeScoped;
using pma::MemoryResource;
using pma::New;
using pma::PolyAllocatorDestroy;
using pma::ScopedPtr;

}  // namespace rl5
