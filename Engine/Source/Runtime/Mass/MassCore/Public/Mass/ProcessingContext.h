// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Mass/ExecutionContext.h"
#include "Mass/CommandBuffer.h"
#include "Mass/EntityManager.h"
#include "StructUtils/InstancedStruct.h"

#define UE_API MASSCORE_API

namespace UE::Mass
{
	struct FProcessingContext
	{
		FProcessingContext(FProcessingContext&&) = default;

		explicit FProcessingContext(FMassEntityManager& InEntityManager, const float InDeltaSeconds = 0.f, const bool bInFlushCommandBuffer = true);
		explicit FProcessingContext(const TSharedRef<FMassEntityManager>& InEntityManager, const float InDeltaSeconds = 0.f, const bool bInFlushCommandBuffer = true);
		explicit FProcessingContext(TSharedRef<FMassEntityManager>&& InEntityManager, const float InDeltaSeconds = 0.f, const bool bInFlushCommandBuffer = true);
		explicit FProcessingContext(const TSharedPtr<FMassEntityManager>& InEntityManager, const float InDeltaSeconds = 0.f, const bool bInFlushCommandBuffer = true);
		UE_API ~FProcessingContext();

		[[nodiscard]] FMassExecutionContext& GetExecutionContext() &;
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
		FMassExecutionContext* ExecutionContextPtr = nullptr;
		alignas(FMassExecutionContext) uint8 ExecutionContextBuffer[sizeof(FMassExecutionContext)];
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

	inline FMassExecutionContext& FProcessingContext::GetExecutionContext() &
	{
		if (ExecutionContextPtr == nullptr)
		{
			ExecutionContextPtr = new(&ExecutionContextBuffer) FMassExecutionContext(*EntityManager, DeltaSeconds);

			if (CommandBuffer.IsValid() == false)
			{
				CommandBuffer = MakeShareable(new FMassCommandBuffer());
			}

			ExecutionContextPtr->SetDeferredCommandBuffer(CommandBuffer);

			ExecutionContextPtr->SetFlushDeferredCommands(false);
			ExecutionContextPtr->SetAuxData(AuxData);
			ExecutionContextPtr->SetExecutionType(EMassExecutionContextType::Processor);
		}
		return *ExecutionContextPtr;
	}

	inline FMassExecutionContext FProcessingContext::GetExecutionContext() &&
	{
		// Move the execution context out, then destruct the moved-from copy left in ExecutionContextBuffer. TSharedRef copies
		// on move, so that copy still holds a reference to the entity manager and would otherwise keep it alive forever.
		FMassExecutionContext& LocalExecutionContext = GetExecutionContext();
		FMassExecutionContext Result(MoveTemp(LocalExecutionContext));
		LocalExecutionContext.~FMassExecutionContext();
		ExecutionContextPtr = nullptr;
		CommandBuffer.Reset();

		return Result;
	}

	inline void FProcessingContext::SetCommandBuffer(TSharedPtr<FMassCommandBuffer>&& InCommandBuffer)
	{
		checkf(ExecutionContextPtr == nullptr, TEXT("Setting command buffer after ExecutionContext creation is not supported"));
		if (ExecutionContextPtr == nullptr)
		{
			CommandBuffer = MoveTemp(InCommandBuffer);
		}
	}

	inline void FProcessingContext::SetCommandBuffer(const TSharedPtr<FMassCommandBuffer>& InCommandBuffer)
	{
		checkf(ExecutionContextPtr == nullptr, TEXT("Setting command buffer after ExecutionContext creation is not supported"));
		if (ExecutionContextPtr == nullptr)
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
