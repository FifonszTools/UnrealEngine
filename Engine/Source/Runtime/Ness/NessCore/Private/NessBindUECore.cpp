// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "NessBindUECore.h"
#include "NessBindMember.h"
#include "NessBuild.h"
#include "NessIdSet.inl"
#include "NessDiff.h"
#include "NessSave.h"
#include "Containers/AnsiString.h"
#include "Containers/Utf8String.h"
#include "Math/Transform.h"
#include "Misc/DefinePrivateMemberPtr.h"

#if UE_FNAME_OUTLINE_NUMBER
#if WITH_CASE_PRESERVING_NAME
UE_DEFINE_PRIVATE_MEMBER_PTR(FNameEntryId, GDisplayIndexInternal, FName, DisplayIndex);
#endif
UE_DEFINE_PRIVATE_MEMBER_PTR(FNameEntryId, GComparisonIndexInternal, FName, ComparisonIndex);
#endif

namespace Ness
{

template class NESSCORE_API TIdSet<UE::FSensitiveName>;

}

namespace Ness::UE
{

template<class StringType>
static const ILeafRangeBinding& GetStringBinding()
{
	// The bind name of a range binding is only used when it binds a member, not when saving or loading leaves
	static const TStringBinding<StringType> Binding(FConcreteTypenameId{});
	return Binding;
}

template<class StringType>
static StringType LoadStringVia(TInRange<char8_t> In)
{
	StringType Out;
	In.LoadVia(GetStringBinding<StringType>(), Out);
	return Out;
}

void SaveString(TOutRange<char8_t> Out, const FString& In)				{ Out.SaveVia(GetStringBinding<FString>(), In); }
void SaveAnsiString(TOutRange<char8_t> Out, const FAnsiString& In)		{ Out.SaveVia(GetStringBinding<FAnsiString>(), In); }
void SaveUtf8String(TOutRange<char8_t> Out, const FUtf8String& In)		{ Out.SaveVia(GetStringBinding<FUtf8String>(), In); }
FString LoadString(TInRange<char8_t> In)								{ return LoadStringVia<FString>(In); }
FAnsiString LoadAnsiString(TInRange<char8_t> In)						{ return LoadStringVia<FAnsiString>(In); }
FUtf8String LoadUtf8String(TInRange<char8_t> In)						{ return LoadStringVia<FUtf8String>(In); }

#if UE_FNAME_OUTLINE_NUMBER // dll exported FSensitiveName::InitXXX functions that rely on accessing private members of FName
#if WITH_CASE_PRESERVING_NAME
uint32 FSensitiveName::InitValue(FName Name)
{
	FNameEntryId DisplayId = Name.*GDisplayIndexInternal;
	return DisplayId.ToUnstableInt() | (DisplayId != Name.*GComparisonIndexInternal) * DifferentIdsFlag;
}
#else
FNameEntryId FSensitiveName::InitDisplayId(FName Name)
{
	return Name.*GComparisonIndexInternal;
}
#endif
#endif

static FPredeclaration PredeclareDenseXYZW(FPredeclarations& Predeclarations, FMemberId (*IndexMember)(FAnsiStringView), FDeclId Id, int32 Num)
{
	const FMemberId Names[] = {IndexMember("X"), IndexMember("Y"), IndexMember("Z"), IndexMember("W")};
	const FMemberSpec Types[] = {Specify<double>(), Specify<double>(), Specify<double>(), Specify<double>()};
	return FPredeclaration(Predeclarations, {Id, NoId, 0, EMemberPresence::RequireAll, MakeArrayView(Names).Left(Num), MakeArrayView(Types).Left(Num)});
}

FTransformBindingBase::FTransformBindingBase(FPredeclarations& Predeclarations, FDualStructId InVectorId, FDualStructId InQuatId, FMemberId (*IndexMember)(FAnsiStringView))
: MemberIds{IndexMember("Translate"), IndexMember("Rotate"), IndexMember("Scale")}
, VectorId(InVectorId)
, QuatId(InQuatId)
, VectorDeclaration(PredeclareDenseXYZW(Predeclarations, IndexMember, VectorId, 3))
, QuatDeclaration(PredeclareDenseXYZW(Predeclarations, IndexMember, QuatId, 4))
{}

void FTransformBinding::Save(FMemberBuilder& Dst, const FTransform& Src, const FTransform* Default, const FSaveContext& Ctx) const
{
	static_assert(std::is_same_v<decltype(FTransform().GetTranslation().X), double>);
	
	const FStructDeclaration& VectorDecl = *VectorDeclaration;
	const FStructDeclaration& QuatDecl = *QuatDeclaration;

	FDenseMemberBuilder Inner = { Ctx.Scratch, Ctx.GetDebug() };

	FVector T = Src.GetTranslation();
	FQuat R = Src.GetRotation();
	FVector S = Src.GetScale3D();

	if (Default)
	{
		if (T != Default->GetTranslation())
		{
			Dst.AddStruct(MemberIds[(uint8)EMember::Translate], VectorId, Inner.BuildHomogeneous(VectorDecl, T.X, T.Y, T.Z));
		}

		if (R != Default->GetRotation())
		{
			Dst.AddStruct(MemberIds[(uint8)EMember::Rotate], QuatId, Inner.BuildHomogeneous(QuatDecl, R.X, R.Y, R.Z, R.W));
		}

		if (S != Default->GetScale3D())
		{
			Dst.AddStruct(MemberIds[(uint8)EMember::Scale], VectorId, Inner.BuildHomogeneous(VectorDecl, S.X, S.Y, S.Z));
		}
	}
	else
	{	
		Dst.AddStruct(MemberIds[(uint8)EMember::Translate], VectorId, Inner.BuildHomogeneous(VectorDecl, T.X, T.Y, T.Z));		
		Dst.AddStruct(MemberIds[(uint8)EMember::Rotate], QuatId, Inner.BuildHomogeneous(QuatDecl, R.X, R.Y, R.Z, R.W));
		Dst.AddStruct(MemberIds[(uint8)EMember::Scale], VectorId, Inner.BuildHomogeneous(VectorDecl, S.X, S.Y, S.Z));
	}
}

inline FDiffNode MakeStructDiff(const void* A, const void* B, FMemberId Name, FBindId Id, FDiffContext& Ctx)
{
	return { DefaultStructBindType, Name, {.Struct = Id}, A, B, Ctx.LastSibling };
}

bool FTransformBinding::Diff(const FTransform& A, const FTransform& B, FDiffContext& Ctx) const
{
	if (!A.TranslationEquals(B, 0.0))
	{
		Ctx.AddDiff(MakeStructDiff(&A, &B, MemberIds[(uint8)EMember::Translate], VectorId, Ctx));
		return true;
	}
	if (!A.RotationEquals(B, 0.0))
	{
		Ctx.AddDiff(MakeStructDiff(&A, &B, MemberIds[(uint8)EMember::Rotate], QuatId, Ctx));
		return true;
	}
	if (!A.Scale3DEquals(B, 0.0))
	{
		Ctx.AddDiff(MakeStructDiff(&A, &B, MemberIds[(uint8)EMember::Scale], VectorId, Ctx));
		return true;
	}

	return false;
}

template<typename T>
T GrabAndMemcpy(FMemberLoader& Members)
{
	T Out;
	FStructLoadView Struct = Members.GrabStruct();
	Struct.Values.CheckSize(sizeof(T));
	FMemory::Memcpy(&Out, Struct.Values.Peek(), sizeof(T));
	return Out;
}

void FTransformBinding::Load(FTransform& Dst, FStructLoadView Src, ECustomLoadMethod Method) const
{
	static_assert(std::is_same_v<decltype(FTransform().GetTranslation().X), double>);

	FMemberLoader Members(Src);

	if (Method == ECustomLoadMethod::Construct)
	{
		::new (&Dst) FTransform;
	}
				
	if (!Members.HasMore())
	{
		return;
	}

	if (Members.PeekNameUnchecked() == MemberIds[(uint8)EMember::Translate])
	{
		Dst.SetTranslation(GrabAndMemcpy<FVector>(Members));

		if (!Members.HasMore())
		{
			return;
		}
	}

	if (Members.PeekNameUnchecked() == MemberIds[(uint8)EMember::Rotate])
	{
		Dst.SetRotation(GrabAndMemcpy<FQuat>(Members));

		if (!Members.HasMore())
		{
			return;
		}
	}

	checkSlow(Members.PeekNameUnchecked() == MemberIds[(uint8)EMember::Scale]);
	Dst.SetScale3D(GrabAndMemcpy<FVector>(Members));
	checkSlow(!Members.HasMore());
}

//////////////////////////////////////////////////////////////////////////

void FGuidBinding::Save(FMemberBuilder& Dst, const FGuid& Src, const FGuid*, const FSaveContext&) const
{
	Dst.AddHex(MemberIds[0], Src.A);
	Dst.AddHex(MemberIds[1], Src.B);
	Dst.AddHex(MemberIds[2], Src.C);
	Dst.AddHex(MemberIds[3], Src.D);

	static_assert(offsetof(FGuid, A) == 0);
	static_assert(offsetof(FGuid, B) == 4);
	static_assert(offsetof(FGuid, C) == 8);
	static_assert(offsetof(FGuid, D) == 12);
}

//////////////////////////////////////////////////////////////////////////

void FColorBinding::Save(FMemberBuilder& Dst, const FColor& Src, const FColor*, const FSaveContext&) const
{
	Dst.Add(MemberIds[0], Src.B);
	Dst.Add(MemberIds[1], Src.G);
	Dst.Add(MemberIds[2], Src.R);
	Dst.Add(MemberIds[3], Src.A);

	static_assert(offsetof(FColor, B) == 0);
	static_assert(offsetof(FColor, G) == 1);
	static_assert(offsetof(FColor, R) == 2);
	static_assert(offsetof(FColor, A) == 3);
}

//////////////////////////////////////////////////////////////////////////

void FLinearColorBinding::Save(FMemberBuilder& Dst, const FLinearColor& Src, const FLinearColor*, const FSaveContext&) const
{
	Dst.Add(MemberIds[0], Src.R);
	Dst.Add(MemberIds[1], Src.G);
	Dst.Add(MemberIds[2], Src.B);
	Dst.Add(MemberIds[3], Src.A);

	static_assert(offsetof(FLinearColor, R) == 0);
	static_assert(offsetof(FLinearColor, G) == 4);
	static_assert(offsetof(FLinearColor, B) == 8);
	static_assert(offsetof(FLinearColor, A) == 12);
}

} // namespace Ness::UE

//////////////////////////////////////////////////////////////////////////
namespace Ness
{
	
template<>
void AppendString(FUtf8StringBuilderBase& Out, const Ness::UE::FSensitiveName& Name)
{
	Name.AppendString(Out);
}

}
