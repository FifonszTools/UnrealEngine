// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/Map.h"
#include "Containers/VersePath.h"
#include "Subsystems/EngineSubsystem.h"
#include "UObject/WeakObjectPtrTemplates.h"

#include "VerseGeneratedTypeSubsystem.generated.h"

class UStruct;

/**
 * Every generated Verse type by its path, built in one sweep and read by hash after that: reading a digest class asks
 * for a type per `external{}` member, and a write asks once per object it reaches.
 *
 * Swept again on the first read after Forget, which the code model calls once each Verse build has generated its
 * types, and when an entry proves stale: a build renames the class it replaces with VERSE_DEAD_ and leaves it alive,
 * still answering to its path, until it is collected. A path the sweep did not find stays unknown until the next
 * sweep rather than sweeping again.
 */
UCLASS()
class UVerseGeneratedTypeSubsystem final : public UEngineSubsystem
{
	GENERATED_BODY()

public:
	/** @return Null while there is no engine to hold it: before it starts, after it shuts down. */
	static UVerseGeneratedTypeSubsystem* Get();

	/** @return Null for a path no live generated type answers to. */
	const UStruct* Find(const UE::Core::FVersePath& Path);

	/** Has the next Find sweep for every type again. */
	void Forget();

	virtual void Deinitialize() override;

private:
	void Rebuild();

	void Add(UStruct* Type, const UE::Core::FVersePath& Path);

	TMap<UE::Core::FVersePath, TWeakObjectPtr<UStruct>> Types;

	bool bBuilt = false;
};
