// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/Array.h"
#include "Containers/UnrealString.h"
#include "Internationalization/Text.h"

namespace UE::VerseCodeModel::Private
{

/** The reasons the text readers refused a text for, in the order they were given, for the caller to hand back in its result. */
class FRefusalReasons
{
public:
	void Add(FString Reason);

	/** The reasons joined into one; Fallback when none was given. */
	FText GetReason(const FText& Fallback) const;

	/** Writes each reason to LogVerseCodeModel, for a caller with no result to hand them back in. */
	void Log() const;

private:
	TArray<FString> Reasons;
};

} // namespace UE::VerseCodeModel::Private
