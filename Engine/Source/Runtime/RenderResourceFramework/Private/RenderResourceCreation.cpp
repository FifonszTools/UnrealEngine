// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "RenderResourceCreation.h"

#if WITH_EDITOR

#include "Containers/Map.h"
#include "Containers/SharedString.h"
#include "DerivedDataBuild.h"
#include "DerivedDataBuildInputResolver.h"
#include "DerivedDataBuildInputs.h"
#include "DerivedDataBuildOutput.h"
#include "DerivedDataBuildSession.h"
#include "DerivedDataBuildTypes.h"
#include "DerivedDataCache.h"
#include "DerivedDataCacheRecord.h"
#include "DerivedDataRequestOwner.h"
#include "DerivedDataValue.h"
#include "HAL/CriticalSection.h"
#include "Interfaces/ITargetPlatform.h"
#include "Misc/Paths.h"
#include "Misc/ScopeLock.h"
#include "RenderResourceFrameworkPrivate.h"
#include "RenderResourceHandlePrivate.h"
#include "Serialization/BulkDataRegistry.h"
#include "Serialization/CompactBinaryWriter.h"
#include "Templates/UniquePtr.h"

namespace UE::RenderResource
{
	struct FCreationRequestAccess
	{
		static void Finish(FCreationRequest& Request, FCreationResult&& Result)
		{
			Request.Result = MoveTemp(Result);
			Request.bComplete.store(true, std::memory_order_release);
			Request.CompletedEvent->Trigger();
		}
	};

	namespace Private
	{
		using namespace UE::DerivedData;

		/** Process lifetime, kept alive so a request outlives whoever started it. */
		static FRequestOwner& GetCreationRequestOwner()
		{
			static FRequestOwner* Owner = []()
			{
				FRequestOwner* NewOwner = new FRequestOwner(EPriority::Normal);
				NewOwner->KeepAlive();
				return NewOwner;
			}();
			return *Owner;
		}

		/** The input resolver of every session: a definition's inputs go to the global resolver, looked up at each use since it may be set after the session was made. */
		class FBuildInputResolver final : public IBuildInputResolver
		{
		public:
			using IBuildInputResolver::ResolveInputData;

			virtual void ResolveInputMeta(const FBuildDefinition& Definition, IRequestOwner& Owner, FOnBuildInputMetaResolved&& OnResolved) override
			{
				if (IBuildInputResolver* GlobalResolver = GetGlobalBuildInputResolver())
				{
					GlobalResolver->ResolveInputMeta(Definition, Owner, MoveTemp(OnResolved));
					return;
				}
				OnResolved({ {}, EStatus::Error });
			}

			virtual void ResolveInputData(const FBuildDefinition& Definition, IRequestOwner& Owner, FOnBuildInputDataResolved&& OnResolved, FBuildInputFilter&& Filter) override
			{
				if (IBuildInputResolver* GlobalResolver = GetGlobalBuildInputResolver())
				{
					GlobalResolver->ResolveInputData(Definition, Owner, MoveTemp(OnResolved), MoveTemp(Filter));
					return;
				}
				OnResolved({ {}, EStatus::Error });
			}
		};

		/** Never destroyed: build callbacks may run during engine exit. */
		struct FBuildSessions
		{
			FCriticalSection Lock;
			FBuildInputResolver Resolver;
			TMap<const ITargetPlatform*, TUniquePtr<FBuildSession>> Sessions;
		};

		static FBuildSessions& GetBuildSessions()
		{
			static FBuildSessions* Sessions = new FBuildSessions();
			return *Sessions;
		}

		/** The build session of a target platform, null for the editor host, kept for the process; the one place to swap in a cooker-provided session later. Any thread. */
		static FBuildSession& GetBuildSession(const ITargetPlatform* TargetPlatform)
		{
			// Like textures and shaders for now; longer term the cooker provides the session of each of its targets.
			FBuildSessions& Sessions = GetBuildSessions();
			FScopeLock ScopeLock(&Sessions.Lock);
			TUniquePtr<FBuildSession>& Session = Sessions.Sessions.FindOrAdd(TargetPlatform);
			if (!Session.IsValid())
			{
				TStringBuilder<64> Name;
				Name << TEXT("RenderResource");
				if (TargetPlatform != nullptr)
				{
					Name << TEXT(".") << TargetPlatform->PlatformName();
				}
				Session = MakeUnique<FBuildSession>(GetBuild().CreateSession(FSharedString(Name.ToView()), &Sessions.Resolver));
			}
			return *Session;
		}

		FBuildInput CreateBuildInput(FUtf8StringView FunctionName, FRenderResourceRecipeWriter& RecipeWriter)
		{
			FBuildDefinitionBuilder Builder = GetBuild().CreateDefinition(FSharedString(WriteToString<64>(FunctionName).ToView()), FUtf8SharedString(FunctionName));
			Builder.AddConstant(RecipeConstantKey, RecipeWriter.Save().AsObject());

			FBuildInput Input;
			Input.Definition = Builder.Build();
			return Input;
		}

		FGuid MakeBuildFunctionVersion(const FGuid& KindVersion)
		{
			// Change it whenever framework code changes what a build produces for the same recipe (the build's values) or what URenderResourceAsset::Serialize cooks.
			static const FGuid FrameworkBuildVersion(0x3c1e9b57, 0x6f0448d2, 0x9a7be4c1, 0x52d08f36);
			return FGuid::Combine(FrameworkBuildVersion, KindVersion);
		}

		struct FCreationState
		{
			FCreationParams Params;
			FOnCreationComplete OnComplete;
			TSharedPtr<FCreationRequest> Request;
		};

		static void Finish(const TSharedRef<FCreationState>& State, FCreationResult&& Result)
		{
			FCreationRequestAccess::Finish(*State->Request, MoveTemp(Result));
			if (State->OnComplete)
			{
				State->OnComplete(State->Request->GetResult());
			}
		}

		static void OnBuildComplete(const TSharedRef<FCreationState>& State, FBuildCompleteParams&& Params)
		{
			if (Params.Status != EStatus::Ok || Params.Output.HasError())
			{
				UE_LOGF(LogRenderResourceFramework, Error, "Failed to build render resource %ls for '%ls'.",
					*LexToString(State->Params.Handle), *State->Params.SourcePath);
				Finish(State, FCreationResult());
				return;
			}

			const FValueWithId& PayloadValue = Params.Output.GetValue(GetPayloadValueId());
			if (!PayloadValue.IsValid() || PayloadValue.GetRawSize() == 0)
			{
				Finish(State, FCreationResult());
				return;
			}
			if (!EnumHasAnyFlags(Params.BuildStatus, EBuildStatus::CacheQueryHit | EBuildStatus::CacheStoreHit))
			{
				UE_LOGF(LogRenderResourceFramework, Error, "Render resource %ls for '%ls' was built, but its output reached no cache, so nothing can load it (build status 0x%x).",
					*LexToString(State->Params.Handle), *State->Params.SourcePath, static_cast<uint32>(Params.BuildStatus));
				Finish(State, FCreationResult());
				return;
			}

			FCreationResult Result;
			Result.bSucceeded = true;
			Result.Source = EnumHasAnyFlags(Params.BuildStatus, EBuildStatus::CacheQueryHit) ? ECreationSource::CacheHit : ECreationSource::Built;
			UE_LOGF(LogRenderResourceFramework, Verbose, "Render resource %ls for '%ls': %ls (build status 0x%x).", *LexToString(State->Params.Handle), *State->Params.SourcePath,
				Result.Source == ECreationSource::CacheHit ? TEXT("cache hit") : TEXT("built locally"), static_cast<uint32>(Params.BuildStatus));
			Result.Location = MakeResourceRecordLocation(Params.CacheKey);
			Result.PayloadHash = PayloadValue.GetRawHash();
			Result.PayloadSize = PayloadValue.GetRawSize();
			if (PayloadValue.HasData())
			{
				Result.Payload = PayloadValue.GetData();
			}
			Finish(State, MoveTemp(Result));
		}
	}

	const UE::DerivedData::FValueId& GetPayloadValueId()
	{
		static const UE::DerivedData::FValueId Id = UE::DerivedData::FValueId::FromName(ANSITEXTVIEW("RenderResourcePayload"));
		return Id;
	}

	FPayloadLocation MakeResourceRecordLocation(const UE::DerivedData::FCacheKey& RecordKey)
	{
		return FPayloadLocation { RecordKey, GetPayloadValueId() };
	}

	const UE::DerivedData::FCacheBucket& GetRecordBucket()
	{
		static const UE::DerivedData::FCacheBucket Bucket(UTF8TEXTVIEW("RenderResource"));
		return Bucket;
	}

	void FCreationRequest::Wait()
	{
		if (!IsComplete())
		{
			CompletedEvent->Wait();
		}
	}

	TSharedRef<FCreationRequest> FetchOrBuildAsync(FCreationParams&& Params, FOnCreationComplete&& OnComplete)
	{
		using namespace UE::DerivedData;

		TSharedRef<Private::FCreationState> State = MakeShared<Private::FCreationState>();
		State->Params = MoveTemp(Params);
		State->OnComplete = MoveTemp(OnComplete);
		State->Request = MakeShared<FCreationRequest>();
		TSharedRef<FCreationRequest> Request = State->Request.ToSharedRef();

		const FCreationParams& StateParams = State->Params;
		if (!StateParams.Definition)
		{
			Private::Finish(State, FCreationResult());
			return Request;
		}

		// TODO: Local builds only for now; Default would include BuildRemote.
		// A rebuild keeps its payload, so a caller that needs the bytes does not fetch them back from the cache.
		const EBuildPolicy BuildPolicy = EBuildPolicy::BuildLocal | (StateParams.bSkipCacheQuery ? EBuildPolicy::CacheStore : (EBuildPolicy::Cache | EBuildPolicy::SkipData));
		Private::GetBuildSession(StateParams.TargetPlatform).Build(StateParams.Definition.Get(), {}, FBuildPolicyBuilder(BuildPolicy).Build(), Private::GetCreationRequestOwner(),
			[State](FBuildCompleteParams&& BuildParams)
			{
				Private::OnBuildComplete(State, MoveTemp(BuildParams));
			});

		return Request;
	}
}

#endif
