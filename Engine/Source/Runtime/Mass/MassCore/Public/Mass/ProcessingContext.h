// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Mass/ExecutionContext.h"
#include "Mass/CommandBuffer.h"
#include "Mass/EntityManager.h"
#include "Misc/Optional.h"
#include "StructUtils/InstancedStruct.h"

#define UE_API MASSCORE_API

namespace UE::Mass
{
	struct FProcessingContext
	{
		/**
		 * Takes over Other's hosted execution context, command buffer and AuxData.
		 * Other keeps its entity manager and creates a fresh execution context if asked again.
		 */
		FProcessingContext(FProcessingContext&& Other);

		explicit FProcessingContext(FMassEntityManager& InEntityManager, const float InDeltaSeconds = 0.f, const bool bInFlushCommandBuffer = true);
		explicit FProcessingContext(const TSharedRef<FMassEntityManager>& InEntityManager, const float InDeltaSeconds = 0.f, const bool bInFlushCommandBuffer = true);
		explicit FProcessingContext(TSharedRef<FMassEntityManager>&& InEntityManager, const float InDeltaSeconds = 0.f, const bool bInFlushCommandBuffer = true);
		explicit FProcessingContext(const TSharedPtr<FMassEntityManager>& InEntityManager, const float InDeltaSeconds = 0.f, const bool bInFlushCommandBuffer = true);
		UE_API ~FProcessingContext();

		/**
		 * Returns the hosted execution context, creating it on first call.
		 * The reference stays valid until this processing context is moved from, its rvalue overload runs, or it is destroyed.
		 */
		[[nodiscard]] FMassExecutionContext& GetExecutionContext() &;

		/**
		 * Moves the hosted execution context out and destroys the hosted one, creating it first if needed.
		 * Any reference previously returned by the lvalue overload dangles afterwards.
		 * The caller takes over the command buffer: this processing context's destructor neither flushes nor appends it.
		 */
		[[nodiscard]] FMassExecutionContext GetExecutionContext() &&;
		bool GetWillFlushCommands() const;
		float GetDeltaSeconds() const;

		void SetCommandBuffer(TSharedPtr<FMassCommandBuffer>&& InCommandBuffer);
		void SetCommandBuffer(const TSharedPtr<FMassCommandBuffer>& InCommandBuffer);

		const TSharedRef<FMassEntityManager>& GetEntityManager() const;
		TSharedRef<FMassEntityManager>& GetEntityManager();

		FInstancedStruct AuxData;

	private:
		TSharedPtr<FMassCommandBuffer> CommandBuffer;
		TSharedRef<FMassEntityManager> EntityManager;
		float DeltaSeconds = 0.f;

		/**
		 * If set to "true" the MassExecutor will flush commands at the end of given execution function.
		 * If "false" the caller is responsible for manually flushing the commands.
		 */
		bool bFlushCommandBuffer = true;

	protected:
		TOptional<FMassExecutionContext> HostedExecutionContext;
	};

	//----------------------------------------------------------------------//
	// INLINES
	//----------------------------------------------------------------------//
	// @todo remove the deprecation disabling once CommandBuffer and EntityManager are moved to `protected` and un-deprecated (around UE5.8)
	PRAGMA_DISABLE_DEPRECATION_WARNINGS
	inline FProcessingContext::FProcessingContext(FMassEntityManager& InEntityManager, const float InDeltaSeconds, const bool bInFlushCommandBuffer)
		: FProcessingContext(/*MoveTemp*/(InEntityManager.AsShared()), InDeltaSeconds, bInFlushCommandBuffer)
	{

	}

	inline FProcessingContext::FProcessingContext(const TSharedRef<FMassEntityManager>& InEntityManager, const float InDeltaSeconds, const bool bInFlushCommandBuffer)
		: EntityManager(InEntityManager)
		, DeltaSeconds(InDeltaSeconds)
		, bFlushCommandBuffer(bInFlushCommandBuffer)
	{

	}

	inline FProcessingContext::FProcessingContext(TSharedRef<FMassEntityManager>&& InEntityManager, const float InDeltaSeconds, const bool bInFlushCommandBuffer)
		: EntityManager(MoveTemp(InEntityManager))
		, DeltaSeconds(InDeltaSeconds)
		, bFlushCommandBuffer(bInFlushCommandBuffer)
	{

	}

	inline FProcessingContext::FProcessingContext(const TSharedPtr<FMassEntityManager>& InEntityManager, const float InDeltaSeconds, const bool bInFlushCommandBuffer)
		: FProcessingContext(InEntityManager.ToSharedRef(), InDeltaSeconds, bInFlushCommandBuffer)
	{

	}

	inline FProcessingContext::FProcessingContext(FProcessingContext&& Other)
		: AuxData(MoveTemp(Other.AuxData))
		, CommandBuffer(MoveTemp(Other.CommandBuffer))
		, EntityManager(Other.EntityManager)
		, DeltaSeconds(Other.DeltaSeconds)
		, bFlushCommandBuffer(Other.bFlushCommandBuffer)
		, HostedExecutionContext(MoveTemp(Other.HostedExecutionContext))
	{
		// TOptional's move leaves Other set, and Other's destructor would treat it as live and dereference Other's moved-out command buffer
		Other.HostedExecutionContext.Reset();
	}

	inline FMassExecutionContext& FProcessingContext::GetExecutionContext() &
	{
		if (HostedExecutionContext.IsSet() == false)
		{
			FMassExecutionContext& ExecutionContext = HostedExecutionContext.Emplace(*EntityManager, DeltaSeconds);

			if (CommandBuffer.IsValid() == false)
			{
				CommandBuffer = MakeShareable(new FMassCommandBuffer());
			}

			ExecutionContext.SetDeferredCommandBuffer(CommandBuffer);

			ExecutionContext.SetFlushDeferredCommands(false);
			ExecutionContext.SetAuxData(AuxData);
			ExecutionContext.SetExecutionType(EMassExecutionContextType::Processor);
		}
		return HostedExecutionContext.GetValue();
	}

	inline FMassExecutionContext FProcessingContext::GetExecutionContext() &&
	{
		FMassExecutionContext Result(MoveTemp(GetExecutionContext()));
		// the destructor gates flushing on IsSet(), and this context's command buffer has moved out with Result
		HostedExecutionContext.Reset();
		CommandBuffer.Reset();

		return Result;
	}

	inline void FProcessingContext::SetCommandBuffer(TSharedPtr<FMassCommandBuffer>&& InCommandBuffer)
	{
		checkf(HostedExecutionContext.IsSet() == false, TEXT("Setting command buffer after ExecutionContext creation is not supported"));
		if (HostedExecutionContext.IsSet() == false)
		{
			CommandBuffer = MoveTemp(InCommandBuffer);
		}
	}

	inline void FProcessingContext::SetCommandBuffer(const TSharedPtr<FMassCommandBuffer>& InCommandBuffer)
	{
		checkf(HostedExecutionContext.IsSet() == false, TEXT("Setting command buffer after ExecutionContext creation is not supported"));
		if (HostedExecutionContext.IsSet() == false)
		{
			CommandBuffer = InCommandBuffer;
		}
	}

	inline const TSharedRef<FMassEntityManager>& FProcessingContext::GetEntityManager() const
	{
		return EntityManager;
	}

	inline TSharedRef<FMassEntityManager>& FProcessingContext::GetEntityManager()
	{
		return EntityManager;
	}

	inline bool FProcessingContext::GetWillFlushCommands() const
	{
		return bFlushCommandBuffer;
	}

	inline float FProcessingContext::GetDeltaSeconds() const
	{
		return DeltaSeconds;
	}

	PRAGMA_ENABLE_DEPRECATION_WARNINGS
} // namespace UE::Mass

#undef UE_API
