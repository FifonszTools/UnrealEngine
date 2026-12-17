// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "VerseNessModule.h"
#include "VerseNessBindings.h"
#include "VerseNessDynValueBindings.h"
#include "NessUObjectBindingsInternal.h"
#include "NessUObjectRuntime.h"
#include "Modules/ModuleManager.h"
#include "Templates/UniquePtr.h"

IMPLEMENT_MODULE(FVerseNessModule, VerseNess);

namespace Ness::UE
{

template<Arithmetic T>
struct TVersePrimitiveBinding : ICustomBinding
{
	using Type = T;
	const FMemberId MemberIds[1];

	explicit TVersePrimitiveBinding(TPropertySpecifier<1>& Spec)
		: MemberIds{ GIds.Members.Value }
	{
		Spec.Members[0] = Specify<T>();
	}

	void Save(FMemberBuilder& Dst, const T& Src, const T*, const FSaveContext&) const
	{
		Dst.AddLeaf(MemberIds[0], ReflectLeaf<T>, NoId, ValueCast(Src));
	}

	void Load(T& Dst, FStructLoadView Src, ECustomLoadMethod) const
	{
		LoadSole<T>(&Dst, Src);
	}

	static bool Diff(const T& A, const T& B, const FBindContext&)
	{
		return DiffLeaves(A, B);
	}
};

using FVerseLogicBinding = TVersePrimitiveBinding<bool>;
using FVerseFloatBinding = TVersePrimitiveBinding<double>;
using FVerseChar8Binding = TVersePrimitiveBinding<verse::char8>;
using FVerseChar32Binding = TVersePrimitiveBinding<verse::char32>;
using FVerseInt64Binding = TVersePrimitiveBinding<int64>;

struct FVerseStringWrapperBinding : ICustomBinding
{
	using Type = FVerseString;
	const FMemberId MemberIds[1];

	FVerseStringWrapperBinding(TPropertySpecifier<1>& Spec) : MemberIds{ GIds.Members.Value }
	{
		Spec.Members[0] = FMemberSpec(ESizeType::S32, FMemberSpec(SpecUtf8));
	}

	void Save(FMemberBuilder& Dst, const FVerseString& Src, const FVerseString*, const FSaveContext& Ctx) const
	{
		FBuiltRange* Range = SaveLeafRange(&Src, GetVerseStringLeafBinding(), { ELeafType::Unicode, ELeafWidth::B8 }, Ctx);
		Dst.AddRange(MemberIds[0], { FDeepMemberType{ FMemberType(ESizeType::S32),
													FMemberType(ELeafType::Unicode, ELeafWidth::B8),
													1, NoId, nullptr }, Range });
	}

	void Load(FVerseString& Dst, FStructLoadView Src, ECustomLoadMethod) const
	{
		FMemberLoader Members(Src);
		FRangeBinding Binding(GetVerseStringLeafBinding(), ESizeType::S32);
		LoadRange(&Dst, Members.GrabRange(), MakeArrayView(&Binding, 1));
	}

	static bool Diff(const FVerseString& A, const FVerseString& B, const FBindContext&)
	{
		return !(A == B);
	}
};

////////////////////////////////////////////////////////////////////////////////////////////////

// Mirrors FNessBindingScope in NessUObjectBindings.cpp, but for Verse-specific types.
struct FVerseNessBindingScope
{
	FVerseNessBindingScope()
	: VerseRuntimeTypeIds(GIds.Scopes, GIds.Indexer)
	, ValueWrapperIds(GIds.Scopes, GIds.Indexer)
	, VerseRuntimeTypes(VerseRuntimeTypeIds, ValueWrapperIds)
	, Logic(GIds.VersePrimitiveIds.Logic)
	, Float(GIds.VersePrimitiveIds.Float)
	, Char8(GIds.VersePrimitiveIds.Char8)
	, Char32(GIds.VersePrimitiveIds.Char32)
	, Int64(GIds.VersePrimitiveIds.Int64)
	, Rational(GIds.VersePrimitiveIds.Rational)
	, String(GIds.VersePrimitiveIds.String)
	, Function(GIds.VersePrimitiveIds.Function)
	, ReferencePropertyValue(GIds.VersePrimitiveIds.ReferencePropertyValue)
	{}

	FVerseRuntimeTypeIds VerseRuntimeTypeIds;
	FVerseValueWrapperIds ValueWrapperIds;

	// Also registers the FDynamicallyTypedValue binding at GIds.VersePrimitiveIds.Dynamic.
	FVerseRuntimeTypeBindingScope VerseRuntimeTypes;

	TScopedStructBinding<bool, FDefaultRuntime, FVerseLogicBinding> Logic;
	TScopedStructBinding<double, FDefaultRuntime, FVerseFloatBinding> Float;
	TScopedStructBinding<verse::char8, FDefaultRuntime, FVerseChar8Binding> Char8;
	TScopedStructBinding<verse::char32, FDefaultRuntime, FVerseChar32Binding> Char32;
	TScopedStructBinding<int64, FDefaultRuntime, FVerseInt64Binding> Int64;
	TScopedStructBinding<FVerseRational, FDefaultRuntime> Rational;
	TScopedStructBinding<FVerseString, FDefaultRuntime, FVerseStringWrapperBinding> String;
	TScopedStructBinding<FVerseFunction, FDefaultRuntime> Function;
	TScopedStructBinding<FReferencePropertyValue, FDefaultRuntime> ReferencePropertyValue;
};

} // namespace Ness::UE

static TUniquePtr<Ness::UE::FVerseNessBindingScope> VerseBindingScope = nullptr;

void FVerseNessModule::StartupModule()
{
	NESS_WRITE_LOCK(VerseNess_Startup);
	VerseBindingScope = MakeUnique<Ness::UE::FVerseNessBindingScope>();
}

void FVerseNessModule::ShutdownModule()
{
	NESS_WRITE_LOCK(VerseNess_Shutdown);
	VerseBindingScope.Reset();
}
