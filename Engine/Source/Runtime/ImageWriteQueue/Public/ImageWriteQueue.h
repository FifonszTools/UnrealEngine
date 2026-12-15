// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Async/Future.h"
#include "HAL/Platform.h"
#include "ImageWriteTask.h"
#include "Logging/LogMacros.h"
#include "Logging/LogMacros.h"
#include "Misc/CoreDefines.h"
#include "Misc/Optional.h"
#include "Modules/ModuleInterface.h"
#include "Templates/Function.h"
#include "Templates/SharedPointer.h"
#include "Templates/UniquePtr.h"
#include "UObject/NameTypes.h"

DECLARE_LOG_CATEGORY_EXTERN(LogImageWriteQueue, Warning, Warning);

class IImageWriteTaskBase;
struct FImagePixelPipe;
struct FInstancedStruct;

namespace UE::Renderer::Requests
{
	class FRequest;
}

/**
 * Public interface for an asynchronous queue of work dedicated to writing images to disk
 *
 * Concurrency metrics are controllable by ImageWriteQueue.MaxConcurrency and ImageWriteQueue.MaxQueueSize
 * Dispatched tasks can contain callbacks that are called on the main thread when completed.
 * It is possible to wait on completion of the current queue state by creating a 'fence' that can be waited upon
 */
class IImageWriteQueue
{
public:

	virtual ~IImageWriteQueue()= default;

	/**
	 * (thread-safe) Enqueue a new asynchronous image write task.
	 *
	 * @param InTask                 A unique pointer to a task to perform on a thread when available. Pass with MoveTemp().
	 * @param bInBlockIfAtCapacity   Wait until the number of pending tasks does not exceed the queue capacity. If false and the number of pending tasks does exceed, the function will return and will not enqueue the task.
	 * @return A future to the completion state of the task (success or failure), or an invalid future in the case where the task could not be dispatched
	 */
	virtual TFuture<bool> Enqueue(TUniquePtr<IImageWriteTaskBase>&& InTask, bool bInBlockIfAtCapacity = true) = 0;


	/**
	 * (thread-safe) Create a fence at the current position in the queue. The future and callback will be invoked when all existing tasks in the queue have been completed.
	 * @note: Where the queue is empty, the future will be immediately fulfilled, and callback invoked on the next main thread tick.
	 *
	 * @param InOnFenceReached       A callback to be invoked when the fence has been reached (ie _all_ work ahead of it in the queue has been completed)
	 * @return A future that is fulfilled when the current state of the queue has been completely finished
	 */
	virtual TFuture<void> CreateFence(const TFunction<void()>& InOnFenceReached = TFunction<void()>()) = 0;


	/**
	 * (thread-safe) Query the number of tasks currently pending or in progress
	 */
	virtual int32 GetNumPendingTasks() const = 0;
};

/**
 * Module implementation that returns a write queue. Access is only via the module interface to ensure that
 * the queue is flushed correctly on shutdown
 */
class IImageWriteQueueModule : public IModuleInterface
{
public:

	/**
	 * Rendering thread. Returns the transfer function of a readback's values from the response's data (Readback::FResult::Data), as
	 * it can vary per render, e.g. with the output device. Invalid, or one the readback can't decode, fails the readback.
	 */
	using FReadbackSourceEncoding = TUniqueFunction<EGammaSpace(const FInstancedStruct& ResponseData)>;

	/**
	 * Access a global queue of image writing tasks
	 */
	virtual IImageWriteQueue& GetWriteQueue() = 0;

	/**
	 * Reads back Output of the request's next response, and writes the pixels to a file.
	 * Call on game thread. 
	 * The returned future is set once the file is written, false if the readback or write failed.
	 * It may be set on a write thread before the queue retires the write, so its continuations must not wait on the queue (CreateFence, BeginShutdown).
	 * GetSource returns the transfer function of the read back values, Target is the one the file stores, see AddPipeReadback.
	 * Store float formats (EXR, HDR) as Linear. Values that aren't color pass Linear for both: they're written unchanged, e.g. float to PNG as 16-bit, and
	 * only quantized in 8-bit formats (BMP, JPEG, TGA).
	 */
	virtual TFuture<bool> AddFileReadback(const TSharedRef<const UE::Renderer::Requests::FRequest>& Request, FName Output, const FImageWriteTaskOptions& Options, FReadbackSourceEncoding&& GetSource, EGammaSpace Target) = 0;

	/**
	 * Reads back Output of the request's next response, and pushes the pixels into Pipe. 
	 * Call on game thread. 
	 * The returned future is set to whether the pixels were pushed.
	 * GetSource returns the transfer function of the read back values: Linear, sRGB, or Pow22 for float pixels. Target is the one of the
	 * pushed pixels, Linear or sRGB:
	 * - Equal encodings leave the values unchanged; Target sRGB only quantizes float values to 8-bit.
	 * - Target sRGB pushes 8-bit sRGB codes (FColor), encoding linear values.
	 * - Target Linear keeps float precision, decoding the values; 8-bit sRGB pixels are decoded to float.
	 */
	virtual TFuture<bool> AddPipeReadback(const TSharedRef<const UE::Renderer::Requests::FRequest>& Request, FName Output, const TSharedRef<FImagePixelPipe, ESPMode::ThreadSafe>& Pipe, FReadbackSourceEncoding&& GetSource, EGammaSpace Target) = 0;
};
