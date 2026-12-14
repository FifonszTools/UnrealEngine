// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#if WITH_DEV_AUTOMATION_TESTS

#include "CharacterTattooBuilderTestUtils.h"
#include "Engine/TextureRenderTarget2D.h"
#include "MaterialDomain.h"
#include "Materials/Material.h"
#include "Materials/MaterialBuildData.h"
#include "Materials/MaterialInstanceDynamic.h"
#include "Misc/AutomationTest.h"
#include "Misc/Paths.h"
#include "TattooBuilder/CharacterTattooBuilderState.h"
#include "Tools/CharacterEditAssetLock.h"
#include "Tools/TattooBuilder/CharacterEditTattooBuilderTool.h"
#include "Tools/TattooBuilder/CharacterTattooBuilderConfig.h"
#include "UObject/StrongObjectPtr.h"

#if WITH_EDITOR
#include "Editor.h"
#include "Editor/TransBuffer.h"
#include "Materials/MaterialExpressionScalarParameter.h"
#include "Materials/MaterialExpressionTextureSampleParameter2D.h"
#endif

namespace UE::CharacterEditTools::Tattoo::Tests::ToolTests
{
	const FName ToolName = TEXT("TattooBuilder");

	/** A config of MakeTestConfig with small outputs, so the tests don't allocate 2K maps. */
	TStrongObjectPtr<UCharacterTattooBuilderConfig> MakeConfig(UTexture2D* InPresetTexture = nullptr)
	{
		TStrongObjectPtr<UCharacterTattooBuilderConfig> Config(MakeTestConfig(InPresetTexture));
		for (FCharacterTattooBuilderSurfaceConfig& ConfigSurface : Config->Surfaces)
		{
			ConfigSurface.OutputTextureResolution = ECharacterTattooBuilderResolution::Res256;
		}
		return Config;
	}

	TStrongObjectPtr<UCharacterEditTattooBuilderTool> MakeTool(UCharacterTattooBuilderConfig* InConfig, const FCharacterTattooBuilderState& InState = FCharacterTattooBuilderState(),
		FName InBodyId = NAME_None)
	{
		TStrongObjectPtr<UCharacterEditTattooBuilderTool> Tool(NewObject<UCharacterEditTattooBuilderTool>());
		FCharacterTattooBuilderToolInitParams Params;
		Params.Config = InConfig;
		Params.InitialState = InState;
		Params.BodyId = InBodyId;
		Params.ToolName = ToolName;
		Tool->Initialize(Params);
		return Tool;
	}

	/** A transient texture of the given size (the tool reads only its size and identity). */
	UTexture2D* MakeTexture(int32 InWidth, int32 InHeight)
	{
		UTexture2D* Texture = UTexture2D::CreateTransient(InWidth, InHeight, PF_B8G8R8A8);
		Texture->UpdateResource();
		return Texture;
	}

	FCharacterTattooBuilderUVPlacement MakePlacement(FName InSurface, const FVector2D& InCenter = FVector2D(0.5, 0.5), const FVector2D& InSize = FVector2D(0.2, 0.2))
	{
		FCharacterTattooBuilderUVPlacement Placement;
		Placement.Surface = InSurface;
		Placement.Center = InCenter;
		Placement.Size = InSize;
		return Placement;
	}

	TArray<FGuid> GetIds(TNotNull<const UCharacterEditTattooBuilderTool*> InTool)
	{
		TArray<FGuid> Ids;
		for (const FCharacterTattooBuilderLayer& Layer : InTool->GetLayers())
		{
			Ids.Add(Layer.Id);
		}
		return Ids;
	}

#if WITH_EDITOR
	/** Installs a private transaction buffer, so undo in the test can't consume or touch the editor's history. */
	class FScopedTestTransactionBuffer
	{
	public:
		FScopedTestTransactionBuffer()
		{
			if (GEditor == nullptr || GEditor->Trans.Get() == nullptr || GEditor->Trans->IsActive() || GIsTransacting)
			{
				return;
			}

			OriginalBuffer.Reset(GEditor->Trans.Get());
			TestBuffer.Reset(NewObject<UTransBuffer>(GetTransientPackage()));
			TestBuffer->SetFlags(RF_Transient);
			TestBuffer->Initialize(16 * 1024 * 1024);
			GEditor->Trans = TestBuffer.Get();
			bInstalled = true;
		}

		~FScopedTestTransactionBuffer()
		{
			if (bInstalled && GEditor != nullptr)
			{
				GEditor->Trans = OriginalBuffer.Get();
			}
		}

		bool IsValid() const
		{
			return bInstalled;
		}

		int32 GetQueueLength() const
		{
			return TestBuffer ? TestBuffer->GetQueueLength() : 0;
		}

	private:
		TStrongObjectPtr<UTransactor> OriginalBuffer;
		TStrongObjectPtr<UTransBuffer> TestBuffer;
		bool bInstalled = false;
	};
#endif

#if WITH_EDITOR
	/** A material with the 8 parameters of the skin material's tattoo branch (expression classes exist only with the editor). */
	TStrongObjectPtr<UMaterial> MakeTattooMaterial(UTexture* InDefaultTexture)
	{
		TStrongObjectPtr<UMaterial> Material(NewObject<UMaterial>(GetTransientPackage(), NAME_None, RF_Transient));
		for (const TCHAR* Name : { TEXT("Tattoos Base Color"), TEXT("Tattoos Regions 1"), TEXT("Tattoos Regions 2") })
		{
			UMaterialExpressionTextureSampleParameter2D* Expression = NewObject<UMaterialExpressionTextureSampleParameter2D>(Material.Get());
			Expression->ParameterName = Name;
			Expression->Texture = InDefaultTexture;
			Material->GetPartial<FMaterialBuildData>().GetExpressionCollection().AddExpression(Expression);
		}
		for (const TCHAR* Name : { TEXT("Tat 1"), TEXT("Tat 2"), TEXT("Tat 3"), TEXT("Tat 4"), TEXT("Tat 5") })
		{
			UMaterialExpressionScalarParameter* Expression = NewObject<UMaterialExpressionScalarParameter>(Material.Get());
			Expression->ParameterName = Name;
			Expression->DefaultValue = 0.5f;
			Material->GetPartial<FMaterialBuildData>().GetExpressionCollection().AddExpression(Expression);
		}
		Material->PostEditChange();
		return Material;
	}
#endif // WITH_EDITOR

	UTexture* GetTexture(TNotNull<const UMaterialInstanceDynamic*> InMaterial, FName InName)
	{
		UTexture* Value = nullptr;
		InMaterial->GetTextureParameterValue(FHashedMaterialParameterInfo(InName), Value);
		return Value;
	}

	float GetScalar(TNotNull<const UMaterialInstanceDynamic*> InMaterial, FName InName)
	{
		float Value = -1.f;
		InMaterial->GetScalarParameterValue(FHashedMaterialParameterInfo(InName), Value);
		return Value;
	}

	const FCharacterTattooBuilderSurfaceOutput* FindOutput(const TArray<FCharacterTattooBuilderSurfaceOutput>& InOutputs, FName InSurface)
	{
		return InOutputs.FindByPredicate([InSurface](const FCharacterTattooBuilderSurfaceOutput& InCandidate) { return InCandidate.Surface == InSurface; });
	}
	/** GetOutputs returns a copy: the result would point into a destroyed temporary. Keep the array in a local. */
	const FCharacterTattooBuilderSurfaceOutput* FindOutput(TArray<FCharacterTattooBuilderSurfaceOutput>&& InOutputs, FName InSurface) = delete;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCharacterTattooBuilderToolEditsTest, "CharacterCreationTools.TattooBuilder.Tool.Edits",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FCharacterTattooBuilderToolEditsTest::RunTest(const FString& Parameters)
{
	using namespace UE::CharacterEditTools::Tattoo::Tests;
	using namespace UE::CharacterEditTools::Tattoo::Tests::ToolTests;

#if WITH_EDITOR
	// Commits open transactions: keep them out of the editor's undo history.
	FScopedTestTransactionBuffer Buffer;
#endif

	UTexture2D* Wide = MakeTexture(8, 4);
	UTexture2D* Square = MakeTexture(4, 4);
	TStrongObjectPtr<UCharacterTattooBuilderConfig> Config = MakeConfig(Square);
	Config->Presets[0].DefaultOpacity = 0.75f;
	Config->Presets[0].DefaultRotationDegrees = 10.f;
	TStrongObjectPtr<UCharacterEditTattooBuilderTool> Tool = MakeTool(Config.Get());

	int32 Commits = 0;
	int32 Changes = 0;
	Tool->OnCommitted.AddLambda([&Commits](FConstStructView) { ++Commits; });
	Tool->OnChanged.AddLambda([&Changes](FConstStructView) { ++Changes; });

	const TArray<FCharacterTattooBuilderSurfaceOutput> Outputs = Tool->GetOutputs();
	TestEqual(TEXT("Outputs per surface"), Outputs.Num(), 2);
	const FCharacterTattooBuilderSurfaceOutput* Face = FindOutput(Outputs, FaceSurface);
	if (!TestNotNull(TEXT("Face output"), Face))
	{
		Tool->Shutdown();
		return false;
	}
	if (!TestTrue(TEXT("Face output targets exist at the output resolution"), Face->Color && Face->Alpha && Face->Color->SizeX == 256 && Face->Alpha->SizeY == 256))
	{
		Tool->Shutdown();
		return false;
	}
	// Compact8 (the default) unless the RHI lacks typed R8/R8G8B8A8 UAV stores (then Float16).
	const bool bCompact = Face->Color->OverrideFormat == PF_R8G8B8A8;
	TestTrue(TEXT("Outputs are Compact8 (RGBA8 sRGB colour without a UAV + R8 coverage with one) or Float16 (RGBA16F UAV targets)"), bCompact
		? Face->Color->IsSRGB() && !Face->Color->bCanCreateUAV && Face->Alpha->RenderTargetFormat == RTF_R8 && Face->Alpha->bCanCreateUAV
		: Face->Color->RenderTargetFormat == RTF_RGBA16f && Face->Color->bCanCreateUAV && Face->Alpha->RenderTargetFormat == RTF_RGBA16f);
	TestEqual(TEXT("The active surface starts on the first surface"), Tool->GetActiveSurface(), BodySurface);

	// AddUVLayer
	FText Error;
	const FGuid A = Tool->AddUVLayer(Wide, MakePlacement(FaceSurface, FVector2D(0.3, 0.4), FVector2D(0.2, 0.9)), /*bInMatchTextureAspect*/ true, Error);
	TestTrue(FString::Printf(TEXT("AddUVLayer succeeds (%s)"), *Error.ToString()), A.IsValid());
	FCharacterTattooBuilderLayer Layer;
	TestTrue(TEXT("The new layer is found"), Tool->GetLayer(A, Layer));
	TestEqual(TEXT("Height follows the texture aspect"), Layer.UV.Size.Y, 0.1, 1e-9);
	TestEqual(TEXT("Name is the artwork asset name"), Layer.Name, Wide->GetName());
	TestEqual(TEXT("The new layer is selected"), Tool->GetSelectedLayer(), A);
	TestEqual(TEXT("The active surface follows the new layer"), Tool->GetActiveSurface(), FaceSurface);
	TestEqual(TEXT("One commit per committing setter"), Commits, 1);
	TestTrue(TEXT("The commit reached the committed state"), Tool->GetState() == Tool->GetWorkingState() && !Tool->HasUncommittedChanges());

	const FGuid B = Tool->AddUVLayer(Square, MakePlacement(BodySurface), false, Error);
	if (!TestTrue(TEXT("The second layer exists before checking its placement"), B.IsValid() && Tool->GetLayers().IsValidIndex(1)))
	{
		Tool->Shutdown();
		return false;
	}
	TestEqual(TEXT("New layers go on top"), Tool->GetLayerIndex(B), 1);
	TestEqual(TEXT("Without aspect matching the size is kept"), Tool->GetLayers()[1].UV.Size, FVector2D(0.2, 0.2));

	// Refusals leave the state unchanged and say why.
	const FCharacterTattooBuilderState BeforeRefusals = Tool->GetState();
	const int32 CommitsBeforeRefusals = Commits;
	auto ExpectRefused = [this, &Tool, &BeforeRefusals](const TCHAR* InWhat, bool bInSucceeded, const FText& InError, const TCHAR* InExpected)
	{
		TestFalse(InWhat, bInSucceeded);
		TestTrue(FString::Printf(TEXT("%s: error '%s' mentions '%s'"), InWhat, *InError.ToString(), InExpected), InError.ToString().Contains(InExpected));
		TestTrue(FString::Printf(TEXT("%s: state unchanged"), InWhat), Tool->GetState() == BeforeRefusals && Tool->GetWorkingState() == BeforeRefusals);
		// GetLastError is the scripts' only refusal channel; every refusal sets it.
		TestEqual(FString::Printf(TEXT("%s: GetLastError holds the refusal"), InWhat), Tool->GetLastError().ToString(), InError.ToString());
	};
	ExpectRefused(TEXT("Null artwork"), Tool->AddUVLayer(nullptr, MakePlacement(FaceSurface), false, Error).IsValid(), Error, TEXT("needs an artwork"));
	ExpectRefused(TEXT("Unknown surface"), Tool->AddUVLayer(Square, MakePlacement(TEXT("Chest")), false, Error).IsValid(), Error, TEXT("surface 'Chest'"));
	ExpectRefused(TEXT("Size above the limit"), Tool->AddUVLayer(Square, MakePlacement(FaceSurface, FVector2D(0.5, 0.5), FVector2D(5.0, 0.2)), false, Error).IsValid(), Error, TEXT("must be between"));
	ExpectRefused(TEXT("Size below the limit"), Tool->AddUVLayer(Square, MakePlacement(FaceSurface, FVector2D(0.5, 0.5), FVector2D(0.0005, 0.2)), false, Error).IsValid(), Error, TEXT("must be between"));
	ExpectRefused(TEXT("NaN centre"), Tool->AddUVLayer(Square, MakePlacement(FaceSurface, FVector2D(std::numeric_limits<double>::quiet_NaN(), 0.5)), false, Error).IsValid(), Error, TEXT("finite"));
	ExpectRefused(TEXT("Opacity above 1"), Tool->SetLayerOpacity(A, 1.4f, Error), Error, TEXT("Opacity 1.4 of layer '"));
	ExpectRefused(TEXT("Unknown layer"), Tool->RemoveLayer(FGuid::NewGuid(), Error), Error, TEXT("no tattoo layer with Id"));
	ExpectRefused(TEXT("Empty name"), Tool->RenameLayer(A, TEXT("  "), Error), Error, TEXT("empty name"));
	ExpectRefused(TEXT("Unknown preset"), Tool->AddPresetLayer(TEXT("Nope"), FaceSurface, FVector2D(0.5, 0.5), Error).IsValid(), Error, TEXT("TestPreset"));
	FCharacterTattooBuilderLayer AsStamp = Tool->GetLayers()[0];
	AsStamp.Kind = ECharacterTattooBuilderLayerKind::Stamp;
	ExpectRefused(TEXT("Kind change"), Tool->SetLayer(AsStamp, Error), Error, TEXT("can't change its kind"));
	// Stamps need skin geometry, which this config's surfaces (no surface data) don't have; Tool.Stamps covers the rest.
	ExpectRefused(TEXT("Stamps without skin geometry"), Tool->AddStamp(Square, FCharacterTattooBuilderSurfaceAnchor(), FVector2D(5.0, 5.0), 0.f, 0.f, Error).IsValid(), Error, TEXT("need skin geometry"));
	TestEqual(TEXT("GetLastError holds the refusal (C2)"), Tool->GetLastError().ToString(), Error.ToString());
	ExpectRefused(TEXT("Anchors without skin geometry"), Tool->MakeAnchorFromUV(FaceSurface, FVector2D(0.5, 0.5), AsStamp.Stamp.Anchor, Error), Error, TEXT("need skin geometry"));
	// The outfit is hidden through the host's service (Tool.Wardrobe covers it); without one the request is refused.
	ExpectRefused(TEXT("Wardrobe without a host service"), Tool->SetWardrobeHidden(true, Error), Error, TEXT("outfit visibility service"));
	TestFalse(TEXT("TraceSkin hits nothing without skin geometry"), Tool->TraceSkin(FVector::ZeroVector, FVector::ForwardVector).bHit);
	TestEqual(TEXT("Refusals don't commit"), Commits, CommitsBeforeRefusals);
	FText SelectError;
	TestTrue(TEXT("A successful call (SetSelectedLayer) clears GetLastError (review M12)"), Tool->SetSelectedLayer(FGuid(), SelectError) && Tool->GetLastError().IsEmpty());

	// Limits come from the config.
	Config->Limits.MaxLayers = 3;
	const FGuid C = Tool->AddUVLayer(Square, MakePlacement(FaceSurface, FVector2D(0.6, 0.6)), false, Error);
	TestTrue(TEXT("The third layer fits"), C.IsValid());
	TestFalse(TEXT("MaxLayers is enforced"), Tool->AddUVLayer(Square, MakePlacement(FaceSurface), false, Error).IsValid());
	TestTrue(TEXT("MaxLayers error"), Error.ToString().Contains(TEXT("maximum of 3")));
	TestFalse(TEXT("Duplicate respects MaxLayers"), Tool->DuplicateLayer(A, Error).IsValid());
	Config->Limits.MaxLayers = 64;

	// Duplicate: inserted after the source with a new Id, " copy" and the UV offset; selected.
	const FCharacterTattooBuilderLayer Source = Tool->GetLayers()[0];
	const FGuid D = Tool->DuplicateLayer(A, Error);
	TestTrue(TEXT("Duplicate succeeds"), D.IsValid() && D != A);
	TestEqual(TEXT("Duplicate sits right above its source"), Tool->GetLayerIndex(D), 1);
	if (Tool->GetLayer(D, Layer))
	{
		TestEqual(TEXT("Duplicate name"), Layer.Name, Source.Name + TEXT(" copy"));
		TestEqual(TEXT("Duplicate offset"), Layer.UV.Center, Source.UV.Center + FVector2D(0.015f, 0.015f));
		TestTrue(TEXT("Duplicate keeps the artwork"), Layer.Artwork == Source.Artwork);
	}
	TestEqual(TEXT("The duplicate is selected"), Tool->GetSelectedLayer(), D);

	// Ids are stable across reorders.
	const TArray<FGuid> BeforeMove = GetIds(Tool.Get());
	TestTrue(TEXT("Move to the top"), Tool->MoveLayer(A, 3, Error));
	TestTrue(TEXT("No note for an index in range"), Error.IsEmpty());
	TestEqual(TEXT("Moved layer index"), Tool->GetLayerIndex(A), 3);
	TestTrue(TEXT("Clamped move succeeds"), Tool->MoveLayer(A, -5, Error));
	TestTrue(TEXT("Clamped move says so"), Error.ToString().Contains(TEXT("outside 0..3")));
	TestEqual(TEXT("Clamped to the bottom"), Tool->GetLayerIndex(A), 0);
	const TArray<FGuid> AfterMove = GetIds(Tool.Get());
	TestTrue(TEXT("Same Ids, same order after moving back"), AfterMove == BeforeMove);

	// Property setters.
	TestTrue(TEXT("Rename"), Tool->RenameLayer(A, TEXT(" Rose "), Error));
	TestTrue(TEXT("Opacity"), Tool->SetLayerOpacity(A, 0.25f, Error));
	TestTrue(TEXT("Visibility"), Tool->SetLayerVisible(A, false, Error));
	TestTrue(TEXT("Aspect lock"), Tool->SetAspectLocked(A, true, Error));
	TestTrue(TEXT("Texture"), Tool->SetLayerTexture(A, Square, Error));
	FCharacterTattooBuilderUVPlacement Moved = MakePlacement(BodySurface, FVector2D(0.1, 0.9), FVector2D(0.3, 0.3));
	Moved.RotationDegrees = 45.f;
	TestTrue(TEXT("Placement (to another surface)"), Tool->SetUVPlacement(A, Moved, Error));
	if (Tool->GetLayer(A, Layer))
	{
		TestEqual(TEXT("Renamed (trimmed)"), Layer.Name, FString(TEXT("Rose")));
		TestEqual(TEXT("Opacity set"), Layer.Opacity, 0.25f);
		TestFalse(TEXT("Hidden"), Layer.bVisible);
		TestTrue(TEXT("Texture set"), Layer.Artwork == Square);
		TestTrue(TEXT("Placement set"), Layer.UV == Moved);
	}
	FCharacterTattooBuilderLayer Whole = Layer;
	Whole.Opacity = 0.5f;
	Whole.bVisible = true;
	TestTrue(TEXT("SetLayer replaces the whole layer"), Tool->SetLayer(Whole, Error));
	TestTrue(TEXT("SetLayer result"), Tool->GetLayer(A, Layer) && Layer == Whole);

	// Texture swap with the ratio locked: width kept, height follows the artwork.
	TestTrue(TEXT("Swap to the wide texture"), Tool->SetLayerTexture(A, Wide, Error));
	TestTrue(TEXT("Locked swap keeps width, height follows"), Tool->GetLayer(A, Layer) && FMath::IsNearlyEqual(Layer.UV.Size.X, 0.3) && FMath::IsNearlyEqual(Layer.UV.Size.Y, 0.15));

	// Presets.
	const FGuid P = Tool->AddPresetLayer(TEXT("TestPreset"), FaceSurface, FVector2D(0.5, 0.5), Error);
	TestTrue(TEXT("AddPresetLayer"), P.IsValid());
	if (Tool->GetLayer(P, Layer))
	{
		TestEqual(TEXT("Preset width"), Layer.UV.Size.X, 0.15, 1e-6);
		TestEqual(TEXT("Preset height follows the (square) texture"), Layer.UV.Size.Y, 0.15, 1e-6);
		TestEqual(TEXT("Preset opacity"), Layer.Opacity, 0.75f);
		TestEqual(TEXT("Preset rotation"), Layer.UV.RotationDegrees, 10.f);
		TestEqual(TEXT("Preset name"), Layer.Name, FString(TEXT("Test Preset")));
		TestTrue(TEXT("Preset texture"), Layer.Artwork == Square);
	}
	TestEqual(TEXT("Presets of a category"), Tool->GetPresets(TEXT("Tattoo")).Num(), 1);
	TestEqual(TEXT("Presets of another category"), Tool->GetPresets(TEXT("Scar")).Num(), 0);
	TestEqual(TEXT("Tags"), Tool->GetTags().Num(), 2);

	// Removing the selected layer clears the selection.
	TestEqual(TEXT("The preset layer is selected"), Tool->GetSelectedLayer(), P);
	TestTrue(TEXT("Remove"), Tool->RemoveLayer(P, Error));
	TestFalse(TEXT("Removing the selected layer clears the selection"), Tool->GetSelectedLayer().IsValid());
	TestEqual(TEXT("Removed"), Tool->GetLayerIndex(P), static_cast<int32>(INDEX_NONE));

	// Whole-state edits.
	const FCharacterTattooBuilderState Snapshot = Tool->GetState();
	TestTrue(TEXT("SetState to empty"), Tool->SetState(FCharacterTattooBuilderState(), Error));
	TestEqual(TEXT("Empty after SetState"), Tool->GetLayers().Num(), 0);
	FCharacterTattooBuilderState Bad = Snapshot;
	Bad.Layers[0].UV.Surface = TEXT("Chest");
	TestFalse(TEXT("SetState validates against the config"), Tool->SetState(Bad, Error));
	TestTrue(TEXT("SetState back"), Tool->SetState(Snapshot, Error));
	TestTrue(TEXT("SetState restores the same state"), Tool->GetState() == Snapshot);

	// Batches commit once.
	const int32 CommitsBeforeBatch = Commits;
	Tool->BeginEdit(FText::FromString(TEXT("Batch")));
	Tool->BeginEdit(FText::FromString(TEXT("Nested")));
	TestTrue(TEXT("Batched setter 1"), Tool->SetLayerOpacity(A, 0.9f, Error));
	Tool->EndEdit();
	TestTrue(TEXT("Batched setter 2"), Tool->SetLayerVisible(B, false, Error));
	TestTrue(TEXT("Inside a batch nothing is committed"), Tool->HasUncommittedChanges());
	TestEqual(TEXT("Inside a batch OnCommitted waits"), Commits, CommitsBeforeBatch);
	Tool->EndEdit();
	TestEqual(TEXT("A batch commits once"), Commits, CommitsBeforeBatch + 1);
	TestFalse(TEXT("A batch commits everything"), Tool->HasUncommittedChanges());
	Tool->BeginEdit(FText::GetEmpty());
	Tool->EndEdit();
	TestEqual(TEXT("An empty batch commits nothing"), Commits, CommitsBeforeBatch + 1);

	// Live edits.
	FCharacterTattooBuilderLayer Live = Tool->GetLayers()[0];
	const FCharacterTattooBuilderLayer Committed = Live;
	Live.UV.Center += FVector2D(0.1, 0.0);
	const int32 ChangesBeforePreview = Changes;
	TestTrue(TEXT("PreviewLayer"), Tool->PreviewLayer(Live, Error));
	TestTrue(TEXT("PreviewLayer changes the working state only"), Tool->HasUncommittedChanges() && Tool->GetState().Layers[0] == Committed);
	TestTrue(TEXT("PreviewLayer fires OnChanged"), Changes > ChangesBeforePreview);
	FCharacterTattooBuilderLayer OtherKind = Live;
	OtherKind.Kind = ECharacterTattooBuilderLayerKind::Stamp;
	TestFalse(TEXT("PreviewLayer keeps the kind"), Tool->PreviewLayer(OtherKind, Error));
	Tool->CancelPreview();
	TestFalse(TEXT("CancelPreview drops the live edit"), Tool->HasUncommittedChanges());
	TestTrue(TEXT("PreviewLayer again"), Tool->PreviewLayer(Live, Error));
	Tool->Commit(FText::FromString(TEXT("Drag")));
	TestTrue(TEXT("Commit publishes the live edit"), Tool->GetState().Layers[0] == Live && !Tool->HasUncommittedChanges());
	const int32 CommitsAfterDrag = Commits;
	Tool->Commit(FText::FromString(TEXT("Nothing")));
	TestEqual(TEXT("Commit without changes is a no-op"), Commits, CommitsAfterDrag);

	// Outputs, bodies and assembly checks.
	TestTrue(TEXT("WaitForIdle"), Tool->WaitForIdle(10.f));
	TestFalse(TEXT("Idle after WaitForIdle"), Tool->IsBusy());
	FText Reason;
	TestTrue(TEXT("Any body is supported"), Tool->IsSupported(Reason));
	TestTrue(TEXT("Body (transfer) without surface data is reported"), Reason.ToString().Contains(TEXT("Body tattoos are not available for body")));
	TestTrue(TEXT("SetBody"), Tool->SetBody(TEXT("m_med"), Error));
	TestTrue(TEXT("Supported body without transfer data"), Error.ToString().Contains(TEXT("Body tattoos are not available for body 'm_med' yet.")));
	// Contributing Body layers on a body without Body data would vanish from the assembled maps: refused, with the reason.
	TArray<FGuid> BodyLayers;
	for (const FCharacterTattooBuilderLayer& StateLayer : Tool->GetState().Layers)
	{
		if (StateLayer.Contributes() && StateLayer.Kind == ECharacterTattooBuilderLayerKind::UV && StateLayer.UV.Surface == BodySurface)
		{
			BodyLayers.Add(StateLayer.Id);
		}
	}
	if (TestTrue(TEXT("The lifecycle state has a visible Body layer"), !BodyLayers.IsEmpty()))
	{
		TestFalse(TEXT("Visible Body layers without Body data fail the assembly check"), Tool->ValidateForAssembly(Reason));
		TestTrue(FString::Printf(TEXT("The refusal names the unavailable surface (%s)"), *Reason.ToString()), Reason.ToString().Contains(TEXT("Body tattoos are not available for body 'm_med' yet.")));
		for (const FGuid& Id : BodyLayers)
		{
			TestTrue(TEXT("Hide the Body layer"), Tool->SetLayerVisible(Id, false, Error));
		}
	}
	TestTrue(FString::Printf(TEXT("Assembly check with Face layers only (%s)"), *Reason.ToString()), Tool->ValidateForAssembly(Reason));

	TArray<FCharacterTattooBuilderSurfaceOutput> Generated;
	TestTrue(FString::Printf(TEXT("GenerateOutputs (%s)"), *Error.ToString()), Tool->GenerateOutputs(64, GetTransientPackage(), Generated, Error));
	if (TestEqual(TEXT("Generated outputs per surface"), Generated.Num(), 2))
	{
		TestTrue(TEXT("Generated targets have the asked size"), Generated[0].Color && Generated[0].Color->SizeX == 64);
		TestTrue(TEXT("Generated targets are new"), Generated[0].Color != Tool->GetOutputs()[0].Color);
		const FCharacterTattooBuilderSurfaceOutput* GeneratedFace = FindOutput(Generated, FaceSurface);
		TestTrue(TEXT("Face has content (visible layers with artwork)"), GeneratedFace && GeneratedFace->bHasContent);
	}

	Tool->Shutdown();
	TestTrue(TEXT("Shutdown releases the outputs"), Tool->GetOutputs().IsEmpty());
	TestFalse(TEXT("Edits are refused after Shutdown"), Tool->SetLayerOpacity(A, 0.1f, Error));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCharacterTattooBuilderToolInitialStateTest, "CharacterCreationTools.TattooBuilder.Tool.InitialState",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FCharacterTattooBuilderToolInitialStateTest::RunTest(const FString& Parameters)
{
	using namespace UE::CharacterEditTools::Tattoo::Tests;
	using namespace UE::CharacterEditTools::Tattoo::Tests::ToolTests;

#if WITH_EDITOR
	// Commits open transactions: keep them out of the editor's undo history.
	FScopedTestTransactionBuffer Buffer;
#endif

	UTexture2D* Artwork = MakeTexture(4, 4);
	TStrongObjectPtr<UCharacterTattooBuilderConfig> Config = MakeConfig(Artwork);
	FCharacterTattooBuilderState Default;
	Default.Layers.Add(MakeLayer(FaceSurface, FVector2D(0.5, 0.5), FVector2D(0.1, 0.1), 0.f, Artwork, 1.f, true, TEXT("Default")));

	FCharacterTattooBuilderState Saved;
	Saved.Layers.Add(MakeLayer(BodySurface, FVector2D(0.2, 0.2), FVector2D(0.1, 0.1), 0.f, Artwork, 1.f, true, TEXT("Saved")));
	// A layer on a surface the config doesn't have: kept (not dropped), not rendered.
	Saved.Layers.Add(MakeLayer(TEXT("Chest"), FVector2D(0.2, 0.2), FVector2D(0.1, 0.1), 0.f, Artwork, 1.f, true, TEXT("Orphan")));

	TStrongObjectPtr<UCharacterEditTattooBuilderTool> New = MakeTool(Config.Get(), Default);
	TestTrue(TEXT("The tool starts from the state it is given"), New->GetState() == Default && New->GetWorkingState() == Default);

	AddExpectedMessage(TEXT("has a problem, kept as is"), EAutomationExpectedMessageFlags::Contains, 1);
	TStrongObjectPtr<UCharacterEditTattooBuilderTool> Existing = MakeTool(Config.Get(), Saved);
	TestEqual(TEXT("An existing character keeps its state, invalid layers included"), Existing->GetLayers().Num(), 2);
	FText Error;
	TestTrue(TEXT("Other layers stay editable"), Existing->SetLayerOpacity(Saved.Layers[0].Id, 0.5f, Error));
	TestTrue(TEXT("WaitForIdle with an invalid layer"), Existing->WaitForIdle(10.f));

	// RestoreState: no commit, both states replaced.
	int32 Commits = 0;
	Existing->OnCommitted.AddLambda([&Commits](FConstStructView) { ++Commits; });
	Existing->RestoreState(Default);
	TestTrue(TEXT("RestoreState replaces committed and working"), Existing->GetState() == Default && Existing->GetWorkingState() == Default);
	TestEqual(TEXT("RestoreState doesn't commit"), Commits, 0);

	// A tool attached to an asset takes its lock; a busy asset refuses the edit.
	TStrongObjectPtr<UCharacterTattooBuilderConfig> Asset(MakeTestConfig());
	const TSharedRef<FCharacterEditAssetLock> Lock = MakeShared<FCharacterEditAssetLock>(Asset.Get());
	Existing->SetAssetLock(Lock);
	TestTrue(TEXT("Attached edits work while the lock is free"), Existing->SetLayerOpacity(Default.Layers[0].Id, 0.4f, Error));
	{
		FCharacterEditOperation Holder = FCharacterEditOperation::TryBegin(Lock, TEXT("Other"));
		TestFalse(TEXT("A busy asset refuses the edit"), Existing->SetLayerOpacity(Default.Layers[0].Id, 0.3f, Error));
		TestTrue(TEXT("Busy error"), Error.ToString().Contains(TEXT("busy")));
	}

	New->Shutdown();
	Existing->Shutdown();
	return true;
}

#if WITH_EDITOR
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCharacterTattooBuilderToolUndoRedoTest, "CharacterCreationTools.TattooBuilder.Tool.UndoRedo",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FCharacterTattooBuilderToolUndoRedoTest::RunTest(const FString& Parameters)
{
	using namespace UE::CharacterEditTools::Tattoo::Tests;
	using namespace UE::CharacterEditTools::Tattoo::Tests::ToolTests;

	FScopedTestTransactionBuffer Buffer;
	if (!Buffer.IsValid())
	{
		AddWarning(TEXT("Skipped: no editor transaction buffer, or a transaction is already active."));
		return true;
	}

	UTexture2D* Artwork = MakeTexture(4, 4);
	TStrongObjectPtr<UCharacterTattooBuilderConfig> Config = MakeConfig(Artwork);
	TStrongObjectPtr<UCharacterEditTattooBuilderTool> Tool = MakeTool(Config.Get());
	TestTrue(TEXT("The tool is transactional"), Tool->HasAnyFlags(RF_Transactional));

	int32 Commits = 0;
	Tool->OnCommitted.AddLambda([&Commits](FConstStructView) { ++Commits; });
	FText Error;

	// Each committing setter is one undo entry.
	const int32 Queue0 = Buffer.GetQueueLength();
	const FGuid A = Tool->AddUVLayer(Artwork, MakePlacement(FaceSurface), false, Error);
	TestEqual(TEXT("AddUVLayer records one entry"), Buffer.GetQueueLength(), Queue0 + 1);
	TestTrue(TEXT("SetLayerOpacity"), Tool->SetLayerOpacity(A, 0.5f, Error));
	TestTrue(TEXT("RenameLayer"), Tool->RenameLayer(A, TEXT("Rose"), Error));
	TestEqual(TEXT("Three setters, three entries"), Buffer.GetQueueLength(), Queue0 + 3);
	TestEqual(TEXT("Three commits"), Commits, 3);

	TestTrue(TEXT("Undo rename"), GEditor->UndoTransaction());
	FCharacterTattooBuilderLayer Layer;
	TestTrue(TEXT("Undo restores the name"), Tool->GetLayer(A, Layer) && Layer.Name != TEXT("Rose") && Layer.Opacity == 0.5f);
	TestTrue(TEXT("Undo reconciles the working state"), Tool->GetWorkingState() == Tool->GetState());
	TestEqual(TEXT("Undo fires OnCommitted"), Commits, 4);
	TestTrue(TEXT("Undo opacity"), GEditor->UndoTransaction());
	TestTrue(TEXT("Undo restores the opacity"), Tool->GetLayer(A, Layer) && Layer.Opacity == 1.f);
	TestTrue(TEXT("Redo opacity"), GEditor->RedoTransaction());
	TestTrue(TEXT("Redo restores the opacity"), Tool->GetLayer(A, Layer) && Layer.Opacity == 0.5f);
	TestTrue(TEXT("Redo rename"), GEditor->RedoTransaction());
	TestTrue(TEXT("Redo restores the name"), Tool->GetLayer(A, Layer) && Layer.Name == TEXT("Rose"));

	// A batch is one entry.
	const int32 QueueBeforeBatch = Buffer.GetQueueLength();
	const int32 CommitsBeforeBatch = Commits;
	Tool->BeginEdit(FText::FromString(TEXT("Batch")));
	Tool->SetLayerOpacity(A, 0.2f, Error);
	Tool->SetLayerVisible(A, false, Error);
	const FGuid B = Tool->DuplicateLayer(A, Error);
	Tool->EndEdit();
	TestEqual(TEXT("A batch is one entry"), Buffer.GetQueueLength(), QueueBeforeBatch + 1);
	TestEqual(TEXT("A batch commits once"), Commits, CommitsBeforeBatch + 1);
	TestTrue(TEXT("Undo the batch"), GEditor->UndoTransaction());
	TestTrue(TEXT("Undo restores everything in the batch"), Tool->GetLayers().Num() == 1 && Tool->GetLayer(A, Layer) && Layer.Opacity == 0.5f && Layer.bVisible);
	TestFalse(TEXT("Undo of the batch clears the selection of the removed duplicate"), Tool->GetSelectedLayer() == B);
	TestTrue(TEXT("Redo the batch"), GEditor->RedoTransaction());
	TestEqual(TEXT("Redo restores the duplicate"), Tool->GetLayerIndex(B), 1);
	if (!TestTrue(TEXT("The first layer exists before previewing the drag"), Tool->GetLayers().IsValidIndex(0)))
	{
		Tool->Shutdown();
		return false;
	}

	// Live previews record nothing until the commit; then one entry.
	const int32 QueueBeforeDrag = Buffer.GetQueueLength();
	const int32 CommitsBeforeDrag = Commits;
	FCharacterTattooBuilderLayer Live = Tool->GetLayers()[0];
	const FCharacterTattooBuilderLayer BeforeDrag = Live;
	for (int32 Step = 0; Step < 5; ++Step)
	{
		Live.UV.Center.X += 0.01;
		Tool->PreviewLayer(Live, Error);
	}
	TestEqual(TEXT("Previews record nothing"), Buffer.GetQueueLength(), QueueBeforeDrag);
	TestEqual(TEXT("Previews commit nothing"), Commits, CommitsBeforeDrag);
	Tool->Commit(FText::FromString(TEXT("Transform Tattoo")));
	TestEqual(TEXT("PreviewLayer x N + Commit is one entry"), Buffer.GetQueueLength(), QueueBeforeDrag + 1);
	TestEqual(TEXT("PreviewLayer x N + Commit commits once"), Commits, CommitsBeforeDrag + 1);
	TestTrue(TEXT("Undo the drag"), GEditor->UndoTransaction());
	if (!TestTrue(TEXT("The first layer exists after undoing the drag"), Tool->GetLayers().IsValidIndex(0)))
	{
		Tool->Shutdown();
		return false;
	}
	TestTrue(TEXT("Undo restores the pre-drag layer"), Tool->GetLayers()[0] == BeforeDrag);

	// CancelPreview restores the committed layer and records nothing.
	const int32 QueueBeforeCancel = Buffer.GetQueueLength();
	if (!TestTrue(TEXT("The first layer exists before cancelling the preview"), Tool->GetLayers().IsValidIndex(0)))
	{
		Tool->Shutdown();
		return false;
	}
	Live = Tool->GetLayers()[0];
	Live.UV.RotationDegrees = 90.f;
	Tool->PreviewLayer(Live, Error);
	Tool->CancelPreview();
	if (!TestTrue(TEXT("The first layer exists after cancelling the preview"), Tool->GetLayers().IsValidIndex(0)))
	{
		Tool->Shutdown();
		return false;
	}
	TestTrue(TEXT("CancelPreview restores"), Tool->GetLayers()[0] == BeforeDrag);
	TestEqual(TEXT("CancelPreview records nothing"), Buffer.GetQueueLength(), QueueBeforeCancel);

	// Reconcile clears a selection the undo removed.
	const FGuid C = Tool->AddUVLayer(Artwork, MakePlacement(BodySurface), false, Error);
	TestEqual(TEXT("The new layer is selected"), Tool->GetSelectedLayer(), C);
	TestTrue(TEXT("Undo the add"), GEditor->UndoTransaction());
	TestFalse(TEXT("The removed layer is no longer selected"), Tool->GetSelectedLayer().IsValid());
	TestEqual(TEXT("The removed layer is gone"), Tool->GetLayerIndex(C), static_cast<int32>(INDEX_NONE));
	TestTrue(TEXT("Maps update after undo"), Tool->WaitForIdle(10.f));

	Tool->Shutdown();
	return true;
}
#endif // WITH_EDITOR

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCharacterTattooBuilderToolSecondConfigTest, "CharacterCreationTools.TattooBuilder.Tool.SecondConfig",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FCharacterTattooBuilderToolSecondConfigTest::RunTest(const FString& Parameters)
{
	using namespace UE::CharacterEditTools::Tattoo::Tests;
	using namespace UE::CharacterEditTools::Tattoo::Tests::ToolTests;

#if WITH_EDITOR
	// Commits open transactions: keep them out of the editor's undo history.
	FScopedTestTransactionBuffer Buffer;
#endif

	// Another project: other surfaces, categories and presets, no code change.
	UTexture2D* Wide = MakeTexture(8, 4);
	UTexture2D* Tall = MakeTexture(4, 8);
	TStrongObjectPtr<UCharacterTattooBuilderConfig> Config(NewObject<UCharacterTattooBuilderConfig>(GetTransientPackage(), NAME_None, RF_Transient));
	for (const TCHAR* Name : { TEXT("Chest"), TEXT("Back") })
	{
		FCharacterTattooBuilderSurfaceConfig& Surface = Config->Surfaces.AddDefaulted_GetRef();
		Surface.OutputTextureResolution = ECharacterTattooBuilderResolution::Res128;
		Surface.Name = Name;
		Surface.DisplayName = FText::FromString(Name);
		Surface.MeshName = TEXT("Torso");
	}
	Config->Tags.Add({ TEXT("Ink"), FText::FromString(TEXT("Ink")) });
	Config->Tags.Add({ TEXT("Nautical"), FText::FromString(TEXT("Nautical")) });
	for (const TPair<const TCHAR*, UTexture2D*>& Entry : { TPair<const TCHAR*, UTexture2D*>(TEXT("Anchor"), Wide), TPair<const TCHAR*, UTexture2D*>(TEXT("Swallow"), Tall) })
	{
		FCharacterTattooBuilderPreset& Preset = Config->Presets.AddDefaulted_GetRef();
		Preset.Name = Entry.Key;
		Preset.Tags = { TEXT("Ink") };
		if (Preset.Name == TEXT("Anchor"))
		{
			Preset.Tags.Add(TEXT("Nautical"));
		}
		Preset.Texture = Entry.Value;
		Preset.DefaultUVWidth = 0.2f;
	}

	TStrongObjectPtr<UCharacterEditTattooBuilderTool> Tool = MakeTool(Config.Get());
	TestEqual(TEXT("Surfaces come from the config"), Tool->GetSurfaces().Num(), 2);
	TestEqual(TEXT("The first surface is active"), Tool->GetActiveSurface(), FName(TEXT("Chest")));
	const TArray<FCharacterTattooBuilderSurfaceOutput> Outputs = Tool->GetOutputs();
	TestTrue(TEXT("Outputs per config surface"), Outputs.Num() == 2 && FindOutput(Outputs, TEXT("Chest")) && FindOutput(Outputs, TEXT("Back")));
	TestEqual(TEXT("Presets of the category"), Tool->GetPresets(TEXT("Ink")).Num(), 2);
	TestEqual(TEXT("A preset is listed in each of its categories"), Tool->GetPresets(TEXT("Nautical")).Num(), 1);
	TestEqual(TEXT("No category lists every preset"), Tool->GetPresets(NAME_None).Num(), 2);

	FText Error;
	const FGuid A = Tool->AddPresetLayer(TEXT("Anchor"), TEXT("Chest"), FVector2D(0.4, 0.4), Error);
	const FGuid S = Tool->AddPresetLayer(TEXT("Swallow"), TEXT("Back"), FVector2D(0.6, 0.6), Error);
	TestTrue(TEXT("AddPresetLayer on Chest and Back"), A.IsValid() && S.IsValid());
	FCharacterTattooBuilderLayer Layer;
	TestTrue(TEXT("Wide preset aspect"), Tool->GetLayer(A, Layer) && FMath::IsNearlyEqual(Layer.UV.Size.Y, 0.1));
	TestTrue(TEXT("Tall preset aspect"), Tool->GetLayer(S, Layer) && FMath::IsNearlyEqual(Layer.UV.Size.Y, 0.4));
	TestEqual(TEXT("Unnamed preset layers take the texture name"), Layer.Name, Tall->GetName());
	TestEqual(TEXT("Active surface follows the last add"), Tool->GetActiveSurface(), FName(TEXT("Back")));

	TestFalse(TEXT("A surface of another config is refused"), Tool->AddPresetLayer(TEXT("Anchor"), TEXT("Body"), FVector2D(0.5, 0.5), Error).IsValid());
	TestTrue(TEXT("The error lists the config's surfaces"), Error.ToString().Contains(TEXT("Chest, Back")));
	TestFalse(TEXT("SetActiveSurface refuses an unknown surface"), Tool->SetActiveSurface(TEXT("Face"), Error));

	FText Reason;
	TestTrue(TEXT("Native surfaces need no surface data"), Tool->IsSupported(Reason) && Reason.IsEmpty());
	TestTrue(TEXT("WaitForIdle"), Tool->WaitForIdle(10.f));
	Tool->Shutdown();
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCharacterTattooBuilderToolSelectionTest, "CharacterCreationTools.TattooBuilder.Tool.Selection",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FCharacterTattooBuilderToolSelectionTest::RunTest(const FString& Parameters)
{
	using namespace UE::CharacterEditTools::Tattoo::Tests;
	using namespace UE::CharacterEditTools::Tattoo::Tests::ToolTests;

#if WITH_EDITOR
	// Commits open transactions: keep them out of the editor's undo history.
	FScopedTestTransactionBuffer Buffer;
#endif

	UTexture2D* Artwork = MakeTexture(4, 4);
	TStrongObjectPtr<UCharacterTattooBuilderConfig> Config = MakeConfig(Artwork);
	FCharacterTattooBuilderState State;
	const FGuid Lower = State.Layers.Add_GetRef(MakeLayer(FaceSurface, FVector2D(0.5, 0.5), FVector2D(0.4, 0.4), 0.f, Artwork)).Id;
	const FGuid Upper = State.Layers.Add_GetRef(MakeLayer(FaceSurface, FVector2D(0.5, 0.5), FVector2D(0.1, 0.1), 45.f, Artwork)).Id;
	const FGuid Hidden = State.Layers.Add_GetRef(MakeLayer(FaceSurface, FVector2D(0.5, 0.5), FVector2D(0.6, 0.6), 0.f, Artwork, 1.f, false)).Id;
	const FGuid OnBody = State.Layers.Add_GetRef(MakeLayer(BodySurface, FVector2D(0.5, 0.5), FVector2D(0.6, 0.6), 0.f, Artwork)).Id;
	TStrongObjectPtr<UCharacterEditTattooBuilderTool> Tool = MakeTool(Config.Get(), State);

	TestEqual(TEXT("Topmost visible layer wins"), Tool->FindUVLayerAt(FaceSurface, FVector2D(0.5, 0.5)), Upper);
	TestEqual(TEXT("Outside the upper layer the lower one is hit"), Tool->FindUVLayerAt(FaceSurface, FVector2D(0.32, 0.5)), Lower);
	TestFalse(TEXT("Hidden layers are not hit"), Tool->FindUVLayerAt(FaceSurface, FVector2D(0.78, 0.5)).IsValid());
	TestEqual(TEXT("Other surfaces are separate"), Tool->FindUVLayerAt(BodySurface, FVector2D(0.5, 0.5)), OnBody);

	FText Error;
	TestFalse(TEXT("Nothing is selected at first"), Tool->GetSelectedLayer().IsValid());
	TestTrue(TEXT("Select a Face layer"), Tool->SetSelectedLayer(Upper, Error));
	TestEqual(TEXT("Selected"), Tool->GetSelectedLayer(), Upper);
	TestEqual(TEXT("Selecting a UV layer makes its surface active"), Tool->GetActiveSurface(), FaceSurface);
	TestFalse(TEXT("Unknown layers can't be selected"), Tool->SetSelectedLayer(FGuid::NewGuid(), Error));
	TestEqual(TEXT("A refused selection keeps the old one"), Tool->GetSelectedLayer(), Upper);
	TestTrue(TEXT("Switching to Body"), Tool->SetActiveSurface(BodySurface, Error));
	TestFalse(TEXT("A Face layer doesn't stay selected on the Body canvas"), Tool->GetSelectedLayer().IsValid());
	TestTrue(TEXT("Select the Body layer"), Tool->SetSelectedLayer(OnBody, Error));
	TestTrue(TEXT("Hidden layers can be selected from the stack"), Tool->SetSelectedLayer(Hidden, Error));
	TestEqual(TEXT("Surface follows"), Tool->GetActiveSurface(), FaceSurface);
	TestTrue(TEXT("An invalid Guid clears"), Tool->SetSelectedLayer(FGuid(), Error));
	TestFalse(TEXT("Cleared"), Tool->GetSelectedLayer().IsValid());

	// Selection is transient: it neither commits nor changes the state.
	int32 Commits = 0;
	Tool->OnCommitted.AddLambda([&Commits](FConstStructView) { ++Commits; });
	Tool->SetSelectedLayer(Lower, Error);
	TestEqual(TEXT("Selection doesn't commit"), Commits, 0);
	TestTrue(TEXT("Selection doesn't change the state"), Tool->GetState() == State);

	// Selection follows add/remove.
	const FGuid Added = Tool->AddUVLayer(Artwork, MakePlacement(BodySurface), false, Error);
	TestEqual(TEXT("Add selects"), Tool->GetSelectedLayer(), Added);
	TestTrue(TEXT("Remove another layer"), Tool->RemoveLayer(Lower, Error));
	TestEqual(TEXT("Removing another layer keeps the selection"), Tool->GetSelectedLayer(), Added);
	TestTrue(TEXT("Remove the selected layer"), Tool->RemoveLayer(Added, Error));
	TestFalse(TEXT("Removing the selected layer clears it"), Tool->GetSelectedLayer().IsValid());

	Tool->Shutdown();
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCharacterTattooBuilderMaterialBindingTest, "CharacterCreationTools.TattooBuilder.Material.Binding",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FCharacterTattooBuilderMaterialBindingTest::RunTest(const FString& Parameters)
{
	using namespace UE::CharacterEditTools::Tattoo::Tests;
	using namespace UE::CharacterEditTools::Tattoo::Tests::ToolTests;

#if !WITH_EDITOR
	// The test material is authored from expressions, whose classes exist only with the editor.
	return true;
#else
	// Commits open transactions: keep them out of the editor's undo history.
	FScopedTestTransactionBuffer Buffer;

	const FName BaseColor = TEXT("Tattoos Base Color");
	const FName Regions1 = TEXT("Tattoos Regions 1");
	const FName Regions2 = TEXT("Tattoos Regions 2");
	const FName Tat1 = TEXT("Tat 1");
	const FName Tat2 = TEXT("Tat 2");

	UTexture2D* DefaultTexture = MakeSolidTexture(FColor::White);
	UTexture2D* ClearTexture = MakeSolidTexture(FColor::Black);
	UTexture2D* ConstantTexture = MakeSolidTexture(FColor(1, 2, 3));
	UTexture2D* Artwork = MakeSolidTexture(FColor::Red);
	TStrongObjectPtr<UMaterial> Material = MakeTattooMaterial(DefaultTexture);

	// The reference binding (defaults + Regions 2 constant, clear texture, Tat 1..5).
	TStrongObjectPtr<UCharacterTattooBuilderConfig> Config = MakeConfig(Artwork);
	FCharacterTattooBuilderMaterialBinding Binding = MakeTestBinding();
	Binding.ClearTexture = ClearTexture;
	Binding.ConstantTextures.Add(Regions2, ConstantTexture);
	for (const TCHAR* Name : { TEXT("Tat 2"), TEXT("Tat 3"), TEXT("Tat 4"), TEXT("Tat 5") })
	{
		Binding.ScalarsWhenActive.Add(Name, 0.f);
		Binding.ScalarsWhenInactive.Add(Name, 0.f);
	}

	TStrongObjectPtr<UCharacterEditTattooBuilderTool> Tool = MakeTool(Config.Get());
	TStrongObjectPtr<UMaterialInstanceDynamic> FaceMID(UMaterialInstanceDynamic::Create(Material.Get(), GetTransientPackage()));
	TStrongObjectPtr<UMaterialInstanceDynamic> BodyMID(UMaterialInstanceDynamic::Create(Material.Get(), GetTransientPackage()));
	TStrongObjectPtr<UMaterialInstanceDynamic> MatcapMID(UMaterialInstanceDynamic::Create(UMaterial::GetDefaultMaterial(MD_Surface), GetTransientPackage()));
	Tool->SetSurfaceMaterials(FaceSurface, { FaceMID.Get(), MatcapMID.Get() }, Binding);
	Tool->SetSurfaceMaterials(BodySurface, { BodyMID.Get() }, Binding);
	TestTrue(TEXT("WaitForIdle (empty)"), Tool->WaitForIdle(10.f));

	TArray<FCharacterTattooBuilderSurfaceOutput> Outputs = Tool->GetOutputs();
	const FCharacterTattooBuilderSurfaceOutput* Face = FindOutput(Outputs, FaceSurface);
	if (!TestNotNull(TEXT("Face output"), Face))
	{
		Tool->Shutdown();
		return false;
	}
	UTextureRenderTarget2D* FaceColor = Face->Color;
	UTextureRenderTarget2D* FaceAlpha = Face->Alpha;

	// No content: inactive binding.
	TestFalse(TEXT("No layers: no content"), Face->bHasContent);
	TestTrue(TEXT("Inactive: colour bound to the (cleared) output"), GetTexture(FaceMID.Get(), BaseColor) == FaceColor);
	TestTrue(TEXT("Inactive: alpha is the clear texture"), GetTexture(FaceMID.Get(), Regions1) == ClearTexture);
	TestTrue(TEXT("Constant textures are bound"), GetTexture(FaceMID.Get(), Regions2) == ConstantTexture);
	TestEqual(TEXT("Inactive: Tat 1 = 0"), GetScalar(FaceMID.Get(), Tat1), 0.f);
	TestEqual(TEXT("Inactive: Tat 2 = 0"), GetScalar(FaceMID.Get(), Tat2), 0.f);

	// Content on the face: active binding; the body stays inactive.
	FText Error;
	const FGuid Layer = Tool->AddUVLayer(Artwork, MakePlacement(FaceSurface), false, Error);
	TestTrue(TEXT("WaitForIdle (face layer)"), Tool->WaitForIdle(10.f));
	Outputs = Tool->GetOutputs();
	Face = FindOutput(Outputs, FaceSurface);
	TestTrue(TEXT("Face has content"), Face && Face->bHasContent && Face->Revision == Tool->GetRevision());
	TestTrue(TEXT("Active: colour is the output"), GetTexture(FaceMID.Get(), BaseColor) == FaceColor);
	TestTrue(TEXT("Active: alpha is the output"), GetTexture(FaceMID.Get(), Regions1) == FaceAlpha);
	TestEqual(TEXT("Active: Tat 1 = 1"), GetScalar(FaceMID.Get(), Tat1), 1.f);
	TestEqual(TEXT("Active: Tat 2 = 0"), GetScalar(FaceMID.Get(), Tat2), 0.f);
	TestEqual(TEXT("The body is still inactive"), GetScalar(BodyMID.Get(), Tat1), 0.f);
	TestTrue(TEXT("The body alpha is the clear texture"), GetTexture(BodyMID.Get(), Regions1) == ClearTexture);

	// The host recreated the MIDs (OnMaterialsApplied): rebinding moves the outputs, the old MID gets its own values back.
	TStrongObjectPtr<UMaterialInstanceDynamic> NewFaceMID(UMaterialInstanceDynamic::Create(Material.Get(), GetTransientPackage()));
	Tool->SetSurfaceMaterials(FaceSurface, { NewFaceMID.Get() }, Binding);
	TestTrue(TEXT("Rebind: the new MID gets the outputs"), GetTexture(NewFaceMID.Get(), BaseColor) == FaceColor && GetTexture(NewFaceMID.Get(), Regions1) == FaceAlpha);
	TestEqual(TEXT("Rebind: the new MID is active"), GetScalar(NewFaceMID.Get(), Tat1), 1.f);
	TestTrue(TEXT("Rebind: the old MID is unbound"), GetTexture(FaceMID.Get(), BaseColor) == DefaultTexture && GetTexture(FaceMID.Get(), Regions1) == DefaultTexture);
	TestEqual(TEXT("Rebind: the old MID is inactive"), GetScalar(FaceMID.Get(), Tat1), 0.f);

	// Hiding the only layer makes the face inactive again.
	TestTrue(TEXT("Hide the layer"), Tool->SetLayerVisible(Layer, false, Error));
	TestTrue(TEXT("WaitForIdle (hidden)"), Tool->WaitForIdle(10.f));
	TestTrue(TEXT("Hidden: alpha back to the clear texture"), GetTexture(NewFaceMID.Get(), Regions1) == ClearTexture);
	TestEqual(TEXT("Hidden: Tat 1 = 0"), GetScalar(NewFaceMID.Get(), Tat1), 0.f);

	// Shutdown unbinds and releases the targets.
	TestTrue(TEXT("Show the layer again"), Tool->SetLayerVisible(Layer, true, Error));
	TestTrue(TEXT("WaitForIdle (shown)"), Tool->WaitForIdle(10.f));
	Tool->Shutdown();
	TestTrue(TEXT("Shutdown: no MID keeps the colour output"), GetTexture(NewFaceMID.Get(), BaseColor) == DefaultTexture);
	TestTrue(TEXT("Shutdown: no MID keeps the alpha output"), GetTexture(NewFaceMID.Get(), Regions1) == DefaultTexture);
	TestEqual(TEXT("Shutdown: inactive scalars"), GetScalar(NewFaceMID.Get(), Tat1), 0.f);
	TestTrue(TEXT("Shutdown: no outputs"), Tool->GetOutputs().IsEmpty());
	return true;
#endif // !WITH_EDITOR
}

/** NonNullRHI: checks composited render targets. */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCharacterTattooBuilderMaterialOutputSettingsTest, "CharacterCreationTools.TattooBuilder.Material.OutputSettings",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::NonNullRHI | EAutomationTestFlags::EngineFilter)

bool FCharacterTattooBuilderMaterialOutputSettingsTest::RunTest(const FString& Parameters)
{
	using namespace UE::CharacterEditTools::Tattoo::Tests;
	using namespace UE::CharacterEditTools::Tattoo::Tests::ToolTests;

#if !WITH_EDITORONLY_DATA
	// The test material is authored from expressions, which only exist with editor-only data (Game/cooked builds).
	return true;
#else

#if WITH_EDITOR
	// Commits open transactions: keep them out of the editor's undo history.
	FScopedTestTransactionBuffer Buffer;
	if (!Buffer.IsValid())
	{
		AddWarning(TEXT("Skipped: no editor transaction buffer, or a transaction is already active."));
		return true;
	}
#endif

	const FName BaseColor = TEXT("Tattoos Base Color");
	UTexture2D* Artwork = MakeSolidTexture(FColor::Red);
	TStrongObjectPtr<UMaterial> Material = MakeTattooMaterial(MakeSolidTexture(FColor::White));
	TStrongObjectPtr<UCharacterTattooBuilderConfig> Config = MakeConfig(Artwork);
	const int32 ConfigResolution = UE::CharacterEditTools::Tattoo::GetResolutionPixels(Config->FindSurface(FaceSurface)->OutputTextureResolution);

	// Overrides given to Initialize: the maps are made at their final size.
	FCharacterTattooBuilderOutputSettings Small;
	Small.bOverrideOutputTextureResolution = true;
	Small.OutputTextureResolution = ECharacterTattooBuilderResolution::Res128;
	TStrongObjectPtr<UCharacterEditTattooBuilderTool> Tool(NewObject<UCharacterEditTattooBuilderTool>());
	FCharacterTattooBuilderToolInitParams Params;
	Params.Config = Config.Get();
	Params.ToolName = ToolName;
	Params.SurfaceOutputSettings.Add(FaceSurface, Small);
	Params.SurfaceOutputSettings.Add(TEXT("NotASurface"), Small);
	AddExpectedMessage(TEXT("output settings for unknown surface 'NotASurface' ignored"), EAutomationExpectedMessageFlags::Contains, 1);
	Tool->Initialize(Params);

	const auto GetFaceColor = [&Tool]()
	{
		const TArray<FCharacterTattooBuilderSurfaceOutput> Outputs = Tool->GetOutputs();
		const FCharacterTattooBuilderSurfaceOutput* Output = FindOutput(Outputs, FaceSurface);
		return Output ? Output->Color.Get() : nullptr;
	};
	TestEqual(TEXT("Initialize: the face override is the face's resolution"), Tool->GetSurfaceOutputResolution(FaceSurface), 128);
	TestEqual(TEXT("Initialize: the body keeps the config's resolution"), Tool->GetSurfaceOutputResolution(BodySurface), ConfigResolution);
	TestTrue(TEXT("Initialize: the face maps are made at the override's size"), GetFaceColor() && GetFaceColor()->SizeX == 128);

	TStrongObjectPtr<UMaterialInstanceDynamic> FaceMID(UMaterialInstanceDynamic::Create(Material.Get(), GetTransientPackage()));
	Tool->SetSurfaceMaterials(FaceSurface, { FaceMID.Get() }, MakeTestBinding());
	FText Error;
	TestTrue(FString::Printf(TEXT("AddUVLayer (%s)"), *Error.ToString()), Tool->AddUVLayer(Artwork, MakePlacement(FaceSurface), false, Error).IsValid());
	TestTrue(TEXT("WaitForIdle (layer)"), Tool->WaitForIdle(10.f));

	// A new size remakes the maps, rebinds them and composites them in full.
	UTextureRenderTarget2D* SmallColor = GetFaceColor();
	FCharacterTattooBuilderOutputSettings Large;
	Large.bOverrideOutputTextureResolution = true;
	Large.OutputTextureResolution = ECharacterTattooBuilderResolution::Res512;
	Tool->SetSurfaceOutputSettings(FaceSurface, Large);
	TestTrue(TEXT("WaitForIdle (resized)"), Tool->WaitForIdle(10.f));
	UTextureRenderTarget2D* LargeColor = GetFaceColor();
	TestTrue(TEXT("Resize: new maps at the new size"), LargeColor && LargeColor != SmallColor && LargeColor->SizeX == 512);
	TestTrue(TEXT("Resize: the material samples the new maps"), GetTexture(FaceMID.Get(), BaseColor) == LargeColor);
	const TArray<FCharacterTattooBuilderSurfaceOutput> ResizedOutputs = Tool->GetOutputs();
	const FCharacterTattooBuilderSurfaceOutput* Face = FindOutput(ResizedOutputs, FaceSurface);
	TestTrue(TEXT("Resize: the new maps are composited"), Face && Face->bHasContent && Face->Revision == Tool->GetRevision());

	Tool->SetSurfaceOutputSettings(FaceSurface, Large);
	TestTrue(TEXT("Same settings: the maps are kept"), GetFaceColor() == LargeColor);

	// The format override.
	FCharacterTattooBuilderOutputSettings Float16 = Large;
	Float16.bOverrideOutputFormat = true;
	Float16.OutputFormat = ECharacterTattooBuilderOutputFormat::Float16;
	Tool->SetSurfaceOutputSettings(FaceSurface, Float16);
	TestEqual(TEXT("Format: the override is the face's format"), Tool->GetSurfaceOutputFormat(FaceSurface), ECharacterTattooBuilderOutputFormat::Float16);
	TestTrue(TEXT("Format: Float16 maps"), GetFaceColor() && GetFaceColor() != LargeColor && GetFaceColor()->RenderTargetFormat == RTF_RGBA16f);

	// GenerateOutputs (Assembly) uses the overrides too.
	TArray<FCharacterTattooBuilderSurfaceOutput> Generated;
	TestTrue(FString::Printf(TEXT("GenerateOutputs (%s)"), *Error.ToString()), Tool->GenerateOutputs(0, GetTransientPackage(), Generated, Error));
	const FCharacterTattooBuilderSurfaceOutput* GeneratedFace = FindOutput(Generated, FaceSurface);
	const FCharacterTattooBuilderSurfaceOutput* GeneratedBody = FindOutput(Generated, BodySurface);
	TestTrue(TEXT("GenerateOutputs: the face at the override's size"), GeneratedFace && GeneratedFace->Color && GeneratedFace->Color->SizeX == 512);
	TestTrue(TEXT("GenerateOutputs: the body at the config's size"), GeneratedBody && GeneratedBody->Color && int32(GeneratedBody->Color->SizeX) == ConfigResolution);

	// No override: back to the config's values.
	Tool->SetSurfaceOutputSettings(FaceSurface, FCharacterTattooBuilderOutputSettings());
	TestTrue(TEXT("Reset: the config's size"), GetFaceColor() && int32(GetFaceColor()->SizeX) == ConfigResolution);

	Tool->Shutdown();
	return true;
#endif // WITH_EDITORONLY_DATA
}

#endif // WITH_DEV_AUTOMATION_TESTS
