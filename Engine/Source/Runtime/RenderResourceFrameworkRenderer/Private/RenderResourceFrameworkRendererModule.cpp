// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Modules/ModuleManager.h"
#include "RenderGraphBuilder.h"
#include "RenderResourceManager.h"

DEFINE_LOG_CATEGORY(LogRenderResourceManager);

namespace UE::RenderResource
{
	void QueueBufferUpload(FRDGBuilder& GraphBuilder, FRDGBuffer* Buffer, const FIoBuffer& Bytes)
	{
		// The callback's copy of the ref-counted buffer is what keeps the bytes alive.
		GraphBuilder.QueueBufferUpload(Buffer, Bytes.GetData(), Bytes.GetSize(), [KeptBytes = Bytes](const void*)
		{
		});
	}
}

const TCHAR* LexToString(ERenderResourceEntryState State)
{
	switch (State)
	{
	case ERenderResourceEntryState::Loading:
		return TEXT("Loading");
	case ERenderResourceEntryState::Resident:
		return TEXT("Resident");
	case ERenderResourceEntryState::Unavailable:
		return TEXT("Unavailable");
	case ERenderResourceEntryState::Failed:
		return TEXT("Failed");
	}
	return TEXT("Unknown");
}

IMPLEMENT_MODULE(FDefaultModuleImpl, RenderResourceFrameworkRenderer)
