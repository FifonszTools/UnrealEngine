// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

// Lets Ness save the uLang types that describe a package, where they are defined.

#include "QueryEngine/NessBlob.h"

#include "HAL/Platform.h"
#include "Misc/AssertionMacros.h"
#include "NessBind.h"
#include "NessCtti.h"

#include "uLang/Common/Containers/Array.h"
#include "uLang/Common/Misc/Optional.h"
#include "Compiler/Legacy/CompilerPasses/VerseDialect.h"
#include "Compiler/Legacy/SourceProject/PackageRole.h"
#include "Compiler/Legacy/SourceProject/SourceProject.h"
#include "Compiler/Legacy/SourceProject/SourceProjectWriter.h"
#include "Compiler/Legacy/SourceProject/VerseScope.h"

#include <string_view>

namespace Ness
{
template <typename T>
struct TULangArrayBinding : IItemRangeBinding
{
	using SizeType = int32;
	using ItemType = T;
	using IItemRangeBinding::IItemRangeBinding;
	inline static constexpr std::string_view RangeBindName = "ULangArray";

	virtual void MakeItems(FLoadRangeContext& Ctx) const override
	{
		uLang::TArray<T>& Array = Ctx.Request.template GetRange<uLang::TArray<T>>();
		const int32 Num = IntCastChecked<int32>(Ctx.Request.NumTotal());

		// Items are made again, as a struct item may leave out members that equal their default.
		Array.Empty(Num);
		Array.AddDefaulted(Num);
		Ctx.Items.Set(Array.GetData(), Ctx.Request.NumTotal());
	}

	virtual void ReadItems(FSaveRangeContext& Ctx) const override
	{
		const uLang::TArray<T>& Array = Ctx.Request.template GetRange<uLang::TArray<T>>();
		Ctx.Items.SetAll(Array.GetData(), static_cast<uint64>(Array.Num()));
	}
};

// No items if the optional is unset, one if it is set
template <typename T>
struct TULangOptionalBinding : IItemRangeBinding
{
	using ItemType = T;
	using IItemRangeBinding::IItemRangeBinding;
	inline static constexpr std::string_view RangeBindName = "ULangOptional";

	static const void*	GetItem(const void* Range)
	{
		const uLang::TOptional<T>& Optional = *static_cast<const uLang::TOptional<T>*>(Range);
		return Optional.IsSet() ? &Optional.GetValue() : nullptr;
	}

	static void			ResetItem(void* Range)
	{
		static_cast<uLang::TOptional<T>*>(Range)->Reset();
	}

	static void*		RecreateItem(void* Range, bool&)
	{
		uLang::TOptional<T>& Optional = *static_cast<uLang::TOptional<T>*>(Range);
		Optional.Emplace();
		return &Optional.GetValue();
	}
};

template <typename T> struct TRangeBind<uLang::TArray<T>> { using Type = TULangArrayBinding<T>; };
template <typename T> struct TRangeBind<uLang::TOptional<T>> { using Type = TUniRangeBinding<TULangOptionalBinding<T>>; };
} // namespace Ness

template <typename TElement>
struct TBindNessMember<uLang::TArray<TElement>>
{
	static void Bind() { TBindNessMember<TElement>::Bind(); }
};

template <typename TValue>
struct TBindNessMember<uLang::TOptional<TValue>>
{
	static void Bind() { TBindNessMember<TValue>::Bind(); }
};

// Ness finds a type's reflection in the type's namespace.
namespace VerseLegacy
{
NESS_REFLECT_ENUM(VerseLegacy, EVerseScope, PublicAPI, InternalAPI, PublicUser, InternalUser);
NESS_REFLECT_ENUM(VerseLegacy, EVerseDialect, Standard, BPVerse);
NESS_REFLECT_ENUM(VerseLegacy, EPackageRole, Source, External, GeneralCompatConstraint, PersistenceCompatConstraint, PersistenceSoftCompatConstraint);
NESS_REFLECT_ENUM(VerseLegacy, EAssetAccessSpecifier, Private, EpicInternal);

// The reflection macro needs an unqualified name.
// A member added to the settings has to be added to the list below, or it is not saved.
using SPackageSettings = CSourcePackage::SSettings;
NESS_REFLECT_STRUCT(VerseLegacy, SPackageSettings, void,
	_VersePath,
	_VerseScope,
	_Dialect,
	_Role,
	_VerseVersion,
	_UploadedAtFNVersion,
	_bTreatModulesAsImplicit,
	_DependencyPackages,
	_VniDestDir,
	_bAllowExperimental,
	_bEnableSceneGraph,
	_bEnableSceneGraphAnimation,
	_bEnableSkeletalMeshAsComponent,
	_bEnableAssetRedirectorReflection,
	_DefaultAssetAccessSpecifier,
	_AdditionalScopedAccessPaths,
	_bDefsInClassesInAssetManifests,
	_bEnableVNI,
	_RootModuleScopes);

NESS_REFLECT_STRUCT(VerseLegacy, SPackageDesc, void, _Name, _PublicName, _DirPath, _FilePaths, _Settings);
} // namespace VerseLegacy
