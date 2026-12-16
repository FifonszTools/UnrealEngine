// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "NessUObjectRuntime.h"
#include "Containers/Set.h"
#include "Async/SharedMutex.h"
#include "Templates/UniquePtr.h"

namespace Ness::UE
{

struct FUnsupportedStructIds
{
	void			Add(FBindId Id)					{ Ids.Add(Id); }
	bool			Contains(FBindId Id) const		{ return Ids.Contains(Id); }

private:
	TSet<FBindId>	Ids;
};

struct FPropertyBindingFactories;

struct FGlobals
{
	explicit FGlobals(const FGlobalIds& Ids);
	~FGlobals();

	FEnumDeclarations			Enums;
	FPredeclarations			Predeclarations;
	FSchemaBindings				Schemas;
	FCustomBindingsBottom		Customs;
	FDefaultStructs				Defaults;
	FUnsupportedStructIds		UnsupportedStructs;
	//Upgrade::FHistory			Upgrades;

	TUniquePtr<FPropertyBindingFactories>	Factories;
	mutable ::UE::FSharedMutex				Lock;
	mutable ::UE::FSharedMutex				PendingLock;
};
extern FGlobals GUE;

// Linked during static init of any module, i.e. possibly before GUE is constructed, see NessRegister.h
extern FStaticRegistrations GStaticRegistrations;

} // namespace Ness::UE
