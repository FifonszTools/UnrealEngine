// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "VerseCodeModelNessRuntime.h"

namespace UE::VerseCodeModel::Serialization::Private
{

FRuntimeGlobals& GetRuntime()
{
	static FRuntimeGlobals Runtime;
	return Runtime;
}

} // namespace UE::VerseCodeModel::Serialization::Private
