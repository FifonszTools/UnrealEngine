// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "VerseRuntimeValue.h"

#include "Containers/Array.h"
#include "Containers/StringConv.h"
#include "Containers/StringView.h"
#include "Containers/UnrealString.h"
#include "Containers/VersePath.h"
#include "Logging/LogMacros.h"
#include "Misc/Optional.h"
#include "Misc/ScopeExit.h"
#include "Modules/ModuleManager.h"
#include "Templates/Casts.h"
#include "Templates/UniquePtr.h"
#include "UObject/Class.h"
#include "UObject/NameTypes.h"
#include "UObject/OverridableManager.h"
#include "UObject/OverriddenPropertySet.h"
#include "UObject/PropertyVisitor.h"
#include "UObject/StructOnScope.h"
#include "UObject/UnrealType.h"
#include "UObject/VerseStringProperty.h"
#include "VerseGeneratedTypeSubsystem.h"
#include "VerseRuntimeValueInternal.h"
#include "VerseVM/VVMNames.h"
#include "VerseVM/VVMNativeRational.h"
#include "VerseVM/VVMNativeString.h"
#include "VerseVM/VVMVerseClass.h"

DEFINE_LOG_CATEGORY(LogVerseCodeModelVM);

namespace UE::VerseCodeModelVM::Private
{

FString GetLeafName(const UE::Core::FVersePath& Path)
{
	const FString& Text = Path.ToString();

	int32 LastSeparator = INDEX_NONE;
	return Text.FindLastChar(TEXT('/'), LastSeparator) ? Text.RightChop(LastSeparator + 1) : Text;
}

const UStruct* FindGeneratedType(const UE::Core::FVersePath& Path)
{
	UVerseGeneratedTypeSubsystem* GeneratedTypes = UVerseGeneratedTypeSubsystem::Get();
	if (GeneratedTypes == nullptr)
	{
		UE_LOGF(LogVerseCodeModelVM, Warning, "No generated-type subsystem (no engine), so '%ls' resolves to no type.", *Path);
		return nullptr;
	}

	return GeneratedTypes->Find(Path);
}

const UVerseClass* FindVerseClass(const UE::Core::FVersePath& Path)
{
	return Cast<UVerseClass>(FindGeneratedType(Path));
}

UE::Core::FVersePath GetParentPath(const UE::Core::FVersePath& Path)
{
	const FString& Text = Path.ToString();

	UE::Core::FVersePath Parent;
	int32 LastSeparator = INDEX_NONE;
	if (Text.FindLastChar(TEXT('/'), LastSeparator) && LastSeparator > 0)
	{
		UE::Core::FVersePath::TryMake(Parent, Text.Left(LastSeparator));
	}

	return Parent;
}

EMemberNameMatch MatchVerseMemberName(FName UEName, const FString& MemberText, const UE::Core::FVersePath& DeclaringType)
{
	const FString VerseName = ::Verse::Names::UEPropToVerseName(UEName);

	// "(" encodes to "_L", and only an encoded qualified name starts that way; decoding anything else could eat the
	// underscores of a plain name.
	if (!VerseName.StartsWith(TEXT("_L"), ESearchCase::CaseSensitive))
	{
		return VerseName.Equals(MemberText, ESearchCase::CaseSensitive) ? EMemberNameMatch::Plain : EMemberNameMatch::None;
	}

	// The only decode CoreUObject exports sits in its Private namespace; its public function-name wrapper is the same call.
	const FString Decoded = ::Verse::Names::Private::DecodeName(FStringView(VerseName));
	const FStringView Qualified(Decoded);
	if (!::Verse::Names::RemoveQualifier(Qualified).Equals(MemberText, ESearchCase::CaseSensitive))
	{
		return EMemberNameMatch::None;
	}

	// The qualifier is "(/Scope:)"; the scope is compared as a path so that the domain's case does not matter.
	const FStringView Qualifier = Qualified.Left(::Verse::Names::GetQualifierLength(Qualified));
	UE::Core::FVersePath Scope;
	return Qualifier.Len() > 3
			&& UE::Core::FVersePath::TryMake(Scope, FString(Qualifier.Mid(1, Qualifier.Len() - 3)))
			&& Scope == DeclaringType
		? EMemberNameMatch::Declared
		: EMemberNameMatch::None;
}

const FProperty* FindPropertyByVerseName(const UStruct& Type, FName MemberName, const UE::Core::FVersePath& DeclaringType)
{
	const FString MemberText = MemberName.ToString();

	const FProperty* PlainMatch = nullptr;
	for (TFieldIterator<FProperty> It(&Type); It; ++It)
	{
		switch (MatchVerseMemberName(It->GetFName(), MemberText, DeclaringType))
		{
		case EMemberNameMatch::Declared:
			return *It;

		case EMemberNameMatch::Plain:
			PlainMatch = PlainMatch != nullptr ? PlainMatch : *It;
			break;

		default:
			break;
		}
	}

	return PlainMatch;
}

FName GetMemberName(const FVerseRuntimeMemberPath& MemberPath, int32 Index)
{
	return Index == 0 ? FName(*GetLeafName(MemberPath.MemberVersePath)) : MemberPath.Steps[Index - 1].Name;
}

UE::Core::FVersePath GetDeclaringType(const FVerseRuntimeMemberPath& MemberPath, int32 Index)
{
	return Index == 0 ? GetParentPath(MemberPath.MemberVersePath) : MemberPath.Steps[Index - 1].OwnerTypeVersePath;
}

int32 GetMemberNum(const FVerseRuntimeMemberPath& MemberPath)
{
	return MemberPath.Steps.Num() + 1;
}

/** Where a member path ends in one object, and what that object has to be told. */
struct FResolvedLeaf
{
	const FProperty* Property = nullptr;

	void* ValuePtr = nullptr;

	/** The innermost object on the path: the one a Verse `set` would notify. */
	UObject* Owner = nullptr;

	/** Each object the path passes through, with the property taken out of it: where an override would be recorded. */
	TArray<TPair<UObject*, const FProperty*>, TInlineAllocator<2>> Levels;
};

static bool ResolveLeaf(UObject& Root, const FVerseRuntimeMemberPath& MemberPath, FResolvedLeaf& OutLeaf)
{
	const UStruct* ContainerType = Root.GetClass();
	void* Container = &Root;
	OutLeaf.Owner = &Root;

	const int32 MemberNum = GetMemberNum(MemberPath);
	for (int32 Index = 0; Index < MemberNum; ++Index)
	{
		const FName MemberName = GetMemberName(MemberPath, Index);
		const FProperty* Property = FindPropertyByVerseName(*ContainerType, MemberName, GetDeclaringType(MemberPath, Index));
		if (Property == nullptr)
		{
			UE_LOGF(LogVerseCodeModelVM, Log, "No property for member '%ls' on '%ls'.", *MemberName.ToString(), *ContainerType->GetPathName());
			return false;
		}

		if (Container == OutLeaf.Owner)
		{
			OutLeaf.Levels.Emplace(OutLeaf.Owner, Property);
		}

		void* ValuePtr = Property->ContainerPtrToValuePtr<void>(Container);
		if (Index + 1 == MemberNum)
		{
			OutLeaf.Property = Property;
			OutLeaf.ValuePtr = ValuePtr;
			return true;
		}

		if (const FStructProperty* StructProperty = CastField<FStructProperty>(Property))
		{
			ContainerType = StructProperty->Struct;
			Container = ValuePtr;
		}
		else if (const FObjectPropertyBase* ObjectProperty = CastField<FObjectPropertyBase>(Property))
		{
			// Only into an object this one owns: an asset or another shared object would carry the write to
			// everything that references it.
			UObject* Inner = ObjectProperty->GetObjectPropertyValue(ValuePtr);
			if (Inner == nullptr || !Inner->IsIn(&Root))
			{
				UE_LOGF(LogVerseCodeModelVM, Log, "'%ls' on '%ls' does not hold an object of its own, so the path stops there.",
					*MemberName.ToString(), *Root.GetPathName());
				return false;
			}

			ContainerType = Inner->GetClass();
			Container = Inner;
			OutLeaf.Owner = Inner;
		}
		else
		{
			UE_LOGF(LogVerseCodeModelVM, Log, "'%ls' on '%ls' is a %ls, which a member path cannot go through.",
				*MemberName.ToString(), *ContainerType->GetPathName(), *Property->GetClass()->GetName());
			return false;
		}
	}

	return false;
}

/**
 * Whether an instance still takes this member from its archetype, so that a new default reaches it.
 *
 * Under overridable serialization that is recorded per property; anything else is compared with what the default
 * held before the write, the way the details panel propagates.
 */
static bool InheritsDefault(const FResolvedLeaf& Leaf, const void* PreviousDefault)
{
	FOverridableManager& Overridable = FOverridableManager::Get();

	bool bIsAnyOverridable = false;
	for (const TPair<UObject*, const FProperty*>& Level : Leaf.Levels)
	{
		if (!Overridable.IsEnabled(Level.Key))
		{
			continue;
		}

		bIsAnyOverridable = true;
		if (Overridable.GetOverriddenPropertyOperation(Level.Key, FPropertyVisitorPath(FPropertyVisitorInfo(Level.Value))) != EOverriddenPropertyOperation::None)
		{
			return false;
		}
	}

	return bIsAnyOverridable || Leaf.Property->Identical(Leaf.ValuePtr, PreviousDefault);
}

/** Whether the property holds a Verse `rational`, which compiles to a struct property of FVerseRational. */
static bool IsRationalProperty(const FProperty& Property)
{
	const FStructProperty* StructProperty = CastField<FStructProperty>(&Property);
	return StructProperty != nullptr && StructProperty->Struct == FVerseRational::StaticStruct();
}

static bool WriteScalar(const FProperty& Property, void* ValuePtr, const FVerseRuntimeValue& Value)
{
	if (const FBoolProperty* BoolProperty = CastField<FBoolProperty>(&Property))
	{
		if (const bool* Logic = Value.Value.TryGet<bool>())
		{
			BoolProperty->SetPropertyValue(ValuePtr, *Logic);
			return true;
		}
	}
	else if (const FInt64Property* IntProperty = CastField<FInt64Property>(&Property))
	{
		if (const int64* Int = Value.Value.TryGet<int64>())
		{
			IntProperty->SetPropertyValue(ValuePtr, *Int);
			return true;
		}
	}
	else if (const FDoubleProperty* FloatProperty = CastField<FDoubleProperty>(&Property))
	{
		if (const double* Float = Value.Value.TryGet<double>())
		{
			FloatProperty->SetPropertyValue(ValuePtr, *Float);
			return true;
		}
	}
	else if (const FVerseStringProperty* StringProperty = CastField<FVerseStringProperty>(&Property))
	{
		if (const FString* String = Value.Value.TryGet<FString>())
		{
			StringProperty->SetPropertyValue(ValuePtr, ::Verse::FNativeString(FUtf8String(StringCast<UTF8CHAR>(**String).Get())));
			return true;
		}
	}
	else if (IsRationalProperty(Property))
	{
		if (const FVerseRuntimeRational* Rational = Value.Value.TryGet<FVerseRuntimeRational>())
		{
			FVerseRational& Target = *static_cast<FVerseRational*>(ValuePtr);
			Target.Numerator = Rational->Numerator;
			Target.Denominator = Rational->Denominator;
			return true;
		}
	}

	return false;
}

/**
 * An edit of one of an object's own properties, bracketed the way the editor brackets one: PreEditChange before the
 * write and PostEditChangeChainProperty after, which is what makes each class refresh what it draws - a SceneGraph
 * component re-adds its entity, a material pushes the parameter to its material instance.
 */
class FScopedEdit
{
public:
	FScopedEdit(UObject& InObject, const FProperty& InProperty)
		: Object(InObject)
		, Property(const_cast<FProperty*>(&InProperty))
	{
		Chain.AddHead(Property);
		Chain.SetActivePropertyNode(Property);
		Chain.SetActiveMemberPropertyNode(Property);
		Object.PreEditChange(Chain);
	}

	~FScopedEdit()
	{
		FPropertyChangedEvent Event(Property, EPropertyChangeType::ValueSet);
		FPropertyChangedChainEvent ChainEvent(Chain, Event);
		Object.PostEditChangeChainProperty(ChainEvent);

		// The edit records an override on an object with overridable serialization. This one took the new value
		// as its archetype's, so it goes back to inheriting it.
		FOverridableManager& Overridable = FOverridableManager::Get();
		if (Overridable.IsEnabled(&Object))
		{
			Overridable.ClearOverriddenProperty(&Object, FPropertyVisitorPath(FPropertyVisitorInfo(Property)));
		}
	}

private:
	UObject& Object;

	FProperty* Property;

	FEditPropertyChain Chain;
};

/** Writes into the class's default object and every instance that still inherits the member from it. */
static int32 WriteRuntimeValue(const FVerseRuntimeMemberPath& MemberPath, const FVerseRuntimeValue& Value)
{
	const UVerseClass* VerseClass = FindVerseClass(MemberPath.TypeVersePath);
	UObject* DefaultObject = VerseClass != nullptr ? VerseClass->GetDefaultObject(false) : nullptr;
	if (DefaultObject == nullptr)
	{
		UE_LOGF(LogVerseCodeModelVM, Log, "No generated class or default object for '%ls'.", *MemberPath.TypeVersePath);
		return 0;
	}

	FResolvedLeaf DefaultLeaf;
	if (!ResolveLeaf(*DefaultObject, MemberPath, DefaultLeaf))
	{
		return 0;
	}

	// Taken before anything is written, to tell an instance that still holds the default from one the user set.
	TArray<uint8> PreviousDefault;
	PreviousDefault.SetNumZeroed(DefaultLeaf.Property->GetSize());
	DefaultLeaf.Property->InitializeValue(PreviousDefault.GetData());
	DefaultLeaf.Property->CopyCompleteValue(PreviousDefault.GetData(), DefaultLeaf.ValuePtr);
	ON_SCOPE_EXIT
	{
		DefaultLeaf.Property->DestroyValue(PreviousDefault.GetData());
	};

	TArray<UObject*> Objects;
	DefaultObject->GetArchetypeInstances(Objects);
	Objects.Remove(DefaultObject);
	Objects.Insert(DefaultObject, 0);

	int32 Written = 0;
	for (UObject* Object : Objects)
	{
		if (!IsValid(Object))
		{
			continue;
		}

		FResolvedLeaf Leaf;
		if (!ResolveLeaf(*Object, MemberPath, Leaf))
		{
			continue;
		}

		const bool bIsDefault = Object == DefaultObject;
		if (!bIsDefault && !InheritsDefault(Leaf, PreviousDefault.GetData()))
		{
			continue;
		}

		// Templates draw nothing, so they are written without an edit; editing a class default or a prefab's would
		// also have the editor treat it as a change to propagate.
		const bool bIsEdited = !Leaf.Owner->IsTemplate();
		bool bIsWritten = false;
		{
			TOptional<FScopedEdit> Edit;
			if (bIsEdited)
			{
				Edit.Emplace(*Leaf.Owner, *Leaf.Levels.Last().Value);
			}

			bIsWritten = WriteScalar(*Leaf.Property, Leaf.ValuePtr, Value);
		}

		if (!bIsWritten)
		{
			UE_LOGF(LogVerseCodeModelVM, Log, "Cannot write variant %d into a %ls on '%ls'.",
				static_cast<int32>(Value.Value.GetIndex()), *Leaf.Property->GetClass()->GetName(), *Object->GetPathName());
			return Written;
		}

		++Written;
	}

	return Written;
}

} // namespace UE::VerseCodeModelVM::Private

namespace UE::VerseCodeModelVM
{

FVerseRuntimeValue GetRuntimeValue(const FVerseRuntimeMemberPath& MemberPath)
{
	using namespace Private;

	FVerseRuntimeValue Result;

	if (!MemberPath.TypeVersePath.IsValid() || !MemberPath.MemberVersePath.IsValid())
	{
		return Result;
	}

	const UStruct* ContainerType = nullptr;
	const void* Container = nullptr;
	TUniquePtr<FStructOnScope> StructDefault;

	const UStruct* Type = FindGeneratedType(MemberPath.TypeVersePath);
	if (const UVerseClass* VerseClass = Cast<UVerseClass>(Type))
	{
		// Its value is only reachable through the getter, which is not safe to call on the default object.
		if (HasClassAccessors(*VerseClass, GetMemberName(MemberPath, 0), GetDeclaringType(MemberPath, 0)))
		{
			Result.Status = EVerseRuntimeValueStatus::Unreadable;
			return Result;
		}

		ContainerType = VerseClass;
		Container = VerseClass->GetDefaultObject(false);
	}
	else if (const UScriptStruct* Struct = Cast<UScriptStruct>(Type))
	{
		StructDefault = MakeUnique<FStructOnScope>(Struct);
		ContainerType = Struct;
		Container = StructDefault->GetStructMemory();
	}
	else
	{
		return Result;
	}

	const FProperty* Property = nullptr;
	const void* ValuePtr = nullptr;
	const int32 MemberNum = GetMemberNum(MemberPath);
	for (int32 Index = 0; Index < MemberNum; ++Index)
	{
		if (Container == nullptr)
		{
			return Result;
		}

		Property = FindPropertyByVerseName(*ContainerType, GetMemberName(MemberPath, Index), GetDeclaringType(MemberPath, Index));
		if (Property == nullptr)
		{
			return Result;
		}

		ValuePtr = Property->ContainerPtrToValuePtr<void>(Container);

		if (Index + 1 < MemberNum)
		{
			const FStructProperty* StructProperty = CastField<FStructProperty>(Property);
			if (StructProperty == nullptr)
			{
				return Result;
			}

			ContainerType = StructProperty->Struct;
			Container = ValuePtr;
		}
	}

	if (Property == nullptr)
	{
		return Result;
	}

	if (const FBoolProperty* BoolProperty = CastField<FBoolProperty>(Property))
	{
		Result.Value.Set<bool>(BoolProperty->GetPropertyValue(ValuePtr));
	}
	else if (const FInt64Property* IntProperty = CastField<FInt64Property>(Property))
	{
		Result.Value.Set<int64>(IntProperty->GetPropertyValue(ValuePtr));
	}
	else if (const FDoubleProperty* FloatProperty = CastField<FDoubleProperty>(Property))
	{
		Result.Value.Set<double>(FloatProperty->GetPropertyValue(ValuePtr));
	}
	else if (const FVerseStringProperty* StringProperty = CastField<FVerseStringProperty>(Property))
	{
		const ::Verse::FNativeString& String = StringProperty->GetPropertyValue(ValuePtr);
		Result.Value.Set<FString>(FString(UTF8_TO_TCHAR(*String)));
	}
	else if (IsRationalProperty(*Property))
	{
		const FVerseRational& Rational = *static_cast<const FVerseRational*>(ValuePtr);
		Result.Value.Set<FVerseRuntimeRational>(FVerseRuntimeRational{ Rational.Numerator, Rational.Denominator });
	}
	else
	{
		UE_LOGF(LogVerseCodeModelVM, Verbose, "'%ls' is held as a %ls, which is not read.", *Property->GetName(), *Property->GetClass()->GetName());
		return Result;
	}

	Result.Status = EVerseRuntimeValueStatus::Value;
	return Result;
}

bool HasAccessors(const UE::Core::FVersePath& MemberVersePath)
{
	using namespace Private;

	const UE::Core::FVersePath DeclaringType = GetParentPath(MemberVersePath);
	const UVerseClass* VerseClass = FindVerseClass(DeclaringType);
	return VerseClass != nullptr && HasClassAccessors(*VerseClass, FName(*GetLeafName(MemberVersePath)), DeclaringType);
}

int32 SetRuntimeValue(const FVerseRuntimeMemberPath& MemberPath, const FVerseRuntimeValue& Value)
{
	using namespace Private;

	if (Value.Status != EVerseRuntimeValueStatus::Value || !MemberPath.TypeVersePath.IsValid() || !MemberPath.MemberVersePath.IsValid())
	{
		return 0;
	}

	return WriteRuntimeValue(MemberPath, Value);
}

void ForgetGeneratedTypes()
{
	if (UVerseGeneratedTypeSubsystem* GeneratedTypes = UVerseGeneratedTypeSubsystem::Get())
	{
		GeneratedTypes->Forget();
	}
}

} // namespace UE::VerseCodeModelVM

IMPLEMENT_MODULE(FDefaultModuleImpl, VerseCodeModelVM);
