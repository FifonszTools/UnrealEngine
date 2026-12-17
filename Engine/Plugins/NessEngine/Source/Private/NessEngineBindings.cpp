// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "NessBindUE.h"
#include "Engine/UserDefinedEnum.h"
#include "GameplayEffect.h"
#include "MovieSceneFrameMigration.h"

#if WITH_EDITOR
#include "Kismet2/EnumEditorUtils.h"
#endif

////////////////////////////////////////////////////////////////////////////////////////////////
//// Temp hacks for non-intrusive prototype
//UE_DEFINE_PRIVATE_MEMBER_PTR(FIntPoint, GTexture2DImportedSize, UTexture2D, ImportedSize);
//
//
//template <typename T>
//struct TIsContiguousContainer<TIndirectArray<T>>
//{
//	enum { Value = true };
//};
//
//static bool DiffMip(const FTexture2DMipMap* A, const FTexture2DMipMap* B)
//{
//	unimplemented(); // todo
//	return false;
//}
//
//// In :: since Algo::Compare calls UE::Core::Private:: instead of ::UE::Core::Private::,
//// which fails to handle nested the UE::Ness namespace
//static bool DiffMips(const TIndirectArray<FTexture2DMipMap>& A, const TIndirectArray<FTexture2DMipMap>& B)
//{
//	return !Algo::Compare(A, B, DiffMip);
//}
//
//namespace UE::Ness
//{
//
//static FEnumId			IndexEnum(FScopeId Scope, FAnsiStringView Name)			{ return GIds.Indexer.IndexEnum({Scope, GIds.Indexer.MakeTypename(Name)}); }
//static FStructId		IndexStruct(FScopeId Scope, FAnsiStringView Name)		{ return GIds.Indexer.IndexStruct({Scope, GIds.Indexer.MakeTypename(Name)}); }
//static FEnumId			IndexEngineEnum(FAnsiStringView Name)					{ return IndexEnum(GIds.Scopes.Engine, Name); }
//static FStructId		IndexEngineStruct(FAnsiStringView Name)					{ return IndexStruct(GIds.Scopes.Engine, Name); }
//
//struct FTexture2DCook : ICustomBinding
//{
//	using Type = UTexture2D;
//
//	const FEnumId TextureAddressId;
//	const FDualStructId IntPointId;
//	const FDualStructId PlatformTextureDataId;
//	const FMemberId MemberIds[5];
//
//	FTexture2DCook(TPropertySpecifier<5>& Spec)
//	: TextureAddressId(IndexEngineEnum("TextureAddress"))
//	, IntPointId(IndexStruct(GIds.Scopes.CoreUObject, "IntPoint"))
//	, PlatformTextureDataId(IndexEngineStruct("PlatformTextureData"))
//	, MemberIds{GIds.Indexer.NameMember("AddressX"),
//				GIds.Indexer.NameMember("AddressY"),
//				GIds.Indexer.NameMember("ImportedSize"),
//				GIds.Indexer.NameMember("CookedFormats"),
//				GIds.Indexer.NameMember("CookedTextures")}
//	{
//		Spec.Members[0] = Specify<TextureAddress>(TextureAddressId);
//		Spec.Members[1] = Specify<TextureAddress>(TextureAddressId);
//		Spec.Members[2] = FMemberSpec(IntPointId);
//		Spec.Members[3] = DefaultRangeOf(Specify<EPixelFormat>(GIds.EnumIds.PixelFormat));
//		Spec.Members[4] = DefaultRangeOf(PlatformTextureDataId);
//	}
//	
//	inline void Save(FMemberBuilder& Dst, const UTexture2D& Src, const UTexture2D* Default, const FSaveContext& Ctx) const
//	{
//#if WITH_EDITOR // Todo: Encapsulate in a TScopedCookBinding, maybe use requires(WITH_EDTIOR)
//		FTypedRange CookedTextures;
//		FTypedRange CookedFormats = CookTexture(/* out */ CookedTextures, Src, Ctx);
//		FIntPoint ImportedSize = Src.GetImportedSize();
//
//		Dst.AddEnum(MemberIds[0], TextureAddressId, Src.AddressX.GetValue());
//		Dst.AddEnum(MemberIds[1], TextureAddressId, Src.AddressY.GetValue());
//		Dst.AddStruct(MemberIds[2], IntPointId, SaveStruct(&ImportedSize, IntPointId, Ctx));
//		Dst.AddRange(MemberIds[3], CookedFormats);
//		Dst.AddRange(MemberIds[4], CookedTextures);
//#else
//		unimplemented();
//#endif // WITH_EDITOR
//	}
//		
//	inline void Load(UTexture2D& Dst, FStructLoadView Src, ECustomLoadMethod Method) const
//	{
//		check(Method == ECustomLoadMethod::Assign);
//		FMemberLoader It(Src);
//		
//		Dst.AddressX = It.GrabLeaf().As<TextureAddress>();
//		Dst.AddressY = It.GrabLeaf().As<TextureAddress>();
//		LoadStruct(&(Dst.*GTexture2DImportedSize), It.GrabStruct());
//		FLeafRangeLoadView CookedFormats = It.GrabRange().AsLeaves();
//		FStructRangeLoadView CookedTextures = It.GrabRange().AsStructs();
//		Dst.SetPlatformData(LoadTexture(CookedFormats, CookedTextures));
//	}
//
//	static bool Diff(const UTexture2D& A, const UTexture2D& B, const FBindContext& Ctx)
//	{
//		check(WITH_EDITOR);
//		// Todo: Research how to implement this
//		return A.GetPlatformData() != B.GetPlatformData();
//	}
//
//	static bool Diff(const UTexture2D& A, const UTexture2D& B, FDiffContext& Ctx)
//	{
//		return	A.GetTextureAddressX() != B.GetTextureAddressX() ||
//				A.GetTextureAddressY() != B.GetTextureAddressY() ||
//				A.GetImportedSize() != B.GetImportedSize() ||
//				DiffTexture(*A.GetPlatformData(), *B.GetPlatformData(), Ctx);
//	}
//	
//	FTypedRange CookTexture(FTypedRange& OutCookedTextures, const UTexture2D& Src, const FSaveContext& Ctx) const
//	{
//		unimplemented(); // todo
//		return {};
//	}
//	
//	FTexturePlatformData* LoadTexture(FLeafRangeLoadView CookedFormats, FStructRangeLoadView CookedTextures) const
//	{
//		unimplemented(); // todo
//		return nullptr;
//	}
//
//	static bool DiffTexture(const FTexturePlatformData& A, const FTexturePlatformData& B, FDiffContext& Ctx)
//	{
//		return A.SizeX != B.SizeX || A.SizeY != B.SizeY || A.PackedData != B.PackedData || A.PixelFormat != B.PixelFormat ||
//			A.OptData != B.OptData || DiffMips(A.Mips, B.Mips) || !!A.VTData != !!B.VTData;
//	}
//};
//} // namespace UE::Ness
//
////////////////////////////////////////////////////////////////////////////////////////////////

struct FMovieSceneFrameRangeSerializer
{
UE_NESS_LIST_MEMBERS(FMovieSceneFrameRange, Value)
};
UE_NESS_REBIND_DENSE_STRUCT(FMovieSceneFrameRangeSerializer);

////////////////////////////////////////////////////////////////////////////////////////////////

// TODO: do we need support for opting out of delta serialization?
// The existing custom serialize implementation always returns false from Identical as a hack to disable delta serialization.
struct FGameplayEffectVersionSerializer
{
UE_NESS_LIST_MEMBERS(FGameplayEffectVersion, CurrentVersion)
};
UE_NESS_REBIND_DENSE_STRUCT(FGameplayEffectVersionSerializer);

////////////////////////////////////////////////////////////////////////////////////////////////

// Diffs tag containers like their native equality (WithIdenticalViaEquality), which ignores tag order.
// The member-wise diff of the schema binding saved containers whose tags only differ in order from
// their archetype, e.g. ABuildingActor::StaticGameplayTags rebuilt by UpdateStaticGameplayTags.
// Declares the same members as the schema binding, ParentTags is transient and rebuilt on load.
struct FGameplayTagContainerSerializer
{
UE_NESS_BEGIN_MEMBERS(FGameplayTagContainer)
	UE_NESS_SYNTHETIC_MEMBER(GameplayTags, TDefaultRange<FGameplayTag>)
UE_NESS_END_MEMBERS()

	static bool Diff(GameplayTags, FDiffScope& Op)
	{
		return Op.A != Op.B;
	}
	static void Save(GameplayTags, TOutRange<FGameplayTag> Out, FSaveScope& Op)
	{
		Out.SaveAllFull(Op.Src.GetGameplayTagArray());
	}
	static void Load(GameplayTags, TInRange<FGameplayTag> In, FLoadScope& Op)
	{
		TArray<FGameplayTag> Tags;
		In.LoadAll(Tags);
		Op.Dst = FGameplayTagContainer::CreateFromArray(Tags);
	}
};
UE_NESS_REBIND_SPARSE_STRUCT(FGameplayTagContainerSerializer);

////////////////////////////////////////////////////////////////////////////////////////////////

#if WITH_EDITOR
struct UUserDefinedEnum::FSerializer
{
	UE_NESS_LIST_MEMBERS(UUserDefinedEnum)
	UE_NESS_FINISH_LOAD(FLoadScope& Op)
	{
		NESS_ASSERT_UNLOCKED();
		::UE::Private::EnumHelpers::MakeEnumValuesSequentialFromZero(Op.Dst);
		FEnumEditorUtils::UpdateAfterPathChanged(&Op.Dst);
		FEnumEditorUtils::EnsureAllDisplayNamesExist(&Op.Dst);
	}
};
UE_NESS_BIND_EXTRA(UUserDefinedEnum::FSerializer); // All persistent members are reflected, just add load fixup
#endif // WITH_EDITOR