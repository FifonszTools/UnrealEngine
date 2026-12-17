// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "CoreTypes.h"
#include "RenderResourceHandle.h"

#if WITH_EDITOR

#include "Compression/CompressedBuffer.h"
#include "Containers/Array.h"
#include "Containers/ArrayView.h"
#include "Containers/SharedString.h"
#include "Containers/StringView.h"
#include "Containers/UnrealString.h"
#include "DerivedDataBuildDefinition.h"
#include "DerivedDataBuildFunction.h"
#include "DerivedDataBuildFunctionFactory.h"
#include "DerivedDataBuildKey.h"
#include "DerivedDataCacheKey.h"
#include "HAL/Event.h"
#include "HAL/PreprocessorHelpers.h"
#include "IO/IoHash.h"
#include "Memory/SharedBuffer.h"
#include "Misc/Guid.h"
#include "Misc/StringBuilder.h"
#include "RenderResourceEditorPayloadSource.h"
#include "Serialization/CompactBinary.h"
#include "Serialization/CompactBinaryWriter.h"
#include "Serialization/MemoryWriter.h"
#include "Templates/Function.h"
#include "Templates/SharedPointer.h"

#include <atomic>

class ITargetPlatform;

/** What a kind's SaveRecipe writes the fields of its recipe object with. */
using FRenderResourceRecipeWriter = FCbWriter;

/** What a kind's BuildPayload writes its payload with. */
using FRenderResourcePayloadWriter = FMemoryWriter;

namespace UE::RenderResource
{
	/** The value of a render resource build output, and so of its cache record. */
	RENDERRESOURCEFRAMEWORK_API const UE::DerivedData::FValueId& GetPayloadValueId();

	/** Where the values of a build output are cached: the record of its cache key. */
	RENDERRESOURCEFRAMEWORK_API FPayloadLocation MakeResourceRecordLocation(const UE::DerivedData::FCacheKey& RecordKey);

	/** The one cache bucket of every render resource build output; build functions configure it. */
	RENDERRESOURCEFRAMEWORK_API const UE::DerivedData::FCacheBucket& GetRecordBucket();

	enum class ECreationSource : uint8
	{
		None,
		CacheHit,
		Built,
	};

	/** What a source builds from: its build definition, whose key is the DDC key. */
	struct FBuildInput
	{
		/** Unset when the source has nothing to build. */
		UE::DerivedData::FOptionalBuildDefinition Definition;
	};

	/**
	 * What a source makes its build input with, made by the framework for one platform.
	 * The source gets its kind's platform settings from it and passes it on to the kind's MakeBuildInput; the platform itself stays with the framework.
	 */
	class FBuildInputContext
	{
	private:
		explicit FBuildInputContext(const ITargetPlatform* InTargetPlatform)
			: TargetPlatform(InTargetPlatform)
		{
		}

		friend struct FBuildInputContextAccess;
		template<typename TraitsType>
		friend class TRenderResourceCreation;

		const ITargetPlatform* TargetPlatform = nullptr;
	};

	struct FCreationParams
	{
		/** Handle and SourcePath only name the request in log messages. */
		FRenderResourceHandle Handle;
		FString SourcePath;
		UE::DerivedData::FOptionalBuildDefinition Definition;
		/** Selects the build session; null for the editor. */
		const ITargetPlatform* TargetPlatform = nullptr;
		/** Builds without querying the cache, for a payload the cache lost. */
		bool bSkipCacheQuery = false;
	};

	struct FCreationResult
	{
		bool bSucceeded = false;
		ECreationSource Source = ECreationSource::None;
		/** The record of the build output, under the build's cache key. */
		FPayloadLocation Location;
		FIoHash PayloadHash;
		uint64 PayloadSize = 0;
		/** The built payload, set only by a build that skipped the cache query; null otherwise. */
		FCompressedBuffer Payload;
	};

	using FOnCreationComplete = TUniqueFunction<void(const FCreationResult& Result)>;

	/** One fetch-or-build. Completion is polled (cook) or delivered to the completion callback on any thread (editor). */
	class FCreationRequest
	{
	public:
		bool IsComplete() const
		{
			return bComplete.load(std::memory_order_acquire);
		}

		/** Blocking. Prefer polling IsComplete where the caller can do other work. */
		RENDERRESOURCEFRAMEWORK_API void Wait();

		const FCreationResult& GetResult() const
		{
			check(IsComplete());
			return Result;
		}

	private:
		friend struct FCreationRequestAccess;

		FCreationResult Result;
		std::atomic<bool> bComplete = false;
		FEventRef CompletedEvent { EEventMode::ManualReset };
	};

	/**
	 * Fetches Params.Definition's output from the cache, or builds it locally (no remote execution yet) and stores it so renderers holding the name can resolve it.
	 * The result names the payload's cache record; the bytes are not fetched, but a build that skipped the cache query keeps the ones it built.
	 * A failed build stores nothing, so the next request retries; a build whose output reached no cache fails, since nothing could load it.
	 */
	RENDERRESOURCEFRAMEWORK_API TSharedRef<FCreationRequest> FetchOrBuildAsync(FCreationParams&& Params, FOnCreationComplete&& OnComplete);

	namespace Private
	{
		/** The constant of a definition that holds the kind's recipe. */
		inline constexpr FUtf8StringView RecipeConstantKey = UTF8TEXTVIEW("Recipe");

		/**
		 * The build input of a recipe. The definition holds nothing of a platform but what the recipe holds.
		 * Any thread.
		 */
		RENDERRESOURCEFRAMEWORK_API FBuildInput CreateBuildInput(FUtf8StringView FunctionName, FRenderResourceRecipeWriter& RecipeWriter);

		/**
		 * The version a kind's build function registers: the kind's own combined with the framework's.
		 * The framework's changes with the framework code that runs in a build and with what URenderResourceAsset cooks, so either change misses the cache and recooks the kind's assets.
		 */
		RENDERRESOURCEFRAMEWORK_API FGuid MakeBuildFunctionVersion(const FGuid& KindVersion);
	}

	/**
	 * Kind-specific creation over DDC2 builds.
	 * Register the kind's build function once with UE_RENDER_RESOURCE_BUILD_FUNCTION(TraitsType) in a source file.
	 * The source copies into the recipe only the settings its asset uses, so platforms whose settings differ only in others share the asset's definition and DDC key.
	 *
	 * TraitsType provides:
	 *   using FKindTag; using FRecipe;
	 *   static FUtf8StringView GetBuildFunctionName();     // The kind's name; names its build function.
	 *   static FGuid GetBuildFunctionVersion();            // Change it whenever the build's output changes for the same recipe.
	 *   static void SaveRecipe(const FRecipe& Recipe, FRenderResourceRecipeWriter& Writer);    // The recipe object's fields.
	 *   static bool LoadRecipe(const FCbObject& Constant, FRecipe& OutRecipe);
	 *   static bool BuildPayload(const FRecipe& Recipe, FRenderResourcePayloadWriter& Writer);    // Pure: any thread or worker.
	 * and, only for a kind whose builds depend on the target platform:
	 *   static FCbObject GetPlatformSettings(const ITargetPlatform* TargetPlatform);    // Null for the running platform.
	 * which returns the platform settings any of its builds can depend on, from the platform alone: it reads no asset and runs on any thread.
	 */
	template<typename TraitsType>
	class TRenderResourceCreation
	{
	public:
		using FTraits = TraitsType;
		using FKindTag = typename FTraits::FKindTag;
		using FRecipe = typename FTraits::FRecipe;
		using FHandle = TRenderResourceHandle<FKindTag>;

		struct FResult
		{
			bool bSucceeded = false;
			ECreationSource Source = ECreationSource::None;
			FPayloadLocation Location;
			FIoHash PayloadHash;
			uint64 PayloadSize = 0;
		};

		using FOnComplete = TUniqueFunction<void(const FResult& Result)>;

		/** The kind's platform settings for Context's platform, which the recipe takes its platform values from; empty for a kind without any. */
		static FCbObject GetPlatformSettings(const FBuildInputContext& Context)
		{
			if constexpr (requires { FTraits::GetPlatformSettings(Context.TargetPlatform); })
			{
				return FTraits::GetPlatformSettings(Context.TargetPlatform);
			}
			else
			{
				return FCbObject();
			}
		}

		/** The build input of a recipe made for Context, for IRenderResourceSource::MakeBuildInput. Any thread. */
		static FBuildInput MakeBuildInput(const FRecipe& Recipe, const FBuildInputContext& Context)
		{
			FRenderResourceRecipeWriter Writer;
			Writer.BeginObject();
			FTraits::SaveRecipe(Recipe, Writer);
			Writer.EndObject();
			return Private::CreateBuildInput(FTraits::GetBuildFunctionName(), Writer);
		}

		/** The recipe's build definition: its key is the DDC key. */
		static UE::DerivedData::FBuildDefinition MakeBuildDefinition(const FRecipe& Recipe, const ITargetPlatform* TargetPlatform)
		{
			return MakeBuildInput(Recipe, FBuildInputContext(TargetPlatform)).Definition.Get();
		}

		static TSharedRef<FCreationRequest> FetchOrBuildAsync(const FHandle& Handle, FStringView SourcePath, const FRecipe& Recipe,
			FOnComplete&& OnComplete = nullptr, const ITargetPlatform* TargetPlatform = nullptr)
		{
			FBuildInput Input = MakeBuildInput(Recipe, FBuildInputContext(TargetPlatform));
			FCreationParams Params;
			Params.Handle = Handle.GetUntyped();
			Params.SourcePath = FString(SourcePath);
			Params.Definition = MoveTemp(Input.Definition);
			Params.TargetPlatform = TargetPlatform;

			FOnCreationComplete OnCreationComplete;
			if (OnComplete)
			{
				OnCreationComplete = [OnComplete = MoveTemp(OnComplete)](const FCreationResult& Result)
				{
					OnComplete(ToResult(Result));
				};
			}
			return UE::RenderResource::FetchOrBuildAsync(MoveTemp(Params), MoveTemp(OnCreationComplete));
		}

		static FResult ToResult(const FCreationResult& Result)
		{
			FResult Typed;
			Typed.bSucceeded = Result.bSucceeded;
			Typed.Source = Result.Source;
			Typed.Location = Result.Location;
			Typed.PayloadHash = Result.PayloadHash;
			Typed.PayloadSize = Result.PayloadSize;
			return Typed;
		}
	};

	/** The DDC2 build function of a kind. Pure and worker-compatible: nothing may come from UObjects or globals. */
	template<typename TraitsType>
	class TRenderResourceBuildFunction final : public UE::DerivedData::IBuildFunction
	{
	public:
		using FTraits = TraitsType;
		using FRecipe = typename FTraits::FRecipe;

		virtual const FUtf8SharedString& GetName() const override
		{
			static const FUtf8SharedString Name(FTraits::GetBuildFunctionName());
			return Name;
		}

		virtual FGuid GetVersion() const override
		{
			return Private::MakeBuildFunctionVersion(FTraits::GetBuildFunctionVersion());
		}

		virtual void Configure(UE::DerivedData::FBuildConfigContext& Context) const override
		{
			Context.SetCacheBucket(GetRecordBucket());
		}

		virtual void Build(UE::DerivedData::FBuildContext& Context) const override
		{
			FRecipe Recipe;
			if (!FTraits::LoadRecipe(Context.FindConstant(Private::RecipeConstantKey), Recipe))
			{
				Context.AddError(TEXT("The render resource recipe constant does not load."));
				return;
			}

			TArray<uint8> Bytes;
			FRenderResourcePayloadWriter Writer(Bytes);
			if (!FTraits::BuildPayload(Recipe, Writer) || Writer.IsError() || Bytes.IsEmpty())
			{
				Context.AddError(TEXT("The render resource build failed."));
				return;
			}

			Context.AddValue(GetPayloadValueId(), MakeSharedBufferFromArray(MoveTemp(Bytes)));
		}
	};
}

/** Registers a kind's build function; once per kind, in a source file of a module loaded wherever the kind builds. */
#define UE_RENDER_RESOURCE_BUILD_FUNCTION(TraitsType) \
	static const UE::DerivedData::TBuildFunctionFactory<UE::RenderResource::TRenderResourceBuildFunction<TraitsType>> UE_JOIN(GRenderResourceBuildFunctionFactory, __LINE__)

#endif
