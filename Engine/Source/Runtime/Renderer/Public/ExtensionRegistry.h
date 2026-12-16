// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "CoreTypes.h"
#include "Containers/Array.h"
#include "Containers/SparseArray.h"
#include "Misc/AssertionMacros.h"

template<typename TExtensionBase, typename... TCreateArgs>
class TExtensionRegistry;

/**
 * Creates one extension type. Instances are statics owned by the extension class (see TExtensionRegistration);
 * the registry assigns the extension ID at registration.
 */
template<typename TExtensionBase, typename... TCreateArgs>
class TExtensionFactory
{
	friend class TExtensionRegistry<TExtensionBase, TCreateArgs...>;

public:
	virtual ~TExtensionFactory() = default;
	virtual TExtensionBase* CreateInstance(TCreateArgs... Args) = 0;

	int32 GetExtensionID() const
	{
		return ExtensionID;
	}

private:
	int32 ExtensionID = INDEX_NONE;
};

/** The registered factories of one extension kind. Extension IDs index the sparse arrays of created extensions. */
template<typename TExtensionBase, typename... TCreateArgs>
class TExtensionRegistry
{
public:
	using FFactory = TExtensionFactory<TExtensionBase, TCreateArgs...>;

	int32 GetMaxRegistrationID() const
	{
		return Factories.Num() - 1;
	}

	void Register(FFactory& Factory)
	{
		Factory.ExtensionID = Factories.Num();
		Factories.Add(&Factory);
	}

	/** Slots of factories whose type declined creation stay empty, so an extension's index is always its ID. */
	TSparseArray<TExtensionBase*> CreateExtensions(TCreateArgs... Args) const
	{
		TSparseArray<TExtensionBase*> Extensions;
		Extensions.Empty(Factories.Num());

		for (int32 ExtensionID = 0; ExtensionID < Factories.Num(); ++ExtensionID)
		{
			FFactory* Factory = Factories[ExtensionID];
			checkSlow(Factory->GetExtensionID() == ExtensionID);
			if (TExtensionBase* Extension = Factory->CreateInstance(Args...))
			{
				Extensions.EmplaceAt(ExtensionID, Extension);
			}
		}

		return Extensions;
	}

private:
	TArray<FFactory*> Factories;
};

/** A live set of extensions created from a registry, looked up by type through the type's static GetExtensionID(). */
template<typename TExtensionBase>
class TExtensionSet
{
public:
	TExtensionSet() = default;
	TExtensionSet(const TExtensionSet&) = delete;
	TExtensionSet& operator=(const TExtensionSet&) = delete;

	~TExtensionSet()
	{
		Reset();
	}

	template<typename TDerivedExtension>
	TDerivedExtension* GetExtensionPtr()
	{
		const int32 Index = TDerivedExtension::GetExtensionID();
		if (Extensions.IsValidIndex(Index))
		{
			return static_cast<TDerivedExtension*>(Extensions[Index]);
		}
		return nullptr;
	}

	template<typename TDerivedExtension>
	const TDerivedExtension* GetExtensionPtr() const
	{
		return const_cast<TExtensionSet*>(this)->template GetExtensionPtr<TDerivedExtension>();
	}

	template<typename TDerivedExtension>
	TDerivedExtension& GetExtension()
	{
		TDerivedExtension* Extension = this->template GetExtensionPtr<TDerivedExtension>();
		check(Extension != nullptr);
		return *Extension;
	}

	template<typename TDerivedExtension>
	const TDerivedExtension& GetExtension() const
	{
		return const_cast<TExtensionSet*>(this)->template GetExtension<TDerivedExtension>();
	}

	template<typename TFunc>
	void ForEachExtension(const TFunc& Func)
	{
		for (TExtensionBase* Extension : Extensions)
		{
			Func(Extension);
		}
	}

	void Reset()
	{
		for (TExtensionBase* Extension : Extensions)
		{
			delete Extension;
		}
		Extensions.Reset();
	}

protected:
	TSparseArray<TExtensionBase*> Extensions;
};

/** Declares the static extension ID accessor and the static registration object an extension class owns. */
#define DECLARE_EXTENSION_REGISTRATION(ModuleExport, ClassName, RegistrationType) \
	public: \
		ModuleExport static int32 GetExtensionID(); \
	private: \
		ModuleExport static RegistrationType<ClassName> ExtensionRegistration

#define IMPLEMENT_EXTENSION_REGISTRATION(ClassName, RegistrationType) \
	int32 ClassName::GetExtensionID() { return ExtensionRegistration.GetExtensionID(); } \
	RegistrationType<ClassName> ClassName::ExtensionRegistration
