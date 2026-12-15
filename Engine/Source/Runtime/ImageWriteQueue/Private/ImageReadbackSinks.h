// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "ImageWriteQueue.h"

namespace UE::Renderer::Requests::Readback
{
	struct FResult;
}

namespace UE::ImageWriteQueue::Private
{
	/** See IImageWriteQueueModule::AddFileReadback. */
	TUniqueFunction<void(const Renderer::Requests::Readback::FResult&)> MakeReadbackFileSink(
		const TSharedRef<IImageWriteQueue, ESPMode::ThreadSafe>& WriteQueue, const FImageWriteTaskOptions& Options, IImageWriteQueueModule::FReadbackSourceEncoding&& GetSource, EGammaSpace Target,
		TPromise<bool>&& Completion);

	/** See IImageWriteQueueModule::AddPipeReadback. */
	TUniqueFunction<void(const Renderer::Requests::Readback::FResult&)> MakeReadbackPipeSink(
		const TSharedRef<FImagePixelPipe, ESPMode::ThreadSafe>& Pipe, IImageWriteQueueModule::FReadbackSourceEncoding&& GetSource, EGammaSpace Target,
		TPromise<bool>&& Completion);
}
