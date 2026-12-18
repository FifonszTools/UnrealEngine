// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/Array.h"
#include "Containers/StringFwd.h"
#include "Containers/Utf8String.h"
#include "IoStoreMiddleware.h"
#include "VerseIoGraph.h"

#define UE_API VERSEIOSTOREGRAPH_API

namespace UE::Verse::IoStore
{

/**
 * Conveys the graph a Verse cook stored in its oplog (FGraphWriter) into reference-only package entries, and adds
 * asset-to-verse edges from each cooked package that has serialized UVerseClass references.
 *
 * Internal so that tests can drive it through a fake IIoStoreReferenceEditor; the module registers it for UnrealPak.
 */
class FGraphInjector final
	: public IIoStoreMiddleware
{
public:
	UE_API virtual ~FGraphInjector() override;

	//~ Begin IIoStoreMiddleware interface
	UE_API virtual void GetRequiredOplogAttachmentKeys(TArray<FUtf8String>& OutKeys) const override;
	UE_API virtual void GetRequiredOplogOpKeys(FStringView DlcName, TArray<FUtf8String>& OutKeys) const override;
	UE_API virtual void PostprocessGraph(IIoStoreReferenceEditor& Editor) override;
	//~ End IIoStoreMiddleware interface

private:
	/** Reads the graph on the first container, and does nothing on the rest. */
	void LoadVerseGraph(IIoStoreReferenceEditor& Editor);

	bool bLoadAttempted = false;

	/** The graph read from the oplog. Each package leaves it when a container holding its cooked package takes it. */
	FGraph Graph;
};

} // namespace UE::Verse::IoStore

#undef UE_API
