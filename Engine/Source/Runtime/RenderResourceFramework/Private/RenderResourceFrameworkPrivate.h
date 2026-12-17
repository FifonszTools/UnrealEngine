// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/ArrayView.h"
#include "CoreTypes.h"
#include "Logging/LogMacros.h"
#include "RenderResourcePayloadSource.h"
#include "Templates/Function.h"

DECLARE_LOG_CATEGORY_EXTERN(LogRenderResourceFramework, Log, All);

namespace UE::RenderResource
{
	/**
	 * Sends one notice for Names to every subscriber, as a render command.
	 * Game thread only, after the name table changed for them, so a subscriber that applies the notice resolves the change.
	 */
	void NotifyChanged(TConstArrayView<FRenderResourceHandle> Names);
}

namespace UE::RenderResource::Private
{
	/** The source of cooked payloads: the derived data reference the handle's asset loaded. Any thread. */
	IRenderResourcePayloadSource& GetCookedPayloadSource();

	/** Issues a read of a source's own storage, unchecked by the whole-payload cache. */
	using FIssuePayloadRead = TFunctionRef<FRenderResourceReadRequest(uint64 Offset, uint64 Size, FOnRenderResourceRead&& OnRead)>;

	/** One read of a source's IssueReads through the whole-payload cache, which may answer it inline. Any thread. */
	FRenderResourceReadRequest ReadThroughPayloadCache(const FRenderResourceHandle& Handle, const FRenderResourceRecord& Record, uint64 Offset, uint64 Size,
		FOnRenderResourceRead&& OnRead, FIssuePayloadRead IssueRead);

#if WITH_EDITOR
	/** The payload source found that the name's location no longer holds its payload: the game thread rebuilds it. Any thread. */
	void ReportLocationMiss(const FRenderResourceHandle& Name, const struct FNameLocation& MissedLocation);

	/** Game thread, once, from module startup. Does nothing for cooked data. The source lives until process exit. */
	void StartEditorPayloadSource();

	/** Null when the editor payload source is not active. */
	IRenderResourcePayloadSource* GetEditorPayloadSource();
#endif
}
