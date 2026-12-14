// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "CQTest.h"
#include "Dom/JsonObject.h"
#include "Dom/JsonValue.h"
#include "Editor.h"
#include "EditorModeManager.h"
#include "Engine/SkeletalMesh.h"
#include "HAL/PlatformApplicationMisc.h"
#include "InteractiveToolManager.h"
#include "Misc/ScopeExit.h"
#include "Modules/ModuleManager.h"
#include "Selection/DynamicMeshElementSelectionMechanic.h"
#include "Selections/GeometrySelection.h"
#include "Serialization/JsonReader.h"
#include "Serialization/JsonSerializer.h"
#include "SkeletalMesh/SkinWeightsPaintTool.h"
#include "SkeletalMeshNotifier.h"
#include "Subsystems/AssetEditorSubsystem.h"
#include "Toolkits/AssetEditorToolkit.h"
#include "Tools/UEdMode.h"

IMPLEMENT_MODULE(FDefaultModuleImpl, SkeletalMeshModelingToolsCQTests)

namespace UE::SkeletalMeshModelingToolsCQTests
{
	// Case input data: SKM_Quinn_Simple (QAGame / Third Person template), bone thumb_03_l.
	static const TCHAR* MeshPath = TEXT("/Game/Characters/Mannequins/Meshes/SKM_Quinn_Simple.SKM_Quinn_Simple");
	static const FName CopyBone(TEXT("thumb_03_l"));
	// "A different set of vertices somewhere else on the mesh": vertices weighted to the right foot.
	static const FName PasteRegionBone(TEXT("foot_r"));
	static const FEditorModeID SkeletalMeshEditingModeId(TEXT("SkeletalMeshModelingToolsEditorMode"));
	static const TCHAR* SkinWeightsToolId = TEXT("BeginSkinWeightsPaintTool");
	static constexpr int32 NumPasteVertices = 16;
	static constexpr float WeightTolerance = 1.e-3f;

	static TMap<FName, float> ParseClipboardWeights(const FString& Clipboard, bool& bOutHasHeader)
	{
		TMap<FName, float> Result;
		bOutHasHeader = Clipboard.StartsWith(USkinWeightsPaintTool::CopyPasteWeightsIdentifier);
		if (!bOutHasHeader)
		{
			return Result;
		}
		TSharedPtr<FJsonValue> Parsed;
		TSharedRef<TJsonReader<>> Reader = TJsonReaderFactory<>::Create(Clipboard.RightChop(USkinWeightsPaintTool::CopyPasteWeightsIdentifier.Len()));
		if (FJsonSerializer::Deserialize(Reader, Parsed) && Parsed.IsValid())
		{
			for (const TSharedPtr<FJsonValue>& Entry : Parsed->AsArray())
			{
				const TSharedPtr<FJsonObject> Obj = Entry->AsObject();
				FString Name;
				double Weight = 0.0;
				if (Obj.IsValid() && Obj->TryGetStringField(TEXT("BoneName"), Name) && Obj->TryGetNumberField(TEXT("Weight"), Weight))
				{
					Result.Add(FName(Name), static_cast<float>(Weight));
				}
			}
		}
		return Result;
	}

	static UInteractiveToolManager* GetToolManager(USkeletalMesh* Mesh)
	{
		UAssetEditorSubsystem* AssetEditors = GEditor->GetEditorSubsystem<UAssetEditorSubsystem>();
		IAssetEditorInstance* Instance = AssetEditors ? AssetEditors->FindEditorForAsset(Mesh, false) : nullptr;
		if (!Instance)
		{
			return nullptr;
		}
		// The Skeletal Mesh Editor is an FAssetEditorToolkit (ISkeletalMeshEditor -> FPersonaAssetEditorToolkit).
		FAssetEditorToolkit* Toolkit = static_cast<FAssetEditorToolkit*>(Instance);
		UEdMode* Mode = Toolkit->GetEditorModeManager().GetActiveScriptableMode(SkeletalMeshEditingModeId);
		return Mode ? Mode->GetToolManager() : nullptr;
	}
}

TEST_CLASS_WITH_FLAGS_AND_TAGS(SkinWeights, "Animation.SkeletalMeshEditor", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter, "[Animation][SkeletalMeshEditor][SkinWeights]")
{
	AFTER_EACH()
	{
		using namespace UE::SkeletalMeshModelingToolsCQTests;
		// Postcondition (UE-TC-17805): leave the Skeletal Editor with no committed changes.
		if (USkeletalMesh* Mesh = FindObject<USkeletalMesh>(nullptr, MeshPath))
		{
			if (UInteractiveToolManager* ToolManager = GetToolManager(Mesh))
			{
				if (ToolManager->HasActiveTool(EToolSide::Left))
				{
					ToolManager->DeactivateTool(EToolSide::Left, EToolShutdownType::Cancel);
				}
			}
			GEditor->GetEditorSubsystem<UAssetEditorSubsystem>()->CloseAllEditorsForAsset(Mesh);
		}
	}

	/**
	 * UE-TC-17805: In the Skeletal Mesh Editor's Edit Skin Weights tool (Mesh mode), copying the weights of the vertices
	 * affected by thumb_03_l and pasting them onto a different vertex selection replaces the existing weights of the
	 * selected vertices with the copied bones and weights.
	 */
	TEST_METHOD_WITH_TAGS(CopyPasteReplacesSelectedVertexWeights, "[UE-TC-17805]")
	{
		using namespace UE::SkeletalMeshModelingToolsCQTests;
		using namespace UE::Geometry;

		USkeletalMesh* Mesh = LoadObject<USkeletalMesh>(nullptr, MeshPath);
		ASSERT_THAT(IsNotNull(Mesh, TEXT("SKM_Quinn_Simple loads")));
		const FReferenceSkeleton& RefSkeleton = Mesh->GetRefSkeleton();

		// Open the asset in the Skeletal Mesh Editor; the Editing Tools mode activates on open.
		UAssetEditorSubsystem* AssetEditors = GEditor->GetEditorSubsystem<UAssetEditorSubsystem>();
		ASSERT_THAT(IsTrue(AssetEditors->OpenEditorForAsset(Mesh), TEXT("Skeletal Mesh Editor opens for SKM_Quinn_Simple")));
		UInteractiveToolManager* ToolManager = GetToolManager(Mesh);
		ASSERT_THAT(IsNotNull(ToolManager, TEXT("Skeletal mesh Editing Tools mode is active and has a tool manager")));

		// Skin > Edit Skin Weights
		ASSERT_THAT(IsTrue(ToolManager->SelectActiveToolType(EToolSide::Left, SkinWeightsToolId), TEXT("Edit Skin Weights tool can be selected")));
		ASSERT_THAT(IsTrue(ToolManager->ActivateTool(EToolSide::Left), TEXT("Edit Skin Weights tool activates")));
		USkinWeightsPaintTool* Tool = Cast<USkinWeightsPaintTool>(ToolManager->GetActiveTool(EToolSide::Left));
		ASSERT_THAT(IsNotNull(Tool, TEXT("Active tool is the Edit Skin Weights tool")));

		// Weight Editing Mode: Mesh
		Tool->GetWeightToolProperties()->EditingMode = EWeightEditMode::Mesh;
		Tool->ToggleEditingMode();
		UDynamicMeshElementSelectionMechanic* Selection = Tool->GetMainSelectionMechanic();
		ASSERT_THAT(IsNotNull(Selection, TEXT("Tool has a mesh selection mechanic")));

		// Select thumb_03_l in the hierarchy (same notification the skeleton tree sends), then let the tool consume it.
		Tool->GetNotifier()->HandleNotification({ CopyBone }, ESkeletalMeshNotifyType::BonesSelected);
		Tool->Tick(0.016f);
		const int32 CopyBoneIndex = Tool->GetCurrentBoneIndex();
		ASSERT_THAT(IsTrue(CopyBoneIndex != INDEX_NONE && Tool->GetBoneNameFromIndex(CopyBoneIndex) == CopyBone, TEXT("thumb_03_l is the current bone")));

		// Edit Weights > Affected
		Tool->SelectAffected();
		const TArray<int32> SourceVertices = Selection->GetSelectedVertices();
		ASSERT_THAT(IsTrue(SourceVertices.Num() > 0, TEXT("Affected selects the vertices weighted to thumb_03_l")));

		// Independent expectation of what Copy should carry: the average weight per bone over the source vertices.
		TArray<int32> SourceBones;
		Tool->GetInfluences(SourceVertices, SourceBones);
		TMap<FName, float> ExpectedCopy;
		float ExpectedTotal = 0.f;
		for (const int32 Bone : SourceBones)
		{
			float Sum = 0.f;
			for (const int32 V : SourceVertices)
			{
				Sum += Tool->GetAverageWeightOnBone(Bone, { V });
			}
			ExpectedCopy.Add(Tool->GetBoneNameFromIndex(Bone), Sum);
			ExpectedTotal += Sum;
		}

		// Copy/Paste go through the system clipboard: keep what the user had there and put it back whenever the test
		// returns, including after a failed ASSERT_THAT.
		FString OriginalClipboard;
		FPlatformApplicationMisc::ClipboardPaste(OriginalClipboard);
		ON_SCOPE_EXIT
		{
			FPlatformApplicationMisc::ClipboardCopy(*OriginalClipboard);
		};

		// Edit Weights > Copy
		FPlatformApplicationMisc::ClipboardCopy(TEXT("CQTest clipboard sentinel"));
		Tool->CopyWeights();
		FString Clipboard;
		FPlatformApplicationMisc::ClipboardPaste(Clipboard);
		bool bHasHeader = false;
		const TMap<FName, float> Copied = ParseClipboardWeights(Clipboard, bHasHeader);
		ASSERT_THAT(IsTrue(bHasHeader, TEXT("Copy put skin weights on the clipboard")));
		ASSERT_THAT(IsTrue(Copied.Num() > 0, TEXT("Copied weights contain at least one bone")));
		TestRunner->TestTrue(TEXT("Copied weights include thumb_03_l"), Copied.Contains(CopyBone));
		{
			TArray<FString> Parts;
			for (const TPair<FName, float>& Pair : Copied)
			{
				Parts.Add(FString::Printf(TEXT("%s=%.4f"), *Pair.Key.ToString(), Pair.Value));
			}
			AddInfo(FString::Printf(TEXT("Copied from %d affected vertices of %s: %s (independent average check %s)"), SourceVertices.Num(), *CopyBone.ToString(),
				*FString::Join(Parts, TEXT(", ")), ExpectedCopy.Num() == Copied.Num() ? TEXT("applied") : TEXT("skipped: truncated")));
		}
		if (ExpectedCopy.Num() == Copied.Num() && ExpectedTotal > 0.f) // no truncation happened -> exact averages expected
		{
			for (const TPair<FName, float>& Pair : ExpectedCopy)
			{
				const float* Got = Copied.Find(Pair.Key);
				TestRunner->TestTrue(*FString::Printf(TEXT("Copied bone %s is on the clipboard"), *Pair.Key.ToString()), Got != nullptr);
				if (Got)
				{
					TestRunner->TestEqual(*FString::Printf(TEXT("Copied weight of %s is the average over the selected vertices"), *Pair.Key.ToString()),
						*Got, Pair.Value / ExpectedTotal, WeightTolerance);
				}
			}
		}

		// Select a different set of vertices elsewhere on the mesh: right-foot vertices that share no bone with the copy.
		const int32 PasteRegionIndex = RefSkeleton.FindBoneIndex(PasteRegionBone);
		ASSERT_THAT(IsTrue(PasteRegionIndex != INDEX_NONE && Tool->GetBoneNameFromIndex(PasteRegionIndex) == PasteRegionBone,
			TEXT("foot_r exists and tool bone indices match the reference skeleton")));
		TSet<int32> FootVertices;
		Tool->GetVerticesAffectedByBone(PasteRegionIndex, FootVertices);
		TArray<int32> TargetVertices;
		for (const int32 V : FootVertices)
		{
			TArray<int32> Bones;
			Tool->GetInfluences({ V }, Bones);
			const bool bSharesCopiedBone = Bones.ContainsByPredicate([Tool, &Copied](int32 B) { return Copied.Contains(Tool->GetBoneNameFromIndex(B)); });
			if (!bSharesCopiedBone && !SourceVertices.Contains(V))
			{
				TargetVertices.Add(V);
				if (TargetVertices.Num() == NumPasteVertices)
				{
					break;
				}
			}
		}
		ASSERT_THAT(AreEqual(NumPasteVertices, TargetVertices.Num(), TEXT("Found distinct target vertices")));
		FGeometrySelection TargetSelection;
		TargetSelection.InitializeTypes(EGeometryElementType::Vertex, EGeometryTopologyType::Triangle);
		for (const int32 V : TargetVertices)
		{
			TargetSelection.Selection.Add(FGeoSelectionID::MeshVertex(V).Encoded());
		}
		Selection->SetSelection(TargetSelection);
		ASSERT_THAT(AreEqual(NumPasteVertices, Selection->GetSelectedVertices().Num(), TEXT("Target vertices are selected")));

		// Edit Weights > Paste
		{
			TArray<int32> Before;
			Tool->GetInfluences({ TargetVertices[0] }, Before);
			AddInfo(FString::Printf(TEXT("Pasting onto %d foot_r vertices; vertex %d had %d influences before paste"), TargetVertices.Num(), TargetVertices[0], Before.Num()));
		}
		Tool->PasteWeights();

		// Expected: the copied bones and weights replace the existing weights on every selected vertex.
		TSet<FName> CopiedNames;
		Copied.GetKeys(CopiedNames);
		for (const int32 V : TargetVertices)
		{
			TArray<int32> Bones;
			Tool->GetInfluences({ V }, Bones);
			TSet<FName> BoneNames;
			for (const int32 B : Bones)
			{
				BoneNames.Add(Tool->GetBoneNameFromIndex(B));
			}
			TestRunner->TestTrue(*FString::Printf(TEXT("Vertex %d influences are exactly the copied bones (has %d, copied %d; old foot weights removed)"),
				V, BoneNames.Num(), CopiedNames.Num()), BoneNames.Num() == CopiedNames.Num() && BoneNames.Includes(CopiedNames));
			for (const TPair<FName, float>& Pair : Copied)
			{
				TestRunner->TestEqual(*FString::Printf(TEXT("Vertex %d weight on %s equals the copied weight"), V, *Pair.Key.ToString()),
					Tool->GetAverageWeightOnBone(RefSkeleton.FindBoneIndex(Pair.Key), { V }), Pair.Value, WeightTolerance);
			}
		}
	}
};
