// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Mass/ProcessingContext.h"

namespace UE::Mass
{
	// @todo remove the deprecation disabling once CommandBuffer and EntityManager are moved to `protected` and un-deprecated (around UE5.8)
	PRAGMA_DISABLE_DEPRECATION_WARNINGS
	FProcessingContext::~FProcessingContext()
	{
		if (HostedExecutionContext.IsSet())
		{
			checkf(HostedExecutionContext->GetSharedDeferredCommandBuffer(), TEXT("A valid execution context without a valid command buffer is unexpected"));
			checkf(HostedExecutionContext->GetSharedDeferredCommandBuffer() == CommandBuffer
			   , TEXT("Hosted Execution Context's command buffer is not the same as FProcessingContext's command buffer. "
				 "This is not supposed to happen. Make sure FProcessingContext.CommandBuffer never gets assigned after FMassExecutionContext's creation"));

			ensure(!CommandBuffer->IsFlushing());

			if (bFlushCommandBuffer)
			{
				EntityManager->FlushCommands(CommandBuffer);
			}
			else
			{
				EntityManager->AppendCommands(CommandBuffer);
			}
		}
	}
	PRAGMA_ENABLE_DEPRECATION_WARNINGS
} // namespace UE::Mass
