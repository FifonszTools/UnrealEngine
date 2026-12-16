// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"

#if WITH_DEV_AUTOMATION_TESTS && WITH_EDITOR

#include "CharacterEditTextureSynthesisToolTestTypes.h"
#include "CharacterEditToolsLatentTestSteps.h"

#include "Materials/MaterialBuildData.h"
#include "Misc/DataValidation.h"
#include "ResourceSource.h"
#include "StylizedTextureSynthesisConfig.h"
#include "StylizedTextureSynthesisTypes.h"
#include "TextureModel.h"
#include "TextureSynthesisGPUImage.h"
#include "TextureSynthesisModel.h"
#include "TextureSynthesisSession.h"
#include "TextureSynthesisSettings.h"
#include "UObject/PropertyText.h"
#include "Algo/Sort.h"
#include "AssetCompilingManager.h"
#include "Async/TaskGraphInterfaces.h"
#include "Containers/Ticker.h"
#include "Editor.h"
#include "DynamicRHI.h"
#include "Editor/TransBuffer.h"
#include "Engine/SkeletalMesh.h"
#include "Engine/SkinnedAssetCommon.h"
#include "HAL/FileManager.h"
#include "HAL/IConsoleManager.h"
#include "HAL/PlatformMemory.h"
#include "HAL/PlatformProcess.h"
#include "HAL/PlatformTime.h"
#include "HeadMeshFromRenderData.h"
#include "Engine/Texture2D.h"
#include "Framework/Application/SlateApplication.h"
#include "ImageCore.h"
#include "MaterialBakeAsset.h"
#include "MaterialDomain.h"
#include "Materials/Material.h"
#include "Materials/MaterialBuildData.h"
#include "Materials/MaterialEditorOnlyData.h"
#include "Materials/MaterialExpressionConstant3Vector.h"
#include "Materials/MaterialExpressionLinearInterpolate.h"
#include "Materials/MaterialExpressionScalarParameter.h"
#include "Materials/MaterialExpressionTextureSampleParameter2D.h"
#include "Materials/MaterialInstanceConstant.h"
#include "Materials/MaterialInstanceDynamic.h"
#include "Materials/MaterialInstanceEngineData.h"
#include "Misc/Crc.h"
#include "VT/RuntimeVirtualTexture.h"
#include "Misc/Optional.h"
#include "ScopedTransaction.h"
#include "Misc/ScopeExit.h"
#include "Serialization/MemoryWriter.h"
#include "Serialization/ObjectAndNameAsStringProxyArchive.h"
#include "Serialization/ObjectReader.h"
#include "Serialization/ObjectWriter.h"
#include "StructUtils/InstancedStruct.h"
#include "StructUtils/PropertyBag.h"
#include "TextureSynthesis/CharacterTextureSynthesisState.h"
#include "Tools/CharacterEditAssetLock.h"
#include "Tools/MaterialEditing/CharacterMaterialEditConfig.h"
#include "Tools/MaterialEditing/CharacterMaterialEditLeafStructRegistry.h"
#include "Tools/MaterialEditing/CharacterMaterialEditTool.h"
#include "Tools/MaterialEditing/CharacterTextureSynthesisModelSettings.h"
#include "Tools/MaterialEditing/Mappings/CharacterMaterialEditTextureSynthesisMappings.h"
#include "Tools/TextureSynthesis/CharacterEditTextureSynthesisTool.h"
#include "UObject/UObjectIterator.h"
#include "UObject/StrongObjectPtr.h"
#include "UObject/GarbageCollection.h"
#include "UObject/UnrealType.h"

// The texture synthesis inputs UI
#include "ContextObjectStore.h"
#include "Engine/TextureRenderTarget2D.h"
#include "TextureSynthesis/CharacterTextureSynthesisInputsRows.h"
#include "TextureSynthesis/SCharacterTextureSynthesisInputs.h"
#include "TextureSynthesis/SCharacterTextureSynthesisTintSlider.h"
#include "IDetailsView.h"
#include "IDetailTreeNode.h"
#include "IPropertyRowGenerator.h"
#include "ImageUtils.h"
#include "Input/Events.h"
#include "InputCoreTypes.h"
#include "InteractiveTool.h"
#include "InteractiveToolManager.h"
#include "InteractiveToolsContext.h"
#include "ISinglePropertyView.h"
#include "MaterialEdit/Customization/CharacterMaterialEditLeafStructRows.h"
#include "MaterialEdit/Customization/CharacterMaterialEditParameterDetails.h"
#include "MaterialEdit/Customization/CharacterMaterialEditToolCustomization.h"
#include "MaterialEdit/CharacterMaterialEditViewSettings.h"
#include "MaterialEdit/Customization/CharacterMaterialEditHierarchyDetails.h"
#include "MaterialEdit/Widgets/SCharacterUVColorPicker.h"
#include "Widgets/Input/SEditableTextBox.h"
#include "Misc/CommandLine.h"
#include "Misc/FileHelper.h"
#include "Misc/Parse.h"
#include "Misc/Paths.h"
#include "Modules/ModuleManager.h"
#include "PropertyEditorModule.h"
#include "PropertyHandle.h"
#include "RenderCooker/TextureBuildData.h"
#include "RenderingThread.h"
#include "Rendering/SkeletalMeshLODModel.h"
#include "Rendering/SkeletalMeshModel.h"
#include "RHICommandList.h"
#include "RHIGlobals.h"
#include "RHIStats.h"
#include "Slate/WidgetRenderer.h"
#include "Styling/AppStyle.h"
#include "TextureResource.h"
#include "Tools/CharacterEditToolRegistry.h"
#include "Tools/MaterialEditing/Mappings/CharacterMaterialEditDirectMappings.h"
#include "Tools/MaterialEditing/Mappings/CharacterMaterialEditUVMappings.h"
#include "Widgets/Colors/SColorBlock.h"
#include "Widgets/Layout/SBorder.h"
#include "Widgets/Layout/SBox.h"
#include "Widgets/SBoxPanel.h"
#include "Widgets/SNullWidget.h"
#include "Widgets/SWindow.h"
#include "Widgets/Text/STextBlock.h"

namespace UE::CharacterEditToolsEditor::TextureSynthesisToolTests
{
	/** The pixels InTexture shows, read from its CPU mip, which the tool keeps equal to them; empty without a texture. */
	TArray<FColor> ReadShownPixels(UTexture2D* InTexture)
	{
		TArray<FColor> Pixels;
		FTexturePlatformData* PlatformData = InTexture ? InTexture->GetPlatformData() : nullptr;
		if (!PlatformData || PlatformData->Mips.IsEmpty())
		{
			return Pixels;
		}
		FByteBulkData& BulkData = PlatformData->Mips[0].BulkData;
		if (const FColor* Data = static_cast<const FColor*>(BulkData.LockReadOnly()))
		{
			Pixels.Append(Data, BulkData.GetBulkDataSize() / sizeof(FColor));
		}
		BulkData.Unlock();
		return Pixels;
	}

	/** Whether InTexture's CPU mip holds InExpected's pixels, as BGRA8 sRGB. */
	bool ShowsImage(UTexture2D* InTexture, const FImage& InExpected)
	{
		FImage Expected;
		InExpected.CopyTo(Expected, ERawImageFormat::BGRA8, EGammaSpace::sRGB);
		const TArray<FColor> Pixels = ReadShownPixels(InTexture);
		return InTexture && InTexture->GetSizeX() == Expected.SizeX && InTexture->GetSizeY() == Expected.SizeY
			&& Pixels.Num() == Expected.AsBGRA8().Num() && FMemory::Memcmp(Pixels.GetData(), Expected.RawData.GetData(), Expected.RawData.Num()) == 0;
	}

	/** The fake model's image of InInputs, which the tool shows for them. */
	FImage MakeShownImage(const FCharacterEditTextureSynthesisToolTestInputs& InInputs)
	{
		return MakeFakeImage(FConstStructView::Make(InInputs));
	}

	/** The live textures in the transient package, where the tool makes its textures. */
	int32 CountTransientTextures()
	{
		int32 Num = 0;
		for (TObjectIterator<UTexture2D> It; It; ++It)
		{
			Num += It->GetOuter() == GetTransientPackage() ? 1 : 0;
		}
		return Num;
	}

	const FName SkinConfigName(TEXT("Skin"));
	const FName AlbedoOutputName(TEXT("Albedo"));
	const FName InputsPropertyName(TEXT("Inputs"));
	const FName AlbedoParameterName(TEXT("SynthesizedAlbedo"));
	const FName SynthesisAppearanceName(TEXT("Stylized"));
	const FName PlainAppearanceName(TEXT("Plain"));

	using UE::TextureSynthesis::EColorPicker;
	using UE::TextureSynthesis::FTextureSynthesisResult;
	using UE::TextureSynthesis::FTextureSynthesisSession;

	/** Starts InSession's load of the model of InSettings, as the texture synthesis tool does once the asset is loaded. */
	TFuture<FText> StartLoad(FTextureSynthesisSession& InSession, const FCharacterTextureSynthesisModelSettings& InSettings)
	{
		FString Error;
		const UTextureSynthesisConfig* Config = InSettings.FindModel(Error);
		return Config ? InSession.StartLoadAsync(Config, FConstStructView(InSettings.Options)) : MakeFulfilledPromise<FText>(FText::FromString(Error)).GetFuture();
	}

	/** The fake model's version of the test characters' model kinds (fake_model.txt of its import). */
	const TCHAR* const FakeModelVersion = TEXT("model-1");

	/** The fake stylized extension's picker gradients, as the widget tests read them. */
	FColor MakeFakePickerColor(EColorPicker InPicker, int32 InSlice, const FVector2f& InUV)
	{
		return FakeStylized::MakePickerColor(InPicker, InSlice, InUV);
	}

	struct FFakeStylizedModel
	{
		static constexpr int32 NumSlices = FakeStylized::NumSlices;
		static constexpr int32 NumFaceTextures = FakeStylized::NumFaceTextures;

		static FColor MakeFakePickerColor(EColorPicker InPicker, int32 InSlice, const FVector2f& InUV)
		{
			return UE::CharacterEditToolsEditor::TextureSynthesisToolTests::MakeFakePickerColor(InPicker, InSlice, InUV);
		}

		static FVector2f GetPickerUV(EColorPicker InPicker, const FColor& InColor)
		{
			const float U = float(InColor.R) / 255.0f;
			const float V = float(InColor.G) / 255.0f;
			return InPicker == EColorPicker::SkinTone
				? FVector2f((U - 0.35f) / 0.6f, (V - 0.2f) / 0.5f)
				: FVector2f((U - 0.4f) / 0.55f, (V - 0.1f) / 0.3f);
		}

		static FLinearColor GetShownColor(EColorPicker InPicker, int32 InSlice, const FVector2f& InUV)
		{
			return FakeStylized::GetShownColor(InPicker, InSlice, InUV);
		}
	};

	/** Gives InMesh a head section in a slot of the default head slot name, one triangle that the tool can read as the head. */
	void AddTestHeadSection(USkeletalMesh& InMesh)
	{
		const int32 MaterialIndex = InMesh.GetMaterials().Add(FSkeletalMaterial(UMaterial::GetDefaultMaterial(MD_Surface), UE::TextureSynthesis::GetDefaultHeadMaterialSlotName()));
		FSkeletalMeshModel* ImportedModel = InMesh.GetImportedModel();
		check(ImportedModel);
		FSkeletalMeshLODModel* LODModel = new FSkeletalMeshLODModel();
		ImportedModel->LODModels.Add(LODModel);
		LODModel->NumTexCoords = 1;
		FSkelMeshSection& Section = LODModel->Sections.AddDefaulted_GetRef();
		Section.MaterialIndex = static_cast<uint16>(MaterialIndex);
		Section.NumTriangles = 1;
		const FVector3f Positions[] = { FVector3f(0.0f, 0.0f, 0.0f), FVector3f(1.0f, 0.0f, 0.0f), FVector3f(0.0f, 0.0f, 1.0f) };
		const FVector2f UVs[] = { FVector2f(0.0f, 0.0f), FVector2f(1.0f, 0.0f), FVector2f(0.0f, 1.0f) };
		for (int32 Corner = 0; Corner < 3; ++Corner)
		{
			FSoftSkinVertex& Vertex = Section.SoftVertices.AddDefaulted_GetRef();
			Vertex.Position = Positions[Corner];
			Vertex.UVs[0] = UVs[Corner];
			LODModel->IndexBuffer.Add(static_cast<uint32>(Corner));
		}
		Section.NumVertices = Section.SoftVertices.Num();
	}

	/** Gives the test its own undo history, so it neither consumes nor leaves entries in the editor's. */
	class FScopedTestTransactionBuffer
	{
	public:
		FScopedTestTransactionBuffer()
		{
			if (GEditor == nullptr || GEditor->Trans.Get() == nullptr || GEditor->Trans->IsActive() || GIsTransacting)
			{
				return;
			}

			// Undoing flushes a focused text edit into the transaction buffer first, which could consume the test's undo.
			if (FSlateApplication::IsInitialized())
			{
				FSlateApplication::Get().ClearKeyboardFocus(EFocusCause::SetDirectly);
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

	private:
		TStrongObjectPtr<UTransactor> OriginalBuffer;
		TStrongObjectPtr<UTransBuffer> TestBuffer;
		bool bInstalled = false;
	};

	/**
	 * A character as the host sets it up: a config set whose Skin config holds the inputs, a face mesh, the material edit
	 * tool and the texture synthesis tool following it, both attached to the asset.
	 */
	struct FTestCharacter
	{
		/** What the models of this character's sessions report, and how the test holds them; current while the character lives. */
		TSharedRef<FFakeModelLog> Log = MakeShared<FFakeModelLog>();
		FScopedFakeModelLog ScopedLog{ Log };
		/** The sessions the tool created, as Settle saw them. */
		int32 NumSessions = 0;
		TWeakPtr<FTextureSynthesisSession> LastSession;
		TStrongObjectPtr<UCharacterMaterialEditConfigSet> ConfigSet;
		TStrongObjectPtr<USkeletalMesh> Mesh;
		TStrongObjectPtr<UCharacterEditTextureSynthesisToolTestAsset> Asset;
		TStrongObjectPtr<UCharacterMaterialEditTool> MaterialTool;
		TStrongObjectPtr<UCharacterEditTextureSynthesisTool> TextureSynthesisTool;
		/** The model of the synthesizing appearance, kept alive for its settings' soft reference. */
		TStrongObjectPtr<UCharacterEditTextureSynthesisToolTestConfig> Model;
		TSharedPtr<FCharacterEditAssetLock> AssetLock;
		FCharacterTextureSynthesisModelSettings* ModelSettings = nullptr;
		UCharacterMaterialEditTextureSynthesisMappings* Mappings = nullptr;
		/** The struct of the Inputs property, and the model kind of the synthesizing appearance, whose inputs struct it must be. */
		const UScriptStruct* InputsStruct = FCharacterEditTextureSynthesisToolTestInputs::StaticStruct();
		TSubclassOf<UCharacterEditTextureSynthesisToolTestConfig> ModelClass = UCharacterEditTextureSynthesisToolTestConfig::StaticClass();
		/** Gives the tool the face mesh as its head once it is initialized. */
		bool bSetHeadMesh = true;
		int32 FaceChanges = 0;
		int32 TextureSynthesisCommits = 0;

		~FTestCharacter()
		{
			// No load or request waits for the test once it ends.
			Log->ReleaseAll();
			Settle();
		}

		/** Imports InVersion as the fake model of InModel unless it holds that version, so that every test starts from the same model. */
		static void ImportFakeModel(UCharacterEditTextureSynthesisToolTestConfig& InModel, const FString& InVersion)
		{
			if (InModel.GetModelVersion() != InVersion)
			{
				FString Error;
				ensureMsgf(InModel.ImportFakeModel(InVersion, Error), TEXT("The fake model %s does not import: %s"), *InVersion, *Error);
			}
		}

		/** Replaces the model's files with another version, as a re-import does: the stored textures of the old one are stale. */
		void SetModelVersion(const FString& InVersion)
		{
			ImportFakeModel(*Model, InVersion);
		}

		/**
		 * Runs the tool's texture synthesis session as the editor would between frames: the game-thread tasks (the end of a
		 * model load) and the core ticker (the session's head changes and requests), until the session waits for nothing
		 * but the loads and requests the test holds.
		 */
		void Settle()
		{
			const double EndTime = FPlatformTime::Seconds() + 10.0;
			int32 QuietRounds = 0;
			while (QuietRounds < 2 && FPlatformTime::Seconds() < EndTime)
			{
				FTaskGraphInterface::Get().ProcessThreadUntilIdle(ENamedThreads::GameThread);
				FTSTicker::GetCoreTicker().Tick(0.0f);
				const TSharedPtr<FTextureSynthesisSession> Session = TextureSynthesisTool ? TextureSynthesisTool->GetSession() : nullptr;
				if (Session.IsValid() && Session != LastSession.Pin())
				{
					++NumSessions;
					LastSession = Session;
				}
				const bool bRequestHeld = Session.IsValid() && Session->IsRequestRunning() && Log->GetNumHeldRequests() > 0;
				const bool bLoading = Session.IsValid() && Session->IsLoading() && !Log->IsLoadHeld();
				const bool bBusy = Session.IsValid() && (bLoading || (!bRequestHeld && (Session->IsRequestWaiting() || Session->IsRequestRunning())));
				QuietRounds = bBusy ? 0 : QuietRounds + 1;
				if (bLoading)
				{
					FPlatformProcess::SleepNoStats(0.001f);
				}
			}
		}

		/** The requests of the tool's session that run or wait. */
		int32 GetNumPendingRequests() const
		{
			const TSharedPtr<FTextureSynthesisSession> Session = TextureSynthesisTool ? TextureSynthesisTool->GetSession() : nullptr;
			return Session.IsValid() ? (Session->IsRequestRunning() ? 1 : 0) + (Session->IsRequestWaiting() ? 1 : 0) : 0;
		}

		/** Makes the held request done, and runs the session until it is handled. False when no request is held. */
		bool CompleteRequest()
		{
			const bool bCompleted = Log->CompleteRequest();
			Settle();
			return bCompleted;
		}

		/** Fails the held request, and runs the session until it is handled. False when no request is held. */
		bool FailRequest()
		{
			const bool bFailed = Log->FailRequest();
			Settle();
			return bFailed;
		}

		/** Ends the held load, and runs the session until it is ready. False when no load is held. */
		bool CompleteLoad()
		{
			const bool bCompleted = Log->CompleteLoad();
			Settle();
			return bCompleted;
		}

		/** Fails the held load, and runs the session until the failure is handled. False when no load is held. */
		bool FailLoad()
		{
			const bool bFailed = Log->FailLoad();
			Settle();
			return bFailed;
		}

		/** Builds the character; InDefaultAppearance picks whether it opens on the synthesizing appearance. */
		void Create(FName InDefaultAppearance, const FCharacterTextureSynthesisState& InStoredState = FCharacterTextureSynthesisState(),
			const FCharacterEditTextureSynthesisToolTestInputs& InStoredInputs = FCharacterEditTextureSynthesisToolTestInputs(),
			TFunction<void(UCharacterMaterialEditConfig&)> InEditSkinConfig = {},
			TFunction<void(UCharacterMaterialEditConfigSet&)> InEditConfigSet = {})
		{
			ConfigSet.Reset(NewObject<UCharacterMaterialEditConfigSet>());
			ConfigSet->ReferenceMeshes.Add(TEXT("Face"), FCharacterMaterialReferenceMesh());

			UCharacterMaterialEditConfig* SkinConfig = NewObject<UCharacterMaterialEditConfig>(ConfigSet.Get());
			SkinConfig->CustomPropertiesStruct.AddProperty(InputsPropertyName, EPropertyBagPropertyType::Struct, const_cast<UScriptStruct*>(InputsStruct));
			Mappings = NewObject<UCharacterMaterialEditTextureSynthesisMappings>(SkinConfig);
			SkinConfig->Mappings.Add(Mappings);
			ConfigSet->Configs.Add(SkinConfigName, SkinConfig);
			if (InEditSkinConfig)
			{
				InEditSkinConfig(*SkinConfig);
			}

			for (const FName AppearanceName : { SynthesisAppearanceName, PlainAppearanceName })
			{
				UCharacterMaterialAppearance* Appearance = NewObject<UCharacterMaterialAppearance>(ConfigSet.Get());
				UCharacterMaterialAppearanceSet* Set = NewObject<UCharacterMaterialAppearanceSet>(Appearance);
				Set->MeshName = TEXT("Face");
				Set->SlotMaterials.Add(TEXT("Skin"), UMaterial::GetDefaultMaterial(MD_Surface));
				Appearance->MaterialSets.Add(Set);
				ConfigSet->Appearances.Add(AppearanceName, Appearance);
			}

			UCharacterMaterialAppearance* SynthesisAppearance = ConfigSet->Appearances[SynthesisAppearanceName];
			SynthesisAppearance->bUseTextureSynthesis = true;
			ModelSettings = &SynthesisAppearance->TextureSynthesis;
			// One name per kind, so that every session of a test has the same model and so the same source keys.
			const FString ModelName = ModelClass == UCharacterEditTextureSynthesisToolTestConfig::StaticClass() ? FString(TEXT("CharacterEditTextureSynthesisToolTestModel")) : ModelClass->GetName();
			UCharacterEditTextureSynthesisToolTestConfig* ExistingModel = FindObject<UCharacterEditTextureSynthesisToolTestConfig>(GetTransientPackage(), *ModelName);
			Model.Reset(ExistingModel ? ExistingModel : NewObject<UCharacterEditTextureSynthesisToolTestConfig>(GetTransientPackage(), ModelClass.Get(), FName(*ModelName)));
			ImportFakeModel(*Model, FakeModelVersion);
			ModelSettings->Model = Model.Get();
			ModelSettings->Options.InitializeAs<FCharacterEditTextureSynthesisToolTestOptions>();
			FCharacterMaterialEditTextureSynthesisMapping& Mapping = Mappings->Mappings.AddDefaulted_GetRef();
			Mapping.InputsProperty = InputsPropertyName;
			FCharacterTextureSynthesisBinding& Binding = Mapping.TextureBindings.AddDefaulted_GetRef();
			Binding.Output = AlbedoOutputName;
			Binding.TargetMaterialSlots.Add({ TEXT("Face"), TEXT("Skin") });
			Binding.TextureParameter = AlbedoParameterName;

			ConfigSet->DefaultAppearance = InDefaultAppearance;
			if (InEditConfigSet)
			{
				InEditConfigSet(*ConfigSet);
			}
			// The other models the test gives its appearances load from files too.
			for (const TPair<FName, TObjectPtr<UCharacterMaterialAppearance>>& Appearance : ConfigSet->Appearances)
			{
				UCharacterEditTextureSynthesisToolTestConfig* AppearanceModel = Appearance.Value
					? Cast<UCharacterEditTextureSynthesisToolTestConfig>(const_cast<UTextureSynthesisConfig*>(Appearance.Value->TextureSynthesis.FindModel()))
					: nullptr;
				if (AppearanceModel && AppearanceModel->GetEntries().IsEmpty())
				{
					ImportFakeModel(*AppearanceModel, FakeModelVersion);
				}
			}

			Mesh.Reset(NewObject<USkeletalMesh>());
			Mesh->GetMaterials().Add(FSkeletalMaterial(UMaterial::GetDefaultMaterial(MD_Surface), FName(TEXT("Skin"))));
			AddTestHeadSection(*Mesh);

			Asset.Reset(NewObject<UCharacterEditTextureSynthesisToolTestAsset>(GetTransientPackage(), NAME_None, RF_Transactional));
			Asset->TextureSynthesisState = InStoredState;
			AssetLock = MakeShared<FCharacterEditAssetLock>(Asset.Get());

			FInstancedStruct InitialState;
			InitialState.InitializeAs(SkinConfig->CustomPropertiesStruct.GetPropertyBagStruct(), SkinConfig->CustomPropertiesStruct.GetValue().GetMemory());
			const FStructProperty* InputsProperty = CastFieldChecked<FStructProperty>(InitialState.GetScriptStruct()->FindPropertyByName(InputsPropertyName));
			if (InputsProperty->Struct == FCharacterEditTextureSynthesisToolTestInputs::StaticStruct())
			{
				*InputsProperty->ContainerPtrToValuePtr<FCharacterEditTextureSynthesisToolTestInputs>(InitialState.GetMutableMemory()) = InStoredInputs;
			}
			MaterialTool.Reset(NewObject<UCharacterMaterialEditTool>(GetTransientPackage(), NAME_None, RF_Transactional));
			UCharacterMaterialEditTool::FInitParams MaterialParams;
			MaterialParams.ConfigSet = ConfigSet.Get();
			MaterialParams.InitialParameterStates.Add(SkinConfigName, InitialState);
			MaterialParams.ToolName = TEXT("MaterialEdit");
			MaterialTool->Initialize(MaterialParams);
			MaterialTool->SetAssetLock(AssetLock);

			TextureSynthesisTool.Reset(NewObject<UCharacterEditTextureSynthesisTool>(GetTransientPackage(), NAME_None, RF_Transactional));
			UCharacterEditTextureSynthesisTool::FInitParams TextureSynthesisParams;
			TextureSynthesisParams.MaterialEditTool = MaterialTool.Get();
			TextureSynthesisParams.InitialState = InStoredState;
			TextureSynthesisParams.ToolName = TEXT("TextureSynthesis");
			TextureSynthesisTool->Initialize(TextureSynthesisParams);
			TextureSynthesisTool->SetAssetLock(AssetLock);

			// The host mirrors the stored textures onto its asset, as it does for every tool.
			TextureSynthesisTool->OnChanged.AddLambda([this](FConstStructView)
			{
				++FaceChanges;
			});
			TextureSynthesisTool->OnCommitted.AddLambda([this](FConstStructView)
			{
				++TextureSynthesisCommits;
				Asset->TextureSynthesisState = TextureSynthesisTool->GetCommittedState();
			});

			if (bSetHeadMesh)
			{
				TextureSynthesisTool->SetHeadMesh(Mesh.Get(), TEXT("head-1"));
			}
			MaterialTool->SetTargetMeshes({ { TEXT("Face"), Mesh.Get() } });
			Settle();
		}

		void Destroy()
		{
			if (TextureSynthesisTool)
			{
				TextureSynthesisTool->Shutdown();
				TextureSynthesisTool->OnChanged.Clear();
				TextureSynthesisTool->OnCommitted.Clear();
				TextureSynthesisTool->SetAssetLock(nullptr);
			}
			if (MaterialTool)
			{
				MaterialTool->Shutdown();
				MaterialTool->SetAssetLock(nullptr);
			}
		}

		TSharedPtr<FTextureSynthesisSession> GetSession() const
		{
			return TextureSynthesisTool ? TextureSynthesisTool->GetSession() : nullptr;
		}

		static FCharacterEditTextureSynthesisToolTestInputs MakeInputs(float InSkinU, int32 InFaceTextureIndex = 0)
		{
			FCharacterEditTextureSynthesisToolTestInputs Inputs;
			Inputs.SkinU = InSkinU;
			Inputs.FaceTextureIndex = InFaceTextureIndex;
			return Inputs;
		}

		/** The working state with InInputs, a value of InputsStruct, in the Inputs property. */
		template <typename InputsType>
		FInstancedStruct MakeState(const InputsType& InInputs) const
		{
			FInstancedStruct State = MaterialTool->GetState(SkinConfigName);
			const FStructProperty* Property = CastFieldChecked<FStructProperty>(State.GetScriptStruct()->FindPropertyByName(InputsPropertyName));
			check(Property->Struct == InputsType::StaticStruct());
			*Property->ContainerPtrToValuePtr<InputsType>(State.GetMutableMemory()) = InInputs;
			return State;
		}

		template <typename InputsType>
		void Preview(const InputsType& InInputs)
		{
			MaterialTool->PreviewState(SkinConfigName, MakeState(InInputs));
			Settle();
		}

		template <typename InputsType>
		void Commit(const InputsType& InInputs)
		{
			Preview(InInputs);
			MaterialTool->Commit(SkinConfigName);
			Settle();
		}

		template <typename InputsType>
		FString KeyOf(const InputsType& InInputs) const
		{
			return TextureSynthesisTool->MakeSourceKey(FConstStructView::Make(InInputs));
		}

		/** The path stored textures of the appearance's model record. */
		FSoftObjectPath GetModelPath() const
		{
			return FSoftObjectPath(Model.Get());
		}

		const FCharacterTextureEntry* FindStored() const
		{
			return TextureSynthesisTool->GetCommittedState().Find(GetModelPath(), AlbedoOutputName, ECharacterTextureOrigin::Synthesized);
		}

		/** The override of InParameter on the face slot's material, unset when the material has none. */
		TOptional<float> GetMaterialScalar(FName InParameter) const
		{
			const UMaterialInstanceDynamic* Material = Cast<UMaterialInstanceDynamic>(Mesh->GetMaterials()[0].MaterialInterface);
			const FScalarParameterValue* Value = Material
				? Material->ScalarParameterValues.FindByPredicate([InParameter](const FScalarParameterValue& InValue) { return InValue.ParameterInfo.Name == InParameter; })
				: nullptr;
			return Value ? TOptional<float>(Value->ParameterValue) : TOptional<float>();
		}

		/** The texture the face slot's material holds in the synthesized albedo parameter, or null. */
		UTexture* GetMaterialTexture() const
		{
			const UMaterialInstanceDynamic* Material = Cast<UMaterialInstanceDynamic>(Mesh->GetMaterials()[0].MaterialInterface);
			if (!Material)
			{
				return nullptr;
			}

			for (const FTextureParameterValue& Value : Material->TextureParameterValues)
			{
				if (Value.ParameterInfo.Name == AlbedoParameterName)
				{
					return Value.ParameterValue;
				}
			}
			return nullptr;
		}
	};

	/** Registers the test inputs as a leaf value for the test's duration, as a model kind's module would on startup. */
	struct FScopedTestInputsRegistration
	{
		FScopedTestInputsRegistration()
		{
			FCharacterMaterialEditLeafStruct LeafStruct;
			LeafStruct.bDirectSource = false;
			LeafStruct.MappingKind = UCharacterMaterialEditTextureSynthesisMappings::LeafMappingKind;
			FCharacterMaterialEditLeafStructRegistry::Get().Register(FCharacterEditTextureSynthesisToolTestInputs::StaticStruct(), MoveTemp(LeafStruct));
		}

		~FScopedTestInputsRegistration()
		{
			FCharacterMaterialEditLeafStructRegistry::Get().Unregister(FCharacterEditTextureSynthesisToolTestInputs::StaticStruct());
		}
	};

	/** The stylized inputs of the Inputs property, the struct the stylized rows are registered for. */
	void UseStylizedInputs(FTestCharacter& InOutCharacter)
	{
		InOutCharacter.InputsStruct = FStylizedTextureSynthesisInputs::StaticStruct();
		InOutCharacter.ModelClass = UCharacterEditTextureSynthesisToolStylizedTestConfig::StaticClass();
	}

	/** The rows' context of the Inputs property: the character's texture synthesis tool serves it while its appearance reads it. */
	TSharedRef<FCharacterTextureSynthesisInputsContext> MakeInputsContext(const FTestCharacter& InCharacter)
	{
		return MakeShared<FCharacterTextureSynthesisInputsContext>(TArray<TWeakObjectPtr<UCharacterEditTextureSynthesisTool>>({ InCharacter.TextureSynthesisTool.Get() }), InputsPropertyName);
	}

	/** Searches InRoot and its descendants for a widget of type InType. */
	TSharedPtr<SWidget> FindWidgetOfType(const TSharedRef<SWidget>& InRoot, FName InType)
	{
		if (InRoot->GetType() == InType)
		{
			return InRoot;
		}

		FChildren* Children = InRoot->GetChildren();
		for (int32 Index = 0; Children && Index < Children->Num(); ++Index)
		{
			if (TSharedPtr<SWidget> Found = FindWidgetOfType(Children->GetChildAt(Index), InType))
			{
				return Found;
			}
		}
		return nullptr;
	}

	/** Collects InRoot and its descendants of type InType, in tree order. */
	void FindWidgetsOfType(const TSharedRef<SWidget>& InRoot, FName InType, TArray<TSharedPtr<SWidget>>& OutWidgets)
	{
		if (InRoot->GetType() == InType)
		{
			OutWidgets.Add(InRoot);
		}

		FChildren* Children = InRoot->GetChildren();
		for (int32 Index = 0; Children && Index < Children->Num(); ++Index)
		{
			FindWidgetsOfType(Children->GetChildAt(Index), InType, OutWidgets);
		}
	}

	/** A small uncompressed sRGB texture of one color, the skin material's default albedo; sRGB like synthesized textures. */
	UTexture2D* NewSolidColorTexture(const FColor& InColor)
	{
		UTexture2D* Texture = NewObject<UTexture2D>(GetTransientPackage(), NAME_None, RF_Transient);
		TArray<FColor> Pixels;
		Pixels.Init(InColor, 4 * 4);
		Texture->GetPartial<FTextureBuildData>().Source.Init(4, 4, 1, 1, TSF_BGRA8, reinterpret_cast<const uint8*>(Pixels.GetData()));
		Texture->SRGB = true;
		Texture->CompressionSettings = TC_EditorIcon;
		Texture->GetPartial<FTextureBuildData>().MipGenSettings = TMGS_NoMipmaps;
		Texture->UpdateResource();
		Texture->BlockOnAnyAsyncBuild();
		return Texture;
	}

	/**
	 * A wide uncompressed sRGB swatch for a non-TS UV color row, as the skin tone texture the panel's UV mappings name:
	 * light to dark from left to right, warmer from top to bottom.
	 */
	UTexture2D* NewUVSwatchTexture()
	{
		constexpr int32 Width = 256;
		constexpr int32 Height = 128;
		UTexture2D* Texture = NewObject<UTexture2D>(GetTransientPackage(), NAME_None, RF_Transient);
		TArray<FColor> Pixels;
		Pixels.SetNumUninitialized(Width * Height);
		for (int32 Row = 0; Row < Height; ++Row)
		{
			for (int32 Column = 0; Column < Width; ++Column)
			{
				const float U = static_cast<float>(Column) / (Width - 1);
				const float V = static_cast<float>(Row) / (Height - 1);
				const float Light = 1.0f - 0.8f * U;
				Pixels[Row * Width + Column] = FLinearColor(Light * (0.95f + 0.05f * V), Light * (0.8f - 0.15f * V), Light * (0.7f - 0.3f * V)).ToFColor(/*bSRGB*/ true);
			}
		}
		Texture->GetPartial<FTextureBuildData>().Source.Init(Width, Height, 1, 1, TSF_BGRA8, reinterpret_cast<const uint8*>(Pixels.GetData()));
		Texture->SRGB = true;
		Texture->CompressionSettings = TC_EditorIcon;
		Texture->GetPartial<FTextureBuildData>().MipGenSettings = TMGS_NoMipmaps;
		Texture->UpdateResource();
		Texture->BlockOnAnyAsyncBuild();
		return Texture;
	}

	/** The texts of the visible text blocks in InRoot, in tree order. */
	void FindVisibleTexts(const TSharedRef<SWidget>& InRoot, TArray<FString>& OutTexts)
	{
		if (!InRoot->GetVisibility().IsVisible())
		{
			return;
		}
		if (InRoot->GetType() == FName(TEXT("STextBlock")))
		{
			OutTexts.Add(StaticCastSharedRef<STextBlock>(InRoot)->GetText().ToString());
		}
		FChildren* Children = InRoot->GetChildren();
		for (int32 Index = 0; Children && Index < Children->Num(); ++Index)
		{
			FindVisibleTexts(Children->GetChildAt(Index), OutTexts);
		}
	}

	/** Whether InRoot shows a text block of InText. */
	bool HasVisibleText(const TSharedRef<SWidget>& InRoot, const TCHAR* InText)
	{
		TArray<FString> Texts;
		FindVisibleTexts(InRoot, Texts);
		return Texts.Contains(InText);
	}

	/**
	 * A skin material whose base color is the synthesized albedo parameter, InDefaultAlbedo until it is set. The sampler
	 * is Color: synthesized textures are sRGB, and a bake refuses a Linear Color sampler for them.
	 */
	UMaterial* NewSkinMaterial(UTexture* InDefaultAlbedo)
	{
		UMaterial* Material = NewObject<UMaterial>(GetTransientPackage(), NAME_None, RF_Transient);
		Material->SetShadingModel(MSM_DefaultLit);
		UMaterialExpressionTextureSampleParameter2D* Albedo = NewObject<UMaterialExpressionTextureSampleParameter2D>(Material);
		Albedo->ParameterName = AlbedoParameterName;
		Albedo->Texture = InDefaultAlbedo;
		Albedo->SamplerType = SAMPLERTYPE_Color;
		Albedo->ExpressionGUID = FGuid::NewGuid();
		Material->GetPartial<FMaterialBuildData>().GetExpressionCollection().AddExpression(Albedo);
		Material->GetEditorOnlyData()->BaseColor.Connect(0, Albedo);
		Material->PostEditChange();
		FAssetCompilingManager::Get().FinishAllCompilation();
		return Material;
	}

	/** The scalar that makes the gated skin material read the albedo parameter, as "Use Base Color Texture" does on a character skin. */
	const FName UseAlbedoParameterName(TEXT("UseSynthesizedAlbedo"));

	/**
	 * A skin material like a character skin: its base color is InOwnColor unless the UseAlbedoParameterName scalar (0 by
	 * default) is 1, which makes it read the synthesized albedo parameter (InDefaultAlbedo until it is set).
	 */
	UMaterial* NewGatedSkinMaterial(UTexture* InDefaultAlbedo, const FLinearColor& InOwnColor)
	{
		UMaterial* Material = NewObject<UMaterial>(GetTransientPackage(), NAME_None, RF_Transient);
		Material->SetShadingModel(MSM_DefaultLit);
		UMaterialExpressionTextureSampleParameter2D* Albedo = NewObject<UMaterialExpressionTextureSampleParameter2D>(Material);
		Albedo->ParameterName = AlbedoParameterName;
		Albedo->Texture = InDefaultAlbedo;
		Albedo->SamplerType = SAMPLERTYPE_Color;
		Albedo->ExpressionGUID = FGuid::NewGuid();
		UMaterialExpressionConstant3Vector* OwnColor = NewObject<UMaterialExpressionConstant3Vector>(Material);
		OwnColor->Constant = InOwnColor;
		UMaterialExpressionScalarParameter* UseAlbedo = NewObject<UMaterialExpressionScalarParameter>(Material);
		UseAlbedo->ParameterName = UseAlbedoParameterName;
		UseAlbedo->DefaultValue = 0.0f;
		UseAlbedo->ExpressionGUID = FGuid::NewGuid();
		UMaterialExpressionLinearInterpolate* Gate = NewObject<UMaterialExpressionLinearInterpolate>(Material);
		Gate->A.Connect(0, OwnColor);
		Gate->B.Connect(0, Albedo);
		Gate->Alpha.Connect(0, UseAlbedo);
		for (UMaterialExpression* Expression : TArray<UMaterialExpression*>({ Albedo, OwnColor, UseAlbedo, Gate }))
		{
			Material->GetPartial<FMaterialBuildData>().GetExpressionCollection().AddExpression(Expression);
		}
		Material->GetEditorOnlyData()->BaseColor.Connect(0, Gate);
		Material->PostEditChange();
		FAssetCompilingManager::Get().FinishAllCompilation();
		return Material;
	}

	const FName SkinBakeEntryName(TEXT("Skin"));
	const FName BakedSkinColorName(TEXT("T_BakedSkinColor"));

	/**
	 * A bake asset with one entry that bakes InMaterial's base color, uncompressed and linear, into a child of InMaterial
	 * whose albedo parameter holds the baked texture.
	 */
	UMaterialBakeAsset* NewSkinBakeAsset(UObject* InOuter, UMaterialInterface* InMaterial)
	{
		UMaterialBakeAsset* Asset = NewObject<UMaterialBakeAsset>(InOuter);
		FMaterialBakeEntry& Entry = Asset->Entries.AddDefaulted_GetRef();
		Entry.Name = SkinBakeEntryName;
		Entry.Material = InMaterial;

		FMaterialBakeOutput& Output = Entry.Outputs.AddDefaulted_GetRef();
		Output.Name = BakedSkinColorName;
		Output.Size = FIntPoint(32, 32);
		Output.bSRGB = false;
		Output.Compression = TC_VectorDisplacementmap;
		FMaterialBakeChannelMapping& Mapping = Output.Channels.AddDefaulted_GetRef();
		Mapping.SourceProperty = MP_BaseColor;
		Mapping.RTarget = EMaterialBakeTextureChannel::R;
		Mapping.GTarget = EMaterialBakeTextureChannel::G;
		Mapping.BTarget = EMaterialBakeTextureChannel::B;

		Entry.TargetMaterial.Parent = InMaterial;
		Entry.TargetMaterial.Name = TEXT("MI_BakedSkin");
		FMaterialBakeParameterOverride& Override = Entry.TargetMaterial.ParameterValues.AddDefaulted_GetRef();
		Override.Parameter = FMaterialParameterInfo(AlbedoParameterName);
		Override.Type = EMaterialBakeParameterType::Texture;
		Override.TextureSource = EMaterialBakeTextureSource::BakeOutput;
		Override.BakeOutputName = BakedSkinColorName;
		return Asset;
	}

	/** Makes InAppearance show InMaterial on the face's skin slot and bake that slot through a skin bake asset. */
	void SetUpSkinBake(UCharacterMaterialAppearance& InAppearance, UMaterialInterface* InMaterial)
	{
		InAppearance.MaterialSets[0]->SlotMaterials.Add(TEXT("Skin"), InMaterial);
		InAppearance.bAllowBaking = true;
		InAppearance.BakeAsset = NewSkinBakeAsset(&InAppearance, InMaterial);
		FCharacterMaterialBakeBinding& Binding = InAppearance.BakeBindings.AddDefaulted_GetRef();
		Binding.EntryName = SkinBakeEntryName;
		Binding.Slot.MeshName = TEXT("Face");
		Binding.Slot.MaterialSlotName = TEXT("Skin");
	}

	bool ArePixelsEqual(const FCharacterTextureEntry* InEntry, const FImage& InExpected)
	{
		const TOptional<FImage> Decoded = InEntry ? InEntry->DecodeImage() : TOptional<FImage>();
		return Decoded && Decoded->SizeX == InExpected.SizeX && Decoded->SizeY == InExpected.SizeY
			&& Decoded->RawData == InExpected.RawData;
	}
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCharacterEditTextureSynthesisToolEditCommitTest,
	"CharacterCreationTools.TextureSynthesis.EditAndCommit",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FCharacterEditTextureSynthesisToolEditCommitTest::RunTest(const FString& Parameters)
{
	using namespace UE::CharacterEditToolsEditor::TextureSynthesisToolTests;

	FScopedTestTransactionBuffer TransactionBuffer;
	if (!TestTrue(TEXT("Isolated transaction buffer available"), TransactionBuffer.IsValid()))
	{
		return false;
	}
	FScopedTestInputsRegistration Registration;
	FTestCharacter Character;
	Character.Create(SynthesisAppearanceName);
	ON_SCOPE_EXIT
	{
		Character.Destroy();
	};

	TestTrue(TEXT("The synthesizing appearance activates the tool"), Character.TextureSynthesisTool->IsActive());
	TestTrue(TEXT("The session is ready"), Character.TextureSynthesisTool->IsModelReady());
	TestEqual(TEXT("One session is created"), Character.NumSessions, 1);
	TestEqual(TEXT("The head mesh reaches the ready session"), Character.Log->NumSetHeadMesh, 1);
	TestEqual(TEXT("Opening without a stored texture synthesizes the inputs once"), Character.Log->NumRequests, 1);
	TestEqual(TEXT("Opening with the default inputs stores their texture"), Character.FindStored() ? Character.FindStored()->SourceKey : FString(),
		Character.KeyOf(FCharacterEditTextureSynthesisToolTestInputs()));

	int32 MaterialChanges = 0;
	const FDelegateHandle MaterialChangesHandle = Character.MaterialTool->OnChanged.AddLambda([&MaterialChanges](FConstStructView)
	{
		++MaterialChanges;
	});
	ON_SCOPE_EXIT
	{
		Character.MaterialTool->OnChanged.Remove(MaterialChangesHandle);
	};

	const int32 CommitsBefore = Character.TextureSynthesisCommits;
	const FCharacterEditTextureSynthesisToolTestInputs Edited = FTestCharacter::MakeInputs(0.25f);
	Character.Preview(Edited);
	TestEqual(TEXT("An edit fires the material edit tool's OnChanged"), MaterialChanges, 1);
	TestEqual(TEXT("An edit requests a texture"), Character.Log->NumRequests, 2);
	UTexture2D* PreviewTexture = Character.TextureSynthesisTool->GetTexture();
	TestNotNull(TEXT("The preview texture is shown"), PreviewTexture);
	TestTrue(TEXT("The preview texture is written to the bound slot"), Character.GetMaterialTexture() == PreviewTexture);
	TestEqual(TEXT("A preview stores nothing"), Character.TextureSynthesisCommits, CommitsBefore);
	TestNotEqual(TEXT("A preview leaves the stored texture"), Character.FindStored()->SourceKey, Character.KeyOf(Edited));

	Character.MaterialTool->Commit(SkinConfigName);
	Character.Settle();
	TestEqual(TEXT("A commit fires the texture synthesis tool's OnCommitted once"), Character.TextureSynthesisCommits, CommitsBefore + 1);
	TestEqual(TEXT("A commit makes no request for the texture it previewed"), Character.Log->NumRequests, 2);
	const FCharacterTextureEntry* Stored = Character.FindStored();
	if (TestNotNull(TEXT("A commit stores the texture"), Stored))
	{
		TestEqual(TEXT("The stored texture is keyed by the committed inputs"), Stored->SourceKey, Character.KeyOf(Edited));
		TestEqual(TEXT("The stored texture keeps its size"), Stored->Info.SizeX, 8);
		TestTrue(TEXT("The stored texture holds the session's pixels"),
			ArePixelsEqual(Stored, MakeFakeImage(FConstStructView::Make(Edited))));
	}
	TestEqual(TEXT("The host persisted the stored texture"), Character.Asset->TextureSynthesisState.Textures.Num(), 1);
	TestFalse(TEXT("The stored texture is current"), Character.TextureSynthesisTool->IsStoredTextureStale());

	// A commit whose result is still being made stores it when it arrives, in the commit's undo step.
	Character.Log->bAutoComplete = false;
	const FCharacterEditTextureSynthesisToolTestInputs Late = FTestCharacter::MakeInputs(0.75f);
	Character.Commit(Late);
	TestEqual(TEXT("A pending commit keeps the old stored texture"), Character.FindStored()->SourceKey, Character.KeyOf(Edited));
	Character.CompleteRequest();
	TestEqual(TEXT("A late result of the committed inputs is stored"), Character.FindStored()->SourceKey, Character.KeyOf(Late));
	TestTrue(TEXT("Undo the late commit"), GEditor->UndoTransaction());
	Character.Settle();
	TestEqual(TEXT("Undo restores the texture from before the late commit"), Character.FindStored()->SourceKey, Character.KeyOf(Edited));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCharacterEditTextureSynthesisToolUndoTest,
	"CharacterCreationTools.TextureSynthesis.UndoRedo",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FCharacterEditTextureSynthesisToolUndoTest::RunTest(const FString& Parameters)
{
	using namespace UE::CharacterEditToolsEditor::TextureSynthesisToolTests;

	FScopedTestTransactionBuffer TransactionBuffer;
	if (!TestTrue(TEXT("Isolated transaction buffer available"), TransactionBuffer.IsValid()))
	{
		return false;
	}
	FScopedTestInputsRegistration Registration;
	FTestCharacter Character;
	Character.Create(SynthesisAppearanceName);
	ON_SCOPE_EXIT
	{
		Character.Destroy();
	};

	const FCharacterEditTextureSynthesisToolTestInputs First = FTestCharacter::MakeInputs(0.25f);
	const FCharacterEditTextureSynthesisToolTestInputs Second = FTestCharacter::MakeInputs(0.5f, 3);
	Character.Commit(First);
	const TArray<uint8> FirstPng = Character.FindStored()->PngData;
	Character.Commit(Second);
	const int32 RequestsBeforeUndo = Character.Log->NumRequests;

	auto ReadCommittedInputs = [&Character]()
	{
		FInstancedStruct State = Character.MaterialTool->GetCommittedState(SkinConfigName);
		const FStructProperty* Property = CastFieldChecked<FStructProperty>(State.GetScriptStruct()->FindPropertyByName(InputsPropertyName));
		return *Property->ContainerPtrToValuePtr<FCharacterEditTextureSynthesisToolTestInputs>(State.GetMemory());
	};

	TestTrue(TEXT("Undo the second commit"), GEditor->UndoTransaction());
	Character.Settle();
	TestEqual(TEXT("Undo restores the inputs"), ReadCommittedInputs().SkinU, 0.25f);
	TestEqual(TEXT("Undo restores the stored texture's key"), Character.FindStored()->SourceKey, Character.KeyOf(First));
	TestTrue(TEXT("Undo restores the stored texture's pixels"), Character.FindStored()->PngData == FirstPng);
	TestEqual(TEXT("Undo runs no request"), Character.Log->NumRequests, RequestsBeforeUndo);
	TestTrue(TEXT("The restored texture is written to the slot"), Character.GetMaterialTexture() == Character.TextureSynthesisTool->GetTexture());
	TestTrue(TEXT("The host re-persists the restored texture"), Character.Asset->TextureSynthesisState.Textures.Num() == 1
		&& Character.Asset->TextureSynthesisState.Textures[0].PngData == FirstPng);

	TestTrue(TEXT("Redo the second commit"), GEditor->RedoTransaction());
	Character.Settle();
	TestEqual(TEXT("Redo restores the inputs"), ReadCommittedInputs().SkinU, 0.5f);
	TestEqual(TEXT("Redo restores the stored texture"), Character.FindStored()->SourceKey, Character.KeyOf(Second));
	TestEqual(TEXT("Redo runs no request"), Character.Log->NumRequests, RequestsBeforeUndo);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCharacterEditTextureSynthesisToolUndoWhileInFlightTest,
	"CharacterCreationTools.TextureSynthesis.UndoRedoWhileInFlight",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FCharacterEditTextureSynthesisToolUndoWhileInFlightTest::RunTest(const FString& Parameters)
{
	using namespace UE::CharacterEditToolsEditor::TextureSynthesisToolTests;

	FScopedTestTransactionBuffer TransactionBuffer;
	if (!TestTrue(TEXT("Isolated transaction buffer available"), TransactionBuffer.IsValid()))
	{
		return false;
	}
	FScopedTestInputsRegistration Registration;
	FTestCharacter Character;
	Character.Create(SynthesisAppearanceName);
	ON_SCOPE_EXIT
	{
		Character.Destroy();
	};

	const FCharacterEditTextureSynthesisToolTestInputs First = FTestCharacter::MakeInputs(0.25f);
	Character.Commit(First);
	const FString FirstKey = Character.FindStored()->SourceKey;

	// Undo comes before the result of the commit; the result arrives after redo, whatever the order, and is dropped.
	Character.Log->bAutoComplete = false;
	const FCharacterEditTextureSynthesisToolTestInputs Second = FTestCharacter::MakeInputs(0.5f, 3);
	Character.Commit(Second);
	const int32 RequestsAfterCommit = Character.Log->NumRequests;
	TestEqual(TEXT("The commit's texture is being made"), Character.GetNumPendingRequests(), 1);
	TestTrue(TEXT("Undo the commit before its result"), GEditor->UndoTransaction());
	Character.Settle();
	TestEqual(TEXT("Undo restores the stored texture"), Character.FindStored()->SourceKey, FirstKey);
	TestEqual(TEXT("Undo sends no request"), Character.Log->NumRequests, RequestsAfterCommit);

	TestTrue(TEXT("Redo the commit while its first request is still in flight"), GEditor->RedoTransaction());
	Character.Settle();
	TestEqual(TEXT("Redo requests the redone inputs again, after the running request"), Character.GetNumPendingRequests(), 2);
	Character.CompleteRequest();
	Character.CompleteRequest();
	TestEqual(TEXT("The redone inputs' request runs once the first one ended"), Character.Log->NumRequests, RequestsAfterCommit + 1);
	TestEqual(TEXT("The redone inputs get their texture"), Character.FindStored() ? Character.FindStored()->SourceKey : FString(), Character.KeyOf(Second));
	TestFalse(TEXT("The stored texture matches the redone inputs"), Character.TextureSynthesisTool->IsStoredTextureStale());
	TestTrue(TEXT("The slot shows the redone inputs' texture"), Character.GetMaterialTexture() == Character.TextureSynthesisTool->GetTexture());
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCharacterEditTextureSynthesisToolLateResultInOtherTransactionTest,
	"CharacterCreationTools.TextureSynthesis.LateResultInOtherTransaction",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FCharacterEditTextureSynthesisToolLateResultInOtherTransactionTest::RunTest(const FString& Parameters)
{
	using namespace UE::CharacterEditToolsEditor::TextureSynthesisToolTests;

	FScopedTestTransactionBuffer TransactionBuffer;
	if (!TestTrue(TEXT("Isolated transaction buffer available"), TransactionBuffer.IsValid()))
	{
		return false;
	}
	FScopedTestInputsRegistration Registration;
	FTestCharacter Character;
	Character.Create(SynthesisAppearanceName);
	ON_SCOPE_EXIT
	{
		Character.Destroy();
	};

	const FCharacterEditTextureSynthesisToolTestInputs First = FTestCharacter::MakeInputs(0.25f);
	Character.Commit(First);
	const FString FirstKey = Character.FindStored()->SourceKey;

	// The commit's transaction closes before its texture arrives; the texture arrives while the user edits something else.
	Character.Log->bAutoComplete = false;
	const FCharacterEditTextureSynthesisToolTestInputs Late = FTestCharacter::MakeInputs(0.75f);
	Character.Commit(Late);
	TestFalse(TEXT("The commit's transaction is closed when the commit returns"), GEditor->IsTransactionActive());
	TStrongObjectPtr<UCharacterEditTextureSynthesisToolTestAsset> Unrelated(NewObject<UCharacterEditTextureSynthesisToolTestAsset>(GetTransientPackage(), NAME_None, RF_Transactional));
	GEditor->BeginTransaction(FText::FromString(TEXT("Unrelated edit")));
	Unrelated->Modify();
	Unrelated->TextureSynthesisState = Character.TextureSynthesisTool->GetCommittedState();
	Character.CompleteRequest();
	GEditor->EndTransaction();
	TestEqual(TEXT("The late result of the committed inputs is stored"), Character.FindStored() ? Character.FindStored()->SourceKey : FString(), Character.KeyOf(Late));

	TestTrue(TEXT("Undo the unrelated edit"), GEditor->UndoTransaction());
	Character.Settle();
	TestEqual(TEXT("Undoing the unrelated edit keeps the stored texture of the committed inputs"), Character.FindStored() ? Character.FindStored()->SourceKey : FString(),
		Character.KeyOf(Late));
	TestFalse(TEXT("The stored texture matches the committed inputs"), Character.TextureSynthesisTool->IsStoredTextureStale());
	TestTrue(TEXT("The host's asset keeps the stored texture"), Character.Asset->TextureSynthesisState.Textures.Num() == 1
		&& Character.Asset->TextureSynthesisState.Textures[0].SourceKey == Character.KeyOf(Late));

	TestTrue(TEXT("Undo the late commit"), GEditor->UndoTransaction());
	Character.Settle();
	TestEqual(TEXT("Undoing the commit restores the texture from before it"), Character.FindStored() ? Character.FindStored()->SourceKey : FString(), FirstKey);
	TestTrue(TEXT("The host re-persists the restored texture"), Character.Asset->TextureSynthesisState.Textures.Num() == 1
		&& Character.Asset->TextureSynthesisState.Textures[0].SourceKey == FirstKey);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCharacterEditTextureSynthesisToolSaveLoadTest,
	"CharacterCreationTools.TextureSynthesis.SaveLoad",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FCharacterEditTextureSynthesisToolSaveLoadTest::RunTest(const FString& Parameters)
{
	using namespace UE::CharacterEditToolsEditor::TextureSynthesisToolTests;

	FScopedTestTransactionBuffer TransactionBuffer;
	if (!TestTrue(TEXT("Isolated transaction buffer available"), TransactionBuffer.IsValid()))
	{
		return false;
	}
	FScopedTestInputsRegistration Registration;

	// Make and commit a texture, then save the asset that stores it.
	FCharacterTextureSynthesisState SavedState;
	TArray<uint8> SavedBytes;
	{
		FTestCharacter Character;
		Character.Create(SynthesisAppearanceName);
		Character.Commit(FTestCharacter::MakeInputs(0.25f));
		SavedState = Character.Asset->TextureSynthesisState;
		FObjectWriter Writer(Character.Asset.Get(), SavedBytes);
		Character.Destroy();
	}

	TStrongObjectPtr<UCharacterEditTextureSynthesisToolTestAsset> Loaded(NewObject<UCharacterEditTextureSynthesisToolTestAsset>());
	FObjectReader Reader(Loaded.Get(), SavedBytes);
	if (!TestEqual(TEXT("The loaded asset has the stored texture"), Loaded->TextureSynthesisState.Textures.Num(), 1))
	{
		return false;
	}
	const FCharacterTextureEntry& LoadedEntry = Loaded->TextureSynthesisState.Textures[0];
	TestTrue(TEXT("Save and load keep the PNG bytes"), LoadedEntry.PngData == SavedState.Textures[0].PngData);
	TestTrue(TEXT("Save and load keep the info"), LoadedEntry.Info == SavedState.Textures[0].Info);
	TestEqual(TEXT("Save and load keep the source key"), LoadedEntry.SourceKey, SavedState.Textures[0].SourceKey);
	TestEqual(TEXT("Save and load keep the output name"), LoadedEntry.Output, FName(TEXT("Albedo")));

	// Open the loaded character with a session that is still loading: the stored texture shows at once.
	FTestCharacter Character;
	Character.Log->bAutoLoad = false;
	Character.Create(SynthesisAppearanceName, Loaded->TextureSynthesisState, FTestCharacter::MakeInputs(0.25f));
	ON_SCOPE_EXIT
	{
		Character.Destroy();
	};
	TestFalse(TEXT("The session is still loading"), Character.TextureSynthesisTool->IsModelReady());
	TestNotNull(TEXT("Opening shows the stored texture before the session is ready"), Character.TextureSynthesisTool->GetTexture());
	TestTrue(TEXT("The stored texture is written to the slot on open"), Character.GetMaterialTexture() == Character.TextureSynthesisTool->GetTexture());

	// Edits while loading keep the stored texture; the latest one runs when the session is ready.
	Character.Preview(FTestCharacter::MakeInputs(0.5f));
	Character.Preview(FTestCharacter::MakeInputs(0.25f));
	TestEqual(TEXT("Edits before the session is ready make no request"), Character.Log->NumRequests, 0);

	Character.CompleteLoad();
	TestTrue(TEXT("The session is ready"), Character.TextureSynthesisTool->IsModelReady());
	TestFalse(TEXT("The loaded texture is current"), Character.TextureSynthesisTool->IsStoredTextureStale());
	TestEqual(TEXT("A current stored texture is not made again"), Character.Log->NumRequests, 0);
	TestTrue(TEXT("The loaded pixels are kept"), Character.FindStored()->PngData == SavedState.Textures[0].PngData);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCharacterEditTextureSynthesisToolAppearanceTest,
	"CharacterCreationTools.TextureSynthesis.AppearanceWithoutSettings",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FCharacterEditTextureSynthesisToolAppearanceTest::RunTest(const FString& Parameters)
{
	using namespace UE::CharacterEditToolsEditor::TextureSynthesisToolTests;

	FScopedTestTransactionBuffer TransactionBuffer;
	if (!TestTrue(TEXT("Isolated transaction buffer available"), TransactionBuffer.IsValid()))
	{
		return false;
	}
	FScopedTestInputsRegistration Registration;
	FTestCharacter Character;
	Character.Create(PlainAppearanceName);
	ON_SCOPE_EXIT
	{
		Character.Destroy();
	};

	TestFalse(TEXT("The plain appearance cannot synthesize"), Character.ConfigSet->FindAppearance(PlainAppearanceName)->bUseTextureSynthesis);
	TestTrue(TEXT("The stylized appearance can synthesize"), UCharacterMaterialEditTextureSynthesisMappings::FindSetup(Character.ConfigSet.Get(), SynthesisAppearanceName).IsValid());
	const UCharacterMaterialEditTextureSynthesisMappings* Mappings =
		CastChecked<UCharacterMaterialEditTextureSynthesisMappings>(Character.ConfigSet->FindConfig(SkinConfigName)->Mappings[0]);
	TestEqual(TEXT("The mapping declares the inputs property"), Mappings->GetMappedProperties(), TArray<FName>({ InputsPropertyName }));
	TArray<FCharacterMaterialEditParameterTarget> Written;
	Mappings->GetWrittenParameters(Written);
	FCharacterMaterialEditParameterTarget AlbedoTarget;
	AlbedoTarget.Slot.MeshName = TEXT("Face");
	AlbedoTarget.Slot.MaterialSlotName = TEXT("Skin");
	AlbedoTarget.Parameter = AlbedoParameterName;
	TestTrue(TEXT("The mapping declares the albedo parameter on the bound slot"), Written.Num() == 1 && Written[0] == AlbedoTarget);

	// The appearance's binding is the only source of the parameter: a second binding is reported with its own name.
	FCharacterTextureSynthesisBinding SecondBinding = Character.Mappings->Mappings[0].TextureBindings[0];
	SecondBinding.TextureParameter = TEXT("OtherAlbedo");
	Character.Mappings->Mappings[0].TextureBindings.Add(SecondBinding);
	Written.Reset();
	Mappings->GetWrittenParameters(Written);
	FCharacterMaterialEditParameterTarget OtherTarget = AlbedoTarget;
	OtherTarget.Parameter = SecondBinding.TextureParameter;
	TestTrue(TEXT("Each albedo binding reports its own parameter"), Written.Num() == 2 && Written.Contains(AlbedoTarget) && Written.Contains(OtherTarget));
	Character.Mappings->Mappings[0].TextureBindings.SetNum(1);

	UCharacterMaterialEditTextureSynthesisMappings* UnownedMappings = NewObject<UCharacterMaterialEditTextureSynthesisMappings>(GetTransientPackage());
	Written.Reset();
	UnownedMappings->GetWrittenParameters(Written);
	TestTrue(TEXT("A mapping outside a config set writes nothing"), Written.IsEmpty());
	TestTrue(TEXT("A mapping outside a config set maps nothing"), UnownedMappings->GetMappedProperties().IsEmpty());
	const FCharacterEditTextureSynthesisToolTestInputs Inputs = FTestCharacter::MakeInputs(0.5f, 2);
	const FInstancedStruct State = Character.MakeState(Inputs);
	const FCharacterEditTextureSynthesisToolTestInputs* ReadInputs =
		UCharacterMaterialEditTextureSynthesisMappings::ReadInputs(InputsPropertyName, FCharacterEditTextureSynthesisToolTestInputs::StaticStruct(), FConstStructView(State)).GetPtr<const FCharacterEditTextureSynthesisToolTestInputs>();
	TestFalse(TEXT("The mapping reads no inputs of another struct"),
		UCharacterMaterialEditTextureSynthesisMappings::ReadInputs(InputsPropertyName, FCharacterEditTextureSynthesisToolSecondTestInputs::StaticStruct(), FConstStructView(State)).IsValid());
	TestTrue(TEXT("The mapping reads the inputs as one value"), ReadInputs && ReadInputs->SkinU == 0.5f && ReadInputs->FaceTextureIndex == 2);

	TestFalse(TEXT("An appearance without settings leaves the tool inactive"), Character.TextureSynthesisTool->IsActive());
	Character.Commit(FTestCharacter::MakeInputs(0.25f));
	TestEqual(TEXT("An appearance without settings never creates a session"), Character.NumSessions, 0);
	TestNull(TEXT("An inactive tool writes no texture"), Character.GetMaterialTexture());
	TestTrue(TEXT("An inactive tool stores nothing"), Character.TextureSynthesisTool->GetCommittedState().IsEmpty());

	Character.MaterialTool->SetActiveAppearance(SynthesisAppearanceName);
	Character.Settle();
	TestEqual(TEXT("Switching to a synthesizing appearance creates the session"), Character.NumSessions, 1);
	TestTrue(TEXT("The tool is active"), Character.TextureSynthesisTool->IsActive());
	TestNotNull(TEXT("The switch makes the texture of the shared inputs"), Character.TextureSynthesisTool->GetTexture());
	TestTrue(TEXT("The texture is written to the new appearance's slot"), Character.GetMaterialTexture() == Character.TextureSynthesisTool->GetTexture());

	Character.MaterialTool->SetActiveAppearance(PlainAppearanceName);
	Character.Settle();
	TestFalse(TEXT("Switching away deactivates the tool"), Character.TextureSynthesisTool->IsActive());
	TestFalse(TEXT("Switching away releases the session"), Character.GetSession().IsValid());
	TestNull(TEXT("The plain appearance's slot gets no texture"), Character.GetMaterialTexture());
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCharacterEditTextureSynthesisToolActivationWithPreviewTest,
	"CharacterCreationTools.TextureSynthesis.ActivationWithPreview",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FCharacterEditTextureSynthesisToolActivationWithPreviewTest::RunTest(const FString& Parameters)
{
	using namespace UE::CharacterEditToolsEditor::TextureSynthesisToolTests;

	FScopedTestTransactionBuffer TransactionBuffer;
	if (!TestTrue(TEXT("Isolated transaction buffer available"), TransactionBuffer.IsValid()))
	{
		return false;
	}
	FScopedTestInputsRegistration Registration;

	// A stored texture of the committed inputs, made by a first session.
	const FCharacterEditTextureSynthesisToolTestInputs Committed = FTestCharacter::MakeInputs(0.25f);
	FCharacterTextureSynthesisState StoredState;
	{
		FTestCharacter First;
		First.Create(SynthesisAppearanceName);
		First.Commit(Committed);
		StoredState = First.TextureSynthesisTool->GetCommittedState();
		First.Destroy();
	}

	// Opened on an appearance without texture synthesis, with a preview that differs from the committed inputs.
	FTestCharacter Character;
	Character.Create(PlainAppearanceName, StoredState, Committed);
	ON_SCOPE_EXIT
	{
		Character.Destroy();
	};
	const FCharacterEditTextureSynthesisToolTestInputs Previewed = FTestCharacter::MakeInputs(0.75f);
	Character.Preview(Previewed);
	TestFalse(TEXT("The plain appearance leaves the tool inactive"), Character.TextureSynthesisTool->IsActive());

	// The switch activates the tool, whose model loads; once it is ready the previewed texture is made.
	Character.MaterialTool->SetActiveAppearance(SynthesisAppearanceName);
	Character.Settle();
	TestTrue(TEXT("The switch activates the tool"), Character.TextureSynthesisTool->IsActive());
	TestEqual(TEXT("The switch requests the previewed texture once"), Character.Log->NumRequests, 1);
	UTexture2D* Shown = Character.TextureSynthesisTool->GetTexture();
	TestNotNull(TEXT("A texture is shown"), Shown);
	TestTrue(TEXT("The shown texture is written to the slot"), Character.GetMaterialTexture() == Shown);
	TestEqual(TEXT("The preview stores nothing"), Character.FindStored() ? Character.FindStored()->SourceKey : FString(), Character.KeyOf(Committed));

	// The stored texture shown on activation must not replace the newer result: previewing the same inputs again then
	// finds the shown texture current and keeps it.
	const uint32 ShownRevision = Character.TextureSynthesisTool->GetDisplayRevision();
	Character.Preview(Previewed);
	TestTrue(TEXT("The previewed result stays shown after the activation"), Character.TextureSynthesisTool->GetTexture() == Shown
		&& Character.TextureSynthesisTool->GetDisplayRevision() == ShownRevision);
	TestEqual(TEXT("The previewed inputs are not requested again"), Character.Log->NumRequests, 1);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCharacterEditTextureSynthesisToolRequestTest,
	"CharacterCreationTools.TextureSynthesis.ColorChangeAndLatestRequest",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FCharacterEditTextureSynthesisToolRequestTest::RunTest(const FString& Parameters)
{
	using namespace UE::CharacterEditToolsEditor::TextureSynthesisToolTests;

	FScopedTestTransactionBuffer TransactionBuffer;
	if (!TestTrue(TEXT("Isolated transaction buffer available"), TransactionBuffer.IsValid()))
	{
		return false;
	}
	FScopedTestInputsRegistration Registration;
	FTestCharacter Character;
	Character.Create(SynthesisAppearanceName);
	ON_SCOPE_EXIT
	{
		Character.Destroy();
	};

	const int32 RequestsBefore = Character.Log->NumRequests;
	Character.Preview(FTestCharacter::MakeInputs(0.1f));
	Character.Preview(FTestCharacter::MakeInputs(0.2f));
	TestEqual(TEXT("Each color change makes a request"), Character.Log->NumRequests, RequestsBefore + 2);
	TestEqual(TEXT("The tool requests the albedo output by name"), Character.Log->LastRequestedOutputs, TArray<FName>({ FName(TEXT("Albedo")) }));
	TestEqual(TEXT("A color change does not load the model again"), Character.Log->NumModels, 1);
	TestEqual(TEXT("A color change does not set the head again"), Character.Log->NumSetHeadMesh, 1);
	TestEqual(TEXT("A color change does not update the head"), Character.Log->NumUpdateHeadMesh, 0);

	// One request runs at a time and the newest waiting one replaces the others: a result is shown when it is newer than
	// the one shown, never older (a drag shows results as they come); only the latest one is kept.
	Character.Log->bAutoComplete = false;
	Character.Preview(FTestCharacter::MakeInputs(0.3f));
	Character.Preview(FTestCharacter::MakeInputs(0.4f));
	Character.Preview(FTestCharacter::MakeInputs(0.45f));
	if (!TestEqual(TEXT("One request runs and the newest one waits"), Character.GetNumPendingRequests(), 2))
	{
		return false;
	}
	const int32 RequestsBeforeResults = Character.Log->NumRequests;
	// Each output keeps one texture that every result is written into, so what is shown is told apart by its pixels.
	UTexture2D* ShownTexture = Character.TextureSynthesisTool->GetTexture();
	const TArray<FColor> ShownBefore = ReadShownPixels(ShownTexture);
	const FCharacterTextureSynthesisState StoredBefore = Character.TextureSynthesisTool->GetCommittedState();
	Character.CompleteRequest();
	const TArray<FColor> OlderPixels = ReadShownPixels(Character.TextureSynthesisTool->GetTexture());
	TestTrue(TEXT("An older result arriving first is shown, as it is newer than the one shown"), !OlderPixels.IsEmpty() && OlderPixels != ShownBefore);
	TestTrue(TEXT("The result is written into the output's texture"), Character.TextureSynthesisTool->GetTexture() == ShownTexture);
	TestTrue(TEXT("The slot shows the older result while the latest request runs"), Character.GetMaterialTexture() == Character.TextureSynthesisTool->GetTexture());
	TestEqual(TEXT("An older result is not stored"), Character.TextureSynthesisTool->GetCommittedState().Textures.Num(), StoredBefore.Textures.Num());
	Character.CompleteRequest();
	TestEqual(TEXT("The replaced request never runs"), Character.Log->NumRequests, RequestsBeforeResults + 1);
	const TArray<FColor> LatestPixels = ReadShownPixels(Character.TextureSynthesisTool->GetTexture());
	TestTrue(TEXT("The latest result is shown when it arrives"), !LatestPixels.IsEmpty() && LatestPixels != OlderPixels && LatestPixels != ShownBefore);

	// A newer texture is shown before an older result arrives: the stored texture of the committed inputs, current again.
	Character.Preview(FTestCharacter::MakeInputs(0.6f));
	Character.Preview(FCharacterEditTextureSynthesisToolTestInputs());
	UTexture2D* KeptTexture = Character.TextureSynthesisTool->GetTexture();
	const TArray<FColor> KeptPixels = ReadShownPixels(KeptTexture);
	TestTrue(TEXT("The stored texture is shown for the committed inputs"), KeptTexture && !KeptPixels.IsEmpty() && KeptPixels != LatestPixels);
	Character.CompleteRequest();
	TestTrue(TEXT("An older result arriving later is dropped"), KeptTexture && Character.TextureSynthesisTool->GetTexture() == KeptTexture && ReadShownPixels(KeptTexture) == KeptPixels);
	TestTrue(TEXT("The slot keeps the latest texture"), Character.GetMaterialTexture() == KeptTexture);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCharacterEditTextureSynthesisToolTextureReuseTest,
	"CharacterCreationTools.TextureSynthesis.TextureReuse.SameSize",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FCharacterEditTextureSynthesisToolTextureReuseTest::RunTest(const FString& Parameters)
{
	using namespace UE::CharacterEditToolsEditor::TextureSynthesisToolTests;

	FScopedTestTransactionBuffer TransactionBuffer;
	if (!TestTrue(TEXT("Isolated transaction buffer available"), TransactionBuffer.IsValid()))
	{
		return false;
	}
	FScopedTestInputsRegistration Registration;
	FTestCharacter Character;
	Character.Create(SynthesisAppearanceName);
	ON_SCOPE_EXIT
	{
		Character.Destroy();
	};

	const FCharacterEditTextureSynthesisToolTestInputs First = FTestCharacter::MakeInputs(0.25f);
	const FCharacterEditTextureSynthesisToolTestInputs Second = FTestCharacter::MakeInputs(0.5f, 3);
	Character.Preview(First);
	UTexture2D* Texture = Character.TextureSynthesisTool->GetTexture();
	const uint32 FirstRevision = Character.TextureSynthesisTool->GetDisplayRevision();
	if (!TestNotNull(TEXT("The first result is shown"), Texture))
	{
		return false;
	}
	TestTrue(TEXT("The CPU mip holds the first result"), ShowsImage(Texture, MakeShownImage(First)));
	TestTrue(TEXT("The slot shows the texture"), Character.GetMaterialTexture() == Texture);

	Character.Preview(Second);
	TestTrue(TEXT("The second result of the same size is written into the same texture"), Character.TextureSynthesisTool->GetTexture() == Texture);
	TestTrue(TEXT("The two results differ"), !ShowsImage(Texture, MakeShownImage(First)));
	TestTrue(TEXT("The CPU mip holds the second result"), ShowsImage(Texture, MakeShownImage(Second)));
	TestTrue(TEXT("The display revision advances with the result"), Character.TextureSynthesisTool->GetDisplayRevision() != FirstRevision);
	TestTrue(TEXT("The slot keeps the texture"), Character.GetMaterialTexture() == Texture);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCharacterEditTextureSynthesisToolTextureSizeChangeTest,
	"CharacterCreationTools.TextureSynthesis.TextureReuse.SizeChange",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FCharacterEditTextureSynthesisToolTextureSizeChangeTest::RunTest(const FString& Parameters)
{
	using namespace UE::CharacterEditToolsEditor::TextureSynthesisToolTests;

	FScopedTestTransactionBuffer TransactionBuffer;
	if (!TestTrue(TEXT("Isolated transaction buffer available"), TransactionBuffer.IsValid()))
	{
		return false;
	}
	FScopedTestInputsRegistration Registration;
	FTestCharacter Character;
	Character.Create(SynthesisAppearanceName);
	ON_SCOPE_EXIT
	{
		Character.Destroy();
	};

	const FCharacterEditTextureSynthesisToolTestInputs Original = FTestCharacter::MakeInputs(0.25f);
	Character.Commit(Original);
	UTexture2D* Synthesized = Character.TextureSynthesisTool->GetTexture();
	TestEqual(TEXT("The synthesized texture is shown"), Synthesized ? Synthesized->GetSizeX() : 0, 8);

	// A stored high-resolution texture has another size than a synthesized one, so it cannot be written in place.
	FCharacterTextureSynthesisState State = Character.TextureSynthesisTool->GetCommittedState();
	FImage HighResolution(16, 16, ERawImageFormat::BGRA8, EGammaSpace::sRGB);
	HighResolution.AsBGRA8()[0] = FColor::Red;
	TestTrue(TEXT("A high-resolution texture can be stored"),
		State.Store(Character.GetModelPath(), AlbedoOutputName, ECharacterTextureOrigin::HighResolution, HighResolution, Character.KeyOf(Original)));
	const int32 TexturesBefore = CountTransientTextures();
	Character.TextureSynthesisTool->SetCommittedState(State);
	Character.Settle();
	UTexture2D* HighResolutionTexture = Character.TextureSynthesisTool->GetTexture();
	TestTrue(TEXT("Another size makes a new texture"), HighResolutionTexture && HighResolutionTexture != Synthesized);
	TestTrue(TEXT("The new texture holds the high-resolution pixels"), ShowsImage(HighResolutionTexture, HighResolution));
	TestTrue(TEXT("The slot gets the new texture"), HighResolutionTexture && Character.GetMaterialTexture() == HighResolutionTexture);
	TestEqual(TEXT("The new texture is made once"), CountTransientTextures(), TexturesBefore + 1);

	const FCharacterEditTextureSynthesisToolTestInputs Changed = FTestCharacter::MakeInputs(0.5f);
	Character.Commit(Changed);
	UTexture2D* Resynthesized = Character.TextureSynthesisTool->GetTexture();
	TestTrue(TEXT("Back to the synthesized size makes a new texture"), Resynthesized && Resynthesized != HighResolutionTexture && Resynthesized->GetSizeX() == 8);
	TestTrue(TEXT("It holds the synthesized pixels"), ShowsImage(Resynthesized, MakeShownImage(Changed)));
	TestTrue(TEXT("The slot gets it"), Resynthesized && Character.GetMaterialTexture() == Resynthesized);

	const int32 TexturesAfterChange = CountTransientTextures();
	Character.Preview(FTestCharacter::MakeInputs(0.75f));
	TestTrue(TEXT("A further result of that size is written into it"), Character.TextureSynthesisTool->GetTexture() == Resynthesized);
	TestEqual(TEXT("A further result makes no texture"), CountTransientTextures(), TexturesAfterChange);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCharacterEditTextureSynthesisToolTextureReleaseTest,
	"CharacterCreationTools.TextureSynthesis.TextureReuse.ReleasedOnLeave",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FCharacterEditTextureSynthesisToolTextureReleaseTest::RunTest(const FString& Parameters)
{
	using namespace UE::CharacterEditToolsEditor::TextureSynthesisToolTests;

	FScopedTestTransactionBuffer TransactionBuffer;
	if (!TestTrue(TEXT("Isolated transaction buffer available"), TransactionBuffer.IsValid()))
	{
		return false;
	}
	FScopedTestInputsRegistration Registration;
	FTestCharacter Character;
	Character.Create(SynthesisAppearanceName);
	ON_SCOPE_EXIT
	{
		Character.Destroy();
	};

	Character.Preview(FTestCharacter::MakeInputs(0.25f));
	const TWeakObjectPtr<UTexture2D> Texture = Character.TextureSynthesisTool->GetTexture();
	if (!TestTrue(TEXT("A texture is shown"), Texture.IsValid()))
	{
		return false;
	}

	Character.MaterialTool->SetActiveAppearance(PlainAppearanceName);
	Character.Settle();
	TestFalse(TEXT("Leaving texture synthesis deactivates the tool"), Character.TextureSynthesisTool->IsActive());
	TestNull(TEXT("No texture is shown"), Character.TextureSynthesisTool->GetTexture());
	CollectGarbage(GARBAGE_COLLECTION_KEEPFLAGS);
	TestFalse(TEXT("Leaving texture synthesis releases the output's texture"), Texture.IsValid());

	Character.MaterialTool->SetActiveAppearance(SynthesisAppearanceName);
	Character.Settle();
	TestNotNull(TEXT("Coming back shows a texture again"), Character.TextureSynthesisTool->GetTexture());
	TestTrue(TEXT("The slot shows it"), Character.TextureSynthesisTool->GetTexture() && Character.GetMaterialTexture() == Character.TextureSynthesisTool->GetTexture());
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCharacterEditTextureSynthesisToolTexturePerResultTest,
	"CharacterCreationTools.TextureSynthesis.TextureReuse.NoTexturePerResult",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FCharacterEditTextureSynthesisToolTexturePerResultTest::RunTest(const FString& Parameters)
{
	using namespace UE::CharacterEditToolsEditor::TextureSynthesisToolTests;

	FScopedTestTransactionBuffer TransactionBuffer;
	if (!TestTrue(TEXT("Isolated transaction buffer available"), TransactionBuffer.IsValid()))
	{
		return false;
	}
	FScopedTestInputsRegistration Registration;
	FTestCharacter Character;
	Character.Create(SynthesisAppearanceName);
	ON_SCOPE_EXIT
	{
		Character.Destroy();
	};

	Character.Preview(FTestCharacter::MakeInputs(0.0f));
	UTexture2D* Texture = Character.TextureSynthesisTool->GetTexture();
	const int32 TexturesBefore = CountTransientTextures();
	const int32 RequestsBefore = Character.Log->NumRequests;
	constexpr int32 NumResults = 20;
	for (int32 Index = 1; Index <= NumResults; ++Index)
	{
		Character.Preview(FTestCharacter::MakeInputs(static_cast<float>(Index) / NumResults));
	}
	TestEqual(TEXT("Every edit makes a result"), Character.Log->NumRequests, RequestsBefore + NumResults);
	TestEqual(TEXT("No texture is left per result"), CountTransientTextures(), TexturesBefore);
	TestTrue(TEXT("The last result is shown in the same texture"), Texture && Character.TextureSynthesisTool->GetTexture() == Texture
		&& ShowsImage(Texture, MakeShownImage(FTestCharacter::MakeInputs(1.0f))));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCharacterEditTextureSynthesisToolTextureUndoTest,
	"CharacterCreationTools.TextureSynthesis.TextureReuse.UndoRedoAndStored",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FCharacterEditTextureSynthesisToolTextureUndoTest::RunTest(const FString& Parameters)
{
	using namespace UE::CharacterEditToolsEditor::TextureSynthesisToolTests;

	FScopedTestTransactionBuffer TransactionBuffer;
	if (!TestTrue(TEXT("Isolated transaction buffer available"), TransactionBuffer.IsValid()))
	{
		return false;
	}
	FScopedTestInputsRegistration Registration;
	FTestCharacter Character;
	Character.Create(SynthesisAppearanceName);
	ON_SCOPE_EXIT
	{
		Character.Destroy();
	};

	const FCharacterEditTextureSynthesisToolTestInputs First = FTestCharacter::MakeInputs(0.25f);
	const FCharacterEditTextureSynthesisToolTestInputs Second = FTestCharacter::MakeInputs(0.5f, 3);
	Character.Commit(First);
	UTexture2D* Texture = Character.TextureSynthesisTool->GetTexture();
	const FCharacterTextureEntry* FirstEntry = Character.FindStored();
	const TOptional<FImage> FirstStored = FirstEntry ? FirstEntry->DecodeImage() : TOptional<FImage>();
	if (!TestNotNull(TEXT("A texture is shown"), Texture) || !TestTrue(TEXT("The first texture is stored"), FirstStored.IsSet()))
	{
		return false;
	}
	Character.Commit(Second);
	TestTrue(TEXT("The second commit's result is written into the same texture"), Character.TextureSynthesisTool->GetTexture() == Texture
		&& ShowsImage(Texture, MakeShownImage(Second)));

	uint32 Revision = Character.TextureSynthesisTool->GetDisplayRevision();
	TestTrue(TEXT("Undo the second commit"), GEditor->UndoTransaction());
	Character.Settle();
	TestTrue(TEXT("Undo shows the stored texture in the same texture"), Character.TextureSynthesisTool->GetTexture() == Texture);
	TestTrue(TEXT("Undo shows the stored pixels"), ShowsImage(Texture, *FirstStored));
	TestTrue(TEXT("Undo advances the display revision"), Character.TextureSynthesisTool->GetDisplayRevision() != Revision);
	TestTrue(TEXT("The slot keeps the texture after undo"), Character.GetMaterialTexture() == Texture);

	Revision = Character.TextureSynthesisTool->GetDisplayRevision();
	TestTrue(TEXT("Redo the second commit"), GEditor->RedoTransaction());
	Character.Settle();
	TestTrue(TEXT("Redo shows the second texture in the same texture"), Character.TextureSynthesisTool->GetTexture() == Texture
		&& ShowsImage(Texture, MakeShownImage(Second)));
	TestTrue(TEXT("Redo advances the display revision"), Character.TextureSynthesisTool->GetDisplayRevision() != Revision);

	// The stored-texture path: a host-held state of the same size is shown in the same texture.
	Revision = Character.TextureSynthesisTool->GetDisplayRevision();
	FCharacterTextureSynthesisState State = Character.TextureSynthesisTool->GetCommittedState();
	FImage Stored = MakeShownImage(First);
	Stored.AsBGRA8()[0] = FColor::Green;
	TestTrue(TEXT("A texture of the same size can be stored"),
		State.Store(Character.GetModelPath(), AlbedoOutputName, ECharacterTextureOrigin::HighResolution, Stored, Character.KeyOf(Second)));
	Character.TextureSynthesisTool->SetCommittedState(State);
	Character.Settle();
	TestTrue(TEXT("The stored texture is shown in the same texture"), Character.TextureSynthesisTool->GetTexture() == Texture && ShowsImage(Texture, Stored));
	TestTrue(TEXT("Showing the stored texture advances the display revision"), Character.TextureSynthesisTool->GetDisplayRevision() != Revision);
	TestTrue(TEXT("The slot keeps the texture"), Character.GetMaterialTexture() == Texture);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCharacterEditTextureSynthesisToolStaleTest,
	"CharacterCreationTools.TextureSynthesis.StaleStoredTexture",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FCharacterEditTextureSynthesisToolStaleTest::RunTest(const FString& Parameters)
{
	using namespace UE::CharacterEditToolsEditor::TextureSynthesisToolTests;

	FScopedTestTransactionBuffer TransactionBuffer;
	if (!TestTrue(TEXT("Isolated transaction buffer available"), TransactionBuffer.IsValid()))
	{
		return false;
	}
	FScopedTestInputsRegistration Registration;
	FTestCharacter Character;
	Character.Create(SynthesisAppearanceName);
	ON_SCOPE_EXIT
	{
		Character.Destroy();
	};

	Character.Commit(FTestCharacter::MakeInputs(0.25f));
	TestFalse(TEXT("A fresh commit is current"), Character.TextureSynthesisTool->IsStoredTextureStale());

	// Each part of the key on its own makes the stored texture stale. Requests wait, so nothing replaces it meanwhile.
	Character.Log->bAutoComplete = false;

	Character.MaterialTool->SetState(SkinConfigName, Character.MakeState(FTestCharacter::MakeInputs(0.75f)));
	Character.Settle();
	TestTrue(TEXT("Other committed inputs make the stored texture stale"), Character.TextureSynthesisTool->IsStoredTextureStale());
	Character.MaterialTool->SetState(SkinConfigName, Character.MakeState(FTestCharacter::MakeInputs(0.25f)));
	Character.Settle();
	TestFalse(TEXT("The original inputs make it current again"), Character.TextureSynthesisTool->IsStoredTextureStale());

	Character.SetModelVersion(TEXT("model-2"));
	TestTrue(TEXT("Another model version makes the stored texture stale"), Character.TextureSynthesisTool->IsStoredTextureStale());
	Character.SetModelVersion(FakeModelVersion);

	Character.ModelSettings->Options.GetMutable<FCharacterEditTextureSynthesisToolTestOptions>().Detail = 2;
	TestTrue(TEXT("Other appearance settings make the stored texture stale"), Character.TextureSynthesisTool->IsStoredTextureStale());
	Character.ModelSettings->Options.GetMutable<FCharacterEditTextureSynthesisToolTestOptions>().Detail = 1;
	TestFalse(TEXT("The original settings make it current again"), Character.TextureSynthesisTool->IsStoredTextureStale());

	// A head change (sculpt commit) marks the stored texture stale and regenerates it without loading the model again; the
	// model gets the new head between requests.
	const int32 RequestsBefore = Character.Log->NumRequests;
	Character.TextureSynthesisTool->UpdateHeadMesh(TEXT("head-2"));
	Character.Settle();
	TestTrue(TEXT("A head change makes the stored texture stale"), Character.TextureSynthesisTool->IsStoredTextureStale());
	TestEqual(TEXT("A head change requests the texture again, after the running request"), Character.GetNumPendingRequests(), 2);
	TestEqual(TEXT("The running request keeps the head it started with"), Character.Log->NumUpdateHeadMesh, 0);
	Character.CompleteRequest();
	TestEqual(TEXT("A head change updates the model's head before the next request"), Character.Log->NumUpdateHeadMesh, 1);
	TestEqual(TEXT("A head change does not load the model again"), Character.Log->NumModels, 1);
	TestEqual(TEXT("A head change requests the texture again"), Character.Log->NumRequests, RequestsBefore + 1);
	Character.CompleteRequest();
	TestFalse(TEXT("The regenerated texture is current"), Character.TextureSynthesisTool->IsStoredTextureStale());
	TestEqual(TEXT("The regenerated texture is stored"), Character.FindStored()->SourceKey, Character.KeyOf(FTestCharacter::MakeInputs(0.25f)));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCharacterEditTextureSynthesisToolHighResolutionTest,
	"CharacterCreationTools.TextureSynthesis.HighResolutionDropped",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FCharacterEditTextureSynthesisToolHighResolutionTest::RunTest(const FString& Parameters)
{
	using namespace UE::CharacterEditToolsEditor::TextureSynthesisToolTests;

	FScopedTestTransactionBuffer TransactionBuffer;
	if (!TestTrue(TEXT("Isolated transaction buffer available"), TransactionBuffer.IsValid()))
	{
		return false;
	}
	FScopedTestInputsRegistration Registration;
	FTestCharacter Character;
	Character.Create(SynthesisAppearanceName);
	ON_SCOPE_EXIT
	{
		Character.Destroy();
	};

	const FCharacterEditTextureSynthesisToolTestInputs Original = FTestCharacter::MakeInputs(0.25f);
	Character.Commit(Original);
	FCharacterTextureSynthesisState State = Character.TextureSynthesisTool->GetCommittedState();
	FImage HighResolution(16, 16, ERawImageFormat::BGRA8, EGammaSpace::sRGB);
	HighResolution.AsBGRA8()[0] = FColor::Red;
	TestTrue(TEXT("A high-resolution texture can be stored"),
		State.Store(Character.GetModelPath(), AlbedoOutputName, ECharacterTextureOrigin::HighResolution, HighResolution, Character.KeyOf(Original)));
	Character.TextureSynthesisTool->SetCommittedState(State);
	Character.Settle();
	const FCharacterTextureEntry* Best = Character.TextureSynthesisTool->GetCommittedState().FindBest(Character.GetModelPath(), AlbedoOutputName);
	TestTrue(TEXT("The high-resolution texture wins"), Best && Best->Origin == ECharacterTextureOrigin::HighResolution);
	TestEqual(TEXT("The high-resolution texture is shown"), Character.TextureSynthesisTool->GetTexture() ? Character.TextureSynthesisTool->GetTexture()->GetSizeX() : 0, 16);

	const FCharacterEditTextureSynthesisToolTestInputs Changed = FTestCharacter::MakeInputs(0.5f);
	Character.Commit(Changed);
	TestNull(TEXT("An input change drops the high-resolution texture"),
		Character.TextureSynthesisTool->GetCommittedState().Find(Character.GetModelPath(), AlbedoOutputName, ECharacterTextureOrigin::HighResolution));
	TestEqual(TEXT("An input change updates the synthesized texture"), Character.FindStored()->SourceKey, Character.KeyOf(Changed));

	TestTrue(TEXT("Undo the input change"), GEditor->UndoTransaction());
	Character.Settle();
	TestNotNull(TEXT("Undo brings the high-resolution texture back"),
		Character.TextureSynthesisTool->GetCommittedState().Find(Character.GetModelPath(), AlbedoOutputName, ECharacterTextureOrigin::HighResolution));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCharacterEditTextureSynthesisToolShutdownTest,
	"CharacterCreationTools.TextureSynthesis.Shutdown",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FCharacterEditTextureSynthesisToolShutdownTest::RunTest(const FString& Parameters)
{
	using namespace UE::CharacterEditToolsEditor::TextureSynthesisToolTests;

	FScopedTestTransactionBuffer TransactionBuffer;
	if (!TestTrue(TEXT("Isolated transaction buffer available"), TransactionBuffer.IsValid()))
	{
		return false;
	}
	FScopedTestInputsRegistration Registration;
	FTestCharacter Character;
	Character.Create(SynthesisAppearanceName);
	ON_SCOPE_EXIT
	{
		Character.Destroy();
	};

	Character.Log->bAutoComplete = false;
	Character.Preview(FTestCharacter::MakeInputs(0.25f));
	const TWeakPtr<FTextureSynthesisSession> Session = Character.GetSession();
	TestEqual(TEXT("The edit's request runs"), Character.Log->GetNumHeldRequests(), 1);
	const int32 Commits = Character.TextureSynthesisCommits;

	Character.TextureSynthesisTool->Shutdown();
	TestFalse(TEXT("Shutdown deactivates the tool"), Character.TextureSynthesisTool->IsActive());
	TestNull(TEXT("Shutdown releases the session"), Character.TextureSynthesisTool->GetSession().Get());
	TestFalse(TEXT("Nothing else holds the released session"), Session.IsValid());
	TestEqual(TEXT("Shutdown waits for the running request to end"), Character.Log->GetNumHeldRequests(), 0);

	// The request's end after shutdown, and edits made after it, reach nothing.
	Character.Settle();
	const int32 Requests = Character.Log->NumRequests;
	Character.Commit(FTestCharacter::MakeInputs(0.5f));
	TestEqual(TEXT("Edits after shutdown make no request"), Character.Log->NumRequests, Requests);
	TestEqual(TEXT("Edits after shutdown store nothing"), Character.TextureSynthesisCommits, Commits);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCharacterEditTextureSynthesisToolSettingsEditTest,
	"CharacterCreationTools.TextureSynthesis.SettingsEditedInPlace",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FCharacterEditTextureSynthesisToolSettingsEditTest::RunTest(const FString& Parameters)
{
	using namespace UE::CharacterEditToolsEditor::TextureSynthesisToolTests;

	FScopedTestTransactionBuffer TransactionBuffer;
	if (!TestTrue(TEXT("Isolated transaction buffer available"), TransactionBuffer.IsValid()))
	{
		return false;
	}
	FScopedTestInputsRegistration Registration;
	FTestCharacter Character;
	Character.Create(SynthesisAppearanceName);
	ON_SCOPE_EXIT
	{
		Character.Destroy();
	};

	const int32 Initializations = Character.Log->NumModels;
	const int32 Requests = Character.Log->NumRequests;
	Character.MaterialTool->ApplyToTargets();
	Character.Settle();
	TestEqual(TEXT("A change that leaves the settings as they are does not re-initialize"), Character.Log->NumModels, Initializations);

	// The same settings object, edited in place as the appearance editor does.
	Character.ModelSettings->Options.GetMutable<FCharacterEditTextureSynthesisToolTestOptions>().Detail = 3;
	Character.MaterialTool->ApplyToTargets();
	Character.Settle();
	TestEqual(TEXT("Settings edited in place load the model again"), Character.Log->NumModels, Initializations + 1);
	TestEqual(TEXT("The session is kept"), Character.NumSessions, 1);
	TestTrue(TEXT("The session is ready again"), Character.TextureSynthesisTool->IsModelReady());
	TestEqual(TEXT("The texture is made again for the new settings"), Character.Log->NumRequests, Requests + 1);

	Character.MaterialTool->ApplyToTargets();
	Character.Settle();
	TestEqual(TEXT("The edited settings are initialized once"), Character.Log->NumModels, Initializations + 1);

	// A binding only chooses where the texture goes: editing it keeps the session, the stored texture and its key.
	const FString StoredKey = Character.FindStored() ? Character.FindStored()->SourceKey : FString();
	const int32 RequestsBeforeBinding = Character.Log->NumRequests;
	const int32 CommitsBeforeBinding = Character.TextureSynthesisCommits;
	const FName OtherParameterName(TEXT("OtherAlbedo"));
	Character.Mappings->Mappings[0].TextureBindings[0].TextureParameter = OtherParameterName;
	Character.MaterialTool->ApplyToTargets();
	Character.Settle();
	TestEqual(TEXT("A binding edit does not load the model again"), Character.Log->NumModels, Initializations + 1);
	TestEqual(TEXT("A binding edit makes no request"), Character.Log->NumRequests, RequestsBeforeBinding);
	TestEqual(TEXT("A binding edit stores nothing"), Character.TextureSynthesisCommits, CommitsBeforeBinding);
	TestFalse(TEXT("A binding edit leaves the stored texture current"), Character.TextureSynthesisTool->IsStoredTextureStale());
	TestEqual(TEXT("A binding edit keeps the stored texture's key"), Character.FindStored() ? Character.FindStored()->SourceKey : FString(), StoredKey);
	const UMaterialInstanceDynamic* Material = Cast<UMaterialInstanceDynamic>(Character.Mesh->GetMaterials()[0].MaterialInterface);
	const FTextureParameterValue* OtherValue = Material
		? Material->TextureParameterValues.FindByPredicate([OtherParameterName](const FTextureParameterValue& InValue) { return InValue.ParameterInfo.Name == OtherParameterName; })
		: nullptr;
	TestTrue(TEXT("The texture is written to the edited binding's parameter"), OtherValue && OtherValue->ParameterValue == Character.TextureSynthesisTool->GetTexture());
	Character.Mappings->Mappings[0].TextureBindings[0].TextureParameter = AlbedoParameterName;
	Character.MaterialTool->ApplyToTargets();
	Character.Settle();

	Character.ModelSettings->Options.GetMutable<FCharacterEditTextureSynthesisToolTestOptions>().Detail = 4;
	Character.MaterialTool->SetActiveAppearance(SynthesisAppearanceName);
	Character.Settle();
	TestEqual(TEXT("A model options edit loads the model again"), Character.Log->NumModels, Initializations + 2);
	TestEqual(TEXT("A model options edit keeps the session"), Character.NumSessions, 1);
	return true;
}

/**
 * A mapping entry edit that moves a binding to another texture parameter moves the shown texture there on the next
 * material edit change, without a request and without rebuilding the slot materials, and leaves no override on the old
 * parameter; undoing and redoing the entry edit, or undoing a commit made after it, keeps the texture on the binding's
 * parameter of the time.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCharacterEditTextureSynthesisToolMappingEntryEditTest,
	"CharacterCreationTools.TextureSynthesis.MappingEntryEdits",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FCharacterEditTextureSynthesisToolMappingEntryEditTest::RunTest(const FString& Parameters)
{
	using namespace UE::CharacterEditToolsEditor::TextureSynthesisToolTests;

	FScopedTestTransactionBuffer TransactionBuffer;
	if (!TestTrue(TEXT("Isolated transaction buffer available"), TransactionBuffer.IsValid()))
	{
		return false;
	}
	FScopedTestInputsRegistration Registration;
	FTestCharacter Character;
	Character.Create(SynthesisAppearanceName);
	ON_SCOPE_EXIT
	{
		Character.Destroy();
	};

	const FName OtherParameterName(TEXT("OtherAlbedo"));
	const auto GetParameterTexture = [&Character](FName InParameter) -> const UTexture*
	{
		const UMaterialInstanceDynamic* Material = Cast<UMaterialInstanceDynamic>(Character.Mesh->GetMaterials()[0].MaterialInterface);
		const FTextureParameterValue* Value = Material
			? Material->TextureParameterValues.FindByPredicate([InParameter](const FTextureParameterValue& InValue) { return InValue.ParameterInfo.Name == InParameter; })
			: nullptr;
		return Value ? Value->ParameterValue.Get() : nullptr;
	};
	const auto TestWrittenTo = [this, &Character, &GetParameterTexture](const TCHAR* InWhat, FName InWritten, FName InNotWritten)
	{
		TestTrue(FString::Printf(TEXT("%s: the shown texture is on %s"), InWhat, *InWritten.ToString()),
			Character.TextureSynthesisTool->GetTexture() && GetParameterTexture(InWritten) == Character.TextureSynthesisTool->GetTexture());
		TestNull(FString::Printf(TEXT("%s: no override is left on %s"), InWhat, *InNotWritten.ToString()), GetParameterTexture(InNotWritten));
	};

	Character.Commit(FTestCharacter::MakeInputs(0.25f));
	TestWrittenTo(TEXT("Commit"), AlbedoParameterName, OtherParameterName);
	const int32 Initializations = Character.Log->NumModels;

	// The entry is edited in its own transaction, as the config set's editor does; the tool hears of it with the next edit.
	Character.Mappings->SetFlags(RF_Transactional);
	{
		FScopedTransaction Transaction(FText::FromString(TEXT("Edit the texture synthesis binding")));
		Character.Mappings->Modify();
		Character.Mappings->Mappings[0].TextureBindings[0].TextureParameter = OtherParameterName;
	}
	const UMaterialInterface* MaterialBefore = Character.Mesh->GetMaterials()[0].MaterialInterface;
	const int32 RequestsBefore = Character.Log->NumRequests;
	Character.Preview(FTestCharacter::MakeInputs(0.25f));
	TestTrue(TEXT("The edit keeps the slot material"), Character.Mesh->GetMaterials()[0].MaterialInterface == MaterialBefore);
	TestEqual(TEXT("A binding's parameter edit makes no request"), Character.Log->NumRequests, RequestsBefore);
	TestWrittenTo(TEXT("Binding edit"), OtherParameterName, AlbedoParameterName);

	Character.Commit(FTestCharacter::MakeInputs(0.5f));
	TestWrittenTo(TEXT("Commit after the binding edit"), OtherParameterName, AlbedoParameterName);
	TestTrue(TEXT("Undo the commit"), GEditor->UndoTransaction());
	Character.Settle();
	TestWrittenTo(TEXT("Undo of the commit"), OtherParameterName, AlbedoParameterName);

	TestTrue(TEXT("Undo the binding edit"), GEditor->UndoTransaction());
	Character.Settle();
	TestEqual(TEXT("Undo restores the binding's parameter"), Character.Mappings->Mappings[0].TextureBindings[0].TextureParameter, AlbedoParameterName);
	Character.Preview(FTestCharacter::MakeInputs(0.25f));
	TestWrittenTo(TEXT("Undo of the binding edit"), AlbedoParameterName, OtherParameterName);

	TestTrue(TEXT("Redo the binding edit"), GEditor->RedoTransaction());
	Character.Settle();
	Character.Preview(FTestCharacter::MakeInputs(0.25f));
	TestWrittenTo(TEXT("Redo of the binding edit"), OtherParameterName, AlbedoParameterName);
	TestEqual(TEXT("Binding edits never load the model again"), Character.Log->NumModels, Initializations);
	return true;
}

/**
 * The texture synthesis inputs row registry: registering an inputs struct makes it a material edit leaf value of the
 * texture synthesis mapping with the registry's row builder, with or without a builder of its own (without one, its
 * property rows); a struct that is not an inputs struct is refused; unregistering removes all of it. The stylized inputs
 * are registered by CharacterEditToolsEditor with their rows.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCharacterTextureSynthesisInputsRowRegistryTest,
	"CharacterCreationTools.TextureSynthesis.InputsRowsRegistration",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FCharacterTextureSynthesisInputsRowRegistryTest::RunTest(const FString& Parameters)
{
	using namespace UE::CharacterEditToolsEditor::TextureSynthesisToolTests;

	FCharacterTextureSynthesisInputsRowRegistry& Rows = FCharacterTextureSynthesisInputsRowRegistry::Get();
	TestTrue(TEXT("CharacterEditToolsEditor registers the stylized inputs"), Rows.IsRegistered(FStylizedTextureSynthesisInputs::StaticStruct()));
	TestNotNull(TEXT("The stylized inputs have their rows"), Rows.FindBuilder(FStylizedTextureSynthesisInputs::StaticStruct()));
	TestTrue(TEXT("The stylized inputs are a leaf value"), FCharacterMaterialEditLeafStructRegistry::Get().IsLeafValueStruct(FStylizedTextureSynthesisInputs::StaticStruct()));
	TestNotNull(TEXT("The panel draws the stylized inputs through the registry"), FCharacterMaterialEditLeafStructRowRegistry::Get().Find(FStylizedTextureSynthesisInputs::StaticStruct()));

	const UScriptStruct* InputsStruct = FCharacterEditTextureSynthesisToolTestInputs::StaticStruct();
	ON_SCOPE_EXIT
	{
		Rows.Unregister(InputsStruct);
	};
	TestFalse(TEXT("Before registration the inputs are a grouping struct"), FCharacterMaterialEditLeafStructRegistry::Get().IsLeafValueStruct(InputsStruct));
	TestNull(TEXT("Before registration the inputs have no row builder"), FCharacterMaterialEditLeafStructRowRegistry::Get().Find(InputsStruct));
	TestFalse(TEXT("Before registration the inputs are not registered"), Rows.IsRegistered(InputsStruct));

	AddExpectedMessage(TEXT("does not derive from FTextureSynthesisInputsBase"), EAutomationExpectedMessageFlags::Contains, 1);
	TestFalse(TEXT("A struct that is not texture synthesis inputs is refused"), Rows.Register(FCharacterEditTextureSynthesisToolTestOptions::StaticStruct()));
	TestFalse(TEXT("A refused struct is not a leaf value"), FCharacterMaterialEditLeafStructRegistry::Get().IsLeafValueStruct(FCharacterEditTextureSynthesisToolTestOptions::StaticStruct()));

	int32 NumBuilds = 0;
	TestTrue(TEXT("The test inputs register with a row builder"), Rows.Register(InputsStruct, [&NumBuilds](const FCharacterTextureSynthesisInputsRowArgs&)
	{
		++NumBuilds;
	}));
	TestTrue(TEXT("The inputs are registered"), Rows.IsRegistered(InputsStruct));
	TestNotNull(TEXT("The inputs have their row builder"), Rows.FindBuilder(InputsStruct));
	const FCharacterMaterialEditLeafStruct* LeafStruct = FCharacterMaterialEditLeafStructRegistry::Get().Find(InputsStruct);
	if (TestNotNull(TEXT("Registration makes the inputs a leaf value"), LeafStruct))
	{
		TestFalse(TEXT("Direct mappings are not offered the inputs"), LeafStruct->bDirectSource);
		TestEqual(TEXT("The inputs are read by the texture synthesis mapping"), LeafStruct->MappingKind, UCharacterMaterialEditTextureSynthesisMappings::LeafMappingKind);
	}
	TestNotNull(TEXT("Registration adds the inputs' leaf row builder"), FCharacterMaterialEditLeafStructRowRegistry::Get().Find(InputsStruct));

	FInstancedPropertyBag Bag;
	Bag.AddProperty(InputsPropertyName, EPropertyBagPropertyType::Struct, const_cast<UScriptStruct*>(InputsStruct));
	TestFalse(TEXT("The details panel draws a bag property of the inputs as one value"),
		FCharacterMaterialEditParameterDetails::IsGroupingProperty(Bag.GetPropertyBagStruct()->FindPropertyByName(InputsPropertyName)));

	TestTrue(TEXT("Registering again without a builder replaces the builder"), Rows.Register(InputsStruct));
	TestTrue(TEXT("The inputs stay registered"), Rows.IsRegistered(InputsStruct));
	TestNull(TEXT("Without a builder the inputs fall back to their property rows"), Rows.FindBuilder(InputsStruct));
	TestTrue(TEXT("The inputs stay a leaf value"), FCharacterMaterialEditLeafStructRegistry::Get().IsLeafValueStruct(InputsStruct));
	TestNotNull(TEXT("The panel still draws the inputs through the registry"), FCharacterMaterialEditLeafStructRowRegistry::Get().Find(InputsStruct));
	TestEqual(TEXT("Registration builds no rows"), NumBuilds, 0);

	Rows.Unregister(InputsStruct);
	TestFalse(TEXT("Unregistering removes the inputs"), Rows.IsRegistered(InputsStruct));
	TestFalse(TEXT("Unregistering removes the leaf value"), FCharacterMaterialEditLeafStructRegistry::Get().IsLeafValueStruct(InputsStruct));
	TestNull(TEXT("Unregistering removes the leaf row builder"), FCharacterMaterialEditLeafStructRowRegistry::Get().Find(InputsStruct));
	TestTrue(TEXT("The stylized inputs stay registered"), Rows.IsRegistered(FStylizedTextureSynthesisInputs::StaticStruct()));
	return true;
}

namespace UE::CharacterEditToolsEditor::TextureSynthesisToolTests
{
	/** A left mouse event at InPosition (screen space), the button held or not, as Slate gives a press, move or release. */
	FPointerEvent MakeTintMouseEvent(const FVector2f& InPosition, const FVector2f& InLastPosition, bool bInHeld, const FKey& InEffectingButton)
	{
		TSet<FKey> PressedButtons;
		if (bInHeld)
		{
			PressedButtons.Add(EKeys::LeftMouseButton);
		}
		return FPointerEvent(/*InPointerIndex*/ 0u, InPosition, InLastPosition, PressedButtons, InEffectingButton, /*InWheelDelta*/ 0.0f, FModifierKeysState());
	}

	/** The screen position of the center of InSlice on a tint slider drawn at InGeometry with InNumSlices slices. */
	FVector2f GetTintSliceCenter(const FGeometry& InGeometry, int32 InSlice, int32 InNumSlices)
	{
		const FVector2f Size = InGeometry.GetLocalSize();
		return InGeometry.LocalToAbsolute(FVector2f(SCharacterTextureSynthesisTintSlider::GetSliceCenter(InSlice, Size.X, InNumSlices), 0.5f * Size.Y));
	}
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCharacterTextureSynthesisInputsEditTest,
	"CharacterCreationTools.TextureSynthesis.InputsWidgetEdits",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FCharacterTextureSynthesisInputsEditTest::RunTest(const FString& Parameters)
{
	using namespace UE::CharacterEditToolsEditor::TextureSynthesisToolTests;

	if (!FSlateApplication::IsInitialized())
	{
		AddInfo(TEXT("Slate is not initialized, so no widget can be built; skipping."));
		return true;
	}

	FScopedTestTransactionBuffer TransactionBuffer;
	if (!TestTrue(TEXT("Isolated transaction buffer available"), TransactionBuffer.IsValid()))
	{
		return false;
	}
	FTestCharacter Character;
	UseStylizedInputs(Character);
	Character.Create(SynthesisAppearanceName);
	ON_SCOPE_EXIT
	{
		Character.Destroy();
	};
	const TSharedRef<FCharacterTextureSynthesisInputsContext> InputsContext = MakeInputsContext(Character);

	// The property set the panel edits, forwarding to the material edit tool as its interactive tool does.
	TStrongObjectPtr<UCharacterTextureSynthesisInputsTestObject> Edited(NewObject<UCharacterTextureSynthesisInputsTestObject>(GetTransientPackage(), NAME_None, RF_Transactional));
	Edited->OnEdited = [&Character, Object = Edited.Get()](bool bInInteractive)
	{
		if (bInInteractive)
		{
			Character.Preview(Object->Inputs);
		}
		else
		{
			Character.Commit(Object->Inputs);
		}
	};
	FPropertyEditorModule& PropertyEditor = FModuleManager::LoadModuleChecked<FPropertyEditorModule>(TEXT("PropertyEditor"));
	const TSharedPtr<ISinglePropertyView> PropertyView = PropertyEditor.CreateSingleProperty(Edited.Get(),
		GET_MEMBER_NAME_CHECKED(UCharacterTextureSynthesisInputsTestObject, Inputs), FSinglePropertyParams());
	const TSharedPtr<IPropertyHandle> Handle = PropertyView ? PropertyView->GetPropertyHandle() : nullptr;
	if (!TestTrue(TEXT("The inputs have a property handle"), Handle.IsValid() && Handle->IsValidHandle()))
	{
		return false;
	}

	const TSharedRef<SCharacterTextureSynthesisInputs> Widget = SNew(SCharacterTextureSynthesisInputs)
		.InputsHandle(Handle)
		.Context(InputsContext);
	TestTrue(TEXT("The synthesizing appearance shows the inputs"), InputsContext->IsShown());
	TestTrue(TEXT("The pickers are enabled with a ready session"), Widget->IsModelReady());
	TestTrue(TEXT("A ready session shows no status"), Widget->GetStatusText().IsEmpty());

	const int32 SliceImages = Character.Log->NumSliceImages;
	const FSlateBrush* SkinSwatch = Widget->GetSwatchBrush(EColorPicker::SkinTone);
	TestTrue(TEXT("The skin swatch is the session's slice image"), SkinSwatch && SkinSwatch->GetResourceObject() != nullptr);
	Widget->GetSwatchBrush(EColorPicker::SkinTone);
	TestEqual(TEXT("A slice image is made once"), Character.Log->NumSliceImages, SliceImages + 1);

	// A slide through many slices keeps only the latest few slice images; the latest is not made again.
	const FColor SkinColorBeforeSliceSlide = Edited->Inputs.SkinColor;
	const TOptional<FCharacterTextureSynthesisPickerPositions::FPosition> PositionBeforeSliceSlide = Widget->GetPickerPosition(EColorPicker::SkinTone);
	const FVector2f SkinUVBeforeSliceSlide = PositionBeforeSliceSlide.IsSet() ? PositionBeforeSliceSlide->UV : FVector2f(0.5f);
	for (int32 Slice = 0; Slice < 12; ++Slice)
	{
		Edited->Inputs.SkinColor = MakeFakePickerColor(EColorPicker::SkinTone, Slice, SkinUVBeforeSliceSlide);
		Widget->GetSwatchBrush(EColorPicker::SkinTone);
	}
	TestEqual(TEXT("The picker keeps at most its few latest slice images"), Widget->GetNumCachedSlices(EColorPicker::SkinTone), SCharacterTextureSynthesisInputs::MaxCachedSlices);
	const int32 SliceImagesAfterSlide = Character.Log->NumSliceImages;
	Edited->Inputs.SkinColor = MakeFakePickerColor(EColorPicker::SkinTone, 10, SkinUVBeforeSliceSlide);
	const FSlateBrush* RecentSwatch = Widget->GetSwatchBrush(EColorPicker::SkinTone);
	TestEqual(TEXT("A recent slice is not made again"), Character.Log->NumSliceImages, SliceImagesAfterSlide);
	TestTrue(TEXT("The swatch shows the recent slice's image"), RecentSwatch && RecentSwatch->GetResourceObject() != nullptr);
	Edited->Inputs.SkinColor = SkinColorBeforeSliceSlide;

	const int32 Requests = Character.Log->NumRequests;
	const int32 Commits = Character.TextureSynthesisCommits;
	const int32 UndoSteps = GEditor->Trans->GetQueueLength();
	const TOptional<FCharacterTextureSynthesisPickerPositions::FPosition> SkinPositionBeforeDrag = Widget->GetPickerPosition(EColorPicker::SkinTone);
	if (!TestTrue(TEXT("The initial skin color resolves to a picker position"), SkinPositionBeforeDrag.IsSet()))
	{
		return false;
	}
	Widget->HandleUVChanged(EColorPicker::SkinTone, FVector2f(0.25f, 0.75f), /*bInIsDragging*/ true);
	Character.Settle();
	TestTrue(TEXT("A drag writes the skin color"), Edited->Inputs.SkinColor == MakeFakePickerColor(EColorPicker::SkinTone, SkinPositionBeforeDrag->Slice, FVector2f(0.25f, 0.75f)));
	TestTrue(TEXT("A drag is an interactive change"), !Edited->ChangeTypes.IsEmpty() && Edited->ChangeTypes.Last() == EPropertyChangeType::Interactive);
	TestEqual(TEXT("A drag previews: the texture synthesis tool requests a texture"), Character.Log->NumRequests, Requests + 1);
	Widget->HandleUVChanged(EColorPicker::SkinTone, FVector2f(0.3f, 0.7f), /*bInIsDragging*/ true);
	Character.Settle();
	TestEqual(TEXT("Every drag step previews"), Character.Log->NumRequests, Requests + 2);
	TestEqual(TEXT("A drag commits nothing"), Character.TextureSynthesisCommits, Commits);
	TestTrue(TEXT("A drag keeps its transaction open until the release"), GEditor->IsTransactionActive());

	Widget->HandleUVChanged(EColorPicker::SkinTone, FVector2f(0.3f, 0.7f), /*bInIsDragging*/ false);
	Character.Settle();
	TestTrue(TEXT("The release is a finished change"), Edited->ChangeTypes.Last() == EPropertyChangeType::ValueSet);
	TestEqual(TEXT("The release commits the face texture"), Character.TextureSynthesisCommits, Commits + 1);
	TestEqual(TEXT("The release is one undo step"), GEditor->Trans->GetQueueLength(), UndoSteps + 1);
	TestEqual(TEXT("The release needs no new request"), Character.Log->NumRequests, Requests + 2);
	TestEqual(TEXT("The stored texture is the released inputs'"), Character.FindStored() ? Character.FindStored()->SourceKey : FString(), Character.KeyOf(Edited->Inputs));

	const FVector2f LipUVBeforeSliceChange = Widget->GetPickerPosition(EColorPicker::LipColor)->UV;
	Widget->HandleSliceChanged(EColorPicker::LipColor, 10, /*bInIsInteractive*/ true);
	Character.Settle();
	TestEqual(TEXT("The slice slider previews"), Character.TextureSynthesisCommits, Commits + 1);
	Widget->HandleSliceChanged(EColorPicker::LipColor, 10, /*bInIsInteractive*/ false);
	Character.Settle();
	TestTrue(TEXT("The slice slider writes the lip color"), Edited->Inputs.LipColor == MakeFakePickerColor(EColorPicker::LipColor, 10, LipUVBeforeSliceChange));
	TestTrue(TEXT("Moving the slice keeps the position"), Edited->Inputs.LipColor == MakeFakePickerColor(EColorPicker::LipColor, 10, LipUVBeforeSliceChange));
	TestEqual(TEXT("Releasing the slice slider commits"), Character.TextureSynthesisCommits, Commits + 2);
	Widget->HandleSliceChanged(EColorPicker::LipColor, 500, /*bInIsInteractive*/ false);
	Character.Settle();
	TestTrue(TEXT("A slice past the last is clamped"), Edited->Inputs.LipColor == MakeFakePickerColor(EColorPicker::LipColor, FFakeStylizedModel::NumSlices - 1, LipUVBeforeSliceChange));

	const FColor SkinColorAfterPickerDrag = Edited->Inputs.SkinColor;
	Widget->HandleFaceTextureIndexChanged(94, /*bInIsInteractive*/ false);
	Character.Settle();
	TestEqual(TEXT("A typed face texture index is written"), Edited->Inputs.FaceTextureIndex, 94);
	TestEqual(TEXT("The face texture index names the model's face texture"), Widget->GetFaceTextureIndexToolTip().ToString(), FString(TEXT("Face texture 94 of 152 (chr_0095)")));
	TestEqual(TEXT("A typed face texture index commits"), Character.TextureSynthesisCommits, Commits + 4);
	TestTrue(TEXT("The skin color is kept"), Edited->Inputs.SkinColor == SkinColorAfterPickerDrag);
	TestEqual(TEXT("The face texture index ranges over the session's face textures"), Widget->GetNumFaceTextures(), FFakeStylizedModel::NumFaceTextures);

	TestEqual(TEXT("The color shown is the session's stored color"), Widget->GetPickerColor(EColorPicker::SkinTone), FLinearColor(Edited->Inputs.SkinColor));

	TestTrue(TEXT("Undo the face texture index"), GEditor->UndoTransaction());
	Character.Settle();
	FInstancedStruct CommittedState = Character.MaterialTool->GetState(SkinConfigName);
	const FStructProperty* InputsProperty = CastFieldChecked<FStructProperty>(CommittedState.GetScriptStruct()->FindPropertyByName(InputsPropertyName));
	TestEqual(TEXT("Undo restores the committed face texture index"),
		InputsProperty->ContainerPtrToValuePtr<FStylizedTextureSynthesisInputs>(CommittedState.GetMutableMemory())->FaceTextureIndex, 0);

	// Spinning the index previews each step and the release commits once; values past the last face texture are clamped.
	const int32 RequestsBeforeSpin = Character.Log->NumRequests;
	const int32 CommitsBeforeSpin = Character.TextureSynthesisCommits;
	Widget->HandleFaceTextureIndexChanged(500, /*bInIsInteractive*/ true);
	Character.Settle();
	TestEqual(TEXT("A face texture index past the last is clamped"), Edited->Inputs.FaceTextureIndex, FFakeStylizedModel::NumFaceTextures - 1);
	TestTrue(TEXT("Spinning the face texture index previews"), Character.Log->NumRequests > RequestsBeforeSpin);
	TestEqual(TEXT("Spinning the face texture index commits nothing"), Character.TextureSynthesisCommits, CommitsBeforeSpin);
	Widget->HandleFaceTextureIndexChanged(500, /*bInIsInteractive*/ false);
	Character.Settle();
	TestEqual(TEXT("Releasing the face texture index commits once"), Character.TextureSynthesisCommits, CommitsBeforeSpin + 1);

	// The Skin Tint row: a slider over the skin slices, outside the picker window. A slide previews, the release commits once.
	const TSharedRef<SCharacterTextureSynthesisInputs> TintWidget = SNew(SCharacterTextureSynthesisInputs)
		.InputsHandle(Handle)
		.Context(InputsContext)
		.Row(ECharacterTextureSynthesisInputsRow::SkinTint);
	TestTrue(TEXT("The Skin Tint row is a slider, not a picker"), TintWidget->GetTintSlider().IsValid() && !TintWidget->GetColorPicker().IsValid());
	TestFalse(TEXT("The Skin Tone row has no tint slider"), Widget->GetTintSlider().IsValid());
	const FLinearColor ColorBeforeTint = Widget->GetPickerColor(EColorPicker::SkinTone);
	const int32 RequestsBeforeTint = Character.Log->NumRequests;
	const int32 CommitsBeforeTint = Character.TextureSynthesisCommits;
	const int32 UndoStepsBeforeTint = GEditor->Trans->GetQueueLength();
	TintWidget->HandleSliceChanged(EColorPicker::SkinTone, 60, /*bInIsInteractive*/ true);
	Character.Settle();
	TestTrue(TEXT("A tint slide writes the skin color"), Edited->Inputs.SkinColor == MakeFakePickerColor(EColorPicker::SkinTone, 60, FVector2f(0.3f, 0.7f)));
	TestTrue(TEXT("A tint slide is an interactive change"), Edited->ChangeTypes.Last() == EPropertyChangeType::Interactive);
	TestTrue(TEXT("A tint slide previews"), Character.Log->NumRequests > RequestsBeforeTint);
	TestEqual(TEXT("A tint slide commits nothing"), Character.TextureSynthesisCommits, CommitsBeforeTint);
	TestTrue(TEXT("A tint slide keeps its transaction open until the release"), GEditor->IsTransactionActive());
	TestFalse(TEXT("The Skin Tone color block follows the tint"), Widget->GetPickerColor(EColorPicker::SkinTone).Equals(ColorBeforeTint));
	TintWidget->HandleSliceChanged(EColorPicker::SkinTone, 60, /*bInIsInteractive*/ false);
	Character.Settle();
	TestEqual(TEXT("Releasing the tint commits once"), Character.TextureSynthesisCommits, CommitsBeforeTint + 1);
	TestEqual(TEXT("Releasing the tint is one undo step"), GEditor->Trans->GetQueueLength(), UndoStepsBeforeTint + 1);
	TestTrue(TEXT("The tint keeps the skin position"), Edited->Inputs.SkinColor == MakeFakePickerColor(EColorPicker::SkinTone, 60, FVector2f(0.3f, 0.7f)));

	// Each row resets the fields it edits, in one commit: Skin Tone the UV to center, Skin Tint the slice to center.
	TestEqual(TEXT("The widget draws the Skin Tone row by default"), Widget->GetRow(), ECharacterTextureSynthesisInputsRow::SkinTone);
	TestTrue(TEXT("An edited skin tone differs from the default"), Widget->DiffersFromDefault());
	TestTrue(TEXT("An edited skin tint differs from the default"), TintWidget->DiffersFromDefault());
	const int32 CommitsBeforeReset = Character.TextureSynthesisCommits;
	Widget->ResetToDefault();
	TestTrue(TEXT("Reset restores the skin position"), Edited->Inputs.SkinColor == MakeFakePickerColor(EColorPicker::SkinTone, 60, FVector2f(0.5f, 0.5f)));
	TestEqual(TEXT("Reset keeps the face texture index"), Edited->Inputs.FaceTextureIndex, FFakeStylizedModel::NumFaceTextures - 1);
	TestEqual(TEXT("Reset commits once"), Character.TextureSynthesisCommits, CommitsBeforeReset + 1);
	TestFalse(TEXT("After the reset the skin tone is the default"), Widget->DiffersFromDefault());
	TestTrue(TEXT("The skin tint still differs from the default"), TintWidget->DiffersFromDefault());
	TintWidget->ResetToDefault();
	TestTrue(TEXT("The Skin Tint reset restores the middle slice and keeps the skin position"),
		Edited->Inputs.SkinColor == MakeFakePickerColor(EColorPicker::SkinTone, 50, FVector2f(0.5f, 0.5f)));
	TestEqual(TEXT("The Skin Tint reset commits once"), Character.TextureSynthesisCommits, CommitsBeforeReset + 2);
	TestFalse(TEXT("After the reset the skin tint is the default"), TintWidget->DiffersFromDefault());

	// The Skin Tint slider is a bar of the session's colors, one per slice: each slice's color at the current skin
	// position, the color a move of the tint to that slice gives.
	const TSharedPtr<SCharacterTextureSynthesisTintSlider> TintSlider = TintWidget->GetTintSlider();
	if (!TestTrue(TEXT("The Skin Tint row has a colored slider and a numeric entry"), TintSlider.IsValid() && TintWidget->GetTintEntry().IsValid()))
	{
		return false;
	}
	const auto TestTintColors = [this, &TintSlider, &TintWidget, &Edited](const TCHAR* InWhat)
	{
		const TArray<FLinearColor> Colors = TintSlider->GetSliceColors();
		const TOptional<FCharacterTextureSynthesisPickerPositions::FPosition> Position = TintWidget->GetPickerPosition(EColorPicker::SkinTone);
		const FVector2f UV = Position.IsSet() ? Position->UV : FFakeStylizedModel::GetPickerUV(EColorPicker::SkinTone, Edited->Inputs.SkinColor);
		if (!TestEqual(FString::Printf(TEXT("%s: one tint color per skin slice"), InWhat), Colors.Num(), FFakeStylizedModel::NumSlices))
		{
			return;
		}
		for (int32 Slice = 0; Slice < Colors.Num(); ++Slice)
		{
			const FLinearColor Expected = FFakeStylizedModel::GetShownColor(EColorPicker::SkinTone, Slice, UV);
			if (Colors[Slice] != Expected)
			{
				AddError(FString::Printf(TEXT("%s: the tint color of slice %d is %s, the session's at %s is %s"), InWhat, Slice, *Colors[Slice].ToString(),
					*UV.ToString(), *Expected.ToString()));
				return;
			}
		}
	};
	TestTintColors(TEXT("Default position"));
	const TArray<FLinearColor> DefaultTintColors = TintSlider->GetSliceColors();
	TestTrue(TEXT("The tint colors change along the bar"), DefaultTintColors.Num() > 1 && DefaultTintColors[0] != DefaultTintColors.Last());
	const int32 PickerColorsBefore = Character.Log->NumPickerColors;
	TintSlider->GetSliceColors();
	TestEqual(TEXT("The tint colors are computed once per position"), Character.Log->NumPickerColors, PickerColorsBefore);
	Widget->HandleUVChanged(EColorPicker::SkinTone, FVector2f(0.8f, 0.2f), /*bInIsDragging*/ false);
	Character.Settle();
	TestTintColors(TEXT("After a skin tone pick"));
	// One color for the pick, which stores the color of the new position, and one per slice for the bar.
	TestEqual(TEXT("A new position computes the tint colors once more"), Character.Log->NumPickerColors, PickerColorsBefore + 1 + FFakeStylizedModel::NumSlices);
	TestTrue(TEXT("The tint colors follow the skin position"), TintSlider->GetSliceColors() != DefaultTintColors);
	const TArray<FLinearColor> LipTintColors = TintWidget->GetTintColors(EColorPicker::LipColor);
	TestTrue(TEXT("The lip tint colors are the lip picker's"), LipTintColors.Num() == FFakeStylizedModel::NumSlices
		&& LipTintColors[7] == FFakeStylizedModel::GetShownColor(EColorPicker::LipColor, 7, FFakeStylizedModel::GetPickerUV(EColorPicker::LipColor, Edited->Inputs.LipColor)));

	// Dragging along the bar moves in whole slices: each slice reached previews, the release commits once.
	constexpr int32 NumSlices = FFakeStylizedModel::NumSlices;
	const FGeometry BarGeometry = FGeometry::MakeRoot(FVector2f(4.0f * NumSlices, 20.0f), FSlateLayoutTransform(FVector2f(30.0f, 50.0f)));
	const auto At = [&BarGeometry](int32 InSlice)
	{
		return GetTintSliceCenter(BarGeometry, InSlice, NumSlices);
	};
	TestEqual(TEXT("The center of a slice on the bar is that slice"), SCharacterTextureSynthesisTintSlider::GetSliceAt(BarGeometry.AbsoluteToLocal(At(37)).X, BarGeometry.GetLocalSize().X, NumSlices), 37);
	const int32 RequestsBeforeDrag = Character.Log->NumRequests;
	const int32 CommitsBeforeDrag = Character.TextureSynthesisCommits;
	const int32 UndoStepsBeforeDrag = GEditor->Trans->GetQueueLength();
	const FVector2f SkinUVBeforeTintDrag(0.8f, 0.2f);
	TestTrue(TEXT("A press on the bar is handled"), TintSlider->OnMouseButtonDown(BarGeometry, MakeTintMouseEvent(At(10), At(10), true, EKeys::LeftMouseButton)).IsEventHandled());
	Character.Settle();
	TestTrue(TEXT("A press on the bar starts a drag"), TintSlider->IsDragging());
	TestEqual(TEXT("A press moves the tint to the slice under it"), TintWidget->GetPickerPosition(EColorPicker::SkinTone)->Slice, 10);
	TestTrue(TEXT("A press on the bar is an interactive change"), Edited->ChangeTypes.Last() == EPropertyChangeType::Interactive);
	TintSlider->OnMouseMove(BarGeometry, MakeTintMouseEvent(At(30), At(10), true, EKeys::Invalid));
	Character.Settle();
	TestEqual(TEXT("A drag moves the tint to the slice under the mouse"), TintWidget->GetPickerPosition(EColorPicker::SkinTone)->Slice, 30);
	const int32 RequestsAtSlice30 = Character.Log->NumRequests;
	TintSlider->OnMouseMove(BarGeometry, MakeTintMouseEvent(At(30) + FVector2f(1.0f, 0.0f), At(30), true, EKeys::Invalid));
	Character.Settle();
	TestEqual(TEXT("A move within a slice previews nothing"), Character.Log->NumRequests, RequestsAtSlice30);
	TintSlider->OnMouseMove(BarGeometry, MakeTintMouseEvent(BarGeometry.LocalToAbsolute(FVector2f(10000.0f, 10.0f)), At(30), true, EKeys::Invalid));
	Character.Settle();
	TestEqual(TEXT("A drag past the end stops at the last slice"), TintWidget->GetPickerPosition(EColorPicker::SkinTone)->Slice, NumSlices - 1);
	TintSlider->OnMouseMove(BarGeometry, MakeTintMouseEvent(At(80), At(NumSlices - 1), true, EKeys::Invalid));
	Character.Settle();
	TestEqual(TEXT("A drag back reaches slice 80"), TintWidget->GetPickerPosition(EColorPicker::SkinTone)->Slice, 80);
	TestTrue(TEXT("Dragging the tint previews"), Character.Log->NumRequests > RequestsBeforeDrag);
	TestEqual(TEXT("Dragging the tint commits nothing"), Character.TextureSynthesisCommits, CommitsBeforeDrag);
	TestTrue(TEXT("Dragging the tint keeps its transaction open until the release"), GEditor->IsTransactionActive());
	TestTintColors(TEXT("During a tint drag"));
	TintSlider->OnMouseButtonUp(BarGeometry, MakeTintMouseEvent(At(80), At(80), false, EKeys::LeftMouseButton));
	Character.Settle();
	TestFalse(TEXT("The release ends the drag"), TintSlider->IsDragging());
	TestTrue(TEXT("The release is a finished change"), Edited->ChangeTypes.Last() == EPropertyChangeType::ValueSet);
	TestEqual(TEXT("Releasing the tint drag commits once"), Character.TextureSynthesisCommits, CommitsBeforeDrag + 1);
	TestEqual(TEXT("Releasing the tint drag is one undo step"), GEditor->Trans->GetQueueLength(), UndoStepsBeforeDrag + 1);
	TestEqual(TEXT("The released slice is kept"), TintWidget->GetPickerPosition(EColorPicker::SkinTone)->Slice, 80);
	TestTrue(TEXT("The tint drag keeps the skin position"), Edited->Inputs.SkinColor == MakeFakePickerColor(EColorPicker::SkinTone, 80, SkinUVBeforeTintDrag));
	TestEqual(TEXT("The stored texture is the released tint's"), Character.FindStored() ? Character.FindStored()->SourceKey : FString(), Character.KeyOf(Edited->Inputs));
	TintSlider->OnMouseCaptureLost(FCaptureLostEvent(/*InUserIndex*/ 0, /*InPointerIndex*/ 0));
	Character.Settle();
	TestEqual(TEXT("The capture loss after the release commits nothing more"), Character.TextureSynthesisCommits, CommitsBeforeDrag + 1);

	// A click on the current slice changes and commits nothing; a capture lost mid-drag commits as a release does.
	TintSlider->OnMouseButtonDown(BarGeometry, MakeTintMouseEvent(At(80), At(80), true, EKeys::LeftMouseButton));
	Character.Settle();
	TintSlider->OnMouseButtonUp(BarGeometry, MakeTintMouseEvent(At(80), At(80), false, EKeys::LeftMouseButton));
	Character.Settle();
	TestEqual(TEXT("A click on the current slice commits nothing"), Character.TextureSynthesisCommits, CommitsBeforeDrag + 1);
	TestEqual(TEXT("A click on the current slice records no undo step"), GEditor->Trans->GetQueueLength(), UndoStepsBeforeDrag + 1);
	TintSlider->OnMouseButtonDown(BarGeometry, MakeTintMouseEvent(At(82), At(82), true, EKeys::LeftMouseButton));
	Character.Settle();
	TintSlider->OnMouseCaptureLost(FCaptureLostEvent(/*InUserIndex*/ 0, /*InPointerIndex*/ 0));
	Character.Settle();
	TestEqual(TEXT("A capture lost mid-drag commits once"), Character.TextureSynthesisCommits, CommitsBeforeDrag + 2);
	TestEqual(TEXT("A capture lost mid-drag keeps the dragged slice"), TintWidget->GetPickerPosition(EColorPicker::SkinTone)->Slice, 82);

	// The arrow keys step one slice and commit; the numeric entry beside the bar types a tint as before.
	TintSlider->OnKeyDown(BarGeometry, FKeyEvent(EKeys::Left, FModifierKeysState(), /*InUserIndex*/ 0, /*bInIsRepeat*/ false, /*InCharacterCode*/ 0, /*InKeyCode*/ 0));
	Character.Settle();
	TestEqual(TEXT("Left steps one slice down"), TintWidget->GetPickerPosition(EColorPicker::SkinTone)->Slice, 81);
	TestEqual(TEXT("A key step commits once"), Character.TextureSynthesisCommits, CommitsBeforeDrag + 3);
	TintWidget->ResetToDefault();

	// A color typed or pasted as a picker's value moves the picker to the model's position for it, its nearest in-gamut
	// color, and commits that color once, in one undo step, as any other edit of the inputs.
	{
		const TSharedPtr<SCharacterUVColorPicker> SkinPicker = Widget->GetColorPicker();
		const TSharedRef<SCharacterTextureSynthesisInputs> LipWidget = SNew(SCharacterTextureSynthesisInputs)
			.InputsHandle(Handle)
			.Context(InputsContext)
			.Row(ECharacterTextureSynthesisInputsRow::LipColor);
		const TSharedPtr<SCharacterUVColorPicker> LipPicker = LipWidget->GetColorPicker();
		if (TestTrue(TEXT("The Skin Tone and Lip Color rows have their pickers"), SkinPicker.IsValid() && LipPicker.IsValid()))
		{
			TestEqual(TEXT("The picker shows the stored skin color's value"), SkinPicker->GetHexText().ToString(), SCharacterUVColorPicker::FormatHex(Edited->Inputs.SkinColor));
			const FColor InGamut = MakeFakePickerColor(EColorPicker::SkinTone, 40, FVector2f(0.25f, 0.5f));
			const int32 CommitsBeforePaste = Character.TextureSynthesisCommits;
			const int32 UndoStepsBeforePaste = GEditor->Trans->GetQueueLength();
			TestTrue(TEXT("A pasted hex value of the picker is accepted"), SkinPicker->PasteColorValue(SCharacterUVColorPicker::FormatHex(InGamut)));
			Character.Settle();
			TestTrue(TEXT("A pasted in-gamut color is written as it is"), Edited->Inputs.SkinColor == InGamut);
			TestEqual(TEXT("A pasted color moves the tint to its slice"), Widget->GetPickerPosition(EColorPicker::SkinTone)->Slice, 40);
			TestTrue(TEXT("A paste is a finished change"), Edited->ChangeTypes.Last() == EPropertyChangeType::ValueSet);
			TestEqual(TEXT("A paste commits once"), Character.TextureSynthesisCommits, CommitsBeforePaste + 1);
			TestEqual(TEXT("A paste is one undo step"), GEditor->Trans->GetQueueLength(), UndoStepsBeforePaste + 1);
			TestEqual(TEXT("The stored texture is the pasted inputs'"), Character.FindStored() ? Character.FindStored()->SourceKey : FString(), Character.KeyOf(Edited->Inputs));
			TestEqual(TEXT("The picker shows the pasted value"), SkinPicker->GetHexText().ToString(), SCharacterUVColorPicker::FormatHex(InGamut));

			// Pure red is outside the skin gamut: the model's nearest position is the last U, the first V, slice 0.
			const FColor LipBefore = Edited->Inputs.LipColor;
			TestTrue(TEXT("A pasted R, G, B value is accepted"), SkinPicker->PasteColorValue(TEXT("255, 0, 0")));
			Character.Settle();
			const FColor Projected = MakeFakePickerColor(EColorPicker::SkinTone, 0, FVector2f(1.0f, 0.0f));
			TestTrue(FString::Printf(TEXT("An out-of-gamut color is projected onto the picker (%s, wanted %s)"), *Edited->Inputs.SkinColor.ToString(), *Projected.ToString()),
				Edited->Inputs.SkinColor == Projected && Edited->Inputs.SkinColor != FColor(255, 0, 0, 255));
			TestEqual(TEXT("The projected paste commits once"), Character.TextureSynthesisCommits, CommitsBeforePaste + 2);
			TestTrue(TEXT("A skin paste keeps the lip color"), Edited->Inputs.LipColor == LipBefore);

			const FColor LipInGamut = MakeFakePickerColor(EColorPicker::LipColor, 70, FVector2f(0.6f, 0.3f));
			TestTrue(TEXT("A copied FColor property pastes into the lip color"), LipPicker->PasteColorValue(FString::Printf(TEXT("(B=%d,G=%d,R=%d,A=255)"), LipInGamut.B, LipInGamut.G, LipInGamut.R)));
			Character.Settle();
			TestTrue(TEXT("The lip color paste writes the lip color"), Edited->Inputs.LipColor == LipInGamut);
			TestTrue(TEXT("The lip color paste keeps the skin color"), Edited->Inputs.SkinColor == Projected);

			AddExpectedMessage(TEXT("is not a color value"), EAutomationExpectedMessageFlags::Contains, 1);
			const int32 CommitsBeforeBadPaste = Character.TextureSynthesisCommits;
			TestFalse(TEXT("Text that is not a color is refused"), SkinPicker->PasteColorValue(TEXT("skin")));
			Character.Settle();
			TestEqual(TEXT("A refused paste commits nothing"), Character.TextureSynthesisCommits, CommitsBeforeBadPaste);

			TestTrue(TEXT("Undo the lip color paste"), GEditor->UndoTransaction());
			Character.Settle();
			TestTrue(TEXT("Undo restores the lip color from before the paste"), Edited->Inputs.LipColor == LipBefore);
		}
	}

	// An interactive change that changes nothing (a numeric entry reporting the value it shows) opens no transaction.
	{
		const int32 UndoStepsBeforeEcho = GEditor->Trans->GetQueueLength();
		const int32 RequestsBeforeEcho = Character.Log->NumRequests;
		TintWidget->HandleSliceChanged(EColorPicker::SkinTone, TintWidget->GetPickerPosition(EColorPicker::SkinTone)->Slice, /*bInIsInteractive*/ true);
		Widget->HandleFaceTextureIndexChanged(Edited->Inputs.FaceTextureIndex, /*bInIsInteractive*/ true);
		Character.Settle();
		TestFalse(TEXT("An interactive change to the current values opens no transaction"), GEditor->IsTransactionActive());
		TestEqual(TEXT("An interactive change to the current values previews nothing"), Character.Log->NumRequests, RequestsBeforeEcho);
		TestEqual(TEXT("An interactive change to the current values records no undo step"), GEditor->Trans->GetQueueLength(), UndoStepsBeforeEcho);
	}

	// Zero is a value like any other: face texture index 0 and U 0 are written, not left out.
	Widget->HandleFaceTextureIndexChanged(0, /*bInIsInteractive*/ false);
	Character.Settle();
	TestEqual(TEXT("Face texture index 0 is written"), Edited->Inputs.FaceTextureIndex, 0);
	Widget->HandleUVChanged(EColorPicker::LipColor, FVector2f(0.0f, 0.0f), /*bInIsDragging*/ false);
	Character.Settle();
	TestTrue(TEXT("A lip position of 0, 0 is written"), Edited->Inputs.LipColor == MakeFakePickerColor(EColorPicker::LipColor, FFakeStylizedModel::NumSlices - 1, FVector2f(0.0f, 0.0f)));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCharacterTextureSynthesisInputsStatesTest,
	"CharacterCreationTools.TextureSynthesis.InputsWidgetStates",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FCharacterTextureSynthesisInputsStatesTest::RunTest(const FString& Parameters)
{
	using namespace UE::CharacterEditToolsEditor::TextureSynthesisToolTests;

	if (!FSlateApplication::IsInitialized())
	{
		AddInfo(TEXT("Slate is not initialized, so no widget can be built; skipping."));
		return true;
	}

	FScopedTestTransactionBuffer TransactionBuffer;
	if (!TestTrue(TEXT("Isolated transaction buffer available"), TransactionBuffer.IsValid()))
	{
		return false;
	}
	FTestCharacter Character;
	UseStylizedInputs(Character);
	Character.Log->bAutoLoad = false;
	Character.Create(PlainAppearanceName);
	ON_SCOPE_EXIT
	{
		Character.Destroy();
	};
	const TSharedRef<FCharacterTextureSynthesisInputsContext> InputsContext = MakeInputsContext(Character);

	TStrongObjectPtr<UCharacterTextureSynthesisInputsTestObject> Edited(NewObject<UCharacterTextureSynthesisInputsTestObject>());
	FPropertyEditorModule& PropertyEditor = FModuleManager::LoadModuleChecked<FPropertyEditorModule>(TEXT("PropertyEditor"));
	const TSharedPtr<ISinglePropertyView> PropertyView = PropertyEditor.CreateSingleProperty(Edited.Get(),
		GET_MEMBER_NAME_CHECKED(UCharacterTextureSynthesisInputsTestObject, Inputs), FSinglePropertyParams());
	const TSharedRef<SCharacterTextureSynthesisInputs> Widget = SNew(SCharacterTextureSynthesisInputs)
		.InputsHandle(PropertyView ? PropertyView->GetPropertyHandle() : nullptr)
		.Context(InputsContext);
	const TSharedRef<SCharacterTextureSynthesisInputs> TintWidget = SNew(SCharacterTextureSynthesisInputs)
		.InputsHandle(PropertyView ? PropertyView->GetPropertyHandle() : nullptr)
		.Context(InputsContext)
		.Row(ECharacterTextureSynthesisInputsRow::LipTint);
	const TSharedPtr<SCharacterTextureSynthesisTintSlider> TintSlider = TintWidget->GetTintSlider();
	if (!TestTrue(TEXT("The Lip Tint row has a colored slider"), TintSlider.IsValid()))
	{
		return false;
	}
	const FGeometry BarGeometry = FGeometry::MakeRoot(FVector2f(404.0f, 20.0f), FSlateLayoutTransform());
	const FVector2f BarMiddle = BarGeometry.LocalToAbsolute(FVector2f(202.0f, 10.0f));

	TestFalse(TEXT("An appearance without texture synthesis hides the inputs"), InputsContext->IsShown());
	TestFalse(TEXT("A panel without a texture synthesis tool hides the inputs"), FCharacterTextureSynthesisInputsContext({}, InputsPropertyName).IsShown());

	Character.MaterialTool->SetActiveAppearance(SynthesisAppearanceName);
	Character.Settle();
	TestTrue(TEXT("The synthesizing appearance shows the inputs"), InputsContext->IsShown());
	TestFalse(TEXT("A tool whose appearance reads another property hides the inputs"),
		FCharacterTextureSynthesisInputsContext({ Character.TextureSynthesisTool.Get() }, TEXT("OtherInputs")).IsShown());
	TestFalse(TEXT("The pickers are disabled while the session loads"), Widget->IsModelReady());
	TestTrue(TEXT("The loading state says so"), Widget->GetStatusText().BuildSourceString().Contains(TEXT("Loading")));
	const FSlateBrush* LoadingSwatch = Widget->GetSwatchBrush(EColorPicker::SkinTone);
	TestTrue(TEXT("The loading swatch is a placeholder, not an empty box"), LoadingSwatch && LoadingSwatch->GetResourceObject() == nullptr && LoadingSwatch->DrawAs != ESlateBrushDrawType::NoDrawType);
	TestEqual(TEXT("Nothing is asked of a loading session"), Character.Log->NumSliceImages, 0);
	TestTrue(TEXT("A loading session gives the tint slider no colors"), TintSlider->GetSliceColors().IsEmpty());
	TestEqual(TEXT("No picker color is asked of a loading session"), Character.Log->NumPickerColors, 0);
	const FColor LipColorWhileLoading = Edited->Inputs.LipColor;
	TestFalse(TEXT("A press on the loading tint slider is not handled"),
		TintSlider->OnMouseButtonDown(BarGeometry, MakeTintMouseEvent(BarMiddle, BarMiddle, true, EKeys::LeftMouseButton)).IsEventHandled());
		Character.Settle();
	TestFalse(TEXT("A press on the loading tint slider starts no drag"), TintSlider->IsDragging());
	TestTrue(TEXT("A press on the loading tint slider writes nothing"), Edited->Inputs.LipColor == LipColorWhileLoading);

	Character.CompleteLoad();
	TestEqual(TEXT("A ready session gives the tint slider one color per slice"), TintSlider->GetSliceColors().Num(), FFakeStylizedModel::NumSlices);
	TestTrue(TEXT("The pickers are enabled once the session is ready"), Widget->IsModelReady());
	TestTrue(TEXT("The ready state shows no status"), Widget->GetStatusText().IsEmpty());
	TestNotNull(TEXT("The ready swatch shows a slice"), Widget->GetSwatchBrush(EColorPicker::LipColor)->GetResourceObject());

	// Settings edited in place reload the session, which here fails.
	Character.ModelSettings->Options.GetMutable<FCharacterEditTextureSynthesisToolTestOptions>().Detail = 5;
	Character.MaterialTool->ApplyToTargets();
	Character.Settle();
	TestFalse(TEXT("A reloading session disables the pickers"), Widget->IsModelReady());
	AddExpectedMessage(TEXT("the texture synthesis model failed to load"), EAutomationExpectedMessageFlags::Contains, 1);
	AddExpectedMessage(TEXT("session state Loading -> Failed"), EAutomationExpectedMessageFlags::Contains, 1);
	Character.FailLoad();
	const FString LoadError = FString::Printf(TEXT("The texture synthesis model did not load: %s"), FakeLoadError);
	TestEqual(TEXT("The tool keeps the session's error"), Character.TextureSynthesisTool->GetModelError().ToString(), LoadError);
	TestEqual(TEXT("A failed load says why"), Widget->GetStatusText().ToString(), FString::Printf(TEXT("Texture synthesis failed to load: %s"), *LoadError));
	TestTrue(TEXT("A failed session gives the tint slider no colors"), TintSlider->GetSliceColors().IsEmpty());

	Character.MaterialTool->SetActiveAppearance(PlainAppearanceName);
	Character.Settle();
	TestFalse(TEXT("Switching back hides the inputs"), InputsContext->IsShown());
	return true;
}

namespace UE::CharacterEditToolsEditor::TextureSynthesisToolTests
{
	/** Renders InWidget offscreen at InSize into opaque sRGB pixels; a few passes let lists generate their rows. */
	bool RenderWidgetToPixels(const TSharedRef<SWidget>& InWidget, const FIntPoint& InSize, TArray<FColor>& OutPixels)
	{
		const FVector2D DrawSize(InSize);
		FWidgetRenderer Renderer(/*bUseGammaCorrection*/ true);
		TStrongObjectPtr<UTextureRenderTarget2D> Target(FWidgetRenderer::CreateTargetFor(DrawSize, TF_Bilinear, /*bUseGammaCorrection*/ true));
		for (int32 Pass = 0; Pass < 4; ++Pass)
		{
			Renderer.DrawWidget(Target.Get(), InWidget, DrawSize, 1.0f / 30.0f);
		}
		FlushRenderingCommands();

		FTextureRenderTargetResource* Resource = Target->GameThread_GetRenderTargetResource();
		if (!Resource || !Resource->ReadPixels(OutPixels) || OutPixels.Num() != InSize.X * InSize.Y)
		{
			return false;
		}
		for (FColor& Pixel : OutPixels)
		{
			Pixel.A = 255;
		}
		return true;
	}

	/** Renders InWidget offscreen at InSize and saves it as a PNG. */
	bool RenderWidgetToPng(const TSharedRef<SWidget>& InWidget, const FIntPoint& InSize, const FString& InPath)
	{
		TArray<FColor> Pixels;
		return RenderWidgetToPixels(InWidget, InSize, Pixels)
			&& FImageUtils::SaveImageByExtension(*InPath, FImageView(Pixels.GetData(), InSize.X, InSize.Y, EGammaSpace::sRGB));
	}

	/** Draws InWidget a few times so the details view builds and filters its rows for the current state. */
	void SettleWidget(const TSharedRef<SWidget>& InWidget, const FIntPoint& InSize)
	{
		FWidgetRenderer Renderer(/*bUseGammaCorrection*/ true);
		TStrongObjectPtr<UTextureRenderTarget2D> Target(FWidgetRenderer::CreateTargetFor(FVector2D(InSize), TF_Bilinear, /*bUseGammaCorrection*/ true));
		for (int32 Pass = 0; Pass < 4; ++Pass)
		{
			Renderer.DrawWidget(Target.Get(), InWidget, FVector2D(InSize), 1.0f / 30.0f);
		}
		FlushRenderingCommands();
	}
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCharacterTextureSynthesisInputsScreenshotTest,
	"CharacterCreationTools.TextureSynthesis.PanelScreenshots",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter | EAutomationTestFlags::NonNullRHI)

bool FCharacterTextureSynthesisInputsScreenshotTest::RunTest(const FString& Parameters)
{
	using namespace UE::CharacterEditToolsEditor::TextureSynthesisToolTests;

	if (GUsingNullRHI || !FSlateApplication::IsInitialized())
	{
		AddInfo(TEXT("Skipped: the panel screenshots need a rendering RHI"));
		return true;
	}

	FScopedTestTransactionBuffer TransactionBuffer;
	if (!TestTrue(TEXT("Isolated transaction buffer available"), TransactionBuffer.IsValid()))
	{
		return false;
	}
	// The panel starts with the view options' defaults, and the user's options come back afterwards.
	UCharacterMaterialEditViewSettings* ViewSettings = UCharacterMaterialEditViewSettings::Get();
	const bool bUserExpandColorPickers = ViewSettings->bExpandColorPickers;
	const bool bUserShowColorValues = ViewSettings->bShowColorValues;
	ViewSettings->bExpandColorPickers = false;
	ViewSettings->bShowColorValues = false;
	ON_SCOPE_EXIT
	{
		ViewSettings->SetExpandColorPickers(bUserExpandColorPickers);
		ViewSettings->SetShowColorValues(bUserShowColorValues);
	};

	FTestCharacter Character;
	UseStylizedInputs(Character);
	Character.Log->bAutoLoad = false;

	// Two ordinary rows, so the screenshots show the TS row among the panel's other rows, and a non-TS skin tone UV color
	// row, whose picker window the TS pickers' must match.
	const FText NonTSSkinToneLabel = FText::FromString(TEXT("Skin Tone (non-TS)"));
	TStrongObjectPtr<UTexture2D> NonTSSkinToneTexture(NewUVSwatchTexture());
	Character.Create(PlainAppearanceName, FCharacterTextureSynthesisState(), FCharacterEditTextureSynthesisToolTestInputs(),
		[&NonTSSkinToneLabel, &NonTSSkinToneTexture](UCharacterMaterialEditConfig& InSkinConfig)
	{
		UCharacterMaterialEditDirectMappings* DirectMappings = NewObject<UCharacterMaterialEditDirectMappings>(&InSkinConfig);
		for (const TCHAR* Name : { TEXT("Roughness"), TEXT("Specular") })
		{
			InSkinConfig.CustomPropertiesStruct.AddProperty(Name, EPropertyBagPropertyType::Float);
			FCharacterMaterialEditDirectMapping& Entry = DirectMappings->DirectMappings.AddDefaulted_GetRef();
			Entry.PropertyName = Name;
			Entry.MaterialParameter = Name;
		}
		InSkinConfig.Mappings.Add(DirectMappings);

		UCharacterMaterialEditUVMappings* UVMappings = NewObject<UCharacterMaterialEditUVMappings>(&InSkinConfig);
		FCharacterMaterialEditUVMapping& UVEntry = UVMappings->Mappings.AddDefaulted_GetRef();
		UVEntry.PropertyU = TEXT("SkinToneU");
		UVEntry.PropertyV = TEXT("SkinToneV");
		UVEntry.Label = NonTSSkinToneLabel;
		UVEntry.ParameterU = TEXT("SkinToneU");
		UVEntry.ParameterV = TEXT("SkinToneV");
		UVEntry.ColorPickerTexture = NonTSSkinToneTexture.Get();
		for (const FName Name : { UVEntry.PropertyU, UVEntry.PropertyV })
		{
			InSkinConfig.CustomPropertiesStruct.AddProperty(Name, EPropertyBagPropertyType::Float);
		}
		InSkinConfig.Mappings.Add(UVMappings);
	});
	ON_SCOPE_EXIT
	{
		Character.Destroy();
	};

	// The panel edits a property set of an interactive tool whose context store holds the host's tool registry.
	TStrongObjectPtr<UInteractiveToolsContext> ToolsContext(NewObject<UInteractiveToolsContext>());
	ToolsContext->ContextObjectStore = NewObject<UContextObjectStore>(ToolsContext.Get());
	UInteractiveToolManager* ToolManager = NewObject<UInteractiveToolManager>(ToolsContext.Get());
	UInteractiveTool* InteractiveTool = NewObject<UInteractiveTool>(ToolManager);
	UCharacterEditToolRegistry* Registry = NewObject<UCharacterEditToolRegistry>(ToolsContext.Get());
	Registry->Register(Character.TextureSynthesisTool.Get());
	ToolsContext->ContextObjectStore->AddContextObject(Registry);

	UCharacterTextureSynthesisInputsTestPropertySet* PropertySet = NewObject<UCharacterTextureSynthesisInputsTestPropertySet>(InteractiveTool, NAME_None, RF_Transactional);
	PropertySet->MaterialEditConfig = Character.ConfigSet->FindConfig(SkinConfigName);
	PropertySet->State = Character.MaterialTool->GetState(SkinConfigName);
	PropertySet->OnEdited = [&Character, PropertySet](bool bInInteractive)
	{
		Character.MaterialTool->PreviewState(SkinConfigName, PropertySet->State);
		Character.Settle();
		if (!bInInteractive)
		{
			Character.MaterialTool->Commit(SkinConfigName);
			Character.Settle();
		}
	};

	FPropertyEditorModule& PropertyEditor = FModuleManager::LoadModuleChecked<FPropertyEditorModule>(TEXT("PropertyEditor"));
	const FName PropertySetClassName = UCharacterTextureSynthesisInputsTestPropertySet::StaticClass()->GetFName();
	PropertyEditor.RegisterCustomClassLayout(PropertySetClassName, FOnGetDetailCustomizationInstance::CreateStatic(&FCharacterMaterialEditToolCustomization::MakeInstance));
	ON_SCOPE_EXIT
	{
		PropertyEditor.UnregisterCustomClassLayout(PropertySetClassName);
	};

	FDetailsViewArgs DetailsArgs;
	DetailsArgs.bAllowSearch = false;
	DetailsArgs.bHideSelectionTip = true;
	DetailsArgs.bShowOptions = false;
	DetailsArgs.bShowPropertyMatrixButton = false;
	DetailsArgs.NameAreaSettings = FDetailsViewArgs::HideNameArea;
	const TSharedRef<IDetailsView> DetailsView = PropertyEditor.CreateDetailView(DetailsArgs);
	DetailsView->SetObject(PropertySet);

	// The panel, and to its right the picker window while one is open: a window opened offscreen is not shown, so the
	// screenshots draw its content with a title as the editor would place it beside the panel.
	// The view options' captures are taller, so that the expanded pickers leave the non-TS row in view.
	FIntPoint PanelSize(640, 480);
	FIntPoint CaptureSize(1120, 480);
	TSharedPtr<SBox> PopupHost;
	const TSharedRef<SWidget> Panel = SNew(SBorder)
		.BorderImage(FAppStyle::Get().GetBrush("Brushes.Recessed"))
		.Padding(0.0f)
		[
			SNew(SHorizontalBox)
			+ SHorizontalBox::Slot()
			.AutoWidth()
			[
				SNew(SBox)
				.WidthOverride(PanelSize.X)
				.HeightOverride_Lambda([&PanelSize]()
				{
					return FOptionalSize(static_cast<float>(PanelSize.Y));
				})
				[
					SNew(SBorder)
					.BorderImage(FAppStyle::Get().GetBrush("Brushes.Panel"))
					.Padding(4.0f)
					[
						DetailsView
					]
				]
			]
			+ SHorizontalBox::Slot()
			.AutoWidth()
			.Padding(12.0f, 40.0f, 0.0f, 0.0f)
			[
				SAssignNew(PopupHost, SBox)
				.VAlign(VAlign_Top)
			]
		];
	const auto MakePopupFrame = [](const TSharedRef<SWindow>& InWindow) -> TSharedRef<SWidget>
	{
		return SNew(SBorder)
			.BorderImage(FAppStyle::Get().GetBrush("Brushes.Title"))
			.Padding(1.0f)
			[
				SNew(SVerticalBox)
				+ SVerticalBox::Slot()
				.AutoHeight()
				.Padding(8.0f, 4.0f)
				[
					SNew(STextBlock)
					.Text(InWindow->GetTitle())
				]
				+ SVerticalBox::Slot()
				.AutoHeight()
				[
					InWindow->GetContent()
				]
			];
	};
	const auto ShowPopup = [&PopupHost, &MakePopupFrame](const TSharedPtr<SWindow>& InWindow)
	{
		PopupHost->SetContent(InWindow ? MakePopupFrame(InWindow.ToSharedRef()) : SNullWidget::NullWidget);
	};

	FString Directory;
	if (!FParse::Value(FCommandLine::Get(), TEXT("TSBaselineDir="), Directory))
	{
		Directory = FPaths::Combine(FPaths::AutomationDir(), TEXT("TextureSynthesisScreenshots"));
	}
	const auto Capture = [this, &Panel, &CaptureSize, &Directory](const TCHAR* InName)
	{
		SettleWidget(Panel, CaptureSize);
		const FString Path = FPaths::Combine(Directory, FString(InName) + TEXT(".png"));
		TArray<FColor> Pixels;
		if (!TestTrue(FString::Printf(TEXT("Screenshot %s renders"), InName), RenderWidgetToPixels(Panel, CaptureSize, Pixels)))
		{
			return;
		}
		// The panel's rows, text and swatches give many colors; a blank or failed draw gives a few.
		TSet<FColor> Colors;
		for (const FColor& Pixel : Pixels)
		{
			Colors.Add(Pixel);
		}
		TestTrue(FString::Printf(TEXT("Screenshot %s shows the panel (%d colors)"), InName, Colors.Num()), Colors.Num() >= 32);
		TestTrue(FString::Printf(TEXT("Screenshot %s saved"), InName),
			FImageUtils::SaveImageByExtension(*Path, FImageView(Pixels.GetData(), CaptureSize.X, CaptureSize.Y, EGammaSpace::sRGB)));
		AddInfo(FString::Printf(TEXT("Screenshot: %s"), *Path));
	};

	// The rows of the TS inputs the panel shows now, by kind.
	const FName InputsWidgetType(TEXT("SCharacterTextureSynthesisInputs"));
	const auto FindRows = [&Panel, &InputsWidgetType]()
	{
		TArray<TSharedPtr<SWidget>> Found;
		FindWidgetsOfType(Panel, InputsWidgetType, Found);
		TMap<ECharacterTextureSynthesisInputsRow, TSharedPtr<SCharacterTextureSynthesisInputs>> Rows;
		for (const TSharedPtr<SWidget>& Widget : Found)
		{
			const TSharedPtr<SCharacterTextureSynthesisInputs> Row = StaticCastSharedPtr<SCharacterTextureSynthesisInputs>(Widget);
			Rows.Add(Row->GetRow(), Row);
		}
		return Rows;
	};

	Capture(TEXT("ts-panel-1-no-ts-appearance"));
	TestTrue(TEXT("Without a TS appearance the panel has no TS rows"), FindRows().IsEmpty());

	Character.MaterialTool->SetActiveAppearance(SynthesisAppearanceName);
	Character.Settle();
	Capture(TEXT("ts-panel-2-provider-loading"));
	TMap<ECharacterTextureSynthesisInputsRow, TSharedPtr<SCharacterTextureSynthesisInputs>> Rows = FindRows();
	const ECharacterTextureSynthesisInputsRow ValueRows[] =
	{
		ECharacterTextureSynthesisInputsRow::SkinTone, ECharacterTextureSynthesisInputsRow::SkinTint, ECharacterTextureSynthesisInputsRow::LipColor,
		ECharacterTextureSynthesisInputsRow::LipTint, ECharacterTextureSynthesisInputsRow::FaceTextureIndex
	};
	for (const ECharacterTextureSynthesisInputsRow RowKind : ValueRows)
	{
		if (!TestTrue(FString::Printf(TEXT("A TS appearance shows the %s row"), *SCharacterTextureSynthesisInputs::GetRowLabel(RowKind).ToString()), Rows.Contains(RowKind)))
		{
			return false;
		}
	}
	const TSharedPtr<SCharacterTextureSynthesisInputs> SkinRow = Rows[ECharacterTextureSynthesisInputsRow::SkinTone];
	const TSharedPtr<SCharacterTextureSynthesisInputs> LipRow = Rows[ECharacterTextureSynthesisInputsRow::LipColor];
	const TSharedPtr<SCharacterTextureSynthesisInputs> SkinTintRow = Rows[ECharacterTextureSynthesisInputsRow::SkinTint];
	const TSharedPtr<SCharacterTextureSynthesisInputs> LipTintRow = Rows[ECharacterTextureSynthesisInputsRow::LipTint];
	TestFalse(TEXT("The rows are disabled while the session loads"), SkinRow->IsModelReady());
	TestTrue(TEXT("The tint rows are sliders"), SkinTintRow->GetTintSlider().IsValid() && LipTintRow->GetTintSlider().IsValid());
	TestFalse(TEXT("The tint sliders are disabled while the session loads"), SkinTintRow->GetTintSlider()->IsEnabled() || LipTintRow->GetTintSlider()->IsEnabled());
	TestTrue(TEXT("The loading panel says why"), HasVisibleText(Panel, TEXT("Loading texture synthesis...")));
	TestEqual(TEXT("Nothing is asked of a loading session"), Character.Log->NumSliceImages, 0);
	TestTrue(TEXT("Each picker is a color block, not an inline picker"), SkinRow->GetColorPicker().IsValid() && LipRow->GetColorPicker().IsValid()
		&& !FindWidgetOfType(SkinRow.ToSharedRef(), TEXT("SCharacterUVColorSwatch")).IsValid());

	Character.CompleteLoad();
	const int32 Commits = Character.TextureSynthesisCommits;
	SkinTintRow->HandleSliceChanged(EColorPicker::SkinTone, 72, /*bInIsInteractive*/ false);
	SkinRow->HandleUVChanged(EColorPicker::SkinTone, FVector2f(0.62f, 0.58f), /*bInIsDragging*/ false);
	LipTintRow->HandleSliceChanged(EColorPicker::LipColor, 35, /*bInIsInteractive*/ false);
	LipRow->HandleUVChanged(EColorPicker::LipColor, FVector2f(0.35f, 0.4f), /*bInIsDragging*/ false);
	Rows[ECharacterTextureSynthesisInputsRow::FaceTextureIndex]->HandleFaceTextureIndexChanged(94, /*bInIsInteractive*/ false);
	TestTrue(TEXT("Edits in the panel commit through the material edit tool"), Character.TextureSynthesisCommits > Commits);
	Capture(TEXT("ts-panel-3-ready-collapsed-rows"));
	// The tint and face texture entries report the values they show once the model is ready; that is no edit.
	TestFalse(TEXT("Drawing the ready panel leaves no transaction open"), GEditor->IsTransactionActive());
	TestFalse(TEXT("A ready panel hides the status row"), HasVisibleText(Panel, TEXT("Texture Synthesis")));
	// The enabled state is an attribute Slate updates when it draws the widget, as the capture just did.
	TestTrue(TEXT("The tint sliders are enabled once the session is ready"), SkinTintRow->GetTintSlider()->IsEnabled() && LipTintRow->GetTintSlider()->IsEnabled());

	// Each tint slider draws the session's color of every slice at its picker's current position.
	for (const TSharedPtr<SCharacterTextureSynthesisInputs>& TintRow : { SkinTintRow, LipTintRow })
	{
		const EColorPicker Picker = TintRow == SkinTintRow ? EColorPicker::SkinTone : EColorPicker::LipColor;
		FStylizedTextureSynthesisInputs Values;
		TintRow->GetValues(Values);
		TArray<FLinearColor> Expected;
		for (int32 Slice = 0; Slice < FFakeStylizedModel::NumSlices; ++Slice)
		{
			const FColor Color = Picker == EColorPicker::SkinTone ? Values.SkinColor : Values.LipColor;
			const TOptional<FCharacterTextureSynthesisPickerPositions::FPosition> Position = TintRow->GetPickerPosition(Picker);
			const FVector2f UV = Position.IsSet() ? Position->UV : FFakeStylizedModel::GetPickerUV(Picker, Color);
			Expected.Add(FFakeStylizedModel::GetShownColor(Picker, Slice, UV));
		}
		TestTrue(FString::Printf(TEXT("The %s slider's colors are the session's per slice"), *SCharacterTextureSynthesisInputs::GetRowLabel(TintRow->GetRow()).ToString()),
			TintRow->GetTintSlider()->GetSliceColors() == Expected);
	}

	// The bar as drawn: a bar of the skin tint colors without a handle, four pixels per slice, shows each slice's color at
	// the slice's center as the panel's color blocks (the Skin Tone row's SColorBlock) draw that color.
	{
		constexpr int32 NumSlices = FFakeStylizedModel::NumSlices;
		const FIntPoint BarSize(4 * NumSlices, 20);
		const TSharedRef<SWidget> Bar = SNew(SCharacterTextureSynthesisTintSlider)
			.SliceColors_Lambda([&SkinTintRow]() -> TConstArrayView<FLinearColor>
			{
				return SkinTintRow->GetTintColors(EColorPicker::SkinTone);
			});
		TArray<FColor> Pixels;
		if (TestTrue(TEXT("The tint bar renders"), RenderWidgetToPixels(Bar, BarSize, Pixels)))
		{
			FImageUtils::SaveImageByExtension(*FPaths::Combine(Directory, TEXT("ts-tint-bar-skin.png")), FImageView(Pixels.GetData(), BarSize.X, BarSize.Y, EGammaSpace::sRGB));
			const TArray<FLinearColor> Colors = SkinTintRow->GetTintColors(EColorPicker::SkinTone);
			int32 Compared = 0;
			int32 Mismatches = 0;
			for (const int32 Slice : { 2, 25, 50, 72, 98 })
			{
				const FIntPoint BlockSize(8, 8);
				TArray<FColor> BlockPixels;
				const TSharedRef<SWidget> Block = SNew(SColorBlock)
					.Color(Colors[Slice])
					.UseSRGB(true)
					.AlphaDisplayMode(EColorBlockAlphaDisplayMode::Ignore);
				if (!TestTrue(TEXT("A color block renders"), RenderWidgetToPixels(Block, BlockSize, BlockPixels)))
				{
					break;
				}
				++Compared;
				const FColor Drawn = Pixels[(BarSize.Y / 2) * BarSize.X + 4 * Slice + 2];
				const FColor Wanted = BlockPixels[(BlockSize.Y / 2) * BlockSize.X + BlockSize.X / 2];
				if (FMath::Abs(Drawn.R - Wanted.R) > 3 || FMath::Abs(Drawn.G - Wanted.G) > 3 || FMath::Abs(Drawn.B - Wanted.B) > 3)
				{
					++Mismatches;
					AddError(FString::Printf(TEXT("The tint bar draws slice %d as %s, a color block of its color as %s"), Slice, *Drawn.ToString(), *Wanted.ToString()));
				}
			}
			TestTrue(TEXT("The tint bar draws each slice's color as a color block does"), Compared == 5 && Mismatches == 0);
		}
	}

	// The rows in the panel's order: each tint followed by its picker, then the face texture index.
	{
		TArray<TSharedPtr<SWidget>> Found;
		FindWidgetsOfType(Panel, InputsWidgetType, Found);
		TArray<FString> Order;
		for (const TSharedPtr<SWidget>& Widget : Found)
		{
			Order.Add(SCharacterTextureSynthesisInputs::GetRowLabel(StaticCastSharedPtr<SCharacterTextureSynthesisInputs>(Widget)->GetRow()).ToString());
		}
		TestEqual(TEXT("The TS rows are in order"), FString::Join(Order, TEXT(", ")), FString(TEXT("Skin Tint, Skin Tone, Lip Tint, Lip Color, Face Texture Index")));
	}

	// A click on a color block opens its picker: the swatch of the current slice with the U and V sliders, as the non-TS
	// UV color rows' window; the tint is a row of its own.
	const auto CheckPopupLabels = [this](const TSharedRef<SWindow>& InWindow)
	{
		// The visible texts are the labels and the sliders' values.
		TArray<FString> Texts;
		FindVisibleTexts(InWindow->GetContent(), Texts);
		const FString Joined = FString::Join(Texts, TEXT(", "));
		TestTrue(FString::Printf(TEXT("The window's sliders are U and V (%s)"), *Joined), Texts.Contains(TEXT("U")) && Texts.Contains(TEXT("V")));
		TestFalse(FString::Printf(TEXT("The window has no X, Y or Tint slider (%s)"), *Joined), Texts.Contains(TEXT("X")) || Texts.Contains(TEXT("Y")) || Texts.Contains(TEXT("Tint")));
	};
	const auto OpenPopup = [this, &ShowPopup, &CheckPopupLabels](const TSharedPtr<SCharacterTextureSynthesisInputs>& InRow) -> TSharedPtr<SWindow>
	{
		const TSharedPtr<SCharacterUVColorPicker> Picker = InRow->GetColorPicker();
		Picker->OpenPickerWindow();
		const TSharedPtr<SWindow> Window = Picker->GetPickerWindow();
		if (TestTrue(TEXT("The picker window opens"), Window.IsValid()))
		{
			TestEqual(TEXT("The window is titled as the row"), Window->GetTitle().ToString(), SCharacterTextureSynthesisInputs::GetRowLabel(InRow->GetRow()).ToString());
			TestTrue(TEXT("The window holds the swatch"), FindWidgetOfType(Window->GetContent(), TEXT("SCharacterUVColorSwatch")).IsValid());
			CheckPopupLabels(Window.ToSharedRef());
		}
		ShowPopup(Window);
		return Window;
	};
	const TSharedPtr<SWindow> SkinWindow = OpenPopup(SkinRow);
	Capture(TEXT("ts-panel-4-skin-tone-popup"));
	const TSharedPtr<SWindow> LipWindow = OpenPopup(LipRow);
	Capture(TEXT("ts-panel-5-lip-color-popup"));
	TestTrue(TEXT("Each picker opens its own window"), LipWindow.IsValid() && LipWindow != SkinWindow);

	// A drag in the open skin tone picker previews (the swatch and the color block follow), the release commits once.
	ShowPopup(SkinWindow);
	const int32 Requests = Character.Log->NumRequests;
	const int32 CommitsBeforeDrag = Character.TextureSynthesisCommits;
	SkinRow->HandleUVChanged(EColorPicker::SkinTone, FVector2f(0.2f, 0.25f), /*bInIsDragging*/ true);
	TestTrue(TEXT("Dragging in the panel previews"), Character.Log->NumRequests > Requests);
	TestEqual(TEXT("Dragging in the panel commits nothing"), Character.TextureSynthesisCommits, CommitsBeforeDrag);
	Capture(TEXT("ts-panel-6-skin-tone-dragging"));
	SkinRow->HandleUVChanged(EColorPicker::SkinTone, FVector2f(0.2f, 0.25f), /*bInIsDragging*/ false);
	TestEqual(TEXT("The release commits once"), Character.TextureSynthesisCommits, CommitsBeforeDrag + 1);

	// Sliding the Skin Tint row previews: the color block and the open picker's swatch follow; the release commits once.
	const FLinearColor ColorBeforeTint = SkinRow->GetPickerColor(EColorPicker::SkinTone);
	const UObject* SwatchBeforeTint = SkinRow->GetSwatchBrush(EColorPicker::SkinTone)->GetResourceObject();
	const int32 RequestsBeforeTint = Character.Log->NumRequests;
	const int32 CommitsBeforeTint = Character.TextureSynthesisCommits;
	// The drag on the bar as drawn in the panel: a press on the handle, a move to slice 20, held for the capture.
	const TSharedPtr<SCharacterTextureSynthesisTintSlider> SkinTintSlider = SkinTintRow->GetTintSlider();
	const FGeometry SkinTintGeometry = SkinTintSlider->GetTickSpaceGeometry();
	const int32 NumSkinSlices = SkinTintSlider->GetSliceColors().Num();
	TestTrue(FString::Printf(TEXT("The skin tint slider is laid out in the panel, at least a pixel per slice (%s, %d slices)"), *SkinTintGeometry.GetLocalSize().ToString(), NumSkinSlices),
		SkinTintGeometry.GetLocalSize().X >= NumSkinSlices && NumSkinSlices == FFakeStylizedModel::NumSlices);
	const TOptional<FCharacterTextureSynthesisPickerPositions::FPosition> PositionBeforeTint = SkinRow->GetPickerPosition(EColorPicker::SkinTone);
	const FVector2f TintPress = GetTintSliceCenter(SkinTintGeometry, PositionBeforeTint->Slice, NumSkinSlices);
	const FVector2f TintTarget = GetTintSliceCenter(SkinTintGeometry, 20, NumSkinSlices);
	SkinTintSlider->OnMouseButtonDown(SkinTintGeometry, MakeTintMouseEvent(TintPress, TintPress, true, EKeys::LeftMouseButton));
	Character.Settle();
	TestEqual(TEXT("A press on the handle keeps the slice"), Character.Log->NumRequests, RequestsBeforeTint);
	SkinTintSlider->OnMouseMove(SkinTintGeometry, MakeTintMouseEvent(FMath::Lerp(TintPress, TintTarget, 0.5f), TintPress, true, EKeys::Invalid));
	Character.Settle();
	SkinTintSlider->OnMouseMove(SkinTintGeometry, MakeTintMouseEvent(TintTarget, FMath::Lerp(TintPress, TintTarget, 0.5f), true, EKeys::Invalid));
	Character.Settle();

	TestEqual(TEXT("Dragging the bar to slice 20 moves the tint there"), SkinRow->GetPickerPosition(EColorPicker::SkinTone)->Slice, 20);
	TestTrue(TEXT("Sliding the tint previews"), Character.Log->NumRequests > RequestsBeforeTint);
	TestEqual(TEXT("Sliding the tint commits nothing"), Character.TextureSynthesisCommits, CommitsBeforeTint);
	TestFalse(TEXT("The Skin Tone color block follows the tint"), SkinRow->GetPickerColor(EColorPicker::SkinTone).Equals(ColorBeforeTint));
	TestTrue(TEXT("The open picker's swatch follows the tint"), SkinRow->GetSwatchBrush(EColorPicker::SkinTone)->GetResourceObject() != SwatchBeforeTint);
	Capture(TEXT("ts-panel-7-skin-tint-dragging"));
	TestTrue(TEXT("The bar is still being dragged in the capture"), SkinTintSlider->IsDragging());
	SkinTintSlider->OnMouseButtonUp(SkinTintGeometry, MakeTintMouseEvent(TintTarget, TintTarget, false, EKeys::LeftMouseButton));
	Character.Settle();
	TestEqual(TEXT("Releasing the tint commits once"), Character.TextureSynthesisCommits, CommitsBeforeTint + 1);

	// The non-TS skin tone UV color row's window, at the same scale, and both windows side by side: the same swatch size
	// and layout.
	TSharedPtr<SCharacterUVColorPicker> NonTSPicker;
	{
		TArray<TSharedPtr<SWidget>> Pickers;
		FindWidgetsOfType(Panel, TEXT("SCharacterUVColorPicker"), Pickers);
		for (const TSharedPtr<SWidget>& Widget : Pickers)
		{
			if (Widget != SkinRow->GetColorPicker() && Widget != LipRow->GetColorPicker())
			{
				NonTSPicker = StaticCastSharedPtr<SCharacterUVColorPicker>(Widget);
			}
		}
	}
	if (!TestTrue(TEXT("The panel shows the non-TS skin tone UV color row"), NonTSPicker.IsValid()))
	{
		ShowPopup(nullptr);
		return false;
	}
	NonTSPicker->OpenPickerWindow();
	const TSharedPtr<SWindow> NonTSWindow = NonTSPicker->GetPickerWindow();
	if (!TestTrue(TEXT("The non-TS picker window opens"), NonTSWindow.IsValid()))
	{
		ShowPopup(nullptr);
		return false;
	}
	TestEqual(TEXT("The non-TS window is titled as its row"), NonTSWindow->GetTitle().ToString(), NonTSSkinToneLabel.ToString());
	ShowPopup(NonTSWindow);
	Capture(TEXT("ts-panel-8-non-ts-skin-tone-popup"));

	const FIntPoint CompareSize(960, 320);
	const TSharedRef<SWidget> Compare = SNew(SBorder)
		.BorderImage(FAppStyle::Get().GetBrush("Brushes.Recessed"))
		.Padding(12.0f)
		[
			SNew(SHorizontalBox)
			+ SHorizontalBox::Slot()
			.AutoWidth()
			.VAlign(VAlign_Top)
			[
				MakePopupFrame(SkinWindow.ToSharedRef())
			]
			+ SHorizontalBox::Slot()
			.AutoWidth()
			.VAlign(VAlign_Top)
			.Padding(12.0f, 0.0f, 0.0f, 0.0f)
			[
				MakePopupFrame(NonTSWindow.ToSharedRef())
			]
		];
	ShowPopup(nullptr);
	SettleWidget(Compare, CompareSize);
	const FString ComparePath = FPaths::Combine(Directory, TEXT("ts-panel-9-skin-tone-popups-compared.png"));
	TestTrue(TEXT("Screenshot ts-panel-9-skin-tone-popups-compared saved"), RenderWidgetToPng(Compare, CompareSize, ComparePath));
	AddInfo(FString::Printf(TEXT("Screenshot: %s"), *ComparePath));

	const TSharedPtr<SWidget> TSSwatch = FindWidgetOfType(SkinWindow->GetContent(), TEXT("SCharacterUVColorSwatch"));
	const TSharedPtr<SWidget> NonTSSwatch = FindWidgetOfType(NonTSWindow->GetContent(), TEXT("SCharacterUVColorSwatch"));
	if (TestTrue(TEXT("Both windows hold a swatch"), TSSwatch.IsValid() && NonTSSwatch.IsValid()))
	{
		const FVector2f TSSize = TSSwatch->GetTickSpaceGeometry().GetLocalSize();
		const FVector2f NonTSSize = NonTSSwatch->GetTickSpaceGeometry().GetLocalSize();
		AddInfo(FString::Printf(TEXT("Swatch sizes: TS %s, non-TS %s; window content: TS %s, non-TS %s"), *TSSize.ToString(), *NonTSSize.ToString(),
			*SkinWindow->GetContent()->GetDesiredSize().ToString(), *NonTSWindow->GetContent()->GetDesiredSize().ToString()));
		TestTrue(TEXT("The TS swatch is as large as the non-TS one"), TSSize.Equals(NonTSSize) && TSSize.X > TSSize.Y);
		TestTrue(TEXT("The TS window is as large as the non-TS one"), SkinWindow->GetContent()->GetDesiredSize().Equals(NonTSWindow->GetContent()->GetDesiredSize()));

		// The square slice image is stretched over the swatch, and a pick still spans 0 to 1 with V up: the top left
		// corner is U 0, V 1, the bottom right U 1, V 0.
		const FGeometry SwatchGeometry = TSSwatch->GetTickSpaceGeometry();
		const auto PressAt = [&SwatchGeometry, &TSSwatch](const FVector2f& InLocalPosition)
		{
			const FVector2f ScreenPosition = SwatchGeometry.LocalToAbsolute(InLocalPosition);
			TSet<FKey> PressedButtons;
			PressedButtons.Add(EKeys::LeftMouseButton);
			const FPointerEvent Press(/*InPointerIndex*/ 0u, ScreenPosition, ScreenPosition, PressedButtons, EKeys::LeftMouseButton,
				/*InWheelDelta*/ 0.0f, FModifierKeysState());
			TSSwatch->OnMouseButtonDown(SwatchGeometry, Press);
		};
		const auto SkinUV = [&SkinRow]()
		{
			FStylizedTextureSynthesisInputs Values;
			SkinRow->GetValues(Values);
			const TOptional<FCharacterTextureSynthesisPickerPositions::FPosition> Position = SkinRow->GetPickerPosition(EColorPicker::SkinTone);
			return Position.IsSet() ? Position->UV : FFakeStylizedModel::GetPickerUV(EColorPicker::SkinTone, Values.SkinColor);
		};
		const FVector2f SkinUVBeforePress = SkinUV();
		PressAt(FVector2f::ZeroVector);
		TestTrue(FString::Printf(TEXT("The top left corner of the swatch picks U 0, V 1 (%s)"), *SkinUV().ToString()), SkinUV().Equals(FVector2f(0.0f, 1.0f), 1.0e-3f));
		PressAt(SwatchGeometry.GetLocalSize());
		TestTrue(FString::Printf(TEXT("The bottom right corner of the swatch picks U 1, V 0 (%s)"), *SkinUV().ToString()), SkinUV().Equals(FVector2f(1.0f, 0.0f), 1.0e-3f));
		PressAt(SwatchGeometry.GetLocalSize() * FVector2f(0.25f, 0.25f));
		TestTrue(FString::Printf(TEXT("A quarter in from the top left picks U 0.25, V 0.75 (%s)"), *SkinUV().ToString()), SkinUV().Equals(FVector2f(0.25f, 0.75f), 1.0e-3f));
		SkinRow->HandleUVChanged(EColorPicker::SkinTone, SkinUVBeforePress, /*bInIsDragging*/ false);
	}

	// The cog menu's view options apply to every UV color picker of the panel, TS and non-TS, without rebuilding the rows.
	const FVector2f PopupSwatchSize = TSSwatch.IsValid() ? TSSwatch->GetTickSpaceGeometry().GetLocalSize() : FVector2f::ZeroVector;
	const auto FindPickers = [&Panel]()
	{
		TArray<TSharedPtr<SWidget>> Found;
		FindWidgetsOfType(Panel, TEXT("SCharacterUVColorPicker"), Found);
		TArray<TSharedPtr<SCharacterUVColorPicker>> Pickers;
		for (const TSharedPtr<SWidget>& Widget : Found)
		{
			Pickers.Add(StaticCastSharedPtr<SCharacterUVColorPicker>(Widget));
		}
		return Pickers;
	};
	const auto SetViewOptions = [&ViewSettings, &Panel, &CaptureSize](bool bInExpand, bool bInShowValues)
	{
		ViewSettings->SetExpandColorPickers(bInExpand);
		ViewSettings->SetShowColorValues(bInShowValues);
		SettleWidget(Panel, CaptureSize);
	};
	const auto TestPickersFollow = [this, &FindPickers, &SkinRow, &LipRow, &NonTSPicker](const TCHAR* InWhat, bool bInExpand, bool bInShowValues)
	{
		const TArray<TSharedPtr<SCharacterUVColorPicker>> Pickers = FindPickers();
		TestTrue(FString::Printf(TEXT("%s: the panel keeps its three pickers (%d)"), InWhat, Pickers.Num()), Pickers.Num() == 3
			&& Pickers.Contains(SkinRow->GetColorPicker()) && Pickers.Contains(LipRow->GetColorPicker()) && Pickers.Contains(NonTSPicker));
		for (const TSharedPtr<SCharacterUVColorPicker>& Picker : Pickers)
		{
			TestEqual(FString::Printf(TEXT("%s: every picker is %s"), InWhat, bInExpand ? TEXT("expanded") : TEXT("collapsed")), Picker->GetDisplay(),
				bInExpand ? ECharacterUVColorPickerDisplay::Expanded : ECharacterUVColorPickerDisplay::Collapsed);
			TestEqual(FString::Printf(TEXT("%s: every picker %s its swatch in place"), InWhat, bInExpand ? TEXT("shows") : TEXT("hides")),
				FindWidgetOfType(Picker.ToSharedRef(), TEXT("SCharacterUVColorSwatch")).IsValid(), bInExpand);
			TestEqual(FString::Printf(TEXT("%s: every picker %s its value"), InWhat, bInShowValues ? TEXT("shows") : TEXT("hides")), Picker->IsValueShown(), bInShowValues);
		}
	};

	PanelSize.Y = 900;
	CaptureSize.Y = 900;
	SetViewOptions(/*bInExpand*/ true, /*bInShowValues*/ false);
	TestPickersFollow(TEXT("Expanded"), true, false);
	Capture(TEXT("ts-panel-10-expanded"));
	const TSharedPtr<SCharacterUVColorSwatch> InlineSkinSwatch = SkinRow->GetColorPicker()->GetInlineSwatch();
	const TSharedPtr<SCharacterUVColorSwatch> InlineNonTSSwatch = NonTSPicker->GetInlineSwatch();
	if (!TestTrue(TEXT("Expanded, the Skin Tone and non-TS pickers have their swatches in place"), InlineSkinSwatch.IsValid() && InlineNonTSSwatch.IsValid()))
	{
		return false;
	}
	{
		const FGeometry InlineGeometry = InlineSkinSwatch->GetTickSpaceGeometry();
		AddInfo(FString::Printf(TEXT("Inline swatch: %s at scale %.3f; window swatch %s"), *InlineGeometry.GetLocalSize().ToString(), InlineGeometry.Scale, *PopupSwatchSize.ToString()));
		TestTrue(TEXT("The swatch in place is the window's swatch, scaled to the column at its aspect"), InlineGeometry.GetLocalSize().Equals(PopupSwatchSize, 0.5f)
			&& InlineGeometry.Scale > 0.0f && InlineGeometry.Scale <= 1.0f);
		TestTrue(TEXT("The non-TS swatch in place has the same size"), InlineNonTSSwatch->GetTickSpaceGeometry().GetLocalSize().Equals(PopupSwatchSize, 0.5f));
	}

	// A tint change shows in the swatch in place at the next draw.
	{
		const FSlateRect SwatchRect = InlineSkinSwatch->GetTickSpaceGeometry().GetLayoutBoundingRect();
		TArray<FColor> PixelsBefore;
		TArray<FColor> PixelsAfter;
		const UObject* SwatchBefore = SkinRow->GetSwatchBrush(EColorPicker::SkinTone)->GetResourceObject();
		const bool bRenderedBefore = RenderWidgetToPixels(Panel, CaptureSize, PixelsBefore);
		SkinTintRow->HandleSliceChanged(EColorPicker::SkinTone, 85, /*bInIsInteractive*/ false);
		const bool bRenderedAfter = RenderWidgetToPixels(Panel, CaptureSize, PixelsAfter);
		TestTrue(TEXT("The tint change picks another slice image"), SkinRow->GetSwatchBrush(EColorPicker::SkinTone)->GetResourceObject() != SwatchBefore);
		int32 Changed = 0;
		int32 Compared = 0;
		if (TestTrue(TEXT("The panel renders around the tint change"), bRenderedBefore && bRenderedAfter))
		{
			for (int32 Y = FMath::Max(0, FMath::CeilToInt32(SwatchRect.Top) + 2); Y < FMath::Min(CaptureSize.Y, FMath::FloorToInt32(SwatchRect.Bottom) - 2); ++Y)
			{
				for (int32 X = FMath::Max(0, FMath::CeilToInt32(SwatchRect.Left) + 2); X < FMath::Min(CaptureSize.X, FMath::FloorToInt32(SwatchRect.Right) - 2); ++X)
				{
					++Compared;
					Changed += PixelsBefore[Y * CaptureSize.X + X] != PixelsAfter[Y * CaptureSize.X + X] ? 1 : 0;
				}
			}
		}
		TestTrue(FString::Printf(TEXT("The swatch in place shows the new tint at the next draw (%d of %d pixels changed)"), Changed, Compared), Compared > 0 && Changed > Compared / 4);
		Capture(TEXT("ts-panel-11-expanded-tint-changed"));
	}

	// A drag on the swatch in place edits as one in the window: the press previews in an open transaction, the release
	// (here a release the swatch learns of on leaving, as when input is taken mid-drag) commits once, in one undo step.
	{
		const FGeometry Geometry = InlineSkinSwatch->GetTickSpaceGeometry();
		const FVector2f Position = Geometry.LocalToAbsolute(Geometry.GetLocalSize() * FVector2f(0.3f, 0.6f));
		const int32 InlineRequestsBeforeDrag = Character.Log->NumRequests;
		const int32 InlineCommitsBeforeDrag = Character.TextureSynthesisCommits;
		const int32 InlineUndoStepsBeforeDrag = GEditor->Trans->GetQueueLength();
		InlineSkinSwatch->OnMouseButtonDown(Geometry, MakeTintMouseEvent(Position, Position, true, EKeys::LeftMouseButton));
		Character.Settle();
		TestTrue(TEXT("A press on the swatch in place previews"), Character.Log->NumRequests > InlineRequestsBeforeDrag);
		TestEqual(TEXT("A press on the swatch in place commits nothing"), Character.TextureSynthesisCommits, InlineCommitsBeforeDrag);
		TestTrue(TEXT("A drag on the swatch in place keeps its transaction open"), GEditor->IsTransactionActive());
		const TOptional<FCharacterTextureSynthesisPickerPositions::FPosition> Dragged = SkinRow->GetPickerPosition(EColorPicker::SkinTone);
		TestTrue(FString::Printf(TEXT("The press picks the position under it (%s)"), Dragged.IsSet() ? *Dragged->UV.ToString() : TEXT("none")),
			Dragged.IsSet() && Dragged->UV.Equals(FVector2f(0.3f, 0.4f), 1.0e-3f));
		InlineSkinSwatch->OnMouseLeave(MakeTintMouseEvent(Position, Position, false, EKeys::Invalid));
		Character.Settle();
		TestEqual(TEXT("The release commits once"), Character.TextureSynthesisCommits, InlineCommitsBeforeDrag + 1);
		TestFalse(TEXT("The release closes the drag's transaction"), GEditor->IsTransactionActive());
		TestEqual(TEXT("The drag on the swatch in place is one undo step"), GEditor->Trans->GetQueueLength(), InlineUndoStepsBeforeDrag + 1);

		const FGeometry NonTSGeometry = InlineNonTSSwatch->GetTickSpaceGeometry();
		const FVector2f NonTSPosition = NonTSGeometry.LocalToAbsolute(NonTSGeometry.GetLocalSize() * FVector2f(0.8f, 0.2f));
		const FColor NonTSColorBefore = NonTSPicker->GetColorValue();
		const int32 UndoStepsBeforeNonTSDrag = GEditor->Trans->GetQueueLength();
		InlineNonTSSwatch->OnMouseButtonDown(NonTSGeometry, MakeTintMouseEvent(NonTSPosition, NonTSPosition, true, EKeys::LeftMouseButton));
		InlineNonTSSwatch->OnMouseLeave(MakeTintMouseEvent(NonTSPosition, NonTSPosition, false, EKeys::Invalid));
		Character.Settle();
		TestTrue(TEXT("A drag on the non-TS swatch in place picks its color"), NonTSPicker->GetColorValue() != NonTSColorBefore);
		TestEqual(TEXT("A drag on the non-TS swatch in place is one undo step"), GEditor->Trans->GetQueueLength(), UndoStepsBeforeNonTSDrag + 1);
	}

	// Shown values: the stored colors in hex sRGB and R, G, B, in text boxes that copy, and paste through the model.
	SetViewOptions(/*bInExpand*/ true, /*bInShowValues*/ true);
	TestPickersFollow(TEXT("Expanded with values"), true, true);
	const auto GetValueTexts = [](const TSharedPtr<SCharacterUVColorPicker>& InPicker)
	{
		TArray<TSharedPtr<SWidget>> Boxes;
		FindWidgetsOfType(InPicker.ToSharedRef(), TEXT("SEditableTextBox"), Boxes);
		TArray<FString> Texts;
		for (const TSharedPtr<SWidget>& Box : Boxes)
		{
			Texts.Add(StaticCastSharedPtr<SEditableTextBox>(Box)->GetText().ToString());
		}
		return Texts;
	};
	{
		FStylizedTextureSynthesisInputs Values;
		SkinRow->GetValues(Values);
		const TArray<FString> SkinTexts = GetValueTexts(SkinRow->GetColorPicker());
		TestTrue(FString::Printf(TEXT("The Skin Tone row shows the stored skin color (%s; stored %s)"), *FString::Join(SkinTexts, TEXT(" | ")), *Values.SkinColor.ToString()),
			SkinTexts.Contains(SCharacterUVColorPicker::FormatHex(Values.SkinColor)) && SkinTexts.Contains(SCharacterUVColorPicker::FormatRGB(Values.SkinColor)));
		const TArray<FString> LipTexts = GetValueTexts(LipRow->GetColorPicker());
		TestTrue(FString::Printf(TEXT("The Lip Color row shows the stored lip color (%s)"), *FString::Join(LipTexts, TEXT(" | "))),
			LipTexts.Contains(SCharacterUVColorPicker::FormatHex(Values.LipColor)));
	}
	Capture(TEXT("ts-panel-12-expanded-values"));

	// A pasted value of the non-TS picker moves its UV to the texture's texel of that color.
	{
		constexpr int32 TexelX = 191;
		constexpr int32 TexelY = 32;
		const float Light = 1.0f - 0.8f * (TexelX / 255.0f);
		const float V = TexelY / 127.0f;
		const FColor Texel = FLinearColor(Light * (0.95f + 0.05f * V), Light * (0.8f - 0.15f * V), Light * (0.7f - 0.3f * V)).ToFColor(/*bSRGB*/ true);
		const int32 UndoStepsBeforePaste = GEditor->Trans->GetQueueLength();
		TestTrue(TEXT("A hex value pastes into the non-TS picker"), NonTSPicker->PasteColorValue(SCharacterUVColorPicker::FormatHex(Texel)));
		Character.Settle();
		TestTrue(FString::Printf(TEXT("The non-TS picker moves to the texel of the pasted color (%s, pasted %s)"), *NonTSPicker->GetColorValue().ToString(), *Texel.ToString()),
			NonTSPicker->GetColorValue() == FColor(Texel.R, Texel.G, Texel.B, 255));
		TestEqual(TEXT("The non-TS paste is one undo step"), GEditor->Trans->GetQueueLength(), UndoStepsBeforePaste + 1);
		// A text box takes a new bound text when it is next drawn.
		SettleWidget(Panel, CaptureSize);
		TestTrue(TEXT("The non-TS row shows the pasted value"), GetValueTexts(NonTSPicker).Contains(SCharacterUVColorPicker::FormatHex(Texel)));
	}

	SetViewOptions(/*bInExpand*/ false, /*bInShowValues*/ true);
	TestPickersFollow(TEXT("Collapsed with values"), false, true);
	Capture(TEXT("ts-panel-13-collapsed-values"));
	SetViewOptions(/*bInExpand*/ false, /*bInShowValues*/ false);
	TestPickersFollow(TEXT("Collapsed"), false, false);
	Capture(TEXT("ts-panel-14-collapsed"));

	// The cog menu with the two options, as the view options button opens it.
	{
		TFunction<TSharedPtr<FCharacterMaterialViewOptionsMenuMetaData>(const TSharedRef<SWidget>&)> FindMenu;
		FindMenu = [&FindMenu](const TSharedRef<SWidget>& InWidget) -> TSharedPtr<FCharacterMaterialViewOptionsMenuMetaData>
		{
			if (const TSharedPtr<FCharacterMaterialViewOptionsMenuMetaData> MetaData = InWidget->GetMetaData<FCharacterMaterialViewOptionsMenuMetaData>())
			{
				return MetaData;
			}
			FChildren* Children = InWidget->GetChildren();
			for (int32 Index = 0; Children && Index < Children->Num(); ++Index)
			{
				if (const TSharedPtr<FCharacterMaterialViewOptionsMenuMetaData> Found = FindMenu(Children->GetChildAt(Index)))
				{
					return Found;
				}
			}
			return nullptr;
		};
		const TSharedPtr<FCharacterMaterialViewOptionsMenuMetaData> MenuMetaData = FindMenu(Panel);
		if (TestTrue(TEXT("The panel has its view options button"), MenuMetaData.IsValid() && MenuMetaData->MakeMenu))
		{
			const TSharedRef<SWidget> Menu = MenuMetaData->MakeMenu();
			PopupHost->SetContent(SNew(SBorder).BorderImage(FAppStyle::Get().GetBrush("Menu.Background")).Padding(0.0f)[Menu]);
			Capture(TEXT("ts-panel-15-view-options-menu"));
			TArray<FString> MenuTexts;
			FindVisibleTexts(Menu, MenuTexts);
			TestTrue(FString::Printf(TEXT("The menu offers the color picker options (%s)"), *FString::Join(MenuTexts, TEXT(" | "))),
				MenuTexts.Contains(TEXT("Expand Color Pickers")) && MenuTexts.Contains(TEXT("Show Color Values")));
			ShowPopup(nullptr);
		}
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCharacterEditTextureSynthesisToolBakedPreviewTest,
	"CharacterCreationTools.TextureSynthesis.BakedPreview",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter | EAutomationTestFlags::NonNullRHI)

bool FCharacterEditTextureSynthesisToolBakedPreviewTest::RunTest(const FString& Parameters)
{
	using namespace UE::CharacterEditToolsEditor::TextureSynthesisToolTests;

	FScopedTestTransactionBuffer TransactionBuffer;
	if (!TestTrue(TEXT("Isolated transaction buffer available"), TransactionBuffer.IsValid()))
	{
		return false;
	}
	FScopedTestInputsRegistration Registration;

	// Both appearances show the skin material and bake it; only the synthesizing one writes the albedo parameter.
	const FColor DefaultAlbedo(20, 180, 60, 255);
	const TStrongObjectPtr<UMaterial> SkinMaterial(NewSkinMaterial(NewSolidColorTexture(DefaultAlbedo)));
	FTestCharacter Character;
	Character.Log->bSolidImages = true;
	Character.Create(SynthesisAppearanceName, FCharacterTextureSynthesisState(), FCharacterEditTextureSynthesisToolTestInputs(), {},
		[&SkinMaterial](UCharacterMaterialEditConfigSet& InConfigSet)
		{
			SetUpSkinBake(*InConfigSet.Appearances[SynthesisAppearanceName], SkinMaterial.Get());
			SetUpSkinBake(*InConfigSet.Appearances[PlainAppearanceName], SkinMaterial.Get());
		});
	ON_SCOPE_EXIT
	{
		Character.Destroy();
	};

	UCharacterMaterialEditTool* MaterialTool = Character.MaterialTool.Get();
	if (!TestTrue(TEXT("The synthesizing appearance can bake"), MaterialTool->CanBakeAppearance(SynthesisAppearanceName))
		|| !TestTrue(TEXT("The texture synthesis tool is active"), Character.TextureSynthesisTool->IsActive()))
	{
		return false;
	}

	int32 Applications = 0;
	const FDelegateHandle ApplicationsHandle = MaterialTool->OnMaterialsApplied.AddLambda([&Applications]()
	{
		++Applications;
	});
	ON_SCOPE_EXIT
	{
		MaterialTool->OnMaterialsApplied.Remove(ApplicationsHandle);
	};

	// The baked material on the skin slot, and the color its baked texture holds (all pixels, or a mismatch error).
	const auto GetBakedMaterial = [&Character]()
	{
		return Cast<UMaterialInstanceConstant>(Character.Mesh->GetMaterials()[0].MaterialInterface);
	};
	const auto TestBakedColor = [this, &GetBakedMaterial](const TCHAR* InWhat, const FLinearColor& InExpected)
	{
		const UMaterialInstanceConstant* Baked = GetBakedMaterial();
		UTexture* BakedTexture = nullptr;
		if (!TestNotNull(FString::Printf(TEXT("%s: the skin slot shows a baked material"), InWhat), Baked)
			|| !TestTrue(FString::Printf(TEXT("%s: the baked material holds the baked texture"), InWhat),
				Baked->GetTextureParameterValue(FMaterialParameterInfo(AlbedoParameterName), BakedTexture, /*bOveriddenOnly*/ true)))
		{
			return;
		}

		TArray64<uint8> MipData;
		const UTexture2D* Texture = Cast<UTexture2D>(BakedTexture);
		if (!TestTrue(FString::Printf(TEXT("%s: the baked texture is readable"), InWhat), Texture && Texture->GetPartial<FTextureBuildData>().Source.GetFormat() == TSF_BGRA8
			&& const_cast<UTexture2D*>(Texture)->GetPartial<FTextureBuildData>().Source.GetMipData(MipData, 0)))
		{
			return;
		}

		// The output is linear and uncompressed: it stores the albedo as the material sampled it.
		constexpr float Tolerance = 3.0f / 255.0f;
		const TConstArrayView64<FColor> Pixels(reinterpret_cast<const FColor*>(MipData.GetData()), MipData.Num() / sizeof(FColor));
		for (int64 Index = 0; Index < Pixels.Num(); ++Index)
		{
			const FLinearColor Pixel(Pixels[Index].R / 255.0f, Pixels[Index].G / 255.0f, Pixels[Index].B / 255.0f, 1.0f);
			if (!Pixel.Equals(FLinearColor(InExpected.R, InExpected.G, InExpected.B, 1.0f), Tolerance))
			{
				AddError(FString::Printf(TEXT("%s: baked pixel %lld is %s, expected %s"), InWhat, Index, *Pixel.ToString(), *InExpected.ToString()));
				return;
			}
		}
	};
	const auto SynthesizedColor = [](const FCharacterEditTextureSynthesisToolTestInputs& InInputs)
	{
		const FImage Image = MakeFakeImage(FConstStructView::Make(InInputs), /*bInSolid*/ true);
		return FLinearColor(Image.AsBGRA8()[0]);
	};

	// Turning the baked preview on bakes the texture shown since opening, not the material's default albedo.
	MaterialTool->SetPreviewBaked(true);
	Character.Settle();
	TestBakedColor(TEXT("Baked preview"), SynthesizedColor(FCharacterEditTextureSynthesisToolTestInputs()));

	// A preview (a drag) keeps the last bake, as parameter previews do; its commit bakes the committed texture once.
	const FCharacterEditTextureSynthesisToolTestInputs Edited = FTestCharacter::MakeInputs(0.25f);
	const UMaterialInstanceConstant* BakedBeforeEdit = GetBakedMaterial();
	int32 ApplicationsBefore = Applications;
	Character.Preview(Edited);
	TestEqual(TEXT("A preview result does not rebake"), Applications, ApplicationsBefore);
	TestTrue(TEXT("A preview keeps the baked material"), GetBakedMaterial() == BakedBeforeEdit);
	MaterialTool->Commit(SkinConfigName);
	Character.Settle();
	TestEqual(TEXT("A commit rebakes once"), Applications, ApplicationsBefore + 1);
	TestBakedColor(TEXT("Commit"), SynthesizedColor(Edited));

	// A commit whose texture arrives later bakes the old one, then rebakes exactly once when the texture arrives.
	Character.Log->bAutoComplete = false;
	const FCharacterEditTextureSynthesisToolTestInputs Late = FTestCharacter::MakeInputs(0.75f);
	ApplicationsBefore = Applications;
	Character.Commit(Late);
	TestEqual(TEXT("The commit of a pending texture rebakes once"), Applications, ApplicationsBefore + 1);
	TestBakedColor(TEXT("Pending commit"), SynthesizedColor(Edited));
	const UMaterialInstanceConstant* BakedBeforeResult = GetBakedMaterial();
	if (TestEqual(TEXT("The commit's texture is being made"), Character.GetNumPendingRequests(), 1))
	{
		Character.CompleteRequest();
	}
	TestEqual(TEXT("A late result rebakes exactly once"), Applications, ApplicationsBefore + 2);
	TestTrue(TEXT("A late result replaces the baked material"), GetBakedMaterial() != BakedBeforeResult);
	TestBakedColor(TEXT("Late result"), SynthesizedColor(Late));

	// Without auto bake, a late result keeps the bake as it is, like a commit does.
	MaterialTool->SetAutoBake(false);
	Character.Settle();
	const FCharacterEditTextureSynthesisToolTestInputs Manual = FTestCharacter::MakeInputs(0.5f, 7);
	ApplicationsBefore = Applications;
	Character.Commit(Manual);
	if (TestEqual(TEXT("The manual commit's texture is being made"), Character.GetNumPendingRequests(), 1))
	{
		Character.CompleteRequest();
	}
	TestEqual(TEXT("Without auto bake a late result does not rebake"), Applications, ApplicationsBefore);
	TestBakedColor(TEXT("Without auto bake"), SynthesizedColor(Late));
	MaterialTool->RebakePreview();
	Character.Settle();
	TestBakedColor(TEXT("Manual rebake"), SynthesizedColor(Manual));
	MaterialTool->SetAutoBake(true);
	Character.Settle();

	// An appearance without texture synthesis bakes the material as it is, with its default albedo.
	MaterialTool->SetActiveAppearance(PlainAppearanceName);
	Character.Settle();
	TestFalse(TEXT("The plain appearance leaves the texture synthesis tool inactive"), Character.TextureSynthesisTool->IsActive());
	TestBakedColor(TEXT("No texture synthesis"), FLinearColor(DefaultAlbedo));

	// Back on the synthesizing appearance with a stored texture of another model: the switch bakes the stored texture
	// once; once the session's model is ready it makes and stores the texture again, whose result rebakes exactly once.
	Character.Log->bAutoComplete = true;
	Character.SetModelVersion(TEXT("model-2"));
	ApplicationsBefore = Applications;
	const int32 CommitsBefore = Character.TextureSynthesisCommits;
	MaterialTool->SetActiveAppearance(SynthesisAppearanceName);
	TestEqual(TEXT("The switch bakes once"), Applications, ApplicationsBefore + 1);
	Character.Settle();
	TestEqual(TEXT("The stale stored texture is made again and stored"), Character.TextureSynthesisCommits, CommitsBefore + 1);
	TestEqual(TEXT("The result of the stale stored texture rebakes exactly once"), Applications, ApplicationsBefore + 2);
	TestBakedColor(TEXT("Switch with a stale stored texture"), SynthesizedColor(Manual));
	return true;
}

/**
 * A binding's scalar parameters go with its texture: every path that writes the synthesized texture to the slot's
 * material (opening, an edit, a commit, undo and redo, an appearance switch, a re-seed and a bake) also sets them, and
 * where no texture is shown, no override of them is left on the material. A gated skin material shows the synthesized
 * texture in a bake only with the scalar.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCharacterEditTextureSynthesisToolScalarParametersTest,
	"CharacterCreationTools.TextureSynthesis.ScalarParameters",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter | EAutomationTestFlags::NonNullRHI)

bool FCharacterEditTextureSynthesisToolScalarParametersTest::RunTest(const FString& Parameters)
{
	using namespace UE::CharacterEditToolsEditor::TextureSynthesisToolTests;

	FScopedTestTransactionBuffer TransactionBuffer;
	if (!TestTrue(TEXT("Isolated transaction buffer available"), TransactionBuffer.IsValid()))
	{
		return false;
	}
	FScopedTestInputsRegistration Registration;

	const FColor DefaultAlbedo(20, 180, 60, 255);
	const FLinearColor OwnColor(0.8f, 0.1f, 0.6f);
	const TStrongObjectPtr<UMaterial> SkinMaterial(NewGatedSkinMaterial(NewSolidColorTexture(DefaultAlbedo), OwnColor));
	FTestCharacter Character;
	Character.Log->bSolidImages = true;
	Character.Create(SynthesisAppearanceName, FCharacterTextureSynthesisState(), FCharacterEditTextureSynthesisToolTestInputs(), {},
		[&SkinMaterial](UCharacterMaterialEditConfigSet& InConfigSet)
		{
			SetUpSkinBake(*InConfigSet.Appearances[SynthesisAppearanceName], SkinMaterial.Get());
			SetUpSkinBake(*InConfigSet.Appearances[PlainAppearanceName], SkinMaterial.Get());
			UCharacterMaterialEditTextureSynthesisMappings* Mappings = CastChecked<UCharacterMaterialEditTextureSynthesisMappings>(InConfigSet.FindConfig(SkinConfigName)->Mappings[0]);
			FCharacterTextureSynthesisScalarParameter& Scalar = Mappings->Mappings[0].TextureBindings[0].ScalarParameters.AddDefaulted_GetRef();
			Scalar.Name = UseAlbedoParameterName;
			Scalar.Value = 1.0f;
		});
	ON_SCOPE_EXIT
	{
		Character.Destroy();
	};

	UCharacterMaterialEditTool* MaterialTool = Character.MaterialTool.Get();
	if (!TestTrue(TEXT("The texture synthesis tool is active"), Character.TextureSynthesisTool->IsActive()))
	{
		return false;
	}

	// Shown with the texture, and absent (the material's own value) without it.
	const auto TestShown = [this, &Character](const TCHAR* InWhat)
	{
		TestNotNull(FString::Printf(TEXT("%s: a texture is shown"), InWhat), Character.TextureSynthesisTool->GetTexture());
		TestTrue(FString::Printf(TEXT("%s: the slot material holds the shown texture"), InWhat),
			Character.TextureSynthesisTool->GetTexture() && Character.GetMaterialTexture() == Character.TextureSynthesisTool->GetTexture());
		const TOptional<float> Value = Character.GetMaterialScalar(UseAlbedoParameterName);
		TestTrue(FString::Printf(TEXT("%s: the slot material's scalar is set to 1 with the texture (%s)"), InWhat,
			Value.IsSet() ? *FString::SanitizeFloat(Value.GetValue()) : TEXT("no override")), Value.IsSet() && Value.GetValue() == 1.0f);
	};
	const auto TestNotShown = [this, &Character](const TCHAR* InWhat)
	{
		TestNull(FString::Printf(TEXT("%s: the slot material holds no synthesized texture"), InWhat), Character.GetMaterialTexture());
		TestFalse(FString::Printf(TEXT("%s: the slot material has no override of the scalar"), InWhat), Character.GetMaterialScalar(UseAlbedoParameterName).IsSet());
	};

	// The scalar is declared as written, so a config that writes it too is reported as an overlap.
	const UCharacterMaterialEditTextureSynthesisMappings* Mappings =
		CastChecked<UCharacterMaterialEditTextureSynthesisMappings>(Character.ConfigSet->FindConfig(SkinConfigName)->Mappings[0]);
	TArray<FCharacterMaterialEditParameterTarget> Written;
	Mappings->GetWrittenParameters(Written);
	FCharacterMaterialEditParameterTarget ScalarTarget;
	ScalarTarget.Slot.MeshName = TEXT("Face");
	ScalarTarget.Slot.MaterialSlotName = TEXT("Skin");
	ScalarTarget.Parameter = UseAlbedoParameterName;
	TestTrue(TEXT("The mapping declares the binding's scalar as written"), Written.Num() == 2 && Written.Contains(ScalarTarget));

	TestShown(TEXT("Open"));

	const FCharacterEditTextureSynthesisToolTestInputs First = FTestCharacter::MakeInputs(0.25f);
	Character.Preview(First);
	TestShown(TEXT("Edit"));
	MaterialTool->Commit(SkinConfigName);
	Character.Settle();
	TestShown(TEXT("Commit"));
	const FCharacterEditTextureSynthesisToolTestInputs Second = FTestCharacter::MakeInputs(0.5f, 3);
	Character.Commit(Second);
	TestShown(TEXT("Second commit"));
	TestTrue(TEXT("Undo the second commit"), GEditor->UndoTransaction());
	Character.Settle();
	TestShown(TEXT("Undo"));
	TestTrue(TEXT("Redo the second commit"), GEditor->RedoTransaction());
	Character.Settle();
	TestShown(TEXT("Redo"));

	// A re-seed without a texture while the edited inputs' texture is being made leaves nothing to show until it arrives:
	// the overrides go from the same material.
	Character.Log->bAutoComplete = false;
	Character.Preview(FTestCharacter::MakeInputs(0.75f, 5));
	const UMaterialInterface* MaterialBeforeReseed = Character.Mesh->GetMaterials()[0].MaterialInterface;
	Character.TextureSynthesisTool->SetCommittedState(FCharacterTextureSynthesisState());
	Character.Settle();
	TestNull(TEXT("Re-seed without a texture: nothing is shown"), Character.TextureSynthesisTool->GetTexture());
	TestTrue(TEXT("Re-seed without a texture: the slot keeps its material"), Character.Mesh->GetMaterials()[0].MaterialInterface == MaterialBeforeReseed);
	TestNotShown(TEXT("Re-seed without a texture"));
	if (TestEqual(TEXT("The re-seeded inputs' texture is being made"), Character.GetNumPendingRequests(), 1))
	{
		Character.CompleteRequest();
	}
	TestShown(TEXT("Result after the re-seed"));
	Character.Log->bAutoComplete = true;
	Character.Commit(Second);
	TestShown(TEXT("Commit after the re-seed"));

	MaterialTool->SetActiveAppearance(PlainAppearanceName);
	Character.Settle();
	TestNotShown(TEXT("Appearance without texture synthesis"));
	MaterialTool->SetActiveAppearance(SynthesisAppearanceName);
	Character.Settle();
	TestShown(TEXT("Back on the synthesizing appearance"));

	// The bake reads the slot material with the scalar, so the baked color is the synthesized one, not the material's own.
	const auto GetBakedColor = [&Character](FLinearColor& OutColor)
	{
		const UMaterialInstanceConstant* Baked = Cast<UMaterialInstanceConstant>(Character.Mesh->GetMaterials()[0].MaterialInterface);
		UTexture* BakedTexture = nullptr;
		TArray64<uint8> MipData;
		UTexture2D* Texture = nullptr;
		if (!Baked || !Baked->GetTextureParameterValue(FMaterialParameterInfo(AlbedoParameterName), BakedTexture, /*bOveriddenOnly*/ true)
			|| !(Texture = Cast<UTexture2D>(BakedTexture)) || Texture->GetPartial<FTextureBuildData>().Source.GetFormat() != TSF_BGRA8 || !Texture->GetPartial<FTextureBuildData>().Source.GetMipData(MipData, 0) || MipData.Num() < 4)
		{
			return false;
		}
		const FColor Pixel = reinterpret_cast<const FColor*>(MipData.GetData())[0];
		OutColor = FLinearColor(Pixel.R / 255.0f, Pixel.G / 255.0f, Pixel.B / 255.0f, 1.0f);
		return true;
	};
	const FImage SolidImage = MakeFakeImage(FConstStructView::Make(Second), /*bInSolid*/ true);
	const FLinearColor SynthesizedColor(SolidImage.AsBGRA8()[0]);
	constexpr float Tolerance = 3.0f / 255.0f;
	MaterialTool->SetPreviewBaked(true);
	Character.Settle();
	FLinearColor BakedColor;
	if (TestTrue(TEXT("The baked preview holds a baked texture"), GetBakedColor(BakedColor)))
	{
		TestTrue(FString::Printf(TEXT("The bake holds the synthesized color (baked %s, synthesized %s)"), *BakedColor.ToString(), *SynthesizedColor.ToString()),
			BakedColor.Equals(FLinearColor(SynthesizedColor.R, SynthesizedColor.G, SynthesizedColor.B, 1.0f), Tolerance));
	}

	// Without the scalar, as before bindings had them, the gated material bakes its own color whatever the texture.
	Character.Mappings->Mappings[0].TextureBindings[0].ScalarParameters.Reset();
	// A config edit does not rebake by itself; the user rebakes, which rebuilds the slot materials too.
	MaterialTool->RebakePreview();
	Character.Settle();
	if (TestTrue(TEXT("Without the scalar the baked preview holds a baked texture"), GetBakedColor(BakedColor)))
	{
		TestTrue(FString::Printf(TEXT("Without the scalar the bake holds the material's own color (baked %s)"), *BakedColor.ToString()),
			BakedColor.Equals(FLinearColor(OwnColor.R, OwnColor.G, OwnColor.B, 1.0f), Tolerance));
	}
	MaterialTool->SetPreviewBaked(false);
	Character.Settle();
	TestTrue(TEXT("Without the scalar the texture is still written"), Character.TextureSynthesisTool->GetTexture() && Character.GetMaterialTexture() == Character.TextureSynthesisTool->GetTexture());
	TestFalse(TEXT("Without the scalar the slot material has no override of it"), Character.GetMaterialScalar(UseAlbedoParameterName).IsSet());
	return true;
}

namespace UE::CharacterEditToolsEditor::TextureSynthesisToolTests
{
	const FName SecondInputsPropertyName(TEXT("SecondInputs"));
	const FName SecondAppearanceName(TEXT("Realistic"));
	const FName NormalOutputName(TEXT("Normal"));
	const FName CavityOutputName(TEXT("Cavity"));
	const FName NormalParameterName(TEXT("SynthesizedNormal"));
	const FName CavityParameterName(TEXT("SynthesizedCavity"));

	/** Calls the options function InName of InObject, a UFUNCTION that returns a TArray<T>. */
	template <typename T>
	TArray<T> CallOptionsFunction(UObject& InObject, const TCHAR* InName)
	{
		UFunction* Function = InObject.FindFunctionChecked(InName);
		struct FParams
		{
			TArray<T> ReturnValue;
		};
		FParams Params;
		FEditorScriptExecutionGuard ScriptGuard;
		InObject.ProcessEvent(Function, &Params);
		return Params.ReturnValue;
	}

	/** Registers the second test inputs as a leaf value for the test's duration. */
	struct FScopedSecondInputsRegistration
	{
		FScopedSecondInputsRegistration()
		{
			FCharacterMaterialEditLeafStruct LeafStruct;
			LeafStruct.bDirectSource = false;
			LeafStruct.MappingKind = UCharacterMaterialEditTextureSynthesisMappings::LeafMappingKind;
			FCharacterMaterialEditLeafStructRegistry::Get().Register(FCharacterEditTextureSynthesisToolSecondTestInputs::StaticStruct(), MoveTemp(LeafStruct));
		}

		~FScopedSecondInputsRegistration()
		{
			FCharacterMaterialEditLeafStructRegistry::Get().Unregister(FCharacterEditTextureSynthesisToolSecondTestInputs::StaticStruct());
		}
	};

	/** Adds the second model's inputs property to the Skin config. */
	void AddSecondInputs(UCharacterMaterialEditConfig& InSkinConfig)
	{
		InSkinConfig.CustomPropertiesStruct.AddProperty(SecondInputsPropertyName, EPropertyBagPropertyType::Struct, FCharacterEditTextureSynthesisToolSecondTestInputs::StaticStruct());
	}

	/** Adds the second model appearance with a named mapping entry for Normal and Cavity. */
	FCharacterTextureSynthesisModelSettings* AddSecondAppearance(UCharacterMaterialEditConfigSet& InConfigSet, UCharacterEditTextureSynthesisToolSecondTestConfig* InModel)
	{
		UCharacterMaterialAppearance* Appearance = NewObject<UCharacterMaterialAppearance>(&InConfigSet);
		UCharacterMaterialAppearanceSet* Set = NewObject<UCharacterMaterialAppearanceSet>(Appearance);
		Set->MeshName = TEXT("Face");
		Set->SlotMaterials.Add(TEXT("Skin"), UMaterial::GetDefaultMaterial(MD_Surface));
		Appearance->MaterialSets.Add(Set);
		Appearance->bUseTextureSynthesis = true;
		FCharacterTextureSynthesisModelSettings& ModelSettings = Appearance->TextureSynthesis;
		ModelSettings.Model = InModel;
		ModelSettings.Options.InitializeAs<FCharacterEditTextureSynthesisToolTestOptions>();
		UCharacterMaterialEditTextureSynthesisMappings* Mappings = CastChecked<UCharacterMaterialEditTextureSynthesisMappings>(InConfigSet.FindConfig(SkinConfigName)->Mappings[0]);
		FCharacterMaterialEditTextureSynthesisMapping& Mapping = Mappings->Mappings.AddDefaulted_GetRef();
		Mapping.Appearances.Add(SecondAppearanceName);
		Mapping.InputsProperty = SecondInputsPropertyName;
		for (const TPair<FName, FName>& OutputParameter : { TPair<FName, FName>(NormalOutputName, NormalParameterName), TPair<FName, FName>(CavityOutputName, CavityParameterName) })
		{
			FCharacterTextureSynthesisBinding& Binding = Mapping.TextureBindings.AddDefaulted_GetRef();
			Binding.Output = OutputParameter.Key;
			Binding.TargetMaterialSlots.Add({ TEXT("Face"), TEXT("Skin") });
			Binding.TextureParameter = OutputParameter.Value;
		}
		InConfigSet.Appearances.Add(SecondAppearanceName, Appearance);
		return &ModelSettings;
	}

	/** InState with the second model's inputs InInputs. */
	FInstancedStruct WithSecondInputs(FInstancedStruct InState, const FCharacterEditTextureSynthesisToolSecondTestInputs& InInputs)
	{
		const FStructProperty* Property = CastFieldChecked<FStructProperty>(InState.GetScriptStruct()->FindPropertyByName(SecondInputsPropertyName));
		*Property->ContainerPtrToValuePtr<FCharacterEditTextureSynthesisToolSecondTestInputs>(InState.GetMutableMemory()) = InInputs;
		return InState;
	}
}

/**
 * The checks of an appearance's texture synthesis settings, one message per problem, naming the appearance, the property
 * or output and the expected type; IsDataValid of the config set and of the appearance report them.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCharacterTextureSynthesisSettingsValidationTest,
	"CharacterCreationTools.TextureSynthesis.SettingsValidation",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FCharacterTextureSynthesisSettingsValidationTest::RunTest(const FString& Parameters)
{
	using namespace UE::CharacterEditToolsEditor::TextureSynthesisToolTests;

	FScopedTestTransactionBuffer TransactionBuffer;
	FScopedTestInputsRegistration Registration;
	FTestCharacter Character;
	Character.Create(PlainAppearanceName, FCharacterTextureSynthesisState(), FCharacterEditTextureSynthesisToolTestInputs(), [](UCharacterMaterialEditConfig& InSkinConfig)
	{
		AddSecondInputs(InSkinConfig);
		InSkinConfig.CustomPropertiesStruct.AddProperty(TEXT("Gloss"), EPropertyBagPropertyType::Float);
	});
	ON_SCOPE_EXIT
	{
		Character.Destroy();
	};

	UCharacterMaterialEditConfigSet& ConfigSet = *Character.ConfigSet;
	FCharacterTextureSynthesisModelSettings& ModelSettings = *Character.ModelSettings;
	FCharacterMaterialEditTextureSynthesisMapping& Mapping = Character.Mappings->Mappings[0];
	TestEqual(TEXT("The test character's texture synthesis is valid"), ConfigSet.ValidateTextureSynthesis().Num(), 0);
	{
		FDataValidationContext Context;
		TestEqual(TEXT("A valid config set is not invalid"), ConfigSet.IsDataValid(Context), EDataValidationResult::NotValidated);
	}

	const auto ExpectContains = [this, &ConfigSet](const TCHAR* InWhat, const TCHAR* InMessage)
	{
		const TArray<FText> Errors = ConfigSet.ValidateTextureSynthesis();
		TestTrue(FString::Printf(TEXT("%s reports its problem"), InWhat), Errors.ContainsByPredicate([InMessage](const FText& InError)
		{
			return InError.ToString().Contains(InMessage);
		}));
	};

	ModelSettings.Model.Reset();
	ExpectContains(TEXT("No model"), TEXT("uses texture synthesis but names no model"));
	ModelSettings.Model = TSoftObjectPtr<UTextureSynthesisConfig>(FSoftObjectPath(TEXT("/Engine/Transient.NoSuchTextureSynthesisModel")));
	AddExpectedMessage(TEXT("NoSuchTextureSynthesisModel"), EAutomationExpectedMessageFlags::Contains, -1);
	ExpectContains(TEXT("An unloaded model"), TEXT("does not load"));
	ModelSettings.Model = Character.Model.Get();
	ModelSettings.Options.InitializeAs<FStylizedTextureSynthesisOptions>();
	ExpectContains(TEXT("Options of another struct"), TEXT("model options are StylizedTextureSynthesisOptions"));
	ModelSettings.Options.Reset();
	ExpectContains(TEXT("No options"), TEXT("model options are nothing"));
	ModelSettings.Options.InitializeAs<FCharacterEditTextureSynthesisToolTestOptions>();

	Mapping.InputsProperty = NAME_None;
	ExpectContains(TEXT("No inputs property"), TEXT("inputs property 'None' is not a CharacterEditTextureSynthesisToolTestInputs property"));
	Mapping.InputsProperty = TEXT("Missing");
	ExpectContains(TEXT("A missing inputs property"), TEXT("inputs property 'Missing' is not a CharacterEditTextureSynthesisToolTestInputs property"));
	Mapping.InputsProperty = SecondInputsPropertyName;
	ExpectContains(TEXT("Inputs of another struct"), TEXT("is not a CharacterEditTextureSynthesisToolTestInputs property"));
	Mapping.InputsProperty = TEXT("Gloss");
	ExpectContains(TEXT("A non-struct inputs property"), TEXT("inputs property 'Gloss' is not a CharacterEditTextureSynthesisToolTestInputs property"));
	ExpectContains(TEXT("The valid inputs properties are listed"), TEXT("use one of: Inputs"));
	Mapping.InputsProperty = InputsPropertyName;

	Mapping.TextureBindings[0].Output = NormalOutputName;
	ExpectContains(TEXT("An unknown model output"), TEXT("binding output 'Normal' is not an output"));
	{
		FDataValidationContext Context;
		TestEqual(TEXT("An invalid mapping invalidates the config set"), ConfigSet.IsDataValid(Context), EDataValidationResult::Invalid);
		TestTrue(TEXT("The config set reports the output problem"), Context.GetIssues().ContainsByPredicate([](const FDataValidationContext::FIssue& InIssue)
		{
			return InIssue.Severity == EMessageSeverity::Error && InIssue.Message.ToString().Contains(TEXT("binding output 'Normal'"));
		}));
	}
	Mapping.TextureBindings[0].Output = AlbedoOutputName;

	TestTrue(TEXT("A complete binding requests an output"), Mapping.HasBindings());
	Mapping.TextureBindings[0].Output = NAME_None;
	TestFalse(TEXT("An incomplete binding requests no output"), Mapping.HasBindings());
	TestTrue(TEXT("An incomplete binding requests no named outputs"), Mapping.GetBoundOutputs().IsEmpty());
	Mapping.TextureBindings[0].Output = AlbedoOutputName;

	// A synthesis appearance must resolve an entry; a known but unrelated named entry does not act as the default.
	Mapping.Appearances.Add(PlainAppearanceName);
	ExpectContains(TEXT("No applicable mapping"), TEXT("no texture synthesis mapping entry applies"));
	Mapping.Appearances.Reset();
	Mapping.Appearances.Add(SynthesisAppearanceName);

	// Named entries must be unique and must refer to existing appearances.
	FCharacterMaterialEditTextureSynthesisMapping& Duplicate = Character.Mappings->Mappings.AddDefaulted_GetRef();
	Duplicate.Appearances.Add(SynthesisAppearanceName);
	Duplicate.Appearances.Add(FName(TEXT("MissingAppearance")));
	Duplicate.InputsProperty = InputsPropertyName;
	Duplicate.TextureBindings = Mapping.TextureBindings;
	ExpectContains(TEXT("A duplicated appearance name"), TEXT("is named by 2 texture synthesis mapping entries"));
	ExpectContains(TEXT("An unknown appearance name"), TEXT("config set does not have"));

	FDataValidationContext AppearanceContext;
	TestEqual(TEXT("The appearance reports mapping validation problems"), ConfigSet.Appearances[SynthesisAppearanceName]->IsDataValid(AppearanceContext), EDataValidationResult::Invalid);
	return true;
}

/** The mapping exposes synthesis inputs and outputs; appearance model edits keep or reset options to the model type. */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCharacterTextureSynthesisSettingsOptionsTest,
	"CharacterCreationTools.TextureSynthesis.SettingsOptions",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FCharacterTextureSynthesisSettingsOptionsTest::RunTest(const FString& Parameters)
{
	using namespace UE::CharacterEditToolsEditor::TextureSynthesisToolTests;

	FScopedTestTransactionBuffer TransactionBuffer;
	FScopedTestInputsRegistration Registration;
	FScopedSecondInputsRegistration SecondRegistration;
	const TStrongObjectPtr<UCharacterEditTextureSynthesisToolSecondTestConfig> SecondModel(NewObject<UCharacterEditTextureSynthesisToolSecondTestConfig>(GetTransientPackage()));
	FCharacterTextureSynthesisModelSettings* SecondModelSettings = nullptr;
	FTestCharacter Character;
	Character.Create(PlainAppearanceName, FCharacterTextureSynthesisState(), FCharacterEditTextureSynthesisToolTestInputs(), [](UCharacterMaterialEditConfig& InSkinConfig)
	{
		AddSecondInputs(InSkinConfig);
		InSkinConfig.CustomPropertiesStruct.AddProperty(TEXT("Group"), EPropertyBagPropertyType::Struct, FCharacterEditTextureSynthesisToolTestGroup::StaticStruct());
	}, [&SecondModel, &SecondModelSettings](UCharacterMaterialEditConfigSet& InConfigSet)
	{
		SecondModelSettings = AddSecondAppearance(InConfigSet, SecondModel.Get());
	});
	ON_SCOPE_EXIT
	{
		Character.Destroy();
	};

	const FCharacterTextureSynthesisSetup DefaultSetup = UCharacterMaterialEditTextureSynthesisMappings::FindSetup(Character.ConfigSet.Get(), SynthesisAppearanceName);
	const FCharacterTextureSynthesisSetup NamedSetup = UCharacterMaterialEditTextureSynthesisMappings::FindSetup(Character.ConfigSet.Get(), SecondAppearanceName);
	TestTrue(TEXT("The default entry applies when no entry names the appearance"), DefaultSetup.Mapping == &Character.Mappings->Mappings[0]);
	TestTrue(TEXT("An entry naming the appearance takes precedence over the default"), NamedSetup.Mapping == &Character.Mappings->Mappings[1]);

	const TArray<FName> InputsOptions = CallOptionsFunction<FName>(*Character.Mappings, TEXT("GetTextureSynthesisPropertyOptions"));
	TestTrue(TEXT("The mapping offers the first model's inputs property"), InputsOptions.Contains(InputsPropertyName));
	TestTrue(TEXT("The mapping offers the second model's inputs property"), InputsOptions.Contains(SecondInputsPropertyName));
	TestTrue(TEXT("Nested input properties are offered by dot path"), InputsOptions.Contains(FName(TEXT("Group.Nested"))));

	const TArray<FPropertyTextFName> Outputs = CallOptionsFunction<FPropertyTextFName>(*Character.Mappings, TEXT("GetOutputOptions"));
	const FPropertyTextFName* Albedo = Outputs.FindByPredicate([](const FPropertyTextFName& InOutput) { return InOutput.ValueString == AlbedoOutputName; });
	const FPropertyTextFName* Normal = Outputs.FindByPredicate([](const FPropertyTextFName& InOutput) { return InOutput.ValueString == NormalOutputName; });
	const FPropertyTextFName* Cavity = Outputs.FindByPredicate([](const FPropertyTextFName& InOutput) { return InOutput.ValueString == CavityOutputName; });
	TestTrue(TEXT("Mapping output choices include each model output and its display name"), Albedo && Albedo->DisplayName.ToString() == TEXT("Base Color")
		&& Normal && Normal->DisplayName.ToString() == TEXT("Normal Map") && Cavity && Cavity->DisplayName.ToString() == TEXT("Cavity Map"));

	FCharacterTextureSynthesisModelSettings& ModelSettings = *Character.ModelSettings;
	ModelSettings.Options.GetMutable<FCharacterEditTextureSynthesisToolTestOptions>().Detail = 7;
	ModelSettings.Model = SecondModel.Get();
	UCharacterMaterialAppearance* Appearance = Character.ConfigSet->Appearances[SynthesisAppearanceName];
	FProperty* ModelProperty = FCharacterTextureSynthesisModelSettings::StaticStruct()->FindPropertyByName(
		GET_MEMBER_NAME_CHECKED(FCharacterTextureSynthesisModelSettings, Model));
	FProperty* TextureSynthesisProperty = UCharacterMaterialAppearance::StaticClass()->FindPropertyByName(
		GET_MEMBER_NAME_CHECKED(UCharacterMaterialAppearance, TextureSynthesis));
	FPropertyChangedEvent ModelChanged(ModelProperty, EPropertyChangeType::ValueSet);
	ModelChanged.SetActiveMemberProperty(TextureSynthesisProperty);
	Appearance->PostEditChangeProperty(ModelChanged);
	TestTrue(TEXT("Options of the same struct keep their value"), ModelSettings.Options.GetPtr<const FCharacterEditTextureSynthesisToolTestOptions>()
		&& ModelSettings.Options.Get<const FCharacterEditTextureSynthesisToolTestOptions>().Detail == 7);
	TestEqual(TEXT("Changing the appearance model does not alter the mapping entry"), Character.Mappings->Mappings[0].InputsProperty, InputsPropertyName);
	TestNotNull(TEXT("The second appearance keeps its own model settings"), SecondModelSettings);

	ModelSettings.Model = GetDefault<UTextureSynthesisSettings>()->DefaultConfig;
	Appearance->PostEditChangeProperty(ModelChanged);
	TestTrue(TEXT("Another model's options start from its defaults"), ModelSettings.Options.GetPtr<const FStylizedTextureSynthesisOptions>()
		&& ModelSettings.Options.Get<const FStylizedTextureSynthesisOptions>().HeadLayout == EStylizedTextureSynthesisHeadLayout::Auto);
	return true;
}

/**
 * Two appearances on two models: each reads its own inputs property and requests its own outputs, so switching keeps
 * each model's inputs; a model change creates a new session that loads its model; the stored textures of one model's
 * outputs are left alone by the other model, and switching back shows them without a request.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCharacterTextureSynthesisTwoModelsTest,
	"CharacterCreationTools.TextureSynthesis.TwoModels",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FCharacterTextureSynthesisTwoModelsTest::RunTest(const FString& Parameters)
{
	using namespace UE::CharacterEditToolsEditor::TextureSynthesisToolTests;

	FScopedTestTransactionBuffer TransactionBuffer;
	if (!TestTrue(TEXT("Isolated transaction buffer available"), TransactionBuffer.IsValid()))
	{
		return false;
	}
	FScopedTestInputsRegistration Registration;
	FScopedSecondInputsRegistration SecondRegistration;
	const TStrongObjectPtr<UCharacterEditTextureSynthesisToolSecondTestConfig> SecondModel(NewObject<UCharacterEditTextureSynthesisToolSecondTestConfig>(GetTransientPackage()));
	FTestCharacter Character;
	Character.Create(SynthesisAppearanceName, FCharacterTextureSynthesisState(), FCharacterEditTextureSynthesisToolTestInputs(), AddSecondInputs,
		[&SecondModel](UCharacterMaterialEditConfigSet& InConfigSet)
		{
			AddSecondAppearance(InConfigSet, SecondModel.Get());
		});
	ON_SCOPE_EXIT
	{
		Character.Destroy();
	};

	const FCharacterEditTextureSynthesisToolTestInputs FirstInputs = FTestCharacter::MakeInputs(0.25f, 3);
	Character.Commit(FirstInputs);
	TestEqual(TEXT("The first model's session is created"), Character.NumSessions, 1);
	TestEqual(TEXT("The first model's outputs are requested"), Character.Log->LastRequestedOutputs, TArray<FName>({ AlbedoOutputName }));
	const FCharacterTextureEntry* Albedo = Character.TextureSynthesisTool->GetCommittedState().Find(Character.GetModelPath(), AlbedoOutputName, ECharacterTextureOrigin::Synthesized);
	const FString AlbedoKey = Albedo ? Albedo->SourceKey : FString();
	TestEqual(TEXT("The albedo of the committed inputs is stored"), AlbedoKey, Character.KeyOf(FirstInputs));
	TestEqual(TEXT("The first model stores its output only"), Character.TextureSynthesisTool->GetCommittedState().Textures.Num(), 1);

	// The second model: another session, its own inputs and outputs.
	const int32 InitializationsBefore = Character.Log->NumModels;
	Character.MaterialTool->SetActiveAppearance(SecondAppearanceName);
	Character.Settle();
	TestEqual(TEXT("A model change creates a new session"), Character.NumSessions, 2);
	TestEqual(TEXT("The new session loads its model"), Character.Log->NumModels, InitializationsBefore + 1);
	TestTrue(TEXT("The new session is ready"), Character.TextureSynthesisTool->IsModelReady());
	TestEqual(TEXT("The second model's outputs are requested"), Character.Log->LastRequestedOutputs, TArray<FName>({ NormalOutputName, CavityOutputName }));
	TestEqual(TEXT("The tool names the second model's outputs"), Character.TextureSynthesisTool->GetOutputs(), TArray<FName>({ NormalOutputName, CavityOutputName }));
	TestNotNull(TEXT("The normal map is shown"), Character.TextureSynthesisTool->GetTexture(NormalOutputName));
	TestNotNull(TEXT("The cavity map is shown"), Character.TextureSynthesisTool->GetTexture(CavityOutputName));
	TestNull(TEXT("No albedo is shown for the second model"), Character.TextureSynthesisTool->GetTexture(AlbedoOutputName));

	FCharacterEditTextureSynthesisToolSecondTestInputs SecondInputs;
	SecondInputs.FaceTextureIndex = 9;
	SecondInputs.Roughness = 0.8f;
	Character.MaterialTool->PreviewState(SkinConfigName, WithSecondInputs(Character.MaterialTool->GetState(SkinConfigName), SecondInputs));
	Character.Settle();
	Character.MaterialTool->Commit(SkinConfigName);
	Character.Settle();
	const FCharacterTextureSynthesisState& Stored = Character.TextureSynthesisTool->GetCommittedState();
	const FCharacterTextureEntry* Normal = Stored.Find(FSoftObjectPath(SecondModel.Get()), NormalOutputName, ECharacterTextureOrigin::Synthesized);
	const FCharacterTextureEntry* Cavity = Stored.Find(FSoftObjectPath(SecondModel.Get()), CavityOutputName, ECharacterTextureOrigin::Synthesized);
	TestTrue(TEXT("Both outputs of the second model are stored with one key"), Normal && Cavity && Normal->SourceKey == Cavity->SourceKey);
	TestTrue(TEXT("The outputs are stored as their own images"), Normal && Cavity && Normal->PngData != Cavity->PngData);
	Albedo = Stored.Find(Character.GetModelPath(), AlbedoOutputName, ECharacterTextureOrigin::Synthesized);
	TestTrue(TEXT("The first model's albedo is left as it was"), Albedo && Albedo->SourceKey == AlbedoKey);
	TestFalse(TEXT("The second model's stored textures are current"), Character.TextureSynthesisTool->IsStoredTextureStale());

	FInstancedStruct StateStorage;
	const FCharacterEditTextureSynthesisToolSecondTestInputs* ReadSecond = Character.TextureSynthesisTool->ReadInputs(/*bInCommitted*/ true, StateStorage).GetPtr<const FCharacterEditTextureSynthesisToolSecondTestInputs>();
	TestTrue(TEXT("The second appearance reads the second model's inputs"), ReadSecond && ReadSecond->FaceTextureIndex == 9 && ReadSecond->Roughness == 0.8f);

	// Back to the first model: its inputs were kept, and its stored albedo is current, so nothing is requested.
	const int32 RequestsBeforeBack = Character.Log->NumRequests;
	Character.MaterialTool->SetActiveAppearance(SynthesisAppearanceName);
	Character.Settle();
	TestEqual(TEXT("Switching back creates a session of the first model"), Character.NumSessions, 3);
	FInstancedStruct FirstStorage;
	const FCharacterEditTextureSynthesisToolTestInputs* ReadFirst = Character.TextureSynthesisTool->ReadInputs(/*bInCommitted*/ true, FirstStorage).GetPtr<const FCharacterEditTextureSynthesisToolTestInputs>();
	TestTrue(TEXT("The first model's inputs are kept"), ReadFirst && ReadFirst->SkinU == 0.25f && ReadFirst->FaceTextureIndex == 3);
	TestEqual(TEXT("The stored albedo is shown without a request"), Character.Log->NumRequests, RequestsBeforeBack);
	TestFalse(TEXT("The stored albedo is current"), Character.TextureSynthesisTool->IsStoredTextureStale());
	TestNotNull(TEXT("The albedo is shown"), Character.TextureSynthesisTool->GetTexture());
	TestTrue(TEXT("The albedo is an sRGB color texture"), Character.TextureSynthesisTool->GetTexture() && Character.TextureSynthesisTool->GetTexture()->SRGB
		&& Character.TextureSynthesisTool->GetTexture()->CompressionSettings == TC_Default);
	TestTrue(TEXT("The albedo is written to its slot"), Character.GetMaterialTexture() == Character.TextureSynthesisTool->GetTexture());
	TestEqual(TEXT("Each model keeps its stored textures, so switching back needs no request"), Character.TextureSynthesisTool->GetCommittedState().Textures.Num(), 3);
	return true;
}

/**
 * The texture synthesis session (FTextureSynthesisSession) with a model kind that needs neither a head nor a GPU (the
 * second test model): it loads the model of the settings from the config asset on a task, keeps no head, makes every
 * requested output in one request and refuses other outputs and inputs; the tool with that model makes and stores the
 * outputs without a head, and a head change runs no request.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCharacterTextureSynthesisGenericSessionTest,
	"CharacterCreationTools.TextureSynthesis.GenericSession",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FCharacterTextureSynthesisGenericSessionTest::RunTest(const FString& Parameters)
{
	using namespace UE::CharacterEditToolsEditor::TextureSynthesisToolTests;
	using UE::CharacterEditToolsEditor::Tests::FLatentTestSteps;

	if (!UE::TextureSynthesis::GetModelSourceOverride().IsEmpty())
	{
		AddInfo(TEXT("A process-wide model override is set, which every session loads; skipping."));
		return true;
	}

	struct FState
	{
		TStrongObjectPtr<UCharacterEditTextureSynthesisToolSecondTestConfig> SecondModel;
		FCharacterTextureSynthesisModelSettings Settings;
		int32 HeadMeshesBefore = 0;
		int32 RequestsBeforeHead = 0;
		TSharedPtr<FTextureSynthesisSession> Session;
		TFuture<FText> Initialized;
		TFuture<FTextureSynthesisResult> Request;
		TUniquePtr<FScopedTestTransactionBuffer> TransactionBuffer;
		TUniquePtr<FScopedTestInputsRegistration> Registration;
		TUniquePtr<FScopedSecondInputsRegistration> SecondRegistration;
		TSharedPtr<FTestCharacter> Character;
	};
	const TSharedRef<FState> State = MakeShared<FState>();

	FString Error;
	State->SecondModel.Reset(NewObject<UCharacterEditTextureSynthesisToolSecondTestConfig>(GetTransientPackage()));
	if (!TestTrue(FString::Printf(TEXT("The fake model imports (%s)"), *Error), State->SecondModel->ImportFakeModel(TEXT("v1"), Error)))
	{
		return false;
	}

	State->Settings.Model = State->SecondModel.Get();
		State->Settings.Options.InitializeAs<FCharacterEditTextureSynthesisToolTestOptions>();
	State->HeadMeshesBefore = GetFakeModelLog().NumHeadMeshes;
	State->Session = FTextureSynthesisSession::Create();
	State->Initialized = StartLoad(*State->Session, State->Settings);

	const TSharedRef<FLatentTestSteps> Steps = MakeShared<FLatentTestSteps>(*this);
	Steps->WaitUntil(TEXT("the session loads"), [State] { return State->Initialized.IsReady(); }, 10.0)
		.Then([this, State]
		{
			if (!TestTrue(FString::Printf(TEXT("The session loads the model (%s)"), *State->Initialized.Get().ToString()), State->Initialized.Get().IsEmpty()))
			{
				return false;
			}
			FTextureSynthesisSession& Session = *State->Session;
			FString Error;
			TestTrue(TEXT("The session is ready"), Session.IsReady());
			TestFalse(TEXT("The model needs no head"), Session.RequiresHeadMesh());
			TestEqual(TEXT("The session reports the model's content version"), Session.GetModelVersion(), FString(TEXT("fake-v1")));
			TestEqual(TEXT("The installed version, read without a load, is the same"), State->Settings.GetInstalledModelVersion(Error), FString(TEXT("fake-v1")));
			TestTrue(TEXT("The session runs the settings' model"), Session.GetConfig() == State->SecondModel.Get() && Session.GetModel().IsValid());
			TestNull(TEXT("The model has no stylized UI"), Session.GetModel()->GetExtension<UE::TextureSynthesis::IStylizedTextureSynthesisModel>());

			Session.SetHeadMesh(UE::TextureSynthesis::FHeadMesh(), TEXT("TestHead"));
			FCharacterEditTextureSynthesisToolSecondTestInputs Inputs;
			Inputs.FaceTextureIndex = 4;
			State->Request = Session.StartTextureSynthesisRequestAsync(FConstStructView::Make(Inputs), TArray<FName>({ NormalOutputName, CavityOutputName }));
			return true;
		})
		.WaitUntil(TEXT("the request completes"), [State] { return State->Request.IsReady(); }, 10.0)
		.Do([this, State]
		{
			FTextureSynthesisSession& Session = *State->Session;
			const FTextureSynthesisResult& Result = State->Request.Get();
			TestTrue(FString::Printf(TEXT("The request makes both outputs (%s)"), *Result.Error.ToString()), Result.IsValid() && Result.Images.Num() == 2
				&& Result.Images.Contains(NormalOutputName) && Result.Images.Contains(CavityOutputName));
			TestTrue(TEXT("The normal map is linear, as the model's output info says"), Result.Images.Contains(NormalOutputName)
				&& Result.Images[NormalOutputName].GammaSpace == EGammaSpace::Linear);
			TestEqual(TEXT("The model gets no head"), GetFakeModelLog().NumHeadMeshes, State->HeadMeshesBefore);

			FCharacterEditTextureSynthesisToolSecondTestInputs Inputs;
			Inputs.FaceTextureIndex = 4;
			const TArray<FName> Outputs = { NormalOutputName, CavityOutputName };
			const TArray<FName> AlbedoOutputs = { AlbedoOutputName };
			TFuture<FTextureSynthesisResult> WrongOutput = Session.StartTextureSynthesisRequestAsync(FConstStructView::Make(Inputs), AlbedoOutputs);
			TestTrue(TEXT("Another output is refused at once"), WrongOutput.IsReady()
				&& WrongOutput.Get().Error.ToString() == TEXT("Texture synthesis makes the Normal, Cavity outputs only, not 'Albedo'"));
			const FCharacterEditTextureSynthesisToolTestInputs OtherInputs;
			TFuture<FTextureSynthesisResult> WrongInputs = Session.StartTextureSynthesisRequestAsync(FConstStructView::Make(OtherInputs), Outputs);
			TestTrue(TEXT("Inputs of another struct are refused at once"), WrongInputs.IsReady()
				&& WrongInputs.Get().Error.ToString() == TEXT("The texture synthesis session needs FCharacterEditTextureSynthesisToolSecondTestInputs"));
			State->Session.Reset();

			// The tool with this model kind, as a host creates it, and no head at all.
			State->TransactionBuffer = MakeUnique<FScopedTestTransactionBuffer>();
			State->Registration = MakeUnique<FScopedTestInputsRegistration>();
			State->SecondRegistration = MakeUnique<FScopedSecondInputsRegistration>();
			State->Character = MakeShared<FTestCharacter>();
			FTestCharacter& Character = *State->Character;
			Character.bSetHeadMesh = false;
			UCharacterEditTextureSynthesisToolSecondTestConfig* SecondModel = State->SecondModel.Get();
			Character.Create(PlainAppearanceName, FCharacterTextureSynthesisState(), FCharacterEditTextureSynthesisToolTestInputs(), AddSecondInputs,
				[SecondModel](UCharacterMaterialEditConfigSet& InConfigSet)
				{
					AddSecondAppearance(InConfigSet, SecondModel);
				});
			Character.MaterialTool->SetActiveAppearance(SecondAppearanceName);
			Character.Settle();
			TestTrue(TEXT("The tool creates the texture synthesis session"), Character.TextureSynthesisTool->GetSession().IsValid());
		})
		.WaitUntil(TEXT("the outputs are stored without a head"), [State]
		{
			const FSoftObjectPath ModelPath(State->SecondModel.Get());
			const FCharacterTextureSynthesisState& Committed = State->Character->TextureSynthesisTool->GetCommittedState();
			return Committed.Find(ModelPath, NormalOutputName, ECharacterTextureOrigin::Synthesized) != nullptr
				&& Committed.Find(ModelPath, CavityOutputName, ECharacterTextureOrigin::Synthesized) != nullptr;
		}, 10.0)
		.Do([this, State]
		{
			FTestCharacter& Character = *State->Character;
			TestNotNull(TEXT("The normal map is shown"), Character.TextureSynthesisTool->GetTexture(NormalOutputName));
			TestFalse(TEXT("The stored maps are current"), Character.TextureSynthesisTool->IsStoredTextureStale());

			// Each texture is made as its image's gamma and its output's usage say, from a result and from the stored maps.
			const FCharacterTextureEntry* StoredNormal = Character.TextureSynthesisTool->GetCommittedState().Find(FSoftObjectPath(State->SecondModel.Get()), NormalOutputName, ECharacterTextureOrigin::Synthesized);
			TestEqual(TEXT("The normal map is stored as linear"), StoredNormal ? StoredNormal->Info.GammaSpace : uint8(EGammaSpace::sRGB), static_cast<uint8>(EGammaSpace::Linear));
			for (const TCHAR* Shown : { TEXT("result"), TEXT("stored") })
			{
				const UTexture2D* NormalTexture = Character.TextureSynthesisTool->GetTexture(NormalOutputName);
				const UTexture2D* CavityTexture = Character.TextureSynthesisTool->GetTexture(CavityOutputName);
				TestTrue(FString::Printf(TEXT("%s: the linear normal map is no sRGB texture and is sampled as a normal map"), Shown),
					NormalTexture && !NormalTexture->SRGB && NormalTexture->CompressionSettings == TC_Normalmap);
				TestTrue(FString::Printf(TEXT("%s: the linear cavity map is no sRGB texture and is sampled as a mask"), Shown),
					CavityTexture && !CavityTexture->SRGB && CavityTexture->CompressionSettings == TC_Masks);
				Character.TextureSynthesisTool->SetCommittedState(Character.TextureSynthesisTool->GetCommittedState());
				Character.Settle();
			}

			State->RequestsBeforeHead = Character.Log->NumRequests;
			Character.TextureSynthesisTool->SetHeadMesh(Character.Mesh.Get(), TEXT("head-1"));
			Character.Settle();
			Character.TextureSynthesisTool->UpdateHeadMesh(TEXT("head-2"));
			Character.Settle();
		})
		.WaitFor(0.2)
		.Do([this, State]
		{
			TestEqual(TEXT("A head change runs no request for a model without a head"), State->Character->Log->NumRequests, State->RequestsBeforeHead);
			TestFalse(TEXT("A head change leaves the stored maps current"), State->Character->TextureSynthesisTool->IsStoredTextureStale());
			TestEqual(TEXT("The tool's model never gets a head"), State->Character->Log->NumHeadMeshes, 0);
		})
		.Finally([State]
		{
			State->Session.Reset();
			if (State->Character)
			{
				State->Character->Destroy();
			}
			State->Character.Reset();
			State->SecondRegistration.Reset();
			State->Registration.Reset();
			State->TransactionBuffer.Reset();
		});
	FLatentTestSteps::Enqueue(Steps);
	return true;
}

/**
 * A model kind whose inputs struct is registered without a row builder (the second test model): the material edit panel
 * draws its inputs property with the struct's own property rows, shown while an appearance of that model is active, and
 * an edit of a field through its row reaches the texture synthesis tool, which requests and stores that model's outputs.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCharacterTextureSynthesisDefaultInputsRowsTest,
	"CharacterCreationTools.TextureSynthesis.DefaultInputsRows",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FCharacterTextureSynthesisDefaultInputsRowsTest::RunTest(const FString& Parameters)
{
	using namespace UE::CharacterEditToolsEditor::TextureSynthesisToolTests;

	FScopedTestTransactionBuffer TransactionBuffer;
	if (!TestTrue(TEXT("Isolated transaction buffer available"), TransactionBuffer.IsValid()))
	{
		return false;
	}
	FScopedTestInputsRegistration Registration;
	const UScriptStruct* SecondInputsStruct = FCharacterEditTextureSynthesisToolSecondTestInputs::StaticStruct();
	if (!TestTrue(TEXT("The second model's inputs register without a row builder"), FCharacterTextureSynthesisInputsRowRegistry::Get().Register(SecondInputsStruct)))
	{
		return false;
	}
	ON_SCOPE_EXIT
	{
		FCharacterTextureSynthesisInputsRowRegistry::Get().Unregister(SecondInputsStruct);
	};
	TestNull(TEXT("The second model's inputs have no row builder"), FCharacterTextureSynthesisInputsRowRegistry::Get().FindBuilder(SecondInputsStruct));

	const TStrongObjectPtr<UCharacterEditTextureSynthesisToolSecondTestConfig> SecondModel(NewObject<UCharacterEditTextureSynthesisToolSecondTestConfig>(GetTransientPackage()));
	FTestCharacter Character;
	Character.Create(SynthesisAppearanceName, FCharacterTextureSynthesisState(), FCharacterEditTextureSynthesisToolTestInputs(), AddSecondInputs,
		[&SecondModel](UCharacterMaterialEditConfigSet& InConfigSet)
		{
			AddSecondAppearance(InConfigSet, SecondModel.Get());
		});
	ON_SCOPE_EXIT
	{
		Character.Destroy();
	};

	const FCharacterTextureSynthesisInputsContext SecondContext({ Character.TextureSynthesisTool.Get() }, SecondInputsPropertyName);
	TestFalse(TEXT("The rows are hidden while an appearance of another model is active"), SecondContext.IsShown());
	Character.MaterialTool->SetActiveAppearance(SecondAppearanceName);
	Character.Settle();
	TestTrue(TEXT("The rows are shown while an appearance of the model is active"), SecondContext.IsShown());
	TestTrue(TEXT("The session of the model is ready"), SecondContext.GetReadySession().IsValid());
	TestTrue(TEXT("A ready session shows no status"), SecondContext.GetStatusText().IsEmpty());

	// The panel edits a property set of an interactive tool whose context store holds the host's tool registry.
	TStrongObjectPtr<UInteractiveToolsContext> ToolsContext(NewObject<UInteractiveToolsContext>());
	ToolsContext->ContextObjectStore = NewObject<UContextObjectStore>(ToolsContext.Get());
	UInteractiveToolManager* ToolManager = NewObject<UInteractiveToolManager>(ToolsContext.Get());
	UInteractiveTool* InteractiveTool = NewObject<UInteractiveTool>(ToolManager);
	UCharacterEditToolRegistry* Registry = NewObject<UCharacterEditToolRegistry>(ToolsContext.Get());
	Registry->Register(Character.TextureSynthesisTool.Get());
	ToolsContext->ContextObjectStore->AddContextObject(Registry);

	UCharacterTextureSynthesisInputsTestPropertySet* PropertySet = NewObject<UCharacterTextureSynthesisInputsTestPropertySet>(InteractiveTool, NAME_None, RF_Transactional);
	PropertySet->MaterialEditConfig = Character.ConfigSet->FindConfig(SkinConfigName);
	PropertySet->State = Character.MaterialTool->GetState(SkinConfigName);
	int32 NumEdits = 0;
	PropertySet->OnEdited = [&Character, &NumEdits, PropertySet](bool bInInteractive)
	{
		++NumEdits;
		Character.MaterialTool->PreviewState(SkinConfigName, PropertySet->State);
		Character.Settle();
		if (!bInInteractive)
		{
			Character.MaterialTool->Commit(SkinConfigName);
			Character.Settle();
		}
	};

	FPropertyEditorModule& PropertyEditor = FModuleManager::LoadModuleChecked<FPropertyEditorModule>(TEXT("PropertyEditor"));
	const TSharedRef<IPropertyRowGenerator> Generator = PropertyEditor.CreatePropertyRowGenerator(FPropertyRowGeneratorArgs());
	Generator->RegisterInstancedCustomPropertyLayout(UCharacterTextureSynthesisInputsTestPropertySet::StaticClass(),
		FOnGetDetailCustomizationInstance::CreateStatic(&FCharacterMaterialEditToolCustomization::MakeInstance));
	Generator->SetObjects({ PropertySet });

	// The property rows of the panel, by the name of their property: the second inputs' fields are rows of their own,
	// children of the inputs property.
	TMap<FName, TSharedPtr<IPropertyHandle>> FieldHandles;
	TFunction<void(const TSharedRef<IDetailTreeNode>&)> Collect = [&Collect, &FieldHandles](const TSharedRef<IDetailTreeNode>& InNode)
	{
		const TSharedPtr<IPropertyHandle> Handle = InNode->CreatePropertyHandle();
		const TSharedPtr<IPropertyHandle> Parent = Handle && Handle->IsValidHandle() ? Handle->GetParentHandle() : nullptr;
		if (Parent && Parent->IsValidHandle() && Parent->GetProperty() && Parent->GetProperty()->GetFName() == SecondInputsPropertyName)
		{
			FieldHandles.Add(Handle->GetProperty()->GetFName(), Handle);
		}
		TArray<TSharedRef<IDetailTreeNode>> Children;
		InNode->GetChildren(Children, /*bInIgnoreVisibility*/ true);
		for (const TSharedRef<IDetailTreeNode>& Child : Children)
		{
			Collect(Child);
		}
	};
	for (const TSharedRef<IDetailTreeNode>& Root : Generator->GetRootTreeNodes())
	{
		Collect(Root);
	}
	const TSharedPtr<IPropertyHandle>* FaceTextureIndexHandle = FieldHandles.Find(GET_MEMBER_NAME_CHECKED(FCharacterEditTextureSynthesisToolSecondTestInputs, FaceTextureIndex));
	const TSharedPtr<IPropertyHandle>* RoughnessHandle = FieldHandles.Find(GET_MEMBER_NAME_CHECKED(FCharacterEditTextureSynthesisToolSecondTestInputs, Roughness));
	const bool bHasRowPerField = FaceTextureIndexHandle && RoughnessHandle && FieldHandles.Num() == 2;
	if (!TestTrue(FString::Printf(TEXT("The panel shows a row per field of the second inputs (%d rows)"), FieldHandles.Num()), bHasRowPerField)
		|| !FaceTextureIndexHandle || !RoughnessHandle)
	{
		return false;
	}

	// An edit of a field through its row: the material edit tool commits it, and the texture synthesis tool stores the
	// outputs of the edited inputs.
	const int32 RequestsBefore = Character.Log->NumRequests;
	const int32 CommitsBefore = Character.TextureSynthesisCommits;
	TestEqual(TEXT("The Roughness row edits the inputs"), (*RoughnessHandle)->SetValue(0.8f), FPropertyAccess::Success);
	TestEqual(TEXT("The Face Texture Index row edits the inputs"), (*FaceTextureIndexHandle)->SetValue(7), FPropertyAccess::Success);
	TestEqual(TEXT("Each edit reaches the material edit tool"), NumEdits, 2);
	FCharacterEditTextureSynthesisToolSecondTestInputs Expected;
	Expected.FaceTextureIndex = 7;
	Expected.Roughness = 0.8f;
	FInstancedStruct StateStorage;
	const FCharacterEditTextureSynthesisToolSecondTestInputs* Committed = Character.TextureSynthesisTool->ReadInputs(/*bInCommitted*/ true, StateStorage).GetPtr<const FCharacterEditTextureSynthesisToolSecondTestInputs>();
	TestTrue(TEXT("The committed inputs hold the edited fields"), Committed && Committed->FaceTextureIndex == 7 && Committed->Roughness == 0.8f);
	TestTrue(TEXT("The edits request textures"), Character.Log->NumRequests > RequestsBefore);
	TestTrue(TEXT("The edits commit"), Character.TextureSynthesisCommits > CommitsBefore);
	TestEqual(TEXT("The second model's outputs are requested"), Character.Log->LastRequestedOutputs, TArray<FName>({ NormalOutputName, CavityOutputName }));
	const FCharacterTextureEntry* Normal = Character.TextureSynthesisTool->GetCommittedState().Find(FSoftObjectPath(SecondModel.Get()), NormalOutputName, ECharacterTextureOrigin::Synthesized);
	TestEqual(TEXT("The normal map of the edited inputs is stored"), Normal ? Normal->SourceKey : FString(), Character.KeyOf(Expected));
	TestFalse(TEXT("The stored maps are current"), Character.TextureSynthesisTool->IsStoredTextureStale());
	return true;
}

namespace UE::CharacterEditToolsEditor::TextureSynthesisToolTests
{
	const FName OtherAlbedoAppearanceName(TEXT("OtherAlbedo"));

	/**
	 * Adds an appearance whose model is InModel, another model of the first test kind: it reads the same inputs property
	 * and makes an output of the same name, Albedo, into the same slot parameter.
	 */
	FCharacterTextureSynthesisModelSettings* AddOtherAlbedoAppearance(UCharacterMaterialEditConfigSet& InConfigSet, UCharacterEditTextureSynthesisToolTestConfig* InModel)
	{
		UCharacterMaterialAppearance* Appearance = NewObject<UCharacterMaterialAppearance>(&InConfigSet);
		UCharacterMaterialAppearanceSet* Set = NewObject<UCharacterMaterialAppearanceSet>(Appearance);
		Set->MeshName = TEXT("Face");
		Set->SlotMaterials.Add(TEXT("Skin"), UMaterial::GetDefaultMaterial(MD_Surface));
		Appearance->MaterialSets.Add(Set);
		Appearance->bUseTextureSynthesis = true;
		FCharacterTextureSynthesisModelSettings& ModelSettings = Appearance->TextureSynthesis;
		ModelSettings.Model = InModel;
		ModelSettings.Options.InitializeAs<FCharacterEditTextureSynthesisToolTestOptions>();
		UCharacterMaterialEditTextureSynthesisMappings* Mappings = CastChecked<UCharacterMaterialEditTextureSynthesisMappings>(InConfigSet.FindConfig(SkinConfigName)->Mappings[0]);
		FCharacterMaterialEditTextureSynthesisMapping& Mapping = Mappings->Mappings.AddDefaulted_GetRef();
		Mapping.Appearances.Add(OtherAlbedoAppearanceName);
		Mapping.InputsProperty = InputsPropertyName;
		FCharacterTextureSynthesisBinding& Binding = Mapping.TextureBindings.AddDefaulted_GetRef();
		Binding.Output = AlbedoOutputName;
		Binding.TargetMaterialSlots.Add({ TEXT("Face"), TEXT("Skin") });
		Binding.TextureParameter = AlbedoParameterName;
		InConfigSet.Appearances.Add(OtherAlbedoAppearanceName, Appearance);
		return &ModelSettings;
	}

	/** A model of the first test kind with a stable name, so that its path and the source keys are the same in every session. */
	UCharacterEditTextureSynthesisToolTestConfig* GetOtherAlbedoModel()
	{
		const TCHAR* const Name = TEXT("CharacterEditTextureSynthesisToolOtherAlbedoModel");
		UCharacterEditTextureSynthesisToolTestConfig* Existing = FindObject<UCharacterEditTextureSynthesisToolTestConfig>(GetTransientPackage(), Name);
		return Existing ? Existing : NewObject<UCharacterEditTextureSynthesisToolTestConfig>(GetTransientPackage(), FName(Name));
	}
}

/** A different mapping requests a new output without loading the shared model again. */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCharacterTextureSynthesisMappingSwitchKeepsSessionTest,
	"CharacterCreationTools.TextureSynthesis.MappingSwitchKeepsSession",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FCharacterTextureSynthesisMappingSwitchKeepsSessionTest::RunTest(const FString& Parameters)
{
	using namespace UE::CharacterEditToolsEditor::TextureSynthesisToolTests;

	FScopedTestTransactionBuffer TransactionBuffer;
	if (!TestTrue(TEXT("Isolated transaction buffer available"), TransactionBuffer.IsValid()))
	{
		return false;
	}
	FScopedTestInputsRegistration Registration;
	FScopedSecondInputsRegistration SecondRegistration;
	const TStrongObjectPtr<UCharacterEditTextureSynthesisToolSecondTestConfig> SharedModel(NewObject<UCharacterEditTextureSynthesisToolSecondTestConfig>(GetTransientPackage()));
	FTestCharacter Character;
	Character.InputsStruct = FCharacterEditTextureSynthesisToolSecondTestInputs::StaticStruct();
	Character.ModelClass = UCharacterEditTextureSynthesisToolSecondTestConfig::StaticClass();
	Character.Create(SynthesisAppearanceName, FCharacterTextureSynthesisState(), FCharacterEditTextureSynthesisToolTestInputs(), AddSecondInputs,
		[&SharedModel](UCharacterMaterialEditConfigSet& InConfigSet)
		{
			InConfigSet.Appearances[SynthesisAppearanceName]->TextureSynthesis.Model = SharedModel.Get();
			UCharacterMaterialEditTextureSynthesisMappings* Mappings = CastChecked<UCharacterMaterialEditTextureSynthesisMappings>(InConfigSet.FindConfig(SkinConfigName)->Mappings[0]);
			Mappings->Mappings[0].TextureBindings[0].Output = NormalOutputName;
			AddSecondAppearance(InConfigSet, SharedModel.Get());
			Mappings->Mappings[1].InputsProperty = InputsPropertyName;
			Mappings->Mappings[1].TextureBindings.SetNum(1);
			Mappings->Mappings[1].TextureBindings[0].Output = CavityOutputName;
		});
	ON_SCOPE_EXIT
	{
		Character.Destroy();
	};

	TestEqual(TEXT("The first mapping requests its normal output"), Character.Log->LastRequestedOutputs, TArray<FName>({ NormalOutputName }));
	const int32 Initializations = Character.Log->NumModels;
	const int32 Requests = Character.Log->NumRequests;
	const TSharedPtr<FTextureSynthesisSession> Session = Character.TextureSynthesisTool->GetSession();

	Character.MaterialTool->SetActiveAppearance(SecondAppearanceName);
	Character.Settle();
	TestEqual(TEXT("Switching mapping entries keeps the session's model"), Character.Log->NumModels, Initializations);
	TestTrue(TEXT("The session is retained"), Character.TextureSynthesisTool->GetSession() == Session);
	TestEqual(TEXT("The second mapping requests its cavity output"), Character.Log->LastRequestedOutputs, TArray<FName>({ CavityOutputName }));
	TestEqual(TEXT("The mapping change makes a new output request"), Character.Log->NumRequests, Requests + 1);
	TestNotNull(TEXT("The new mapping's output is available"), Character.TextureSynthesisTool->GetTexture(CavityOutputName));
	return true;
}

/**
 * Two models that both make Albedo: each keeps its own stored albedo. Switching to the other model's appearance shows
 * none of the first model's albedo while its own is made, stores the new one next to the first, and switching back shows
 * the first model's albedo again without a request.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCharacterTextureSynthesisSameOutputTwoModelsTest,
	"CharacterCreationTools.TextureSynthesis.SameOutputTwoModels",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FCharacterTextureSynthesisSameOutputTwoModelsTest::RunTest(const FString& Parameters)
{
	using namespace UE::CharacterEditToolsEditor::TextureSynthesisToolTests;

	FScopedTestTransactionBuffer TransactionBuffer;
	if (!TestTrue(TEXT("Isolated transaction buffer available"), TransactionBuffer.IsValid()))
	{
		return false;
	}
	FScopedTestInputsRegistration Registration;
	const TStrongObjectPtr<UCharacterEditTextureSynthesisToolTestConfig> OtherModel(GetOtherAlbedoModel());
	FTestCharacter Character;
	Character.Create(SynthesisAppearanceName, FCharacterTextureSynthesisState(), FCharacterEditTextureSynthesisToolTestInputs(), {},
		[&OtherModel](UCharacterMaterialEditConfigSet& InConfigSet)
		{
			AddOtherAlbedoAppearance(InConfigSet, OtherModel.Get());
		});
	ON_SCOPE_EXIT
	{
		Character.Destroy();
	};

	const FCharacterEditTextureSynthesisToolTestInputs Inputs = FTestCharacter::MakeInputs(0.25f, 3);
	Character.Commit(Inputs);
	const FSoftObjectPath FirstModel = Character.GetModelPath();
	const FSoftObjectPath SecondModel(OtherModel.Get());
	const FCharacterTextureEntry* FirstAlbedo = Character.TextureSynthesisTool->GetCommittedState().Find(FirstModel, AlbedoOutputName, ECharacterTextureOrigin::Synthesized);
	const FString FirstKey = FirstAlbedo ? FirstAlbedo->SourceKey : FString();
	if (!TestFalse(TEXT("The first model's albedo is stored"), FirstKey.IsEmpty()))
	{
		return false;
	}
	UTexture* FirstTexture = Character.TextureSynthesisTool->GetTexture();

	// The other model: while its albedo is made, the first model's is not shown, and nothing of it is written.
	Character.Log->bAutoComplete = false;
	Character.MaterialTool->SetActiveAppearance(OtherAlbedoAppearanceName);
	Character.Settle();
	TestEqual(TEXT("A model change creates a new session"), Character.NumSessions, 2);
	TestNull(TEXT("The first model's albedo is not shown for the other model"), Character.TextureSynthesisTool->GetTexture());
	TestTrue(TEXT("The first model's albedo is not written to the slot"), Character.GetMaterialTexture() == nullptr || Character.GetMaterialTexture() != FirstTexture);
	TestTrue(TEXT("The other model has no stored albedo"), Character.TextureSynthesisTool->IsStoredTextureStale());
	if (!TestEqual(TEXT("The other model's albedo is requested"), Character.GetNumPendingRequests(), 1))
	{
		return false;
	}
	Character.CompleteRequest();
	Character.Log->bAutoComplete = true;
	const FCharacterTextureEntry* SecondAlbedo = Character.TextureSynthesisTool->GetCommittedState().Find(SecondModel, AlbedoOutputName, ECharacterTextureOrigin::Synthesized);
	TestTrue(TEXT("The other model's albedo is stored as its own"), SecondAlbedo && SecondAlbedo->SourceKey != FirstKey);
	FirstAlbedo = Character.TextureSynthesisTool->GetCommittedState().Find(FirstModel, AlbedoOutputName, ECharacterTextureOrigin::Synthesized);
	TestTrue(TEXT("The first model's albedo is not replaced"), FirstAlbedo && FirstAlbedo->SourceKey == FirstKey);
	TestEqual(TEXT("One albedo per model"), Character.TextureSynthesisTool->GetCommittedState().Textures.Num(), 2);

	// Back: the first model's own albedo is current.
	const int32 RequestsBeforeBack = Character.Log->NumRequests;
	Character.MaterialTool->SetActiveAppearance(SynthesisAppearanceName);
	Character.Settle();
	TestEqual(TEXT("Switching back needs no request"), Character.Log->NumRequests, RequestsBeforeBack);
	TestFalse(TEXT("The first model's albedo is current"), Character.TextureSynthesisTool->IsStoredTextureStale());
	TestTrue(TEXT("The first model's albedo is written to the slot"), Character.TextureSynthesisTool->GetTexture() && Character.GetMaterialTexture() == Character.TextureSynthesisTool->GetTexture());
	return true;
}

/**
 * The bindings and the inputs property of an active appearance, edited in place, change what is requested though not the
 * pixels: a binding of an output that is not stored yet requests it at once, with the session kept.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCharacterTextureSynthesisBindingAddedTest,
	"CharacterCreationTools.TextureSynthesis.BindingAdded",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FCharacterTextureSynthesisBindingAddedTest::RunTest(const FString& Parameters)
{
	using namespace UE::CharacterEditToolsEditor::TextureSynthesisToolTests;

	FScopedTestTransactionBuffer TransactionBuffer;
	if (!TestTrue(TEXT("Isolated transaction buffer available"), TransactionBuffer.IsValid()))
	{
		return false;
	}
	FScopedTestInputsRegistration Registration;
	FScopedSecondInputsRegistration SecondRegistration;
	const TStrongObjectPtr<UCharacterEditTextureSynthesisToolSecondTestConfig> SecondModel(NewObject<UCharacterEditTextureSynthesisToolSecondTestConfig>(GetTransientPackage()));
	FTestCharacter Character;
	Character.Create(PlainAppearanceName, FCharacterTextureSynthesisState(), FCharacterEditTextureSynthesisToolTestInputs(), AddSecondInputs,
		[&SecondModel](UCharacterMaterialEditConfigSet& InConfigSet)
		{
			AddSecondAppearance(InConfigSet, SecondModel.Get());
			UCharacterMaterialEditTextureSynthesisMappings* Mappings = CastChecked<UCharacterMaterialEditTextureSynthesisMappings>(InConfigSet.FindConfig(SkinConfigName)->Mappings[0]);
			Mappings->Mappings[1].TextureBindings.SetNum(1);
		});
	ON_SCOPE_EXIT
	{
		Character.Destroy();
	};

	Character.MaterialTool->SetActiveAppearance(SecondAppearanceName);
	Character.Settle();
	TestEqual(TEXT("Only the bound normal map is requested"), Character.Log->LastRequestedOutputs, TArray<FName>({ NormalOutputName }));
	TestNull(TEXT("No cavity map is shown"), Character.TextureSynthesisTool->GetTexture(CavityOutputName));
	const int32 Initializations = Character.Log->NumModels;
	const int32 Requests = Character.Log->NumRequests;

	FCharacterTextureSynthesisBinding& Cavity = Character.Mappings->Mappings[1].TextureBindings.AddDefaulted_GetRef();
	Cavity.Output = CavityOutputName;
	Cavity.TargetMaterialSlots.Add({ TEXT("Face"), TEXT("Skin") });
	Cavity.TextureParameter = CavityParameterName;
	Character.MaterialTool->ApplyToTargets();
	Character.Settle();
	TestEqual(TEXT("A binding edit keeps the session"), Character.Log->NumModels, Initializations);
	TestEqual(TEXT("The new output is requested at once"), Character.Log->NumRequests, Requests + 1);
	TestEqual(TEXT("The request names both bound outputs"), Character.Log->LastRequestedOutputs, TArray<FName>({ NormalOutputName, CavityOutputName }));
	TestNotNull(TEXT("The cavity map is shown"), Character.TextureSynthesisTool->GetTexture(CavityOutputName));
	TestFalse(TEXT("The stored maps are current"), Character.TextureSynthesisTool->IsStoredTextureStale());

	const int32 RequestsAfter = Character.Log->NumRequests;
	Character.MaterialTool->ApplyToTargets();
	Character.Settle();
	TestEqual(TEXT("Nothing more is requested while the bindings stay"), Character.Log->NumRequests, RequestsAfter);
	return true;
}


/**
 * A model change while a request of the old model is in flight: the old session is released, its result is dropped and
 * nothing of it is shown, stored or written, and the new session makes its own request.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCharacterTextureSynthesisModelChangeInFlightTest,
	"CharacterCreationTools.TextureSynthesis.ModelChangeInFlight",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FCharacterTextureSynthesisModelChangeInFlightTest::RunTest(const FString& Parameters)
{
	using namespace UE::CharacterEditToolsEditor::TextureSynthesisToolTests;
	using UE::CharacterEditToolsEditor::Tests::FLatentTestSteps;

	struct FState
	{
		TUniquePtr<FScopedTestTransactionBuffer> TransactionBuffer;
		TUniquePtr<FScopedTestInputsRegistration> Registration;
		TUniquePtr<FScopedSecondInputsRegistration> SecondRegistration;
		TStrongObjectPtr<UCharacterEditTextureSynthesisToolSecondTestConfig> SecondModel;
		TSharedPtr<FTestCharacter> Character;
		FString StoredKey;
		int32 CommitsBefore = 0;
	};
	const TSharedRef<FState> State = MakeShared<FState>();
	const TSharedRef<FLatentTestSteps> Steps = MakeShared<FLatentTestSteps>(*this);
	Steps->Finally([State]
	{
		if (State->Character)
		{
			State->Character->Destroy();
		}
		State->Character.Reset();
		State->SecondRegistration.Reset();
		State->Registration.Reset();
		State->TransactionBuffer.Reset();
	});

	State->TransactionBuffer = MakeUnique<FScopedTestTransactionBuffer>();
	if (!TestTrue(TEXT("Isolated transaction buffer available"), State->TransactionBuffer->IsValid()))
	{
		return false;
	}
	State->Registration = MakeUnique<FScopedTestInputsRegistration>();
	State->SecondRegistration = MakeUnique<FScopedSecondInputsRegistration>();
	State->SecondModel.Reset(NewObject<UCharacterEditTextureSynthesisToolSecondTestConfig>(GetTransientPackage()));
	State->Character = MakeShared<FTestCharacter>();
	FTestCharacter& Character = *State->Character;
	UCharacterEditTextureSynthesisToolSecondTestConfig* SecondModel = State->SecondModel.Get();
	Character.Create(SynthesisAppearanceName, FCharacterTextureSynthesisState(), FCharacterEditTextureSynthesisToolTestInputs(), AddSecondInputs,
		[SecondModel](UCharacterMaterialEditConfigSet& InConfigSet)
		{
			AddSecondAppearance(InConfigSet, SecondModel);
		});

	// The initial inputs' albedo is made on open; the commit's is left in flight.
	State->StoredKey = Character.FindStored() ? Character.FindStored()->SourceKey : FString();
	TestFalse(TEXT("The initial inputs' albedo is stored"), State->StoredKey.IsEmpty());
	Character.Log->bAutoComplete = false;
	Character.Commit(FTestCharacter::MakeInputs(0.75f, 5));
	State->CommitsBefore = Character.TextureSynthesisCommits;
	if (!TestEqual(TEXT("The first model's request is in flight"), Character.GetNumPendingRequests(), 1))
	{
		return false;
	}
	const TWeakPtr<FTextureSynthesisSession> FirstSession = Character.GetSession();
	const int32 RequestsBefore = Character.Log->NumRequests;

	Character.MaterialTool->SetActiveAppearance(SecondAppearanceName);
	Character.Settle();
	TestFalse(TEXT("The first model's session is released with its request"), FirstSession.IsValid());
	TestEqual(TEXT("The new session makes one request"), Character.Log->NumRequests, RequestsBefore + 1);
	TestEqual(TEXT("It requests the second model's outputs"), Character.Log->LastRequestedOutputs, TArray<FName>({ NormalOutputName, CavityOutputName }));

	Steps->WaitFor(0.1)
		.Do([this, State]
		{
			FTestCharacter& Character = *State->Character;
			TestNull(TEXT("No albedo is shown"), Character.TextureSynthesisTool->GetTexture(AlbedoOutputName));
			TestNull(TEXT("No albedo is written to the slot"), Character.GetMaterialTexture());
			TestEqual(TEXT("The first model's stored albedo is not replaced by the dropped request"), Character.FindStored() ? Character.FindStored()->SourceKey : FString(), State->StoredKey);
			TestEqual(TEXT("Nothing is stored for the dropped request"), Character.TextureSynthesisCommits, State->CommitsBefore);

			Character.CompleteRequest();
			TestNotNull(TEXT("The second model's normal map is shown"), Character.TextureSynthesisTool->GetTexture(NormalOutputName));
			TestEqual(TEXT("The second model's maps are stored next to the first model's albedo"), Character.TextureSynthesisTool->GetCommittedState().Textures.Num(), 3);
		});
	FLatentTestSteps::Enqueue(Steps);
	return true;
}

/**
 * FTextureSynthesisSession loading again with other model options while one request runs and another waits: the
 * waiting one fails at once and the running one when the new model arrives, each with its message, and the session is
 * ready with the new model afterwards.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCharacterTextureSynthesisSessionReloadInFlightTest,
	"CharacterCreationTools.TextureSynthesis.SessionReloadInFlight",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FCharacterTextureSynthesisSessionReloadInFlightTest::RunTest(const FString& Parameters)
{
	using namespace UE::CharacterEditToolsEditor::TextureSynthesisToolTests;
	using UE::CharacterEditToolsEditor::Tests::FLatentTestSteps;

	if (!UE::TextureSynthesis::GetModelSourceOverride().IsEmpty())
	{
		AddInfo(TEXT("A process-wide model override is set, which every session loads; skipping."));
		return true;
	}

	struct FState
	{
		TStrongObjectPtr<UCharacterEditTextureSynthesisToolSecondTestConfig> SecondModel;
		FCharacterTextureSynthesisModelSettings Settings;
		TSharedPtr<FTextureSynthesisSession> Session;
		TFuture<FText> Initialized;
		TFuture<FText> Reinitialized;
		TFuture<FTextureSynthesisResult> Running;
		TFuture<FTextureSynthesisResult> After;
	};
	const TSharedRef<FState> State = MakeShared<FState>();

	FString Error;
	State->SecondModel.Reset(NewObject<UCharacterEditTextureSynthesisToolSecondTestConfig>(GetTransientPackage()));
	if (!TestTrue(FString::Printf(TEXT("The fake model imports (%s)"), *Error), State->SecondModel->ImportFakeModel(TEXT("v1"), Error)))
	{
		return false;
	}
	State->Settings.Model = State->SecondModel.Get();
		State->Settings.Options.InitializeAs<FCharacterEditTextureSynthesisToolTestOptions>();

	State->Session = FTextureSynthesisSession::Create();
	State->Initialized = StartLoad(*State->Session, State->Settings);
	// The core ticker runs every frame, so the running request is made slow enough that the old model cannot finish it
	// before the new model arrives (a model load takes milliseconds); the session drops it without waiting for its task.
	GetFakeModelLog().RequestSeconds = 5.0f;

	const TSharedRef<FLatentTestSteps> Steps = MakeShared<FLatentTestSteps>(*this);
	Steps->WaitUntil(TEXT("the session loads"), [State] { return State->Initialized.IsReady(); }, 10.0)
		.Then([this, State]
		{
			if (!TestTrue(FString::Printf(TEXT("The session loads the model (%s)"), *State->Initialized.Get().ToString()), State->Initialized.Get().IsEmpty()))
			{
				return false;
			}
			const FCharacterEditTextureSynthesisToolSecondTestInputs Inputs;
			State->Running = State->Session->StartTextureSynthesisRequestAsync(FConstStructView::Make(Inputs), TArray<FName>({ NormalOutputName }));
			return true;
		})
		.WaitUntil(TEXT("the first request runs"), [State] { return State->Session->IsRequestRunning(); }, 10.0)
		.Then([this, State]
		{
			FTextureSynthesisSession& Session = *State->Session;
			if (!TestTrue(TEXT("The first request runs"), Session.IsRequestRunning()))
			{
				return false;
			}
			FCharacterEditTextureSynthesisToolSecondTestInputs Inputs;
			Inputs.FaceTextureIndex = 1;
			TFuture<FTextureSynthesisResult> Waiting = Session.StartTextureSynthesisRequestAsync(FConstStructView::Make(Inputs), TArray<FName>({ NormalOutputName }));

			State->Settings.Options.GetMutable<FCharacterEditTextureSynthesisToolTestOptions>().Detail = 2;
			State->Reinitialized = StartLoad(Session, State->Settings);
			TestTrue(TEXT("The waiting request fails at once"), Waiting.IsReady() && !Waiting.Get().IsValid()
				&& Waiting.Get().Error.ToString() == TEXT("The texture synthesis session loads another model"));
			TestFalse(TEXT("The running request waits for the new model"), State->Running.IsReady());
			TestFalse(TEXT("The session is not ready while it loads"), Session.IsReady());
			return true;
		})
		.WaitUntil(TEXT("the session loads again"), [State] { return State->Reinitialized.IsReady(); }, 10.0)
		.Then([this, State]
		{
			FTextureSynthesisSession& Session = *State->Session;
			if (!TestTrue(FString::Printf(TEXT("The session loads the model with the new options (%s)"), *State->Reinitialized.Get().ToString()), State->Reinitialized.Get().IsEmpty()))
			{
				return false;
			}
			TestTrue(TEXT("The running request fails when the new model arrives"), State->Running.IsReady() && !State->Running.Get().IsValid()
				&& State->Running.Get().Error.ToString() == TEXT("The texture synthesis model was loaded again while the request ran"));
			TestTrue(TEXT("The session is ready with the new model"), Session.IsReady() && Session.GetModelVersion() == TEXT("fake-v1"));

			GetFakeModelLog().RequestSeconds = 0.0f;
			FCharacterEditTextureSynthesisToolSecondTestInputs Inputs;
			Inputs.FaceTextureIndex = 1;
			State->After = Session.StartTextureSynthesisRequestAsync(FConstStructView::Make(Inputs), TArray<FName>({ NormalOutputName }));
			return true;
		})
		.WaitUntil(TEXT("a request after the reload completes"), [State] { return State->After.IsReady(); }, 10.0)
		.Do([this, State]
		{
			TestTrue(TEXT("A request after the reload completes"), State->After.Get().IsValid());
		})
		.Finally([State]
		{
			GetFakeModelLog().RequestSeconds = 0.0f;
			State->Session.Reset();
		});
	FLatentTestSteps::Enqueue(Steps);
	return true;
}

/**
 * The test model kinds stay out of the editor's class pickers (HideDropdown), so the startup registration of model kind
 * rows skips them; RegisterDefaultRows registers the property rows of a kind's inputs once, keeps a kind's own builder,
 * and a builder registered afterwards replaces the default rows.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCharacterTextureSynthesisModelKindRowsTest,
	"CharacterCreationTools.TextureSynthesis.ModelKindRows",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FCharacterTextureSynthesisModelKindRowsTest::RunTest(const FString& Parameters)
{
	for (const UClass* TestKind : { UCharacterEditTextureSynthesisToolTestConfig::StaticClass(), UCharacterEditTextureSynthesisToolSecondTestConfig::StaticClass(),
		UCharacterEditTextureSynthesisToolStylizedTestConfig::StaticClass() })
	{
		TestTrue(FString::Printf(TEXT("%s is hidden from the class pickers"), *TestKind->GetName()), TestKind->HasAnyClassFlags(CLASS_HideDropDown));
	}

	FCharacterTextureSynthesisInputsRowRegistry& Registry = FCharacterTextureSynthesisInputsRowRegistry::Get();
	const UScriptStruct* TestInputs = FCharacterEditTextureSynthesisToolTestInputs::StaticStruct();
	TestFalse(TEXT("The hidden test kind's inputs are not registered at startup"), Registry.IsRegistered(TestInputs));
	TestNotNull(TEXT("The stylized inputs have their pickers"), Registry.FindBuilder(FStylizedTextureSynthesisInputs::StaticStruct()));
	ON_SCOPE_EXIT
	{
		Registry.Unregister(TestInputs);
	};

	const TArray<const UScriptStruct*> Registered = Registry.RegisterDefaultRows({ UCharacterEditTextureSynthesisToolTestConfig::StaticClass(), UStylizedTextureSynthesisConfig::StaticClass(),
		UTextureSynthesisConfig::StaticClass() });
	TestEqual(TEXT("Only the kind without rows is registered"), Registered, TArray<const UScriptStruct*>({ TestInputs }));
	TestTrue(TEXT("Its inputs are drawn by their property rows"), Registry.IsRegistered(TestInputs) && Registry.FindBuilder(TestInputs) == nullptr);
	TestNotNull(TEXT("The stylized pickers are kept"), Registry.FindBuilder(FStylizedTextureSynthesisInputs::StaticStruct()));
	TestTrue(TEXT("A second pass registers nothing"), Registry.RegisterDefaultRows({ UCharacterEditTextureSynthesisToolTestConfig::StaticClass() }).IsEmpty());

	Registry.Register(TestInputs, [](const FCharacterTextureSynthesisInputsRowArgs&) {});
	TestNotNull(TEXT("A builder registered afterwards replaces the default rows"), Registry.FindBuilder(TestInputs));
	return true;
}

namespace UE::CharacterEditToolsEditor::TextureSynthesisToolTests
{
	/** The second test model with a fake model imported, and settings that name it. */
	struct FGenericModelSetup
	{
		TStrongObjectPtr<UCharacterEditTextureSynthesisToolSecondTestConfig> Model;
		FCharacterTextureSynthesisModelSettings Settings;

		bool Create(FAutomationTestBase& InTest)
		{
			FString Error;
			Model.Reset(NewObject<UCharacterEditTextureSynthesisToolSecondTestConfig>(GetTransientPackage()));
			if (!InTest.TestTrue(TEXT("The fake model imports"), Model->ImportFakeModel(TEXT("v1"), Error)))
			{
				InTest.AddError(Error);
				return false;
			}
			Settings.Model = Model.Get();
			Settings.Options.InitializeAs<FCharacterEditTextureSynthesisToolTestOptions>();
			return true;
		}
	};
}

/**
 * FTextureSynthesisSession with a model that refuses a request after the session's own checks passed: the request's
 * future completes with the model's error (its promise is never destroyed unset), the session stays ready, and the next
 * request runs.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCharacterTextureSynthesisSessionRequestRefusedTest,
	"CharacterCreationTools.TextureSynthesis.SessionRequestRefused",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FCharacterTextureSynthesisSessionRequestRefusedTest::RunTest(const FString& Parameters)
{
	using namespace UE::CharacterEditToolsEditor::TextureSynthesisToolTests;
	using UE::CharacterEditToolsEditor::Tests::FLatentTestSteps;

	if (!UE::TextureSynthesis::GetModelSourceOverride().IsEmpty())
	{
		AddInfo(TEXT("A process-wide model override is set, which every session loads; skipping."));
		return true;
	}

	struct FState
	{
		FGenericModelSetup Setup;
		TSharedPtr<FTextureSynthesisSession> Session;
		TFuture<FText> Initialized;
		TFuture<FTextureSynthesisResult> Refused;
		TFuture<FTextureSynthesisResult> Accepted;
	};
	const TSharedRef<FState> State = MakeShared<FState>();
	if (!State->Setup.Create(*this))
	{
		return false;
	}
	State->Session = FTextureSynthesisSession::Create();
	State->Initialized = StartLoad(*State->Session, State->Setup.Settings);
	AddExpectedMessage(TEXT("failed to start: The fake model refuses requests."), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 1);

	const TSharedRef<FLatentTestSteps> Steps = MakeShared<FLatentTestSteps>(*this);
	Steps->WaitUntil(TEXT("the session loads"), [State] { return State->Initialized.IsReady(); })
		.Then([this, State]
		{
			if (!TestTrue(FString::Printf(TEXT("The session loads the model (%s)"), *State->Initialized.Get().ToString()), State->Initialized.Get().IsEmpty()))
			{
				return false;
			}
			GetFakeModelLog().bRefuseRequests = true;
			const FCharacterEditTextureSynthesisToolSecondTestInputs Inputs;
			State->Refused = State->Session->StartTextureSynthesisRequestAsync(FConstStructView::Make(Inputs), TArray<FName>({ NormalOutputName }));
			return true;
		})
		.WaitUntil(TEXT("the refused request completes"), [State] { return State->Refused.IsReady(); })
		.Do([this, State]
		{
			TestEqual(TEXT("The refused request completes with the model's error"), State->Refused.Get().Error.ToString(),
				FString(TEXT("Texture synthesis failed: The fake model refuses requests.")));
			TestTrue(TEXT("The session stays ready"), State->Session->IsReady());
			TestFalse(TEXT("No request runs"), State->Session->IsRequestRunning());
			GetFakeModelLog().bRefuseRequests = false;
			FCharacterEditTextureSynthesisToolSecondTestInputs Inputs;
			Inputs.FaceTextureIndex = 2;
			State->Accepted = State->Session->StartTextureSynthesisRequestAsync(FConstStructView::Make(Inputs), TArray<FName>({ NormalOutputName }));
		})
		.WaitUntil(TEXT("the next request completes"), [State] { return State->Accepted.IsReady(); })
		.Do([this, State]
		{
			TestTrue(FString::Printf(TEXT("The next request makes its texture (%s)"), *State->Accepted.Get().Error.ToString()), State->Accepted.Get().IsValid());
		})
		.Finally([State]
		{
			GetFakeModelLog().bRefuseRequests = false;
			State->Session.Reset();
		});
	FLatentTestSteps::Enqueue(Steps);
	return true;
}

/**
 * Shutdown of FTextureSynthesisSession with a request running on its task: the request's future completes with an error
 * at once, the task has ended when Shutdown returns (the fake model does not render, so it is waited for also without a
 * rendering thread), and the session serves nothing more. The texture synthesis tool's ShutdownSession (a host at engine exit)
 * ends the running request the same way, and creates no other session afterwards.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCharacterTextureSynthesisSessionShutdownTest,
	"CharacterCreationTools.TextureSynthesis.SessionShutdown",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FCharacterTextureSynthesisSessionShutdownTest::RunTest(const FString& Parameters)
{
	using namespace UE::CharacterEditToolsEditor::TextureSynthesisToolTests;
	using UE::CharacterEditToolsEditor::Tests::FLatentTestSteps;

	if (!UE::TextureSynthesis::GetModelSourceOverride().IsEmpty())
	{
		AddInfo(TEXT("A process-wide model override is set, which every session loads; skipping."));
		return true;
	}
	struct FState
	{
		FGenericModelSetup Setup;
		TSharedPtr<FTextureSynthesisSession> Session;
		TFuture<FText> Initialized;
		TFuture<FTextureSynthesisResult> Running;
		TUniquePtr<FScopedTestTransactionBuffer> TransactionBuffer;
		TUniquePtr<FScopedTestInputsRegistration> Registration;
		TUniquePtr<FScopedSecondInputsRegistration> SecondRegistration;
		TSharedPtr<FTestCharacter> Character;
	};
	const TSharedRef<FState> State = MakeShared<FState>();
	if (!State->Setup.Create(*this))
	{
		return false;
	}
	State->Session = FTextureSynthesisSession::Create();
	State->Initialized = StartLoad(*State->Session, State->Setup.Settings);
	GetFakeModelLog().RequestSeconds = 0.5f;

	const TSharedRef<FLatentTestSteps> Steps = MakeShared<FLatentTestSteps>(*this);
	Steps->WaitUntil(TEXT("the session loads"), [State] { return State->Initialized.IsReady(); })
		.Then([this, State]
		{
			if (!TestTrue(FString::Printf(TEXT("The session loads the model (%s)"), *State->Initialized.Get().ToString()), State->Initialized.Get().IsEmpty()))
			{
				return false;
			}
			const FCharacterEditTextureSynthesisToolSecondTestInputs Inputs;
			State->Running = State->Session->StartTextureSynthesisRequestAsync(FConstStructView::Make(Inputs), TArray<FName>({ NormalOutputName }));
			return true;
		})
		.WaitUntil(TEXT("the request runs on its task"), [State] { return State->Session->IsRequestRunning(); })
		.Do([this, State]
		{
			const TSharedPtr<UE::TextureSynthesis::FTextureRequestTask> Task = GetFakeModelLog().LastRequest.Pin();
			TestTrue(TEXT("The request's task still runs"), Task.IsValid() && !Task->IsDone());
			State->Session->Shutdown();
			TestTrue(TEXT("Shutdown waits until the running request's task ends"), Task.IsValid() && Task->IsDone());
			TestTrue(TEXT("The running request completes with an error"), State->Running.IsReady() && !State->Running.Get().IsValid()
				&& State->Running.Get().Error.ToString() == TEXT("The texture synthesis session was shut down"));
			TestFalse(TEXT("The session is no longer ready"), State->Session->IsReady() || State->Session->IsRequestRunning());
			TFuture<FText> Again = StartLoad(*State->Session, State->Setup.Settings);
			TestTrue(TEXT("A shut-down session initializes no more"), Again.IsReady() && Again.Get().ToString() == TEXT("The texture synthesis session was shut down"));
			State->Session.Reset();

			// The tool with that model kind, on an appearance of the second model, which needs no head.
			State->TransactionBuffer = MakeUnique<FScopedTestTransactionBuffer>();
			State->Registration = MakeUnique<FScopedTestInputsRegistration>();
			State->SecondRegistration = MakeUnique<FScopedSecondInputsRegistration>();
			State->Character = MakeShared<FTestCharacter>();
			State->Character->bSetHeadMesh = false;
			UCharacterEditTextureSynthesisToolSecondTestConfig* Model = State->Setup.Model.Get();
			State->Character->Create(PlainAppearanceName, FCharacterTextureSynthesisState(), FCharacterEditTextureSynthesisToolTestInputs(), AddSecondInputs,
				[Model](UCharacterMaterialEditConfigSet& InConfigSet)
				{
					AddSecondAppearance(InConfigSet, Model);
				});
			State->Character->Log->RequestSeconds = 0.5f;
			State->Character->MaterialTool->SetActiveAppearance(SecondAppearanceName);
		})
		.WaitUntil(TEXT("the tool's session runs a request"), [State]
		{
			const TSharedPtr<FTextureSynthesisSession> Session = State->Character->TextureSynthesisTool->GetSession();
			return Session && Session->IsRequestRunning();
		})
		.Do([this, State]
		{
			const TSharedPtr<UE::TextureSynthesis::FTextureRequestTask> Task = State->Character->Log->LastRequest.Pin();
			State->Character->TextureSynthesisTool->ShutdownSession();
			TestTrue(TEXT("ShutdownSession waits until the running request's task ends"), Task.IsValid() && Task->IsDone());
			TestFalse(TEXT("ShutdownSession releases the session"), State->Character->TextureSynthesisTool->GetSession().IsValid());
			State->Character->MaterialTool->SetActiveAppearance(PlainAppearanceName);
			State->Character->MaterialTool->SetActiveAppearance(SecondAppearanceName);
			TestFalse(TEXT("After ShutdownSession an appearance change creates no session"), State->Character->TextureSynthesisTool->GetSession().IsValid());
		})
		.Finally([State]
		{
			GetFakeModelLog().RequestSeconds = 0.0f;
			State->Session.Reset();
			if (State->Character)
			{
				State->Character->Destroy();
			}
			State->Character.Reset();
			State->SecondRegistration.Reset();
			State->Registration.Reset();
			State->TransactionBuffer.Reset();
		});
	FLatentTestSteps::Enqueue(Steps);
	return true;
}

/**
 * Source keys and the settings hash of a model kind whose inputs and options reference objects: they hash the references
 * by path (no assert of a plain memory writer), so equal values give equal keys and another object another key.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCharacterTextureSynthesisObjectReferenceKeysTest,
	"CharacterCreationTools.TextureSynthesis.ObjectReferenceKeys",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FCharacterTextureSynthesisObjectReferenceKeysTest::RunTest(const FString& Parameters)
{
	using namespace UE::CharacterEditToolsEditor::TextureSynthesisToolTests;

	FScopedTestTransactionBuffer TransactionBuffer;
	if (!TestTrue(TEXT("Isolated transaction buffer available"), TransactionBuffer.IsValid()))
	{
		return false;
	}
	FScopedTestInputsRegistration Registration;
	FTestCharacter Character;
	Character.Create(SynthesisAppearanceName);
	ON_SCOPE_EXIT
	{
		Character.Destroy();
	};
	if (!TestTrue(TEXT("The session is ready"), Character.TextureSynthesisTool->IsModelReady()))
	{
		return false;
	}

	const TStrongObjectPtr<UObject> First(NewObject<UCharacterEditTextureSynthesisToolTestAsset>(GetTransientPackage()));
	const TStrongObjectPtr<UObject> Second(NewObject<UCharacterEditTextureSynthesisToolTestAsset>(GetTransientPackage()));
	FCharacterEditTextureSynthesisToolObjectTestInputs Inputs;
	Inputs.Reference = First.Get();
	Inputs.SoftReference = Second.Get();
	Inputs.Label = TEXT("Label");
	const FString Key = Character.TextureSynthesisTool->MakeSourceKey(FConstStructView::Make(Inputs));
	TestFalse(TEXT("Inputs with object references have a source key"), Key.IsEmpty());
	TestEqual(TEXT("Equal inputs have the same key"), Character.TextureSynthesisTool->MakeSourceKey(FConstStructView::Make(FCharacterEditTextureSynthesisToolObjectTestInputs(Inputs))), Key);
	Inputs.Reference = Second.Get();
	TestNotEqual(TEXT("Another referenced object gives another key"), Character.TextureSynthesisTool->MakeSourceKey(FConstStructView::Make(Inputs)), Key);
	Inputs.Reference = First.Get();
	Inputs.SoftReference = First.Get();
	TestNotEqual(TEXT("Another soft reference gives another key"), Character.TextureSynthesisTool->MakeSourceKey(FConstStructView::Make(Inputs)), Key);

	FCharacterEditTextureSynthesisToolObjectTestOptions Options;
	Options.Reference = First.Get();
	Character.ModelSettings->Options.InitializeAs<FCharacterEditTextureSynthesisToolObjectTestOptions>(Options);
	const FBlake3Hash OptionsHash = Character.ModelSettings->HashSynthesisInputs();
	TestEqual(TEXT("Equal options hash the same"), Character.ModelSettings->HashSynthesisInputs(), OptionsHash);
	Character.ModelSettings->Options.GetMutable<FCharacterEditTextureSynthesisToolObjectTestOptions>().Reference = Second.Get();
	TestNotEqual(TEXT("Options that reference another object hash differently"), Character.ModelSettings->HashSynthesisInputs(), OptionsHash);
	Character.ModelSettings->Options.InitializeAs<FCharacterEditTextureSynthesisToolTestOptions>();

	// The keys stored before keep matching: for the stylized inputs and options (no object references) the proxy writes
	// the bytes the plain memory writer wrote.
	FStylizedTextureSynthesisInputs StylizedInputs;
	StylizedInputs.SkinColor = MakeFakePickerColor(EColorPicker::SkinTone, 17, FVector2f(0.5f, 0.5f));
	StylizedInputs.LipColor = MakeFakePickerColor(EColorPicker::LipColor, 50, FVector2f(0.25f, 0.5f));
	StylizedInputs.FaceTextureIndex = 9;
	FStylizedTextureSynthesisOptions StylizedOptions;
	StylizedOptions.HeadLayout = EStylizedTextureSynthesisHeadLayout::FNv2;
	for (const FConstStructView Value : { FConstStructView::Make(StylizedInputs), FConstStructView::Make(StylizedOptions) })
	{
		TArray<uint8> PlainBytes;
		FMemoryWriter PlainWriter(PlainBytes);
		Value.GetScriptStruct()->SerializeBin(PlainWriter, const_cast<uint8*>(Value.GetMemory()));
		TArray<uint8> ProxyBytes;
		FMemoryWriter ProxyMemoryWriter(ProxyBytes);
		FObjectAndNameAsStringProxyArchive ProxyWriter(ProxyMemoryWriter, /*bInLoadIfFindFails*/ false);
		Value.GetScriptStruct()->SerializeBin(ProxyWriter, const_cast<uint8*>(Value.GetMemory()));
		TestTrue(FString::Printf(TEXT("%s hashes the bytes it hashed before"), *Value.GetScriptStruct()->GetName()), PlainBytes == ProxyBytes);
	}
	return true;
}

/**
 * A model asset that is not loaded is loaded asynchronously, never on the game thread's call: the texture synthesis tool
 * starts its session's load only once the asset load has ended, and a model asset that does not load fails it with the
 * reason. A model that does not load is remembered, so that later calls neither load nor wait again, and its settings
 * then fail at once with the reason.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCharacterTextureSynthesisAsyncModelLoadTest,
	"CharacterCreationTools.TextureSynthesis.AsyncModelLoad",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FCharacterTextureSynthesisAsyncModelLoadTest::RunTest(const FString& Parameters)
{
	using namespace UE::CharacterEditToolsEditor::TextureSynthesisToolTests;
	using UE::CharacterEditToolsEditor::Tests::FLatentTestSteps;

	struct FState
	{
		TUniquePtr<FScopedTestTransactionBuffer> TransactionBuffer;
		TUniquePtr<FScopedTestInputsRegistration> Registration;
		TSharedPtr<FTestCharacter> Character;
		int32 InitializationsBefore = 0;
		TSharedPtr<FTextureSynthesisSession> Session;
		TFuture<FText> Initialized;
	};
	const TSharedRef<FState> State = MakeShared<FState>();
	State->TransactionBuffer = MakeUnique<FScopedTestTransactionBuffer>();
	if (!TestTrue(TEXT("Isolated transaction buffer available"), State->TransactionBuffer->IsValid()))
	{
		return false;
	}
	State->Registration = MakeUnique<FScopedTestInputsRegistration>();
	State->Character = MakeShared<FTestCharacter>();
	State->Character->Create(PlainAppearanceName);

	// A path no package backs: it is not loaded, so the first use loads it asynchronously, and the load fails.
	const FString MissingModel = FString::Printf(TEXT("/CharacterCreationTools/Tests/DA_MissingModel_%s.DA_MissingModel_%s"),
		*FGuid::NewGuid().ToString(EGuidFormats::Digits), *FGuid::NewGuid().ToString(EGuidFormats::Digits));
	State->Character->ModelSettings->Model = TSoftObjectPtr<UTextureSynthesisConfig>(FSoftObjectPath(MissingModel));
	AddExpectedMessage(TEXT("does not load"), EAutomationExpectedMessageFlags::Contains, 0);
	State->InitializationsBefore = State->Character->Log->NumModels;
	State->Character->MaterialTool->SetActiveAppearance(SynthesisAppearanceName);
	TestTrue(TEXT("The tool is active"), State->Character->TextureSynthesisTool->IsActive());
	TestTrue(TEXT("The model is not loaded on the call"), State->Character->ModelSettings->IsModelLoadPending() || State->Character->ModelSettings->HasModelLoadFailed());
	if (State->Character->ModelSettings->IsModelLoadPending())
	{
		TestEqual(TEXT("The session does not load while the model asset loads"), State->Character->Log->NumModels, State->InitializationsBefore);
		TestTrue(TEXT("No error is reported while the model asset loads"), State->Character->TextureSynthesisTool->GetModelError().IsEmpty());
	}

	const TSharedRef<FLatentTestSteps> Steps = MakeShared<FLatentTestSteps>(*this);
	Steps->WaitUntil(TEXT("the model load ends"), [State] { return State->Character->ModelSettings->HasModelLoadFailed(); })
		.WaitUntil(TEXT("the tool reports the model asset's failed load once it ended"), [State]
		{
			return !State->Character->TextureSynthesisTool->GetModelError().IsEmpty();
		})
		.Do([this, State]
		{
			bool bCalledAtOnce = false;
			State->Character->ModelSettings->LoadModelAsync([&bCalledAtOnce](const UTextureSynthesisConfig* InModel)
			{
				bCalledAtOnce = InModel == nullptr;
			});
			TestTrue(TEXT("A model that failed to load is not loaded again: the callback runs at once, with null"), bCalledAtOnce);
			TestNull(TEXT("LoadModel does not retry a failed model either"), State->Character->ModelSettings->LoadModel());

			State->Session = FTextureSynthesisSession::Create();
			State->Initialized = StartLoad(*State->Session, *State->Character->ModelSettings);
			TestTrue(TEXT("The tool says why its model does not load"), State->Character->TextureSynthesisTool->GetModelError().ToString().Contains(TEXT("does not load")));
			TestEqual(TEXT("No model of the asset is made"), State->Character->Log->NumModels, State->InitializationsBefore);
			TestTrue(TEXT("The settings fail at once for a model that does not load"), State->Initialized.IsReady()
				&& State->Initialized.Get().ToString().Contains(TEXT("does not load")));
		})
		.Finally([State]
		{
			State->Session.Reset();
			if (State->Character)
			{
				State->Character->Destroy();
			}
			State->Character.Reset();
			State->Registration.Reset();
			State->TransactionBuffer.Reset();
		});
	FLatentTestSteps::Enqueue(Steps);
	return true;
}

/**
 * Undo after a drag of the picker: the drag's transaction opened before its first preview, so undo restores the inputs from
 * before the drag on the edited object and in the material edit tool, and redo brings the released values back.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCharacterTextureSynthesisInputsDragUndoTest,
	"CharacterCreationTools.TextureSynthesis.InputsDragUndo",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FCharacterTextureSynthesisInputsDragUndoTest::RunTest(const FString& Parameters)
{
	using namespace UE::CharacterEditToolsEditor::TextureSynthesisToolTests;

	if (!FSlateApplication::IsInitialized())
	{
		AddInfo(TEXT("Slate is not initialized; skipping."));
		return true;
	}
	FScopedTestTransactionBuffer TransactionBuffer;
	if (!TestTrue(TEXT("Isolated transaction buffer available"), TransactionBuffer.IsValid()))
	{
		return false;
	}
	FTestCharacter Character;
	UseStylizedInputs(Character);
	Character.Create(SynthesisAppearanceName);
	ON_SCOPE_EXIT
	{
		Character.Destroy();
	};
	const TSharedRef<FCharacterTextureSynthesisInputsContext> InputsContext = MakeInputsContext(Character);

	TStrongObjectPtr<UCharacterTextureSynthesisInputsTestObject> Edited(NewObject<UCharacterTextureSynthesisInputsTestObject>(GetTransientPackage(), NAME_None, RF_Transactional));
	Edited->OnEdited = [&Character, Object = Edited.Get()](bool bInInteractive)
	{
		if (bInInteractive)
		{
			Character.Preview(Object->Inputs);
		}
		else
		{
			Character.Commit(Object->Inputs);
		}
	};
	FPropertyEditorModule& PropertyEditor = FModuleManager::LoadModuleChecked<FPropertyEditorModule>(TEXT("PropertyEditor"));
	const TSharedPtr<ISinglePropertyView> PropertyView = PropertyEditor.CreateSingleProperty(Edited.Get(),
		GET_MEMBER_NAME_CHECKED(UCharacterTextureSynthesisInputsTestObject, Inputs), FSinglePropertyParams());
	const TSharedPtr<IPropertyHandle> Handle = PropertyView ? PropertyView->GetPropertyHandle() : nullptr;
	if (!TestTrue(TEXT("The inputs have a property handle"), Handle.IsValid() && Handle->IsValidHandle()))
	{
		return false;
	}
	const TSharedRef<SCharacterTextureSynthesisInputs> Widget = SNew(SCharacterTextureSynthesisInputs)
		.InputsHandle(Handle)
		.Context(InputsContext);

	const FStylizedTextureSynthesisInputs Before = Edited->Inputs;
	const TOptional<FCharacterTextureSynthesisPickerPositions::FPosition> PositionBeforeDrag = Widget->GetPickerPosition(EColorPicker::SkinTone);
	if (!TestTrue(TEXT("The initial skin color resolves to a picker position"), PositionBeforeDrag.IsSet()))
	{
		return false;
	}
	const int32 UndoSteps = GEditor->Trans->GetQueueLength();
	Widget->HandleUVChanged(EColorPicker::SkinTone, FVector2f(0.2f, 0.9f), /*bInIsDragging*/ true);
	Character.Settle();
	Widget->HandleUVChanged(EColorPicker::SkinTone, FVector2f(0.35f, 0.65f), /*bInIsDragging*/ true);
	Character.Settle();
	Widget->HandleUVChanged(EColorPicker::SkinTone, FVector2f(0.35f, 0.65f), /*bInIsDragging*/ false);
	Character.Settle();
	TestFalse(TEXT("The release closes the drag's transaction"), GEditor->IsTransactionActive());
	TestEqual(TEXT("The drag and its release are one undo step"), GEditor->Trans->GetQueueLength(), UndoSteps + 1);
	const FColor ReleasedSkinColor = Edited->Inputs.SkinColor;
	TestTrue(TEXT("The released skin color is written"), ReleasedSkinColor == MakeFakePickerColor(EColorPicker::SkinTone, PositionBeforeDrag->Slice, FVector2f(0.35f, 0.65f)));

	const auto ReadToolInputs = [&Character]()
	{
		FInstancedStruct State = Character.MaterialTool->GetCommittedState(SkinConfigName);
		const FStructProperty* Property = CastFieldChecked<FStructProperty>(State.GetScriptStruct()->FindPropertyByName(InputsPropertyName));
		return *Property->ContainerPtrToValuePtr<FStylizedTextureSynthesisInputs>(State.GetMutableMemory());
	};
	TestTrue(TEXT("Undo the drag"), GEditor->UndoTransaction());
	Character.Settle();
	TestTrue(TEXT("Undo restores the edited object's skin color from before the drag"), Edited->Inputs.SkinColor == Before.SkinColor);
	const FStylizedTextureSynthesisInputs UndoneTool = ReadToolInputs();
	TestTrue(TEXT("Undo restores the material edit tool's committed skin color from before the drag"), UndoneTool.SkinColor == Before.SkinColor);

	TestTrue(TEXT("Redo the drag"), GEditor->RedoTransaction());
	Character.Settle();
	TestTrue(TEXT("Redo brings the released skin color back"), Edited->Inputs.SkinColor == ReleasedSkinColor);
	return true;
}

/**
 * Clearing the face texture from a slot material (the appearance stops synthesizing) removes only the binding's texture
 * parameter and scalars; the slot material's other overrides, of every kind, stay.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCharacterTextureSynthesisClearKeepsOtherOverridesTest,
	"CharacterCreationTools.TextureSynthesis.ClearKeepsOtherOverrides",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FCharacterTextureSynthesisClearKeepsOtherOverridesTest::RunTest(const FString& Parameters)
{
	using namespace UE::CharacterEditToolsEditor::TextureSynthesisToolTests;

	FScopedTestTransactionBuffer TransactionBuffer;
	if (!TestTrue(TEXT("Isolated transaction buffer available"), TransactionBuffer.IsValid()))
	{
		return false;
	}
	FScopedTestInputsRegistration Registration;
	const FName UseAlbedoName(TEXT("UseSynthesizedAlbedo"));
	FTestCharacter Character;
	Character.Create(SynthesisAppearanceName, FCharacterTextureSynthesisState(), FCharacterEditTextureSynthesisToolTestInputs(), {},
		[&Character, UseAlbedoName](UCharacterMaterialEditConfigSet&)
		{
			UCharacterMaterialEditTextureSynthesisMappings* SynthesisMappings = Character.Mappings;
			if (!ensure(SynthesisMappings))
			{
				return;
			}
			FCharacterTextureSynthesisScalarParameter& Scalar = SynthesisMappings->Mappings[0].TextureBindings[0].ScalarParameters.AddDefaulted_GetRef();
			Scalar.Name = UseAlbedoName;
			Scalar.Value = 1.0f;
		});
	ON_SCOPE_EXIT
	{
		Character.Destroy();
	};

	UMaterialInstanceDynamic* Material = Cast<UMaterialInstanceDynamic>(Character.Mesh->GetMaterials()[0].MaterialInterface);
	if (!TestNotNull(TEXT("The face slot has a dynamic material"), Material) || !TestNotNull(TEXT("The face texture is written"), Character.GetMaterialTexture()))
	{
		return false;
	}
	TestTrue(TEXT("The binding's scalar is written"), Character.GetMaterialScalar(UseAlbedoName).IsSet());

	// Overrides that other edits wrote: a vector, a scalar and a runtime virtual texture.
	const FName OtherVectorName(TEXT("OtherTint"));
	const FName OtherScalarName(TEXT("OtherAmount"));
	const FName OtherVirtualTextureName(TEXT("OtherVirtualTexture"));
	Material->SetVectorParameterValue(OtherVectorName, FLinearColor::Red);
	Material->SetScalarParameterValue(OtherScalarName, 3.0f);
	FRuntimeVirtualTextureParameterValue& VirtualTexture = Material->RuntimeVirtualTextureParameterValues.AddDefaulted_GetRef();
	VirtualTexture.ParameterInfo.Name = OtherVirtualTextureName;
	VirtualTexture.ParameterValue = NewObject<URuntimeVirtualTexture>(Material);

	// The appearance stops synthesizing in place, and the next change of the material edit tool finds it.
	Character.ConfigSet->Appearances[SynthesisAppearanceName]->bUseTextureSynthesis = false;
	Character.MaterialTool->OnChanged.Broadcast(FConstStructView());
	TestFalse(TEXT("The tool is inactive"), Character.TextureSynthesisTool->IsActive());
	TestTrue(TEXT("The slot keeps its dynamic material"), Character.Mesh->GetMaterials()[0].MaterialInterface == Material);
	TestNull(TEXT("The face texture override is removed"), Character.GetMaterialTexture());
	TestFalse(TEXT("The binding's scalar override is removed"), Character.GetMaterialScalar(UseAlbedoName).IsSet());
	TestTrue(TEXT("The other scalar override stays"), Character.GetMaterialScalar(OtherScalarName) == TOptional<float>(3.0f));
	TestTrue(TEXT("The vector override stays"), Material->VectorParameterValues.ContainsByPredicate([OtherVectorName](const FVectorParameterValue& InValue)
	{
		return InValue.ParameterInfo.Name == OtherVectorName && InValue.ParameterValue == FLinearColor::Red;
	}));
	TestTrue(TEXT("The runtime virtual texture override stays"), Material->RuntimeVirtualTextureParameterValues.ContainsByPredicate(
		[OtherVirtualTextureName](const FRuntimeVirtualTextureParameterValue& InValue)
		{
			return InValue.ParameterInfo.Name == OtherVirtualTextureName && InValue.ParameterValue != nullptr;
		}));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCharacterEditTextureSynthesisToolParameterBindingsTest,
	"CharacterCreationTools.TextureSynthesis.ParameterBindings",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FCharacterEditTextureSynthesisToolParameterBindingsTest::RunTest(const FString& Parameters)
{
	using namespace UE::CharacterEditToolsEditor::TextureSynthesisToolTests;

	const FName ColorParameterName(TEXT("BodyBaseColor"));
	const FName SkinColorField = GET_MEMBER_NAME_CHECKED(FStylizedTextureSynthesisInputs, SkinColor);

	FScopedTestTransactionBuffer TransactionBuffer;
	if (!TestTrue(TEXT("Isolated transaction buffer available"), TransactionBuffer.IsValid()))
	{
		return false;
	}
	FTestCharacter Character;
	UseStylizedInputs(Character);
	Character.Create(SynthesisAppearanceName, FCharacterTextureSynthesisState(), FCharacterEditTextureSynthesisToolTestInputs(), {},
		[&Character, ColorParameterName, SkinColorField](UCharacterMaterialEditConfigSet&)
		{
			FCharacterTextureSynthesisParameterBinding& Binding = Character.Mappings->Mappings[0].ParameterBindings.AddDefaulted_GetRef();
			Binding.InputField = SkinColorField;
			Binding.TargetMaterialSlots.Add({ TEXT("Face"), TEXT("Skin") });
			Binding.MaterialParameter = ColorParameterName;
		});
	ON_SCOPE_EXIT
	{
		Character.Destroy();
	};

	// The vector the face slot's material holds in the bound parameter, unset when it has none.
	const auto GetMaterialColor = [&Character, ColorParameterName]() -> TOptional<FLinearColor>
	{
		const UMaterialInstanceDynamic* Material = Cast<UMaterialInstanceDynamic>(Character.Mesh->GetMaterials()[0].MaterialInterface);
		const FVectorParameterValue* Value = Material
			? Material->VectorParameterValues.FindByPredicate([ColorParameterName](const FVectorParameterValue& InValue) { return InValue.ParameterInfo.Name == ColorParameterName; })
			: nullptr;
		return Value ? TOptional<FLinearColor>(Value->ParameterValue) : TOptional<FLinearColor>();
	};

	TArray<FText> Errors;
	Character.Mappings->Validate(Errors);
	TestEqual(TEXT("A complete parameter binding of a color field validates"), Errors.Num(), 0);

	TArray<FCharacterMaterialEditParameterTarget> WrittenTargets;
	Character.Mappings->GetWrittenParameters(WrittenTargets);
	TestTrue(TEXT("The parameter binding's parameter is a written parameter"),
		WrittenTargets.Contains(FCharacterMaterialEditParameterTarget{ FCharacterMaterialMeshSlot{ TEXT("Face"), TEXT("Skin") }, ColorParameterName }));

	// The color goes to the material as soon as the inputs change, decoded from sRGB, without waiting for synthesis.
	FStylizedTextureSynthesisInputs Inputs;
	Inputs.SkinColor = FColor(200, 100, 50, 255);
	Character.Preview(Inputs);
	const TOptional<FLinearColor> Previewed = GetMaterialColor();
	TestTrue(TEXT("The previewed skin color is written to the bound parameter"), Previewed.IsSet() && Previewed->Equals(FLinearColor(Inputs.SkinColor)));

	Inputs.SkinColor = FColor(20, 40, 60, 255);
	Character.Commit(Inputs);
	const TOptional<FLinearColor> Committed = GetMaterialColor();
	TestTrue(TEXT("The committed skin color is written to the bound parameter"), Committed.IsSet() && Committed->Equals(FLinearColor(Inputs.SkinColor)));

	// An appearance without texture synthesis owns its parameters: the binding writes nothing on its materials.
	Character.MaterialTool->SetActiveAppearance(PlainAppearanceName);
	Character.Settle();
	TestFalse(TEXT("The binding writes nothing on an appearance without texture synthesis"), GetMaterialColor().IsSet());
	Inputs.SkinColor = FColor(90, 90, 90, 255);
	Character.Preview(Inputs);
	TestFalse(TEXT("Edits on an appearance without texture synthesis write nothing either"), GetMaterialColor().IsSet());

	Character.MaterialTool->SetActiveAppearance(SynthesisAppearanceName);
	Character.Settle();
	const TOptional<FLinearColor> Restored = GetMaterialColor();
	TestTrue(TEXT("Returning to the synthesizing appearance writes the color again"), Restored.IsSet() && Restored->Equals(FLinearColor(Inputs.SkinColor)));

	// Validation reports fields the inputs do not have and parameters a texture binding writes too.
	FCharacterTextureSynthesisParameterBinding& Binding = Character.Mappings->Mappings[0].ParameterBindings[0];
	Binding.InputField = TEXT("NoSuchField");
	Errors.Reset();
	Character.Mappings->Validate(Errors);
	TestEqual(TEXT("An unknown input field is reported"), Errors.Num(), 1);

	Binding.InputField = SkinColorField;
	Binding.MaterialParameter = AlbedoParameterName;
	Errors.Reset();
	Character.Mappings->Validate(Errors);
	TestEqual(TEXT("A parameter a texture binding writes on the same slot is reported"), Errors.Num(), 1);

	Binding.MaterialParameter = NAME_None;
	Errors.Reset();
	Character.Mappings->Validate(Errors);
	TestEqual(TEXT("An parameter binding without a parameter is reported"), Errors.Num(), 1);
	return true;
}

namespace UE::CharacterEditToolsEditor::TextureSynthesisToolTests
{
	const FName BindingColorParameterName(TEXT("BodyBaseColor"));

	/** Builds InOutCharacter on stylized inputs whose SkinColor is bound to BindingColorParameterName of the face slot, committed as InCommitted. */
	void CreateWithColorBinding(FTestCharacter& InOutCharacter, const FCharacterTextureSynthesisState& InStoredState = FCharacterTextureSynthesisState(),
		const FStylizedTextureSynthesisInputs& InCommitted = FStylizedTextureSynthesisInputs())
	{
		UseStylizedInputs(InOutCharacter);
		InOutCharacter.Create(SynthesisAppearanceName, InStoredState, FCharacterEditTextureSynthesisToolTestInputs(),
			[&InCommitted](UCharacterMaterialEditConfig& InSkinConfig)
			{
				InSkinConfig.CustomPropertiesStruct.SetValueStruct(InputsPropertyName, FConstStructView::Make(InCommitted));
			},
			[&InOutCharacter](UCharacterMaterialEditConfigSet&)
			{
				FCharacterTextureSynthesisParameterBinding& Binding = InOutCharacter.Mappings->Mappings[0].ParameterBindings.AddDefaulted_GetRef();
				Binding.InputField = GET_MEMBER_NAME_CHECKED(FStylizedTextureSynthesisInputs, SkinColor);
				Binding.TargetMaterialSlots.Add({ TEXT("Face"), TEXT("Skin") });
				Binding.MaterialParameter = BindingColorParameterName;
			});
	}

	/** The bound color the face slot's material holds, unset when it has none. */
	TOptional<FLinearColor> GetBoundColor(const FTestCharacter& InCharacter)
	{
		const UMaterialInstanceDynamic* Material = Cast<UMaterialInstanceDynamic>(InCharacter.Mesh->GetMaterials()[0].MaterialInterface);
		const FVectorParameterValue* Value = Material
			? Material->VectorParameterValues.FindByPredicate([](const FVectorParameterValue& InValue) { return InValue.ParameterInfo.Name == BindingColorParameterName; })
			: nullptr;
		return Value ? TOptional<FLinearColor>(Value->ParameterValue) : TOptional<FLinearColor>();
	}

	/** Whether the texture synthesis tool hands the material edit tool a write of the bound color parameter. */
	bool WritesBoundColor(const FTestCharacter& InCharacter)
	{
		const FCharacterMaterialEditParameterTarget BoundTarget{ FCharacterMaterialMeshSlot{ TEXT("Face"), TEXT("Skin") }, BindingColorParameterName };
		return InCharacter.MaterialTool->GetExternalWrites(InCharacter.TextureSynthesisTool->GetFName()).ContainsByPredicate(
			[&BoundTarget](const FCharacterMaterialEditWrite& InWrite)
			{
				return InWrite.Target == BoundTarget;
			});
	}

	bool IsBoundColor(const FTestCharacter& InCharacter, const FColor& InColor)
	{
		const TOptional<FLinearColor> Color = GetBoundColor(InCharacter);
		return Color.IsSet() && Color->Equals(FLinearColor(InColor));
	}

	FStylizedTextureSynthesisInputs MakeSkinColorInputs(const FColor& InColor)
	{
		FStylizedTextureSynthesisInputs Inputs;
		Inputs.SkinColor = InColor;
		return Inputs;
	}
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCharacterEditTextureSynthesisToolParameterBindingsWithResultTest,
	"CharacterCreationTools.TextureSynthesis.ParameterBindingsWithResult",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FCharacterEditTextureSynthesisToolParameterBindingsWithResultTest::RunTest(const FString& Parameters)
{
	using namespace UE::CharacterEditToolsEditor::TextureSynthesisToolTests;

	FScopedTestTransactionBuffer TransactionBuffer;
	if (!TestTrue(TEXT("Isolated transaction buffer available"), TransactionBuffer.IsValid()))
	{
		return false;
	}
	FTestCharacter Character;
	const FColor OpenColor(155, 103, 83, 255);
	CreateWithColorBinding(Character, FCharacterTextureSynthesisState(), MakeSkinColorInputs(OpenColor));
	ON_SCOPE_EXIT
	{
		Character.Destroy();
	};

	TestTrue(TEXT("A synthesizing tool with a head writes the parameter bindings"), Character.TextureSynthesisTool->OwnsParameterBindings());
	TestTrue(TEXT("The tool writes the bound parameter over the mapping"), WritesBoundColor(Character));
	TestTrue(TEXT("Opening writes the color of the shown texture"), IsBoundColor(Character, OpenColor));

	// A drag: each move requests a texture; the color changes only with a shown texture, and to the inputs it was made from.
	Character.Log->bAutoComplete = false;
	// Results are written into the output's texture, so a shown result is told by the display revision.
	UTexture* const OpenTexture = Character.GetMaterialTexture();
	const uint32 OpenRevision = Character.TextureSynthesisTool->GetDisplayRevision();
	const FColor FirstColor(200, 100, 50, 255);
	const FColor SecondColor(20, 40, 60, 255);
	Character.Preview(MakeSkinColorInputs(FirstColor));
	TestTrue(TEXT("The first move's request is in flight"), Character.TextureSynthesisTool->IsRequestInFlight());
	TestTrue(TEXT("The color keeps its value while the request is in flight"), IsBoundColor(Character, OpenColor));
	TestTrue(TEXT("The texture keeps its value while the request is in flight"), Character.GetMaterialTexture() == OpenTexture
		&& Character.TextureSynthesisTool->GetDisplayRevision() == OpenRevision);
	Character.Preview(MakeSkinColorInputs(SecondColor));
	TestTrue(TEXT("The color keeps its value while both requests are in flight"), IsBoundColor(Character, OpenColor));

	TestTrue(TEXT("The first request completes"), Character.CompleteRequest());
	TestTrue(TEXT("The first result is shown"), Character.TextureSynthesisTool->GetDisplayRevision() != OpenRevision && Character.GetMaterialTexture() == Character.TextureSynthesisTool->GetTexture());
	TestTrue(TEXT("The color is the first move's, as the shown texture is, not the latest input"), IsBoundColor(Character, FirstColor));
	const uint32 FirstRevision = Character.TextureSynthesisTool->GetDisplayRevision();

	TestTrue(TEXT("The second request completes"), Character.CompleteRequest());
	TestTrue(TEXT("The second result is shown"), Character.TextureSynthesisTool->GetDisplayRevision() != FirstRevision && Character.GetMaterialTexture() == Character.TextureSynthesisTool->GetTexture());
	TestTrue(TEXT("The color changes with the second texture"), IsBoundColor(Character, SecondColor));

	// A commit stores the inputs with the texture, so a character that opens with it gets its color.
	Character.MaterialTool->Commit(SkinConfigName);
	Character.Settle();
	const FCharacterTextureEntry* Stored = Character.FindStored();
	if (TestNotNull(TEXT("The commit stores the texture"), Stored))
	{
		const FStylizedTextureSynthesisInputs* StoredInputs = Stored->SourceInputs.GetPtr<const FStylizedTextureSynthesisInputs>();
		TestTrue(TEXT("The stored texture records the inputs it was made from"), StoredInputs && StoredInputs->SkinColor == SecondColor);
	}

	// The slot materials rebuilt by an application carry the shown texture's color, before a bake reads them.
	Character.MaterialTool->ApplyToTargets();
	Character.Settle();
	TestTrue(TEXT("Rebuilt slot materials get the color of the shown texture"), IsBoundColor(Character, SecondColor));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCharacterEditTextureSynthesisToolParameterBindingsOpenStaleTest,
	"CharacterCreationTools.TextureSynthesis.ParameterBindingsOpenStale",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FCharacterEditTextureSynthesisToolParameterBindingsOpenStaleTest::RunTest(const FString& Parameters)
{
	using namespace UE::CharacterEditToolsEditor::TextureSynthesisToolTests;

	FScopedTestTransactionBuffer TransactionBuffer;
	if (!TestTrue(TEXT("Isolated transaction buffer available"), TransactionBuffer.IsValid()))
	{
		return false;
	}

	// A stored texture of other inputs than the committed ones, as when the last result never arrived.
	const FColor StoredColor(200, 100, 50, 255);
	const FColor CommittedColor(20, 40, 60, 255);
	FCharacterTextureSynthesisState StoredState;
	{
		FTestCharacter Writer;
		CreateWithColorBinding(Writer, FCharacterTextureSynthesisState(), MakeSkinColorInputs(StoredColor));
		StoredState = Writer.TextureSynthesisTool->GetCommittedState();
		Writer.Destroy();
	}
	TestEqual(TEXT("The writer stored one texture"), StoredState.Textures.Num(), 1);

	FTestCharacter Character;
	Character.Log->bAutoLoad = false;
	CreateWithColorBinding(Character, StoredState, MakeSkinColorInputs(CommittedColor));
	ON_SCOPE_EXIT
	{
		Character.Destroy();
	};

	TestFalse(TEXT("The model is still loading"), Character.TextureSynthesisTool->IsModelReady());
	TestTrue(TEXT("The tool writes the bindings while the model loads"), Character.TextureSynthesisTool->OwnsParameterBindings());
	TestNotNull(TEXT("The stored texture is shown at once"), Character.GetMaterialTexture());
	TestTrue(TEXT("The color is the stored texture's, not the committed one"), IsBoundColor(Character, StoredColor));

	TestTrue(TEXT("The model loads"), Character.CompleteLoad());
	TestTrue(TEXT("The stale texture is made again and the color changes with it"), IsBoundColor(Character, CommittedColor));
	TestFalse(TEXT("The new texture is stored"), Character.TextureSynthesisTool->IsStoredTextureStale());
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCharacterEditTextureSynthesisToolParameterBindingsUndoTest,
	"CharacterCreationTools.TextureSynthesis.ParameterBindingsUndo",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FCharacterEditTextureSynthesisToolParameterBindingsUndoTest::RunTest(const FString& Parameters)
{
	using namespace UE::CharacterEditToolsEditor::TextureSynthesisToolTests;

	FScopedTestTransactionBuffer TransactionBuffer;
	if (!TestTrue(TEXT("Isolated transaction buffer available"), TransactionBuffer.IsValid()))
	{
		return false;
	}
	FTestCharacter Character;
	CreateWithColorBinding(Character);
	ON_SCOPE_EXIT
	{
		Character.Destroy();
	};

	const FColor FirstColor(200, 100, 50, 255);
	const FColor SecondColor(20, 40, 60, 255);
	Character.Commit(MakeSkinColorInputs(FirstColor));
	Character.Commit(MakeSkinColorInputs(SecondColor));
	TestTrue(TEXT("The second commit's color is shown"), IsBoundColor(Character, SecondColor));

	const int32 RequestsBeforeUndo = Character.Log->NumRequests;
	TestTrue(TEXT("Undo the second commit"), GEditor->UndoTransaction());
	Character.Settle();
	TestEqual(TEXT("Undo runs no request"), Character.Log->NumRequests, RequestsBeforeUndo);
	TestTrue(TEXT("Undo restores the color with the stored texture"), IsBoundColor(Character, FirstColor));
	TestTrue(TEXT("The restored texture is written to the slot"), Character.GetMaterialTexture() == Character.TextureSynthesisTool->GetTexture());

	TestTrue(TEXT("Redo the second commit"), GEditor->RedoTransaction());
	Character.Settle();
	TestTrue(TEXT("Redo restores the color with the stored texture"), IsBoundColor(Character, SecondColor));

	// A commit whose texture is still being made keeps the color of the shown texture, and its undo the restored one.
	Character.Log->bAutoComplete = false;
	const FColor PendingColor(90, 90, 90, 255);
	Character.Commit(MakeSkinColorInputs(PendingColor));
	TestTrue(TEXT("A pending commit keeps the shown texture's color"), IsBoundColor(Character, SecondColor));
	TestTrue(TEXT("Undo the pending commit"), GEditor->UndoTransaction());
	Character.Settle();
	TestTrue(TEXT("Undoing it shows the restored texture's color"), IsBoundColor(Character, SecondColor));
	TestTrue(TEXT("The pending request completes"), Character.CompleteRequest());
	TestTrue(TEXT("Its late result does not change the color"), IsBoundColor(Character, SecondColor));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCharacterEditTextureSynthesisToolParameterBindingsFallbackTest,
	"CharacterCreationTools.TextureSynthesis.ParameterBindingsFallback",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FCharacterEditTextureSynthesisToolParameterBindingsFallbackTest::RunTest(const FString& Parameters)
{
	using namespace UE::CharacterEditToolsEditor::TextureSynthesisToolTests;

	FScopedTestTransactionBuffer TransactionBuffer;
	if (!TestTrue(TEXT("Isolated transaction buffer available"), TransactionBuffer.IsValid()))
	{
		return false;
	}

	// Without a head no texture can come, so the mapping writes each edit at once.
	{
		FTestCharacter Character;
		Character.bSetHeadMesh = false;
		CreateWithColorBinding(Character);
		ON_SCOPE_EXIT
		{
			Character.Destroy();
		};
		TestFalse(TEXT("Without a head the tool leaves the bindings to the mapping"), Character.TextureSynthesisTool->OwnsParameterBindings());
		TestFalse(TEXT("The tool does not write the bound parameter"), WritesBoundColor(Character));
		const FColor EditedColor(200, 100, 50, 255);
		Character.Preview(MakeSkinColorInputs(EditedColor));
		TestEqual(TEXT("Without a head nothing is requested"), Character.Log->NumRequests, 0);
		TestTrue(TEXT("Without a head the color follows the edit at once"), IsBoundColor(Character, EditedColor));

		Character.Log->bAutoComplete = false;
		Character.TextureSynthesisTool->SetHeadMesh(Character.Mesh.Get(), TEXT("head-1"));
		Character.Settle();
		TestTrue(TEXT("With a head the tool writes the bindings"), Character.TextureSynthesisTool->OwnsParameterBindings());
		TestTrue(TEXT("Taking them over keeps the color while nothing is shown"), IsBoundColor(Character, EditedColor));
	}

	// A failed request makes no texture: the color takes the edit, the texture stays.
	{
		FTestCharacter Character;
		CreateWithColorBinding(Character);
		ON_SCOPE_EXIT
		{
			Character.Destroy();
		};
		Character.Log->bAutoComplete = false;
		UTexture* const ShownTexture = Character.GetMaterialTexture();
		const TArray<FColor> ShownPixels = ReadShownPixels(Character.TextureSynthesisTool->GetTexture());
		const FColor FailedColor(30, 200, 30, 255);
		Character.Preview(MakeSkinColorInputs(FailedColor));
		TestFalse(TEXT("The color waits for the request"), IsBoundColor(Character, FailedColor));
		AddExpectedMessage(FakeRequestError, EAutomationExpectedMessageFlags::Contains, 0);
		TestTrue(TEXT("The request fails"), Character.FailRequest());
		TestTrue(TEXT("A failed request gives the color its inputs"), IsBoundColor(Character, FailedColor));
		TestTrue(TEXT("A failed request keeps the shown texture"), Character.GetMaterialTexture() == ShownTexture && ReadShownPixels(Character.TextureSynthesisTool->GetTexture()) == ShownPixels);
	}

	// A model that fails to load makes no texture: the mapping writes each edit at once.
	{
		FTestCharacter Character;
		Character.Log->bAutoLoad = false;
		CreateWithColorBinding(Character);
		ON_SCOPE_EXIT
		{
			Character.Destroy();
		};
		AddExpectedMessage(TEXT("the texture synthesis model failed to load"), EAutomationExpectedMessageFlags::Contains, 1);
		AddExpectedMessage(TEXT("session state Loading -> Failed"), EAutomationExpectedMessageFlags::Contains, 1);
		TestTrue(TEXT("The load fails"), Character.FailLoad());
		TestFalse(TEXT("A failed model leaves the bindings to the mapping"), Character.TextureSynthesisTool->OwnsParameterBindings());
		const FColor EditedColor(200, 100, 50, 255);
		Character.Preview(MakeSkinColorInputs(EditedColor));
		TestTrue(TEXT("With a failed model the color follows the edit at once"), IsBoundColor(Character, EditedColor));
	}

	// An appearance without texture synthesis gives the bindings back.
	{
		FTestCharacter Character;
		CreateWithColorBinding(Character);
		ON_SCOPE_EXIT
		{
			Character.Destroy();
		};
		Character.MaterialTool->SetActiveAppearance(PlainAppearanceName);
		Character.Settle();
		TestFalse(TEXT("An appearance without texture synthesis leaves the bindings"), Character.TextureSynthesisTool->OwnsParameterBindings());
		TestFalse(TEXT("The tool does not write the bound parameter on it"), WritesBoundColor(Character));
	}
	return true;
}

namespace UE::CharacterEditToolsEditor::TextureSynthesisToolTests
{
	/** The texture memory the RHI reports and the live textures of the transient package, once the render thread is idle. */
	struct FToolTextureSnapshot
	{
		uint64 TextureBytes = 0;
		uint64 UsedPhysical = 0;
		int32 LiveTextures = 0;
	};

	FToolTextureSnapshot TakeToolTextureSnapshot()
	{
		FlushRenderingCommands();
		FTextureMemoryStats Stats;
		RHIGetTextureMemoryStats(Stats);
		FToolTextureSnapshot Snapshot;
		Snapshot.TextureBytes = Stats.NonStreamingMemorySize + Stats.StreamingMemorySize;
		Snapshot.UsedPhysical = FPlatformMemory::GetStats().UsedPhysical;
		Snapshot.LiveTextures = CountTransientTextures();
		return Snapshot;
	}

	double GetPercentile(TArray<double> InValues, double InP)
	{
		if (InValues.IsEmpty())
		{
			return 0.0;
		}
		Algo::Sort(InValues);
		return InValues[FMath::Clamp(FMath::CeilToInt(InP * InValues.Num()) - 1, 0, InValues.Num() - 1)];
	}
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCharacterEditTextureSynthesisToolTextureUpdatePerfTest,
	"CharacterCreationTools.TextureSynthesis.Perf.ToolTextureUpdate",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::PerfFilter | EAutomationTestFlags::NonNullRHI)

/**
 * A picker drag through the tool itself, twice: 150 results of 2048 x 1024, the stylized output size, each handled on the
 * game thread as it arrives. Reports the game-thread time per result, from the request's completion until the result is
 * shown, and the textures and memory left until the next garbage collection. Raw numbers go to
 * Saved/Automation/TextureUpdatePerf.
 */
bool FCharacterEditTextureSynthesisToolTextureUpdatePerfTest::RunTest(const FString& Parameters)
{
	using namespace UE::CharacterEditToolsEditor::TextureSynthesisToolTests;

	FScopedTestTransactionBuffer TransactionBuffer;
	if (!TestTrue(TEXT("Isolated transaction buffer available"), TransactionBuffer.IsValid()))
	{
		return false;
	}
	FScopedTestInputsRegistration Registration;
	FTestCharacter Character;
	Character.Log->ImageSize = FIntPoint(2048, 1024);
	Character.Create(SynthesisAppearanceName);
	ON_SCOPE_EXIT
	{
		Character.Destroy();
	};
	Character.Log->bAutoComplete = false;

	// Two drags: the second tells memory kept per result from memory the allocator keeps after the first.
	constexpr int32 NumWarmUp = 5;
	constexpr int32 NumResults = 150;
	constexpr int32 NumDrags = 2;
	for (int32 Index = 0; Index < NumWarmUp; ++Index)
	{
		Character.Preview(FTestCharacter::MakeInputs(static_cast<float>(Index) / NumWarmUp, 100 + Index));
		Character.CompleteRequest();
	}
	TArray<FString> Raw = { TEXT("drag,index,result_gt_ms") };
	TArray<FString> Summary;
	constexpr double MB = 1024.0 * 1024.0;
	for (int32 Drag = 0; Drag < NumDrags; ++Drag)
	{
		CollectGarbage(GARBAGE_COLLECTION_KEEPFLAGS, true);
		const FToolTextureSnapshot Before = TakeToolTextureSnapshot();
		int32 NumCompleted = 0;
		TArray<double> Milliseconds;
		for (int32 Index = 0; Index < NumResults; ++Index)
		{
			Character.Preview(FTestCharacter::MakeInputs(static_cast<float>(Index + 1) / (NumResults + 1) + 0.5f * Drag, Index % 7));
			const double Start = FPlatformTime::Seconds();
			const bool bCompleted = Character.CompleteRequest();
			const double Elapsed = (FPlatformTime::Seconds() - Start) * 1000.0;
			if (bCompleted)
			{
				++NumCompleted;
				Milliseconds.Add(Elapsed);
				Raw.Add(FString::Printf(TEXT("%d,%d,%.4f"), Drag, Index, Elapsed));
			}
		}
		TestEqual(FString::Printf(TEXT("Every result of drag %d arrives"), Drag), NumCompleted, NumResults);
		UTexture2D* Shown = Character.TextureSynthesisTool->GetTexture();
		TestTrue(TEXT("The last result is shown at the drag size"), Shown && Shown->GetSizeX() == 2048 && Shown->GetSizeY() == 1024);

		const FToolTextureSnapshot AfterDrag = TakeToolTextureSnapshot();
		const UMaterialInstanceDynamic* Material = Cast<UMaterialInstanceDynamic>(Character.Mesh->GetMaterials()[0].MaterialInterface);
		const int32 Renamed = Material ? Material->RenamedTextures.Num() : 0;
		const double GCStart = FPlatformTime::Seconds();
		CollectGarbage(GARBAGE_COLLECTION_KEEPFLAGS, true);
		const double GCMilliseconds = (FPlatformTime::Seconds() - GCStart) * 1000.0;
		const FToolTextureSnapshot AfterGC = TakeToolTextureSnapshot();
		const FString Line = FString::Printf(TEXT("Tool,drag=%d,2048x1024,results=%d,ResultGT=%.3f/%.3f/max %.3f,LiveTex2DAfterDragMinusBefore=%d,TexMemAfterDragMinusBeforeMB=%.1f,")
			TEXT("TexMemAfterGCMinusBeforeMB=%.1f,PhysAfterDragMinusBeforeMB=%.1f,PhysAfterGCMinusBeforeMB=%.1f,GCms=%.1f,RenamedTextures=%d"),
			Drag, NumCompleted, GetPercentile(Milliseconds, 0.5), GetPercentile(Milliseconds, 0.95), GetPercentile(Milliseconds, 1.0), AfterDrag.LiveTextures - Before.LiveTextures,
			(double(AfterDrag.TextureBytes) - double(Before.TextureBytes)) / MB, (double(AfterGC.TextureBytes) - double(Before.TextureBytes)) / MB,
			(double(AfterDrag.UsedPhysical) - double(Before.UsedPhysical)) / MB, (double(AfterGC.UsedPhysical) - double(Before.UsedPhysical)) / MB, GCMilliseconds, Renamed);
		Summary.Add(Line);
		AddInfo(FString::Printf(TEXT("TextureUpdatePerf tool: %s"), *Line));
	}

	const FString Directory = FPaths::ProjectSavedDir() / TEXT("Automation") / TEXT("TextureUpdatePerf");
	IFileManager::Get().MakeDirectory(*Directory, true);
	FFileHelper::SaveStringArrayToFile(Raw, *(Directory / TEXT("tool_raw.csv")));
	FFileHelper::SaveStringArrayToFile(Summary, *(Directory / TEXT("tool_summary.txt")));
	return true;
}

namespace UE::CharacterEditToolsEditor::TextureSynthesisToolTests
{
	/** The pixels of InTexture's GPU texture, read back on the render thread (the tool never reads a GPU result back for a preview). */
	TArray<FColor> ReadGPUPixels(UTexture* InTexture)
	{
		TArray<FColor> Pixels;
		FTextureResource* Resource = InTexture ? InTexture->GetResource() : nullptr;
		if (!Resource)
		{
			return Pixels;
		}
		ENQUEUE_RENDER_COMMAND(TextureSynthesisToolTestReadGPU)([Resource, &Pixels](FRHICommandListImmediate& RHICmdList)
		{
			if (FRHITexture* Texture = Resource->GetTextureRHI())
			{
				RHICmdList.ReadSurfaceData(Texture, FIntRect(0, 0, Texture->GetSizeX(), Texture->GetSizeY()), Pixels, FReadSurfaceDataFlags());
			}
		});
		FlushRenderingCommands();
		return Pixels;
	}

	bool ArePixelsEqual(TConstArrayView<FColor> InPixels, const FImage& InExpected)
	{
		return InPixels.Num() * InPixels.GetTypeSize() == InExpected.RawData.Num() && FMemory::Memcmp(InPixels.GetData(), InExpected.RawData.GetData(), InExpected.RawData.Num()) == 0;
	}

	/** Settles InCharacter until InCondition holds, also for the readbacks that end on the game thread after the session is quiet. */
	bool SettleUntil(FTestCharacter& InCharacter, TFunctionRef<bool()> InCondition, double InSeconds = 10.0)
	{
		const double EndTime = FPlatformTime::Seconds() + InSeconds;
		while (!InCondition() && FPlatformTime::Seconds() < EndTime)
		{
			InCharacter.Settle();
			FPlatformProcess::SleepNoStats(0.001f);
		}
		return InCondition();
	}

	/** Sets the tool's GPU results console variable while it lives. */
	struct FScopedGPUResults
	{
		explicit FScopedGPUResults(bool bInEnabled)
			: Variable(IConsoleManager::Get().FindConsoleVariable(TEXT("CharacterEditTools.TextureSynthesis.GPUResults")))
			, bPrevious(Variable ? Variable->GetBool() : true)
		{
			if (Variable)
			{
				Variable->Set(bInEnabled, ECVF_SetByCode);
			}
		}

		~FScopedGPUResults()
		{
			if (Variable)
			{
				Variable->Set(bPrevious, ECVF_SetByCode);
			}
		}

		IConsoleVariable* Variable = nullptr;
		bool bPrevious = true;
	};
}

/**
 * Results that stay on the GPU are shown by a GPU copy into the output's texture: a drag of many results reads none of
 * them back, and the texture the slot samples holds each result's pixels on the GPU. A commit reads the latest result back
 * once and stores a PNG of exactly those pixels, in the commit's undo step; the shown texture's CPU mip gets them too.
 * Undo and redo show the stored textures as before.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCharacterEditTextureSynthesisToolGPUResultsDragTest,
	"CharacterCreationTools.TextureSynthesis.GPUResults.DragReadsNothingBack",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::NonNullRHI | EAutomationTestFlags::EngineFilter)

bool FCharacterEditTextureSynthesisToolGPUResultsDragTest::RunTest(const FString& Parameters)
{
	using namespace UE::CharacterEditToolsEditor::TextureSynthesisToolTests;
	using UE::TextureSynthesis::FTextureSynthesisGPUImage;

	FScopedTestTransactionBuffer TransactionBuffer;
	if (!TestTrue(TEXT("Isolated transaction buffer available"), TransactionBuffer.IsValid()))
	{
		return false;
	}
	FScopedGPUResults GPUResults(true);
	FScopedTestInputsRegistration Registration;
	FTestCharacter Character;
	Character.Log->bGPUOutputs = true;
	Character.Create(SynthesisAppearanceName);
	ON_SCOPE_EXIT
	{
		Character.Destroy();
	};

	// Opening synthesizes the committed inputs, whose result is stored once it is read back.
	TestTrue(TEXT("The opening result is stored once read back"), SettleUntil(Character, [&Character] { return Character.FindStored() != nullptr; }));
	TestEqual(TEXT("The opening result came on the GPU"), Character.Log->NumGPUResults, 1);
	const FCharacterTextureEntry* Opened = Character.FindStored();
	TestTrue(TEXT("The opening result's PNG holds its pixels"), Opened && ArePixelsEqual(Opened, MakeFakeImage(FConstStructView::Make(FCharacterEditTextureSynthesisToolTestInputs()))));
	const FString OpenedKey = Opened ? Opened->SourceKey : FString();

	UTexture2D* Texture = Character.TextureSynthesisTool->GetTexture();
	const int32 ReadbacksBeforeDrag = FTextureSynthesisGPUImage::GetNumReadbacksStarted();
	const int32 CommitsBeforeDrag = Character.TextureSynthesisCommits;
	constexpr int32 NumDragResults = 12;
	int32 NumShownOnGPU = 0;
	FCharacterEditTextureSynthesisToolTestInputs Last;
	for (int32 Index = 0; Index < NumDragResults; ++Index)
	{
		Last = FTestCharacter::MakeInputs(0.05f + 0.07f * Index, Index % 3);
		Character.Preview(Last);
		NumShownOnGPU += ArePixelsEqual(ReadGPUPixels(Character.TextureSynthesisTool->GetTexture()), MakeFakeImage(FConstStructView::Make(Last))) ? 1 : 0;
	}
	TestEqual(TEXT("Every drag result came on the GPU"), Character.Log->NumGPUResults, 1 + NumDragResults);
	TestEqual(TEXT("The shown texture holds each drag result's pixels on the GPU"), NumShownOnGPU, NumDragResults);
	TestEqual(TEXT("A drag reads no result back"), FTextureSynthesisGPUImage::GetNumReadbacksStarted(), ReadbacksBeforeDrag);
	TestTrue(TEXT("Every result is written into the output's texture"), Character.TextureSynthesisTool->GetTexture() == Texture);
	TestTrue(TEXT("The slot samples the output's texture"), Character.GetMaterialTexture() == Texture);
	TestTrue(TEXT("The CPU mip does not hold a GPU result that was not read back"), Character.TextureSynthesisTool->IsCPUMipStaleForTests());
	TestEqual(TEXT("A drag stores nothing"), Character.TextureSynthesisCommits, CommitsBeforeDrag);

	const int32 RequestsBeforeCommit = Character.Log->NumRequests;
	Character.MaterialTool->Commit(SkinConfigName);
	TestTrue(TEXT("The commit stores the latest result once read back"), SettleUntil(Character, [&Character, &Last]
	{
		return Character.FindStored() && Character.FindStored()->SourceKey == Character.KeyOf(Last);
	}));
	TestEqual(TEXT("A commit makes no request for the result it previewed"), Character.Log->NumRequests, RequestsBeforeCommit);
	TestEqual(TEXT("A commit reads the latest result back once"), FTextureSynthesisGPUImage::GetNumReadbacksStarted(), ReadbacksBeforeDrag + 1);
	TestEqual(TEXT("A commit fires OnCommitted once"), Character.TextureSynthesisCommits, CommitsBeforeDrag + 1);
	const FImage Expected = MakeFakeImage(FConstStructView::Make(Last));
	TestTrue(TEXT("The stored PNG holds the GPU result's pixels"), ArePixelsEqual(Character.FindStored(), Expected));
	TestTrue(TEXT("The shown texture still holds them on the GPU"), ArePixelsEqual(ReadGPUPixels(Character.TextureSynthesisTool->GetTexture()), Expected));
	TestFalse(TEXT("The read back pixels are written to the CPU mip"), Character.TextureSynthesisTool->IsCPUMipStaleForTests());
	TestTrue(TEXT("The CPU mip holds them"), ArePixelsEqual(ReadShownPixels(Character.TextureSynthesisTool->GetTexture()), Expected));
	TestTrue(TEXT("The host persisted the stored texture"), Character.Asset->TextureSynthesisState.Textures.Num() == 1
		&& Character.Asset->TextureSynthesisState.Textures[0].SourceKey == Character.KeyOf(Last));

	TestTrue(TEXT("Undo the commit"), GEditor->UndoTransaction());
	Character.Settle();
	TestEqual(TEXT("Undo restores the stored texture from before the commit"), Character.FindStored() ? Character.FindStored()->SourceKey : FString(), OpenedKey);
	TestTrue(TEXT("Undo shows the restored texture on the GPU"), ArePixelsEqual(ReadGPUPixels(Character.TextureSynthesisTool->GetTexture()),
		MakeFakeImage(FConstStructView::Make(FCharacterEditTextureSynthesisToolTestInputs()))));
	TestTrue(TEXT("Redo the commit"), GEditor->RedoTransaction());
	Character.Settle();
	TestEqual(TEXT("Redo restores the committed result"), Character.FindStored() ? Character.FindStored()->SourceKey : FString(), Character.KeyOf(Last));
	TestTrue(TEXT("Redo shows it on the GPU"), ArePixelsEqual(ReadGPUPixels(Character.TextureSynthesisTool->GetTexture()), Expected));
	TestEqual(TEXT("Undo and redo read nothing back"), FTextureSynthesisGPUImage::GetNumReadbacksStarted(), ReadbacksBeforeDrag + 1);
	return true;
}

/**
 * A commit whose result is still being made, with results on the GPU: the result is shown when it arrives, read back and
 * stored in the commit's undo step, as a CPU result is; undo restores the texture from before.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCharacterEditTextureSynthesisToolGPUResultsLateCommitTest,
	"CharacterCreationTools.TextureSynthesis.GPUResults.LateCommit",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::NonNullRHI | EAutomationTestFlags::EngineFilter)

bool FCharacterEditTextureSynthesisToolGPUResultsLateCommitTest::RunTest(const FString& Parameters)
{
	using namespace UE::CharacterEditToolsEditor::TextureSynthesisToolTests;
	using UE::TextureSynthesis::FTextureSynthesisGPUImage;

	FScopedTestTransactionBuffer TransactionBuffer;
	if (!TestTrue(TEXT("Isolated transaction buffer available"), TransactionBuffer.IsValid()))
	{
		return false;
	}
	FScopedGPUResults GPUResults(true);
	FScopedTestInputsRegistration Registration;
	FTestCharacter Character;
	Character.Log->bGPUOutputs = true;
	Character.Create(SynthesisAppearanceName);
	ON_SCOPE_EXIT
	{
		Character.Destroy();
	};
	TestTrue(TEXT("The opening result is stored"), SettleUntil(Character, [&Character] { return Character.FindStored() != nullptr; }));
	const FString OpenedKey = Character.FindStored() ? Character.FindStored()->SourceKey : FString();

	Character.Log->bAutoComplete = false;
	const FCharacterEditTextureSynthesisToolTestInputs Late = FTestCharacter::MakeInputs(0.75f);
	Character.Commit(Late);
	TestEqual(TEXT("A pending commit keeps the old stored texture"), Character.FindStored() ? Character.FindStored()->SourceKey : FString(), OpenedKey);
	const int32 ReadbacksBefore = FTextureSynthesisGPUImage::GetNumReadbacksStarted();
	Character.CompleteRequest();
	TestTrue(TEXT("A late GPU result of the committed inputs is stored once read back"), SettleUntil(Character, [&Character, &Late]
	{
		return Character.FindStored() && Character.FindStored()->SourceKey == Character.KeyOf(Late);
	}));
	TestEqual(TEXT("It is read back once"), FTextureSynthesisGPUImage::GetNumReadbacksStarted(), ReadbacksBefore + 1);
	TestTrue(TEXT("Its PNG holds its pixels"), ArePixelsEqual(Character.FindStored(), MakeFakeImage(FConstStructView::Make(Late))));
	TestTrue(TEXT("Undo the late commit"), GEditor->UndoTransaction());
	Character.Settle();
	TestEqual(TEXT("Undo restores the texture from before the late commit"), Character.FindStored() ? Character.FindStored()->SourceKey : FString(), OpenedKey);
	return true;
}

/**
 * A commit whose GPU result is still being read back when the session is released in the same tick (an appearance switch,
 * or Shutdown): the release reads it back at once and stores it, so the commit's texture is not dropped.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCharacterEditTextureSynthesisToolGPUResultsReleaseAfterCommitTest,
	"CharacterCreationTools.TextureSynthesis.GPUResults.ReleaseAfterCommit",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::NonNullRHI | EAutomationTestFlags::EngineFilter)

bool FCharacterEditTextureSynthesisToolGPUResultsReleaseAfterCommitTest::RunTest(const FString& Parameters)
{
	using namespace UE::CharacterEditToolsEditor::TextureSynthesisToolTests;
	using UE::TextureSynthesis::FTextureSynthesisGPUImage;

	FScopedTestTransactionBuffer TransactionBuffer;
	if (!TestTrue(TEXT("Isolated transaction buffer available"), TransactionBuffer.IsValid()))
	{
		return false;
	}
	FScopedGPUResults GPUResults(true);
	FScopedTestInputsRegistration Registration;

	for (const bool bShutdown : { false, true })
	{
		const FString Release = bShutdown ? TEXT("Shutdown") : TEXT("An appearance switch");
		FTestCharacter Character;
		Character.Log->bGPUOutputs = true;
		Character.Create(SynthesisAppearanceName);
		bool bDestroyed = false;
		ON_SCOPE_EXIT
		{
			if (!bDestroyed)
			{
				Character.Destroy();
			}
		};
		TestTrue(TEXT("The opening result is stored"), SettleUntil(Character, [&Character] { return Character.FindStored() != nullptr; }));

		const FCharacterEditTextureSynthesisToolTestInputs Edited = FTestCharacter::MakeInputs(0.45f, 1);
		Character.Preview(Edited);
		const FString EditedKey = Character.KeyOf(Edited);
		TestTrue(TEXT("The preview's result is shown from the GPU"), Character.TextureSynthesisTool->IsCPUMipStaleForTests());
		const int32 ReadbacksBefore = FTextureSynthesisGPUImage::GetNumReadbacksStarted();
		const int32 CommitsBefore = Character.TextureSynthesisCommits;

		// The commit starts the readback; the release comes before any tick can end it.
		Character.MaterialTool->Commit(SkinConfigName);
		if (bShutdown)
		{
			Character.Destroy();
			bDestroyed = true;
		}
		else
		{
			Character.MaterialTool->SetActiveAppearance(PlainAppearanceName);
		}
		TestEqual(FString::Printf(TEXT("%s right after a commit stores its texture"), *Release), Character.FindStored() ? Character.FindStored()->SourceKey : FString(), EditedKey);
		TestTrue(FString::Printf(TEXT("%s: the stored PNG holds the result's pixels"), *Release), ArePixelsEqual(Character.FindStored(), MakeFakeImage(FConstStructView::Make(Edited))));
		TestEqual(FString::Printf(TEXT("%s: the commit fires OnCommitted once"), *Release), Character.TextureSynthesisCommits, CommitsBefore + 1);
		TestTrue(FString::Printf(TEXT("%s: the host persisted it"), *Release), Character.Asset->TextureSynthesisState.Textures.ContainsByPredicate(
			[&EditedKey](const FCharacterTextureEntry& InEntry) { return InEntry.SourceKey == EditedKey; }));
		TestEqual(FString::Printf(TEXT("%s: the result is read back once"), *Release), FTextureSynthesisGPUImage::GetNumReadbacksStarted(), ReadbacksBefore + 1);

		// The readback's own task ends later; its store must not run again.
		if (!bShutdown)
		{
			for (int32 Tick = 0; Tick < 20; ++Tick)
			{
				Character.Settle();
				FPlatformProcess::SleepNoStats(0.001f);
			}
			TestEqual(TEXT("The readback's task stores nothing more"), Character.TextureSynthesisCommits, CommitsBefore + 1);
		}
	}
	return true;
}

/**
 * With the tool's GPU results off (CharacterEditTools.TextureSynthesis.GPUResults 0), a model that could keep its results
 * on the GPU gives them on the CPU, and nothing is read back: the path before GPU results.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCharacterEditTextureSynthesisToolGPUResultsOffTest,
	"CharacterCreationTools.TextureSynthesis.GPUResults.Off",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FCharacterEditTextureSynthesisToolGPUResultsOffTest::RunTest(const FString& Parameters)
{
	using namespace UE::CharacterEditToolsEditor::TextureSynthesisToolTests;
	using UE::TextureSynthesis::FTextureSynthesisGPUImage;

	FScopedTestTransactionBuffer TransactionBuffer;
	if (!TestTrue(TEXT("Isolated transaction buffer available"), TransactionBuffer.IsValid()))
	{
		return false;
	}
	FScopedGPUResults GPUResults(false);
	FScopedTestInputsRegistration Registration;
	FTestCharacter Character;
	Character.Log->bGPUOutputs = true;
	const int32 ReadbacksBefore = FTextureSynthesisGPUImage::GetNumReadbacksStarted();
	Character.Create(SynthesisAppearanceName);
	ON_SCOPE_EXIT
	{
		Character.Destroy();
	};
	TestNotNull(TEXT("The opening result is stored at once"), Character.FindStored());
	const FCharacterEditTextureSynthesisToolTestInputs Edited = FTestCharacter::MakeInputs(0.25f);
	Character.Commit(Edited);
	TestEqual(TEXT("A commit stores its result at once"), Character.FindStored() ? Character.FindStored()->SourceKey : FString(), Character.KeyOf(Edited));
	TestEqual(TEXT("No result came on the GPU"), Character.Log->NumGPUResults, 0);
	TestEqual(TEXT("Nothing is read back"), FTextureSynthesisGPUImage::GetNumReadbacksStarted(), ReadbacksBefore);
	TestFalse(TEXT("The CPU mip holds what is shown"), Character.TextureSynthesisTool->IsCPUMipStaleForTests());
	TestTrue(TEXT("The CPU mip holds the result"), ArePixelsEqual(ReadShownPixels(Character.TextureSynthesisTool->GetTexture()), MakeFakeImage(FConstStructView::Make(Edited))));
	return true;
}

#endif
