// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "AnimStateTransitionNode.h"
#include "Animation/BlendProfile.h"
#include "Containers/Array.h"
#include "Misc/AutomationTest.h"
#include "Serialization/ObjectReader.h"
#include "Serialization/ObjectWriter.h"
#include "UObject/Package.h"
#include "UObject/UObjectGlobals.h"

#if WITH_DEV_AUTOMATION_TESTS

// A duplicate made before PostLoad must keep the blend profile of a node read from old data.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FAnimStateTransitionBlendProfileDuplicateBeforePostLoadTest, "Animation.AnimGraph.StateTransition.BlendProfile.DuplicateBeforePostLoad", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FAnimStateTransitionBlendProfileDuplicateBeforePostLoadTest::RunTest(const FString& Parameters)
{
	// The node only stores the pointer, so the profile needs no skeleton
	UBlendProfile* BlendProfile = NewObject<UBlendProfile>(GetTransientPackage(), NAME_None, RF_Transient);

	UAnimStateTransitionNode* SourceNode = NewObject<UAnimStateTransitionNode>(GetTransientPackage(), NAME_None, RF_Transient);
	PRAGMA_DISABLE_DEPRECATION_WARNINGS
	SourceNode->BlendProfile_DEPRECATED = BlendProfile;
	PRAGMA_ENABLE_DEPRECATION_WARNINGS

	// Write the node as old asset data holds it: only the deprecated property has the profile. A saving archive
	// writes a deprecated property only when it asks for deprecated properties.
	TArray<uint8> NodeData;
	FObjectWriter Writer(NodeData);
	Writer.SetPortFlags(Writer.GetPortFlags() | PPF_UseDeprecatedProperties);
	SourceNode->Serialize(Writer);

	// Give the reader the custom versions of the writer, so the version-dependent data reads back as it was written
	UAnimStateTransitionNode* LoadedNode = NewObject<UAnimStateTransitionNode>(GetTransientPackage(), NAME_None, RF_Transient);
	FObjectReader Reader(NodeData);
	Reader.SetCustomVersions(Writer.GetCustomVersions());
	LoadedNode->Serialize(Reader);
	if (TestFalse(TEXT("Node data read without error"), Reader.IsError()))
	{
		// Do not call PostLoad on the loaded node
		UAnimStateTransitionNode* DuplicateNode = DuplicateObject<UAnimStateTransitionNode>(LoadedNode, GetTransientPackage());
		TestTrue(TEXT("Duplicate made before PostLoad has the blend profile in its wrapper"), DuplicateNode->BlendProfileWrapper.GetBlendProfile() == BlendProfile);
		DuplicateNode->MarkAsGarbage();
	}

	LoadedNode->MarkAsGarbage();
	SourceNode->MarkAsGarbage();
	BlendProfile->MarkAsGarbage();
	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
