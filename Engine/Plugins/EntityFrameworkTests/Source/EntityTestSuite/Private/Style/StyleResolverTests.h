// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#if WITH_DEV_AUTOMATION_TESTS

#include "Containers/ArrayView.h"
#include "Misc/VersePath.h"

class FAutomationTestBase;
class UClass;

namespace verse
{
class entity;
}

namespace UE::SceneGraph::Style::Tests
{

/**
 * Checks, for every entity in the tree at Root and every one of StyleTypes, that FindImplementers and
 * ForEachImplementerInSubtree find what FindCascadedStyle finds for the entity, and that FindCascadedStyle walks on from
 * each implementer found as the cascade rules say, and that the overloads with Accept find what walking on with
 * FindCascadedStyle past the rejected implementers finds. Runs for the Verse code at CallerPath and for native code.
 */
void TestBatchedMatchesSingleBoth(FAutomationTestBase& Test, const TCHAR* Tree, verse::entity& Root,
	TConstArrayView<UClass*> StyleTypes, const UE::Core::FWeakVersePath& CallerPath);

} // namespace UE::SceneGraph::Style::Tests

#endif // WITH_DEV_AUTOMATION_TESTS
