// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/ArrayView.h"
#include "Containers/Map.h"
#include "Containers/Set.h"
#include "Containers/UnrealString.h"
#include "Hash/Blake3.h"
#include "ImageCore.h"
#include "Internationalization/Text.h"
#include "Misc/Guid.h"
#include "Misc/Optional.h"
#include "StructUtils/InstancedStruct.h"
#include "StructUtils/StructView.h"
#include "Templates/Function.h"
#include "Templates/SharedPointer.h"
#include "TextureSynthesis/CharacterTextureSynthesisState.h"
#include "Tools/CharacterEditToolBase.h"
#include "Tools/MaterialEditing/CharacterTextureSynthesisModelSettings.h"
#include "Tools/MaterialEditing/Mappings/CharacterMaterialEditMapping.h"
#include "Tools/MaterialEditing/Mappings/CharacterMaterialEditTextureSynthesisMappings.h"
#include "TextureSynthesisSession.h"
#include "UObject/NameTypes.h"
#include "UObject/ObjectPtr.h"
#include "UObject/SoftObjectPath.h"
#include "UObject/WeakObjectPtr.h"
#include "CharacterEditTextureSynthesisTool.generated.h"

#define UE_API CHARACTEREDITTOOLS_API

class UCharacterMaterialEditTool;
class UMaterialInstanceDynamic;
class USkeletalMesh;
class UTexture2D;
enum class ETextureSynthesisOutputUsage : uint8;

namespace UE::CharacterEditTextureSynthesisTool
{
	/** The source key of a character's inputs (empty when none). */
	struct FSourceKeys
	{
		FString Current;

		bool IsEmpty() const
		{
			return Current.IsEmpty();
		}

		/** Whether InKey was made from these inputs. */
		bool Matches(const FString& InKey) const
		{
			return !InKey.IsEmpty() && InKey == Current;
		}
	};
}

/**
 * Keeps a character's synthesized textures in step with its texture synthesis inputs. The active appearance names the
 * model and its options; the texture synthesis mapping entry that applies to the appearance names the material edit
 * property holding the inputs and binds the outputs to slots. The tool follows the material edit tool through OnChanged,
 * requests the bound outputs from its texture synthesis session (UE::TextureSynthesis::FTextureSynthesisSession), writes
 * them to the bound slots' texture parameters, and stores the committed ones by output name so a character opens with
 * them without waiting for the model.
 *
 * - Preview: an edit requests a texture. A result is shown if it is newer than the one shown; only the latest request's
 *   result is kept for a commit. Results the model makes on the GPU stay there (CharacterEditTools.TextureSynthesis.GPUResults):
 *   they are copied into the output's texture on the GPU, whose CPU mip then lags until a store reads the result back.
 * - Commit: the material edit commit stores the texture of the committed inputs in the same undo step and fires
 *   OnCommitted; the host persists GetCommittedState(). A result still in flight, or still on the GPU, is stored when it
 *   arrives or is read back. Releasing the session (an appearance or model change, Shutdown) reads a pending one back at
 *   once and stores it first. A failed readback requests the committed inputs again with the result on the CPU.
 * - Undo/redo: the inputs and the stored texture come back together; a texture whose source key matches is not requested again.
 * - Open: the stored texture is shown at once and regenerated, once the model is ready, only if stale.
 * - Baking: textures are written before the material edit tool bakes its preview (OnParametersApplied). With auto bake,
 *   a result for the committed inputs rebakes a baked preview once.
 *
 * - Textures: each output has one transient texture that every result and stored texture of its size and format is
 *   written into, CPU mip included (a GPU result's once it is read back), so the slot materials keep sampling the same
 *   texture and no texture is left for the garbage collector per result. Another size or format makes a new one; leaving
 *   texture synthesis releases them.
 *
 * Writes: the tool writes nothing itself. It hands the material edit tool its writes (SetExternalWrites) at the Generated
 * priority, which the material edit tool resolves with the mappings': each binding's texture and scalar parameters while a
 * texture of its output is shown. A custom texture the user picks (Override) beats them; plain mapping values and defaults
 * (Normal, Fallback) don't, so an edit of another config never takes the texture off. With no texture to show, the parameters
 * fall back to the mappings' values or the material's own.
 *
 * Parameter bindings: while a result can come (a session whose model has not failed, and a head when the model needs
 * one) the tool also writes the bindings' parameters, from the inputs the shown textures were made from (a result's request,
 * or the inputs recorded with a stored texture), so both change in the same frame and a bake sees them together. Otherwise the
 * mapping writes them on every edit.
 *
 * Only appearances whose settings allow texture synthesis activate the tool. The session is created for the model of
 * the active appearance, loads again when its model options change, is replaced when an appearance of another model
 * becomes active, and is released when texture synthesis is left. A model that needs no head (RequiresHeadMesh) runs
 * without one and its textures are keyed without it.
 */
UCLASS(BlueprintType, MinimalAPI, Transient)
class UCharacterEditTextureSynthesisTool : public UCharacterEditToolBase
{
	GENERATED_BODY()

public:
	/** Everything the tool needs, supplied once via Initialize(). */
	struct FInitParams
	{
		/** The tool holding the inputs and the target materials. Must be initialized. */
		UCharacterMaterialEditTool* MaterialEditTool = nullptr;

		/** False shows the stored textures only and creates no session. */
		bool bSynthesize = true;

		/** The stored textures, as persisted on the edited asset. */
		FCharacterTextureSynthesisState InitialState;

		/** Registry id used by tool builders. */
		FName ToolName;

		/** The character's name in the logs, for example its asset name; also passed to the session. */
		FString LogName;
	};

	/** Seeds the state, follows MaterialEditTool and shows the stored textures if the active appearance synthesizes. */
	UE_API void Initialize(const FInitParams& InParams);

	/** Shuts down and releases the session and stops following the material edit tool. Fires nothing. */
	UE_API virtual void Shutdown() override;

	/** Sets the head the textures are made for. InHeadMeshKey identifies its shape, so a texture of another head is stale. */
	UE_API void SetHeadMesh(USkeletalMesh* InHeadMesh, const FString& InHeadMeshKey);

	/** The head changed shape in place (a sculpt commit); InHeadMeshKey identifies the new shape. */
	UE_API void UpdateHeadMesh(const FString& InHeadMeshKey);

	/** The stored textures; the host persists them on OnCommitted. */
	UE_API const FCharacterTextureSynthesisState& GetCommittedState() const;

	/** Replaces the stored textures with a host-held value and shows those that match. Fires OnChanged only. */
	UE_API void SetCommittedState(const FCharacterTextureSynthesisState& InState);

	/** Whether the active appearance synthesizes textures. */
	UFUNCTION(BlueprintPure, Category = "CharacterEdit|Texture Synthesis")
	UE_API bool IsActive() const;

	/** Whether the session's model is loaded and ready for requests; false while loading and while inactive. */
	UFUNCTION(BlueprintPure, Category = "CharacterEdit|Texture Synthesis")
	UE_API bool IsModelReady() const;

	/** Why the session's model could not be loaded; empty while loading, once ready and while inactive. */
	UFUNCTION(BlueprintPure, Category = "CharacterEdit|Texture Synthesis")
	UE_API const FText& GetModelError() const;

	/** Whether the tool writes the mapping's parameter bindings with the textures, rather than the mapping on every edit. */
	UFUNCTION(BlueprintPure, Category = "CharacterEdit|Texture Synthesis")
	UE_API bool OwnsParameterBindings() const;

	/** Whether a texture request is running. Wait for IsModelReady first: requests start once it is ready. */
	UFUNCTION(BlueprintPure, Category = "CharacterEdit|Texture Synthesis")
	UE_API bool IsRequestInFlight() const;

	/** The texture synthesis session, for the picker UI (its model's extensions); null while inactive. */
	UE_API TSharedPtr<UE::TextureSynthesis::FTextureSynthesisSession> GetSession() const;

	/** Shuts down and releases the session and creates no other, for a host that goes away without shutting the tool down. */
	UE_API void ShutdownSession();

	/** The material edit property the active appearance reads its inputs from; None while inactive. */
	UFUNCTION(BlueprintPure, Category = "CharacterEdit|Texture Synthesis")
	UE_API FName GetInputsProperty() const;

	/** The outputs the active appearance's bindings request, in binding order; empty while inactive. */
	UFUNCTION(BlueprintPure, Category = "CharacterEdit|Texture Synthesis")
	UE_API TArray<FName> GetOutputs() const;

	/**
	 * The texture shown for InOutput, or null. None: the first of GetOutputs. The same texture is returned while results
	 * are written into it; GetDisplayRevision tells when what it shows changes.
	 */
	UFUNCTION(BlueprintPure, Category = "CharacterEdit|Texture Synthesis")
	UE_API UTexture2D* GetTexture(FName InOutput = NAME_None) const;

	/** Changes whenever what is shown changes; GetTexture returns the same texture per output while results are written into it. */
	UE_API uint32 GetDisplayRevision() const;

	/**
	 * Whether the stored texture of InOutput was made from other than the committed inputs, head, model and settings.
	 * None: whether any of GetOutputs was. False until the model is ready, as the model version is part of the key.
	 */
	UFUNCTION(BlueprintPure, Category = "CharacterEdit|Texture Synthesis")
	UE_API bool IsStoredTextureStale(FName InOutput = NAME_None) const;

	/** The source key of InInputs with the current head, model and settings; empty while inactive or not ready. */
	UE_API FString MakeSourceKey(FConstStructView InInputs) const;

#if WITH_DEV_AUTOMATION_TESTS
	/** How one shown result went, for the perf tests. Seconds; the render times are of the show's render commands. */
	struct FResultTimingForTests
	{
		uint64 RequestId = 0;
		/** Whether the result came as GPU images (copied on the GPU) rather than CPU images (uploaded). */
		bool bGPU = false;
		/** From the request to the result on the game thread. */
		double RequestToResultSeconds = 0.0;
		/** The show on the game thread: writing the textures and the materials. */
		double ShowGameThreadSeconds = 0.0;
		double RenderBeginSeconds = 0.0;
		/** The show's render commands on the render thread (upload or GPU copy). */
		double RenderSeconds = 0.0;
		/** From the request until the render thread has run the show's commands. */
		double RequestToVisibleSeconds = 0.0;
	};

	/** The last store of a result that had to be read back from the GPU first. */
	struct FStoreTimingForTests
	{
		int32 NumStores = 0;
		/** From the store's start until the pixels were on the CPU, on the game thread. */
		double ReadBackSeconds = 0.0;
		/** The PNG encode and store on the game thread. */
		double StoreSeconds = 0.0;
	};

	/** The shown results since the last ResetTimingsForTests; flushes the render commands first. */
	UE_API TArray<FResultTimingForTests> GetResultTimingsForTests() const;
	UE_API void ResetTimingsForTests();
	const FStoreTimingForTests& GetLastStoreTimingForTests() const
	{
		return LastStoreTimingForTests;
	}

	/** Whether the CPU mip of InOutput's texture lacks the pixels it shows on the GPU (a GPU result not read back). None: the first output. */
	UE_API bool IsCPUMipStaleForTests(FName InOutput = NAME_None) const;
#endif

	/** The working (or committed) inputs of the active appearance, read from the material edit tool's state into OutStateStorage. */
	UE_API FConstStructView ReadInputs(bool bInCommitted, FInstancedStruct& OutStateStorage) const;

	/** What MakeStoredTexturesCurrent makes the stored textures current for. */
	struct FStoredTexturesRequest
	{
		/** The appearance's model and mapping entry; must be valid. */
		FCharacterTextureSynthesisSetup Setup;

		/** The inputs the stored textures must match, a value of the model's inputs struct (UCharacterMaterialEditTextureSynthesisMappings::ReadInputs). */
		FConstStructView Inputs;

		/** The head the textures are made for, null when there is none, and the key of its shape, as a host gives them to SetHeadMesh. */
		USkeletalMesh* HeadMesh = nullptr;
		FString HeadMeshKey;

		/** The name the log lines give the session, such as the character's. */
		FString LogName;

		double LoadTimeoutSeconds = 60.0;
		double RequestTimeoutSeconds = 60.0;
	};

	/**
	 * Makes the stored textures of InRequest's bound outputs in InOutState current for its inputs, for a host that writes them
	 * without a tool, such as an assembly before its bake. A texture whose source key does not match the inputs, head, model
	 * and settings, or that is missing, is synthesized by a session of its own: the game thread waits for the model and the
	 * request within the timeouts, and the result is stored with the inputs. False, with OutError and InOutState unchanged,
	 * when no current texture can be made (the model does not load, there is no head, the request fails or times out).
	 * bOutSynthesized tells whether a request ran. Game thread.
	 */
	UE_API static bool MakeStoredTexturesCurrent(const FStoredTexturesRequest& InRequest, FCharacterTextureSynthesisState& InOutState, bool& bOutSynthesized, FText& OutError);

protected:
	//~Begin UCharacterEditToolBase interface
	/** Shows the restored stored textures; the material edit tool restored the inputs in the same step. */
	UE_API virtual void ReconcileAfterUndo() override;
	//~End UCharacterEditToolBase interface

private:
	/** Why Refresh runs, for the logs. */
	enum class ERefreshReason : uint8
	{
		Edit,
		HeadSet,
		HeadChange,
		ReSeed,
		UndoRedo,
		ModelReady,
		Commit,
		BindingsChange,
	};
	static const TCHAR* RefreshReasonToString(ERefreshReason InReason);

	/** Follows a material edit change: the inputs, the config or the appearance may change what is shown. */
	void HandleMaterialEditChanged(FConstStructView InPayload);

	/** Stores the committed inputs' texture in the material edit commit's transaction. */
	void HandleMaterialEditCommitted(FConstStructView InPayload);

	/** The material edit tool rebuilt its slot materials, dropping the texture parameters, and is about to bake. */
	void HandleParametersApplied(TConstArrayView<FCharacterMaterialEditTarget> InTargets);

	/** Creates, loads again or releases the session for the active appearance's settings. */
	void UpdateActivation();

	/**
	 * Makes InMapping the active mapping entry. When it differs, what the old bindings wrote is removed and the shown
	 * textures are written to the new bindings' slots and parameters.
	 */
	void UpdateActiveMapping(const FCharacterMaterialEditTextureSynthesisMapping& InMapping);

	/** Forgets the session and what it served; bInShutdown also shuts it down first. */
	void ReleaseSession(bool bInShutdown = false);

	/** Starts the session's load of the active model settings; the model is loaded, or failed to load. */
	void StartModelLoad(uint32 InInitializationId);

	void HandleModelLoaded(uint32 InInitializationId, FText InError);

	/** Reads HeadMesh and gives it to the session (an update of its shape when bInUpdate), if the session's model needs a head. */
	void PassHeadMeshToSession(bool bInUpdate);

	/** Shows the stored texture if it matches the working inputs, else requests one. */
	void Refresh();

	/** Requests InInputs' outputs; their result comes on the GPU when the model makes it there, InMemory allows it and the GPUResults CVar is on. */
	void RequestTexture(FConstStructView InInputs, const FString& InSourceKey, UE::TextureSynthesis::ETextureSynthesisOutputMemory InMemory);

	/**
	 * Writes the active mapping's parameter bindings while a result can come, else leaves them to the mapping. Taking them writes
	 * the values of the shown textures; leaving them while active lets the working inputs through, as the mapping writes them.
	 */
	void UpdateParameterBindingsOwnership();

	/** The source keys of InInputs with the settings the session loaded. */
	UE::CharacterEditTextureSynthesisTool::FSourceKeys MakeSourceKeys(FConstStructView InInputs) const;

	/** The source keys of InInputs with InModelSettings. */
	UE::CharacterEditTextureSynthesisTool::FSourceKeys MakeSourceKeys(FConstStructView InInputs, const FCharacterTextureSynthesisModelSettings& InModelSettings) const;

	/** Whether every output has a stored texture (of InOrigin, or the best one when unset) made from InKeys. */
	bool AreStoredTexturesCurrent(const UE::CharacterEditTextureSynthesisTool::FSourceKeys& InKeys, TOptional<ECharacterTextureOrigin> InOrigin = {}) const;

	/** Whether the session's model needs a head. */
	bool NeedsHeadMesh() const;

	/** Whether a request can run: a head is set or the model needs none. */
	bool HasHeadForRequests() const;

	/** The character's name in the logs; "unnamed" without FInitParams::LogName. */
	const TCHAR* GetLogName() const;

	/**
	 * Shows a result newer than the one shown, keeps the latest request's result, and stores it if it is for the
	 * committed inputs. Storing is recorded for undo only in the commit's own transaction while it is open; a later
	 * result is stored without recording, so undoing another transaction leaves it.
	 */
	void HandleResult(uint64 InRequestId, FString InSourceKey, FInstancedStruct InInputs, UE::TextureSynthesis::FTextureSynthesisResult InResult);

	/**
	 * Stores InImages, made from InInputs, as the synthesized textures of the committed inputs, dropping the stored
	 * textures not from synthesis.
	 */
	void StoreSynthesized(const TMap<FName, FImage>& InImages, const FString& InSourceKey, FConstStructView InInputs);

	/**
	 * Stores InResult, made from InInputs, as StoreSynthesized does and fires OnCommitted: at once when its images are on
	 * the CPU, else once its GPU images are read back (HandleReadBack), which makes it the pending store until then.
	 */
	void StoreResult(const UE::TextureSynthesis::FTextureSynthesisResult& InResult, const FString& InSourceKey, FConstStructView InInputs);

	/**
	 * InReadBack, the result of InSourceKey read back from the GPU: kept as the latest result, written to the CPU mips of
	 * the shown textures if they show it, and stored if the committed inputs lack it. A failed readback requests the
	 * committed inputs again, with the result on the CPU. bInReleasing: the session is about to be released, so the commit's
	 * decision stands (the committed inputs are not checked again) and nothing is requested again.
	 */
	void HandleReadBack(FString InSourceKey, FInstancedStruct InInputs, UE::TextureSynthesis::FTextureSynthesisResult InReadBack, double InReadBackSeconds, bool bInReleasing);

	/** Reads the pending store back now, with the game thread waiting for the GPU, and stores it; before the session is released. */
	void FinishPendingStore();

	/** Shows the best stored texture of each output. InWhy is for the log. */
	void ShowStoredTexture(const TCHAR* InWhy);

	/** Shows InResult's images, CPU or GPU, made from InInputs, and writes them and the parameter bindings to the materials. Returns the parameters written. */
	FString ShowResult(const UE::TextureSynthesis::FTextureSynthesisResult& InResult, const FString& InSourceKey, FConstStructView InInputs);

	/** ShowResult of request InRequestId's result, timed for the perf tests. */
	FString ShowResultTimed(uint64 InRequestId, const UE::TextureSynthesis::FTextureSynthesisResult& InResult, const FString& InSourceKey, FConstStructView InInputs);

	/** Drops the shown textures and advances the display revision. */
	void ResetDisplay();

	/** The texture of InOutput holding InImage: OutputTextures' one, updated in place, or a new one when it can't be. Null if none can be made. */
	UTexture2D* WriteOutputTexture(FName InOutput, const FImage& InImage, ETextureSynthesisOutputUsage InUsage);

	/**
	 * The texture of InOutput holding InImage, written by a GPU copy: OutputTextures' one, or a new one when it can't take
	 * it. Its CPU mip is not written (StaleCPUMips). Null if none can be made.
	 */
	UTexture2D* WriteOutputTextureFromGPU(FName InOutput, const UE::TextureSynthesis::FTextureSynthesisGPUImage& InImage, ETextureSynthesisOutputUsage InUsage);

	/** Drops the shown textures and the textures kept for the outputs. */
	void ReleaseOutputTextures();

	/**
	 * Hands the material edit tool what the tool writes now (see the class comment): the shown textures with their bindings'
	 * scalar parameters and, while owned, the parameter bindings from DisplayInputs (else the working inputs). Returns the
	 * parameters handed over ("Mesh.Slot:Parameter=Value, ..."), for the log.
	 */
	FString PublishWrites();

	/** Bakes the material edit tool's preview again so it holds the shown texture, if it is baked and auto bake is on. */
	void RebakeMaterialEditPreview();

	/** The model settings of the active appearance and the mapping entry that applies to it; invalid without texture synthesis. */
	FCharacterTextureSynthesisSetup FindActiveSetup() const;

	/** The stored textures; transactional so undo restores them with the inputs. */
	UPROPERTY(VisibleAnywhere, Category = "Texture Synthesis")
	FCharacterTextureSynthesisState CommittedState;

	UPROPERTY(VisibleAnywhere, Transient, NonTransactional, Category = "Texture Synthesis")
	TWeakObjectPtr<UCharacterMaterialEditTool> MaterialEditTool;

	/** The config holding the inputs, found in the material edit tool's config set. */
	UPROPERTY(VisibleAnywhere, Transient, NonTransactional, Category = "Texture Synthesis")
	FName InputsConfigName;

	/** A copy of the model settings the session loaded; valid while bActive. */
	UPROPERTY(VisibleAnywhere, Transient, NonTransactional, Category = "Texture Synthesis")
	FCharacterTextureSynthesisModelSettings ActiveModelSettings;

	/** A copy of the mapping entry that applies to the active appearance; valid while bActive. */
	UPROPERTY(VisibleAnywhere, Transient, NonTransactional, Category = "Texture Synthesis")
	FCharacterMaterialEditTextureSynthesisMapping ActiveMapping;

	/** Whether the active appearance synthesizes textures (ActiveModelSettings and ActiveMapping are set). */
	UPROPERTY(VisibleAnywhere, Transient, NonTransactional, Category = "Texture Synthesis")
	bool bActive = false;

	/** ActiveModelSettings' synthesis inputs hash when the session started its load. */
	FBlake3Hash ActiveModelSettingsHash;

	/** The model the session was created for. */
	UPROPERTY(VisibleAnywhere, Transient, NonTransactional, Category = "Texture Synthesis")
	FSoftObjectPath ActiveModel;

	/** The inputs property and bound outputs of ActiveMapping when last applied; they change what is requested, not the pixels. */
	UPROPERTY(VisibleAnywhere, Transient, NonTransactional, Category = "Debug")
	uint32 ActiveWiringHash = 0;

	UPROPERTY(VisibleAnywhere, Transient, NonTransactional, Category = "Texture Synthesis")
	TWeakObjectPtr<USkeletalMesh> HeadMesh;

	UPROPERTY(VisibleAnywhere, Transient, NonTransactional, Category = "Debug")
	FString HeadMeshKey;

	/** The textures shown and written to the materials, per output; each is the output's texture in OutputTextures. */
	UPROPERTY(VisibleAnywhere, Transient, NonTransactional, Category = "Texture Synthesis")
	TMap<FName, TObjectPtr<UTexture2D>> DisplayTextures;

	/**
	 * One texture per output, kept while the tool is active so that each result is written into it rather than into a new
	 * texture: the materials keep sampling the same texture and no texture is left for the garbage collector per result.
	 */
	UPROPERTY(Transient, NonTransactional)
	TMap<FName, TObjectPtr<UTexture2D>> OutputTextures;

	/** The outputs whose texture shows a GPU copy that its CPU mip does not hold yet. */
	TSet<FName> StaleCPUMips;

	/** The source key of DisplayTextures; empty when they are stored textures of unknown currency. */
	UPROPERTY(VisibleAnywhere, Transient, NonTransactional, Category = "Debug")
	FString DisplayKey;

	/** The inputs DisplayTextures were made from, which the parameter bindings are written from; empty while nothing is shown. */
	FInstancedStruct DisplayInputs;

	/** Whether the tool writes the parameter bindings (UpdateParameterBindingsOwnership). */
	bool bOwnsParameterBindings = false;

	/** See GetDisplayRevision; advanced by ResetDisplay, which every change of what is shown goes through. */
	uint32 DisplayRevision = 0;

	/**
	 * The latest request's result, kept so a commit can store it without a new request. Its GPU images are the only GPU
	 * memory the tool keeps for shown results; they are released once it is read back or replaced.
	 */
	UE::TextureSynthesis::FTextureSynthesisResult LatestResult;

	UPROPERTY(VisibleAnywhere, Transient, NonTransactional, Category = "Debug")
	FString LatestImageKey;
	FInstancedStruct LatestInputs;

	/** The GPU result StoreResult reads back to store, its source key (empty when none is pending) and inputs. */
	UE::TextureSynthesis::FTextureSynthesisResult PendingStoreResult;
	FString PendingStoreKey;
	FInstancedStruct PendingStoreInputs;

	UPROPERTY(VisibleAnywhere, Transient, NonTransactional, Category = "Texture Synthesis")
	bool bSynthesize = true;

	TSharedPtr<UE::TextureSynthesis::FTextureSynthesisSession> Session;

	/** Identify the latest initialization and request; an initialization also advances LatestRequestId. */
	UPROPERTY(VisibleAnywhere, Transient, NonTransactional, Category = "Debug")
	uint32 InitializationId = 0;

	UPROPERTY(VisibleAnywhere, Transient, NonTransactional, Category = "Debug")
	uint64 LatestRequestId = 0;

	/** The request whose result is shown, or LatestRequestId when a stored or kept texture is shown. Results this old are never shown. */
	UPROPERTY(VisibleAnywhere, Transient, NonTransactional, Category = "Debug")
	uint64 ShownRequestId = 0;

	/** See FInitParams::LogName. */
	UPROPERTY(VisibleAnywhere, Transient, NonTransactional, Category = "Debug")
	FString LogName;

	/** Why Refresh runs; set by its callers. */
	ERefreshReason RefreshReason = ERefreshReason::Edit;

	/** Whether the latest load of the session succeeded. */
	UPROPERTY(VisibleAnywhere, Transient, NonTransactional, Category = "Texture Synthesis")
	bool bModelLoaded = false;

	/** Set while the model asset loads asynchronously. */
	UPROPERTY(VisibleAnywhere, Transient, NonTransactional, Category = "Texture Synthesis")
	bool bWaitingForModel = false;

	/** The error of the latest load of the session. */
	UPROPERTY(VisibleAnywhere, Transient, NonTransactional, Category = "Texture Synthesis")
	FText ModelError;

	/** The source key of the request in flight; empty when none is. */
	UPROPERTY(VisibleAnywhere, Transient, NonTransactional, Category = "Debug")
	FString InFlightKey;

	/** Set while a material edit parameter commit notifies; the commit rebakes after its listeners. */
	bool bInMaterialEditParameterCommit = false;

	/** The transaction the latest commit recorded this tool in; a late result records only into it. */
	FGuid CommitTransactionId;

#if WITH_DEV_AUTOMATION_TESTS
	TMap<uint64, double> RequestStartSecondsForTests;
	TArray<TSharedRef<FResultTimingForTests, ESPMode::ThreadSafe>> ResultTimingsForTests;
	FStoreTimingForTests LastStoreTimingForTests;
#endif
};

#undef UE_API
