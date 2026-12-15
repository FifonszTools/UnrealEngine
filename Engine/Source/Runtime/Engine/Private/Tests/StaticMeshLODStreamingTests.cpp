// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"

#if WITH_DEV_AUTOMATION_TESTS && WITH_EDITOR

#include "Engine/StaticMesh.h"
#include "HAL/IConsoleManager.h"
#include "Interfaces/ITargetPlatform.h"
#include "Interfaces/ITargetPlatformManagerModule.h"
#include "Misc/ScopeExit.h"
#include "StaticMeshLODGroup.h"
#include "UObject/Package.h"

/**
 * UStaticMesh::GetEnableLODStreaming for a cook platform: never with NeverStream, r.MeshStreaming 0 or a platform with editor-only data;
 * otherwise the mesh's LODStreaming setting, and for Default its LOD group's setting on that platform.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FStaticMeshEnableLODStreamingTest, "System.Engine.StaticMesh.EnableLODStreaming",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FStaticMeshEnableLODStreamingTest::RunTest(const FString& Parameters)
{
	ITargetPlatformManagerModule& TargetPlatformManager = GetTargetPlatformManagerRef();
	const ITargetPlatform* StreamingPlatform = nullptr;
	for (const ITargetPlatform* Platform : TargetPlatformManager.GetTargetPlatforms())
	{
		if (Platform->SupportsFeature(ETargetPlatformFeatures::MeshLODStreaming) && !Platform->HasEditorOnlyData())
		{
			StreamingPlatform = Platform;
			break;
		}
	}
	UTEST_NOT_NULL(TEXT("A cook platform supports mesh LOD streaming"), StreamingPlatform);
	const ITargetPlatform* EditorPlatform = TargetPlatformManager.GetRunningTargetPlatform();
	UTEST_TRUE(TEXT("The running platform has editor-only data"), EditorPlatform && EditorPlatform->HasEditorOnlyData());

	IConsoleVariable* MeshStreaming = IConsoleManager::Get().FindConsoleVariable(TEXT("r.MeshStreaming"));
	UTEST_NOT_NULL(TEXT("r.MeshStreaming exists"), MeshStreaming);
	// Writes below the variable's current priority are ignored, so they use at least that priority, under a tag of their own. On exit,
	// unsetting that tag removes the entry they added to the priority history (an existing entry of a single-value priority keeps its
	// own tag and only took their value), and what is still different is set back: the value, then the priority.
	const int32 SavedMeshStreaming = MeshStreaming->GetInt();
	const EConsoleVariableFlags SavedSetBy = EConsoleVariableFlags(MeshStreaming->GetFlags() & ECVF_SetByMask);
	const EConsoleVariableFlags SetBy = EConsoleVariableFlags(FMath::Max<uint32>(SavedSetBy, ECVF_SetByCode));
	const IConsoleVariable::FSetContext TestContext(SetBy, TEXT("StaticMeshLODStreamingTest"));
	{
		ON_SCOPE_EXIT
		{
			MeshStreaming->Unset(SetBy, TestContext.Tag);
			if (MeshStreaming->GetInt() != SavedMeshStreaming)
			{
				MeshStreaming->Set(SavedMeshStreaming, EConsoleVariableFlags(MeshStreaming->GetFlags() & ECVF_SetByMask));
			}
			MeshStreaming->SetFlags(EConsoleVariableFlags((MeshStreaming->GetFlags() & ~ECVF_SetByMask) | SavedSetBy));
		};
		MeshStreaming->Set(1, TestContext);
		UTEST_EQUAL(TEXT("r.MeshStreaming is set to 1"), MeshStreaming->GetInt(), 1);

		UStaticMesh* Mesh = NewObject<UStaticMesh>(GetTransientPackage(), NAME_None, RF_Transient);
		Mesh->NeverStream = false;

		Mesh->SetLODStreaming(EStaticMeshLODStreaming::Enabled);
		UTEST_TRUE(TEXT("Enabled streams on the cook platform"), Mesh->GetEnableLODStreaming(StreamingPlatform));
		UTEST_FALSE(TEXT("Nothing streams on a platform with editor-only data"), Mesh->GetEnableLODStreaming(EditorPlatform));

		Mesh->NeverStream = true;
		UTEST_FALSE(TEXT("NeverStream turns streaming off"), Mesh->GetEnableLODStreaming(StreamingPlatform));
		Mesh->NeverStream = false;

		MeshStreaming->Set(0, TestContext);
		UTEST_EQUAL(TEXT("r.MeshStreaming is set to 0"), MeshStreaming->GetInt(), 0);
		UTEST_FALSE(TEXT("r.MeshStreaming 0 turns streaming off"), Mesh->GetEnableLODStreaming(StreamingPlatform));
		MeshStreaming->Set(1, TestContext);

		Mesh->SetLODStreaming(EStaticMeshLODStreaming::Disabled);
		UTEST_FALSE(TEXT("Disabled doesn't stream"), Mesh->GetEnableLODStreaming(StreamingPlatform));

		Mesh->SetLODStreaming(EStaticMeshLODStreaming::Default);
		const bool bGroupStreams = StreamingPlatform->GetStaticMeshLODSettings().GetLODGroup(Mesh->GetLODGroup()).IsLODStreamingSupported();
		UTEST_EQUAL(TEXT("Default follows the LOD group on the cook platform"), Mesh->GetEnableLODStreaming(StreamingPlatform), bGroupStreams);
	}
	UTEST_EQUAL(TEXT("r.MeshStreaming gets its value back"), MeshStreaming->GetInt(), SavedMeshStreaming);
	UTEST_EQUAL(TEXT("r.MeshStreaming gets its priority back"), uint32(MeshStreaming->GetFlags() & ECVF_SetByMask), uint32(SavedSetBy));
	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS && WITH_EDITOR
