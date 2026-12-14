// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

/*=============================================================================
	ShaderCodeLibrary.h: 
=============================================================================*/

#pragma once

#include "Containers/Array.h"
#include "Containers/ArrayView.h"
#include "Containers/ContainerAllocationPolicies.h"
#include "Containers/Map.h"
#include "Containers/Set.h"
#include "Containers/SparseArray.h"
#include "Containers/StringFwd.h"
#include "Containers/UnrealString.h"
#include "Delegates/Delegate.h"
#include "HAL/Platform.h"
#include "HAL/PlatformCrt.h"
#include "Logging/LogMacros.h"
#include "RHI.h"
#include "RHIDefinitions.h"
#include "Serialization/Archive.h"
#include "ShaderMapAssetAssociation.h"
#include "Templates/Function.h"
#include "Templates/RefCounting.h"
#include "UObject/NameTypes.h"

#define UE_API RENDERCORE_API

UE_API DECLARE_LOG_CATEGORY_EXTERN(LogShaderLibrary, Log, All);

class FShaderMapResource;
class FShaderMapResourceCode;
class FShaderPipeline;

class FIoBuffer;
class FIoChunkId;
class IPlugin;
class UObject;

#if WITH_EDITOR
class FCbFieldView;
class FCbWriter;
#endif

struct FShaderHash;

struct FShaderCodeLibraryPipeline
{
	FShaderHash Shaders[SF_NumGraphicsFrequencies];
	mutable uint32 Hash;

	/** Fills the hashes from the pipeline stage shaders */
	UE_API void Initialize(const FShaderPipeline* Pipeline);

	FShaderCodeLibraryPipeline() : Hash(0) {}

	friend bool operator ==(const FShaderCodeLibraryPipeline& A,const FShaderCodeLibraryPipeline& B)
	{
		for (uint32 Frequency = 0u; Frequency < SF_NumGraphicsFrequencies; ++Frequency)
		{
			if (A.Shaders[Frequency] != B.Shaders[Frequency])
			{
				return false;
			}
		}
		return true;
	}

	friend uint32 GetTypeHash(const FShaderCodeLibraryPipeline &Key)
	{
		if(!Key.Hash)
		{
			for (uint32 Frequency = 0u; Frequency < SF_NumGraphicsFrequencies; ++Frequency)
			{
				Key.Hash = HashCombine(Key.Hash, GetTypeHash(Key.Shaders[Frequency]));
			}
		}
		return Key.Hash;
	}

	/** Computes a longer hash that uniquely identifies the whole pipeline, used in FStableShaderKeyAndValue */
	UE_API void GetPipelineHash(FShaderHash& Output);

	friend FArchive& operator<<( FArchive& Ar, FShaderCodeLibraryPipeline& Info )
	{
		for (uint32 Frequency = 0u; Frequency < SF_NumGraphicsFrequencies; ++Frequency)
		{
			Ar << Info.Shaders[Frequency];
		}
		return Ar << Info.Hash;
	}
};

struct FCompactFullName
{
	TArray<FName, TInlineAllocator<16>> ObjectClassAndPath;

	bool operator==(const FCompactFullName& Other) const
	{
		return ObjectClassAndPath == Other.ObjectClassAndPath;
	}

	UE_API FString ToString() const;
	UE_API FString ToStringPathOnly() const;
	UE_API void AppendString(FStringBuilderBase& Out) const;
	UE_API void AppendString(FAnsiStringBuilderBase& Out) const;
	UE_API void ParseFromString(const FStringView& Src);
	friend UE_API uint32 GetTypeHash(const FCompactFullName& A);

#if WITH_EDITOR
	/** Used to set up some compact FName paths for the FCompactFullName */
	UE_API void SetCompactFullNameFromObject(UObject* InDepObject);
	UE_API FString GetPackageNameOnly() const;
#endif
};


struct FStableShaderKeyAndValue
{
	FCompactFullName ClassNameAndObjectPath;
	FName ShaderType;
	FName ShaderClass;
	FName MaterialDomain;
	FName FeatureLevel;
	FName QualityLevel;
	FName TargetFrequency;
	FName TargetPlatform;
	FName VFType;
	FName PermutationId;
	FShaderHash PipelineHash;

	uint32 KeyHash;

	FShaderHash OutputHash;

	FStableShaderKeyAndValue()
		: KeyHash(0)
	{
	}

	UE_API void ComputeKeyHash();
	UE_API void ParseFromString(const FStringView& Src);
	UE_API FString ToString() const;
	UE_API void ToString(FString& OutResult) const;
	UE_API void AppendString(FAnsiStringBuilderBase& Out) const;
	static UE_API FString HeaderLine();

	/** Computes pipeline hash from the passed pipeline. Pass nullptr to clear */
	UE_API void SetPipelineHash(const FShaderPipeline* Pipeline);

	friend bool operator ==(const FStableShaderKeyAndValue& A, const FStableShaderKeyAndValue& B)
	{
		return
			A.ClassNameAndObjectPath == B.ClassNameAndObjectPath &&
			A.ShaderType == B.ShaderType &&
			A.ShaderClass == B.ShaderClass &&
			A.MaterialDomain == B.MaterialDomain &&
			A.FeatureLevel == B.FeatureLevel &&
			A.QualityLevel == B.QualityLevel &&
			A.TargetFrequency == B.TargetFrequency &&
			A.TargetPlatform == B.TargetPlatform &&
			A.VFType == B.VFType &&
			A.PermutationId == B.PermutationId &&
			A.PipelineHash == B.PipelineHash;
	}

	friend uint32 GetTypeHash(const FStableShaderKeyAndValue &Key)
	{
		return Key.KeyHash;
	}
};

struct FStableShaderKeyFuncs : BaseKeyFuncs<TUniquePtr<FStableShaderKeyAndValue>, FStableShaderKeyAndValue>
{
	[[nodiscard]] static FORCEINLINE const FStableShaderKeyAndValue& GetSetKey(const TUniquePtr<FStableShaderKeyAndValue>& Element)
	{
		return *Element;
	}

	[[nodiscard]] static FORCEINLINE bool Matches(const FStableShaderKeyAndValue& A, const FStableShaderKeyAndValue& B)
	{
		return A == B;
	}

	/** Calculates a hash index for a key. */
	[[nodiscard]] static FORCEINLINE uint32 GetKeyHash(const FStableShaderKeyAndValue& Key)
	{
		return GetTypeHash(Key);
	}
};

using FStableShaderSet = TSet<TUniquePtr<FStableShaderKeyAndValue>, FStableShaderKeyFuncs>;

#if WITH_EDITOR
UE_API void WriteToCompactBinary(FCbWriter& Writer, const FStableShaderKeyAndValue& Key, 
	const TMap<FShaderHash, int32>& HashToIndex);
UE_API bool LoadFromCompactBinary(FCbFieldView Field, FStableShaderKeyAndValue& Key,
	const TArray<FShaderHash>& IndexToHash);
#endif


DECLARE_DELEGATE_OneParam(FSharedShaderMapResourceExplicitRelease, const FShaderMapResource*);
UE_API extern FSharedShaderMapResourceExplicitRelease OnSharedShaderMapResourceExplicitRelease;

namespace UE::ShaderLibrary
{
	/** If bound, invoked from the shader-library deferred deleter's end-of-frame callback when destroying a
	 *  FShaderLibraryInstance whose Resources will trigger FRHIShader destruction. The provided functor does
	 *  the actual destruction. Engine binds this to wrap the destruction.
	 *
	 *  Left unbound by default — if so skip the recreate and destroy directly. */
	UE_API extern TUniqueFunction<void(TFunctionRef<void()> DoUnload)> GUnloadShaderLibraryWithRenderStateRecreate;

	enum class EShaderWorkAdmission : uint8
	{
		/** Refused from BeginShaderWorkMove until EndShaderWorkMove; the caller skips the work. Never blocks. */
		Optional,
		/** Admitted while ReleaseOrMoveShaderMapResources waits for admitted work; waits only while it moves shader map resources between library instances. */
		Required,
	};

	/** Admission for work that reads shader map resource library bindings: while admitted, ReleaseOrMoveShaderMapResources doesn't move them.
	 *  Nested scopes on the same thread are always admitted and never block. Destroy it on the creating thread: nesting is tracked per thread. */
	class FShaderWorkAdmissionScope
	{
	public:
		[[nodiscard]] UE_API explicit FShaderWorkAdmissionScope(EShaderWorkAdmission Mode);
		UE_API ~FShaderWorkAdmissionScope();

		UE_NONCOPYABLE(FShaderWorkAdmissionScope);

		bool IsAdmitted() const
		{
			return bAdmitted;
		}

	private:
		bool bAdmitted = false;
	};
}

using FSharedShaderCodeRequest = TTSMulticastDelegate<void(const FShaderHash&, FArchive*)>; // thread-safe because it's "broadcasted" concurrently
using FSharedShaderCodeRelease = TMulticastDelegate<void(const FShaderHash&)>;

// Collection of unique shader code
// Populated at cook time
struct FShaderCodeLibrary
{
	/** Adds the hooks for OnPakFileMounted, since pak opening normally happens earlier. */
	static UE_API void PreInit();

	/** This is the real initialization function. */
	static UE_API void InitForRuntime(EShaderPlatform ShaderPlatform);
	static UE_API void Shutdown();

	static UE_API bool IsEnabled();

	static UE_API bool AreShaderMapsPreloadedAtLoadTime();

	/**
	 * Makes a number of ChunkIDs known to the library.
	 * 
	 * Normally the library is tracking chunk IDs runtime itself by listening to the pak mounted notifications.
	 * However, sometimes shaderbytecode files are moved between the chunks by the packaging code can can end up being
	 * preloaded.
	 * Takes C array and not TArray because that makes easier to hardcode the chunk IDs (which is the intended use case for this function).
	 */
	static UE_API void AddKnownChunkIDs(const int32* IDs, const int32 NumChunkIDs);

	/** 
	 * Open a named library.
	 * 
	 * At runtime this will open the shader library with this name.
	 * @param Name is a high level description of the library (usually a project name or "Global")
	 * @param Directory location of the .ushadercode file
	 * @param bMonolithicOnly If true, only attempt to open a monolithic library (no chunks)
	 * @return true if successful
	 */
	static UE_API bool OpenLibrary(FString const& Name, FString const& Directory, bool bMonolithicOnly = false);

#if WITH_RUNTIME_FEATURE_LEVEL_SWITCH
	/**
	 * Open a named library's archives for a secondary shader platform so its bytecode is resident alongside
	 * the primary platform's. The entry is tracked under a suffixed key and closed alongside the primary by
	 * CloseLibrary(). No-op if AllowRuntimeFeatureLevelSwitch() is false.
	 * @return true when the secondary platform's library is resident after the call (newly opened, or
	 *         already open from an earlier call); false otherwise.
	 */
	static UE_API bool OpenLibraryForPlatform(FString const& Name, FString const& Directory, EShaderPlatform InShaderPlatform);

	/** Whether a named library's archives for a secondary shader platform are resident, as OpenLibraryForPlatform makes them. */
	static UE_API bool IsLibraryOpenForPlatform(FString const& Name, EShaderPlatform InShaderPlatform);
#endif

	/**
	 * Close a named library.
	 *
	 * At runtime this will release the library data and further requests for shaders from this library will fail.
	 */
	static UE_API void CloseLibrary(FString const& Name);

	static UE_API bool ContainsShaderCode(const FShaderHash& Hash);
    static UE_API bool ContainsShaderCode(const FShaderHash& Hash, const FString& LogicalLibraryName);

	static UE_API TRefCountPtr<FShaderMapResource> LoadResource(const FShaderHash& Hash, FArchive* Ar);

	static UE_API bool PreloadShader(const FShaderHash& Hash, FArchive* Ar);
	static UE_API bool ReleasePreloadedShader(const FShaderHash& Hash);

	static UE_API FVertexShaderRHIRef CreateVertexShader(EShaderPlatform Platform, const FShaderHash& Hash);
	static UE_API FPixelShaderRHIRef CreatePixelShader(EShaderPlatform Platform, const FShaderHash& Hash);
	static UE_API FGeometryShaderRHIRef CreateGeometryShader(EShaderPlatform Platform, const FShaderHash& Hash);
	static UE_API FComputeShaderRHIRef CreateComputeShader(EShaderPlatform Platform, const FShaderHash& Hash);
	static UE_API FMeshShaderRHIRef CreateMeshShader(EShaderPlatform Platform, const FShaderHash& Hash);
	static UE_API FAmplificationShaderRHIRef CreateAmplificationShader(EShaderPlatform Platform, const FShaderHash& Hash);
	static UE_API FRayTracingShaderRHIRef CreateRayTracingShader(EShaderPlatform Platform, const FShaderHash& Hash, EShaderFrequency Frequency);

	// Total number of shader entries in the library
	static UE_API uint32 GetShaderCount(void);
	
	// The shader platform that the library manages - at runtime this will only be one
	static UE_API EShaderPlatform GetRuntimeShaderPlatform(void);

	// Safely assign the hash to a shader object
	static UE_API void SafeAssignHash(FRHIShader* InShader, const FShaderHash& Hash);

	// Delegate called whenever shader code is requested.
	static UE_API FDelegateHandle RegisterSharedShaderCodeRequestDelegate_Handle(const FSharedShaderCodeRequest::FDelegate& Delegate);
	static UE_API void UnregisterSharedShaderCodeRequestDelegate_Handle(FDelegateHandle Handle);

	// Disables opening the specified plugin's shader library on mount
	static UE_API void DontOpenPluginShaderLibraryOnMount(const FString& PluginName);
	
	// Open the plugin's shader library
	// @param bMonolithicOnly If true, only attempt to open a monolithic library (no chunks) - which is a default behavior for DLC plugins, see FShaderLibraryChunkDataGenerator.
	static UE_API void OpenPluginShaderLibrary(IPlugin& Plugin, bool bMonolithicOnly = true);

#if WITH_EDITOR
	/** Whether cook-serialized shader maps must embed their shader code inline instead of adding it to the shader library */
	static UE_API bool IsInlineShaderCodeForced();

	/** Forces cook-serialized shader maps to embed their shader code inline */
	static UE_API void SetForceInlineShaderCode(bool bForce);
#endif
};

#undef UE_API
