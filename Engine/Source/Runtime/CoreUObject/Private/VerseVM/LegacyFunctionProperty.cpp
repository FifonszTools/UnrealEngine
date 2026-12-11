// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "VerseVM/LegacyFunctionProperty.h"

#include "Hash/Blake3.h"
#include "Misc/StringBuilder.h"
#include "UObject/Class.h"
#include "UObject/GarbageCollectionSchema.h"
#include "UObject/ObjectMacros.h"
#include "UObject/UnrealType.h"
#include "UObject/UnrealTypePrivate.h"
#include "VerseVM/VVMNames.h"
#include "VerseVM/VVMVerseFunction.h"

#if WITH_VERSE_VM
#include "VerseVM/Inline/VVMShapeInline.h"
#include "VerseVM/Inline/VVMVerseClassInline.h"
#include "VerseVM/VVMFalse.h"
#include "VerseVM/VVMFunction.h"
#include "VerseVM/VVMGlobalProgram.h"
#include "VerseVM/VVMNativeProcedure.h"
#include "VerseVM/VVMPackage.h"
#include "VerseVM/VVMProcedure.h"
#include "VerseVM/VVMShape.h"
#include "VerseVM/VVMVerseClass.h"
#include "VerseVM/VVMVerseModuleClass.h"
#endif

const TCHAR* FVerseFunctionProperty::ImportValueFromText(Verse::FLegacyFunction& Function, const UFunction* SignatureFunction, const TCHAR* Buffer, UObject* Parent, FOutputDevice* ErrorText)
{
	while (FChar::IsWhitespace(*Buffer))
	{
		Buffer++;
	}

	// TODO: Parse into string views instead of fixed buffers, as
	// DelegatePropertyTools::ImportDelegateFromText does.
	TCHAR ObjName[NAME_SIZE];
	TCHAR FuncName[NAME_SIZE];
	// Get object name
	int32 i;
	while (*Buffer == TEXT('('))
	{
		++Buffer;
	}
	for (i = 0; *Buffer && *Buffer != TCHAR('.') && *Buffer != TCHAR(')') && *Buffer != TCHAR(','); Buffer++)
	{
		checkf(i < UE_ARRAY_COUNT(ObjName) - 1, TEXT("Object name exceeds %d characters"), int32(UE_ARRAY_COUNT(ObjName)) - 1);
		ObjName[i++] = *Buffer;
	}
	ObjName[i] = TCHAR('\0');
	UClass* Cls = nullptr;
	UObject* Object = nullptr;
	// Get function name
	if (*Buffer == TCHAR('.'))
	{
		Buffer++;
		for (i = 0; *Buffer && *Buffer != TCHAR(')') && *Buffer != TCHAR(','); Buffer++)
		{
			checkf(i < UE_ARRAY_COUNT(FuncName) - 1, TEXT("Function name exceeds %d characters"), int32(UE_ARRAY_COUNT(FuncName)) - 1);
			FuncName[i++] = *Buffer;
		}
		FuncName[i] = TEXT('\0');
	}
	else
	{
		// if there's no dot, then a function name was specified without any object qualifier
		// if we're importing for a subobject, assume the parent object as the source
		// otherwise, assume Parent for the source
		// if neither are valid, then the importing fails
		if (Parent == nullptr)
		{
			FString DelegateString = Function.GetFunctionName().ToString();
			FString SignatureFunctionString = GetNameSafe(SignatureFunction);
			ErrorText->Logf(ELogVerbosity::Warning, TEXT("Cannot import unqualified delegate name; no object to search. Delegate=%s SignatureFunction=%s"),
				*DelegateString, *SignatureFunctionString);
			return nullptr;
		}
		// since we don't support nested components, we only need to check one level deep
		else if (!Parent->HasAnyFlags(RF_ClassDefaultObject) && Parent->GetOuter()->HasAnyFlags(RF_ClassDefaultObject))
		{
			Object = Parent->GetOuter();
			Cls = Parent->GetOuter()->GetClass();
		}
		else
		{
			Object = Parent;
			Cls = Parent->GetClass();
		}
		FCString::Strncpy(FuncName, ObjName, i + 1);
	}
	if (Cls == nullptr)
	{
		// Check outer chain before checking all packages
		UObject* OuterToCheck = Parent;
		while (Object == nullptr && OuterToCheck)
		{
			Object = StaticFindObject(UObject::StaticClass(), OuterToCheck, ObjName);
			OuterToCheck = OuterToCheck->GetOuter();
		}

		if (Object == nullptr)
		{
			Object = StaticFindFirstObject(UObject::StaticClass(), ObjName, EFindFirstObjectOptions::NativeFirst | EFindFirstObjectOptions::EnsureIfAmbiguous);
		}
		if (Object != nullptr)
		{
			Cls = Object->GetClass();
		}
	}
	UFunction* Func = FindUField<UFunction>(Cls, FuncName);
	// Check function params.
	if (Func != nullptr)
	{
		// Find the signature UFunction to check params
		if (SignatureFunction)
		{
			// check return type and params
			if (Func->NumParms == SignatureFunction->NumParms)
			{
				int32 Count = 0;
				for (TFieldIterator<FProperty> It1(Func), It2(SignatureFunction); Count < SignatureFunction->NumParms; ++It1, ++It2, ++Count)
				{
					if (It1->GetClass() != It2->GetClass() || (It1->PropertyFlags & CPF_OutParm) != (It2->PropertyFlags & CPF_OutParm))
					{
						ErrorText->Logf(ELogVerbosity::Warning, TEXT("Function %s does not match param types with delegate signature %s"), *Func->GetName(), *SignatureFunction->GetName());
						Func = nullptr;
						break;
					}
				}
			}
			else
			{
				ErrorText->Logf(ELogVerbosity::Warning, TEXT("Function %s does not match number of params with delegate signature %s"), *Func->GetName(), *SignatureFunction->GetName());
				Func = nullptr;
			}
		}
	}
	else
	{
		ErrorText->Logf(ELogVerbosity::Warning, TEXT("Unable to find function %s in object %s for delegate (found class: %s)"), FuncName, ObjName, *GetNameSafe(Cls));
	}

	if (Object && Func)
	{
		Function = Verse::FLegacyFunction(Object, FuncName);
		return Buffer;
	}
	else
	{
		Function = Verse::FLegacyFunction();
		return nullptr;
	}
}

void FVerseFunctionProperty::ExportValueToText(FString& OutputString, const Verse::FLegacyFunction& Function, UObject* Parent)
{
	OutputString += FString::Printf(TEXT("%s.%s"),
		Function.GetUObject() != nullptr ? *Function.GetUObject()->GetName() : TEXT("(null)"),
		*Function.GetFunctionName().ToString());
}

IMPLEMENT_FIELD(FVerseFunctionProperty)

FVerseFunctionProperty::FVerseFunctionProperty(FFieldVariant InOwner, const UECodeGen_Private::FVerseFunctionPropertyParams& Prop)
	: Super(InOwner, (const UECodeGen_Private::FPropertyParamsBaseWithOffset&)Prop)
{
	SignatureFunction = Prop.SignatureFunctionFunc ? Prop.SignatureFunctionFunc(ETypeConstructPhase::Outer) : nullptr;
}

void FVerseFunctionProperty::PostDuplicate(const FField& InField)
{
	const FVerseFunctionProperty& Source = static_cast<const FVerseFunctionProperty&>(InField);
	SignatureFunction = Source.SignatureFunction;
	Super::PostDuplicate(InField);
}

void FVerseFunctionProperty::InstanceSubobjects(void* Data, void const* DefaultData, TNotNull<UObject*> InOwner, FObjectInstancingGraph* InstanceGraph)
{
	for (int32 i = 0; i < ArrayDim; i++)
	{
		Verse::FLegacyFunction& DestDelegate = reinterpret_cast<Verse::FLegacyFunction*>(Data)[i];
		DestDelegate.InstanceSubobjects(
			DefaultData ? &reinterpret_cast<Verse::FLegacyFunction const*>(DefaultData)[i] : nullptr,
			InOwner,
			InstanceGraph);
	}
}

bool FVerseFunctionProperty::Identical(TNotNull<const void*> A, const void* B, uint32 PortFlags) const
{
	const Verse::FLegacyFunction* DA = (const Verse::FLegacyFunction*)NotNullGet(A);
	const Verse::FLegacyFunction* DB = (const Verse::FLegacyFunction*)B;

	if (!DB)
	{
		return DA->GetFunctionName() == NAME_None;
	}

	if (DA->GetUObject() != DB->GetUObject())
	{
		return false;
	}

	if (DA->GetFunctionName() != DB->GetFunctionName())
	{
		return false;
	}

	return true;
}

void FVerseFunctionProperty::SerializeItem(FStructuredArchive::FSlot Slot, TNotNull<void*> Value, void const* Defaults) const
{
	Slot << *GetPropertyValuePtr(Value);
}

bool FVerseFunctionProperty::NetSerializeItem(FArchive& Ar, UPackageMap* Map, TNotNull<void*> Data, TArray<uint8>* MetaData) const
{
	// Do not allow replication, as there is no way to make this secure (it allows the execution of any function in any object, on the remote client/server)
	return 1;
}

FString FVerseFunctionProperty::GetCPPType(FString* ExtendedTypeText /*=nullptr*/, uint32 CPPExportFlags /*=0*/) const
{
	check(SignatureFunction);

	return FString(TEXT("FVerseFunction"));
}

void FVerseFunctionProperty::ExportText_Internal(FString& ValueStr, TNotNull<const void*> PropertyValueOrContainer, EPropertyPointerType PropertyPointerType, const void* DefaultValue, UObject* Parent, int32 PortFlags, UObject* ExportRootScope) const
{
	if (PropertyPointerType == EPropertyPointerType::Container && HasGetter())
	{
		Verse::FLegacyFunction LocalScriptDelegate;
		GetValue_InContainer(PropertyValueOrContainer, &LocalScriptDelegate);
		ExportValueToText(ValueStr, LocalScriptDelegate, Parent);
	}
	else
	{
		Verse::FLegacyFunction* ScriptDelegate = (Verse::FLegacyFunction*)PointerToValuePtr(PropertyValueOrContainer, PropertyPointerType);
		ExportValueToText(ValueStr, *ScriptDelegate, Parent);
	}
}

const TCHAR* FVerseFunctionProperty::ImportText_Internal(const TCHAR* Buffer, TNotNull<void*> ContainerOrPropertyPtr, EPropertyPointerType PropertyPointerType, UObject* Parent, int32 PortFlags, FOutputDevice* ErrorText) const
{
	checkf(SignatureFunction, TEXT("SignatureFunction should be set to validate the type of imported values"));

	const TCHAR* Result = nullptr;
	if (PropertyPointerType == EPropertyPointerType::Container && HasSetter())
	{
		Verse::FLegacyFunction LocalScriptDelegate;
		Result = ImportValueFromText(LocalScriptDelegate, SignatureFunction, Buffer, Parent, ErrorText);
		SetValue_InContainer(ContainerOrPropertyPtr, LocalScriptDelegate);
	}
	else
	{
		void* PropertyValue = PointerToValuePtr(ContainerOrPropertyPtr, PropertyPointerType);
		Result = ImportValueFromText(*(Verse::FLegacyFunction*)PropertyValue, SignatureFunction, Buffer, Parent, ErrorText);
	}

	return Result;
}

void FVerseFunctionProperty::Serialize(FArchive& Ar)
{
	Super::Serialize(Ar);
	Ar << SignatureFunction;
}

void FVerseFunctionProperty::AddReferencedObjects(FReferenceCollector& Collector)
{
	Collector.AddReferencedObject(SignatureFunction);
	Super::AddReferencedObjects(Collector);
}

bool FVerseFunctionProperty::SameType(const FProperty* Other) const
{
	return Super::SameType(Other) && (SignatureFunction == ((FVerseFunctionProperty*)Other)->SignatureFunction);
}

EConvertFromTypeResult FVerseFunctionProperty::ConvertFromType(const FPropertyTag& Tag, FStructuredArchive::FSlot Slot, uint8* Data, const UStruct* DefaultsStruct, const uint8* Defaults)
{
	if (Tag.Type == NAME_DelegateProperty)
	{
		FScriptDelegate InDelegate;
		// Fill InDelegate with the serialized data.
		Slot << InDelegate;

		check(Tag.ArrayIndex == 0);
		Verse::FLegacyFunction* OutFunction = ContainerPtrToValuePtr<Verse::FLegacyFunction>(Data);
		*OutFunction = Verse::FLegacyFunction(InDelegate.GetUObject(), InDelegate.GetFunctionName());
		return EConvertFromTypeResult::Converted;
	}
	return EConvertFromTypeResult::UseSerializeItem;
}

#if WITH_EDITORONLY_DATA
void FVerseFunctionProperty::AppendSchemaHash(FBlake3& Builder, bool bSkipEditorOnly) const
{
	Super::AppendSchemaHash(Builder, bSkipEditorOnly);
	if (SignatureFunction)
	{
		// Hash the function's name instead of recursively hashing the function; the function's schema does not impact how we serialize our pointer to it
		FNameBuilder ObjectPath;
		SignatureFunction->GetPathName(nullptr, ObjectPath);
		Builder.Update(ObjectPath.GetData(), ObjectPath.Len() * sizeof(ObjectPath.GetData()[0]));
	}
}
#endif

bool FVerseFunctionProperty::ContainsObjectReference(TArray<const FStructProperty*>& EncounteredStructProps, EPropertyObjectReferenceType InReferenceType) const
{
	return true;
}

void FVerseFunctionProperty::EmitReferenceInfo(UE::GC::FSchemaBuilder& Schema, int32 BaseOffset, TArray<const FStructProperty*>& EncounteredStructProps, UE::GC::FPropertyStack& DebugPath)
{
	check(ArrayDim == 1);
	Schema.Add(UE::GC::DeclareMember(DebugPath, BaseOffset + GetOffset_ForGC() + offsetof(Verse::FLegacyFunction, SelfObject), UE::GC::EMemberType::Reference));
}

#if WITH_VERSE_VM

Verse::VValue FVerseFunctionProperty::ResolveFunction(Verse::FAllocationContext Context, const Verse::FLegacyFunction& Value)
{
	using namespace Verse;

	UObject* SelfObject = Value.GetUObject();
	const FName FunctionName = Value.GetFunctionName();
	if (SelfObject == nullptr && FunctionName.IsNone())
	{
		// BPVM wrote an empty pair for a field with no initializer. That has its own representation
		// on this side, distinct from the failures below.
		return VValue(VFunction::NewWithoutProcedure(Context));
	}
	if (SelfObject == nullptr || FunctionName.IsNone())
	{
		// Only half the pair names anything; BPVM would never have written this.
		return VValue();
	}

	const FUtf8String DecoratedName(Names::UEFuncToVerseName(FunctionName));

	// BPVM's self is the receiver for a method, and the enclosing module for a module-scoped function.
	// VerseVM stores methods on the class shape and module-scoped functions in the package, so the self
	// decides which to search: a module's class is emitted as a UVerseModuleClass.
	if (Cast<UVerseModuleClass>(SelfObject->GetClass()) != nullptr)
	{
		if (VPackage* Package = GlobalProgram->LookupPackage(Context, SelfObject->GetOutermost()))
		{
			// Package definitions are keyed by a name decorated twice: once with the scope the function
			// is defined in, and once with the scope of its base definition.
			const FUtf8StringView QualifiedName(DecoratedName);
			const FUtf8StringView ScopePath = Names::GetScopePath(QualifiedName);
			if (!ScopePath.IsEmpty())
			{
				const TUtf8StringBuilder<Names::DefaultNameLength> Key = Names::GetDecoratedName(ScopePath, QualifiedName);
				if (VFunction* Function = Package->LookupDefinition<VFunction>(Key.ToView()))
				{
					// A module-scoped function stores False for its self, so it needs no receiver.
					return VValue(*Function);
				}
			}
			// <suspends> module functions omit the inner scope prefix in their procedure name, so their package key is single-decorated.
			if (VFunction* Function = Package->LookupDefinition<VFunction>(QualifiedName))
			{
				return VValue(*Function);
			}
		}
	}
	else
	{
		// If we can't find a shape for this class, something is very wrong; dying is an acceptable outcome.
		VShape& Shape = UVerseClass::GetShapeForLoadField(Context, SelfObject->GetClass());
		VUniqueString& DecoratedNameString = VUniqueString::New(Context, DecoratedName);
		if (const VShape::VEntry* ShapeField = Shape.GetField(DecoratedNameString))
		{
			VValue FieldValue = UVerseClass::PeekField(Context, SelfObject, ShapeField, VValue(SelfObject));
			V_DIE_UNLESS(FieldValue);
			if (FieldValue.IsCellOfType<VFunction>())
			{
				return FieldValue;
			}
		}
	}

	return VValue();
}

bool FVerseFunctionProperty::FromFunction(Verse::FAllocationContext Context, Verse::VValue Value, Verse::FLegacyFunction& OutValue)
{
	using namespace Verse;

	VFunction* Function = Value.DynamicCast<VFunction>();
	if (!Function)
	{
		return false;
	}

	if (!Function->HasProcedure())
	{
		OutValue = Verse::FLegacyFunction();
		return true;
	}

	const FName FunctionName = UVerseFunction::GetUFunctionFName(*Function);
	if (FunctionName.IsNone())
	{
		return false;
	}

	auto IsMethodScope = [](const VScope* Scope) -> bool {
		return Scope
			&& Scope->NumCaptures == 1
			&& Scope->Captures[0].Get().IsCellOfType<VArchetype>();
	};

	VValue Self = Function->Self.Get();
	VScope* ParentScope = Function->ParentScope.Get();
	if (Self.IsUObject())
	{
		// Methods carry a single-capture ClassScope (holding VArchetype); local closures have either
		// no ParentScope or a nested capture scope and cannot be represented as an FLegacyFunction.
		if (!IsMethodScope(ParentScope))
		{
			return false;
		}
		OutValue = Verse::FLegacyFunction(Self.AsUObject(), FunctionName);
		return true;
	}

	if (Self == GlobalFalse() && !ParentScope)
	{
		// Module-scoped functions are created with Self = GlobalFalse() and ParentScope = nullptr.
		FUtf8StringView ProcName;
		if (VProcedure* Procedure = Function->Procedure.Get().DynamicCast<VProcedure>())
		{
			ProcName = Procedure->Name->AsStringView();
		}
		else if (VNativeProcedure* NativeProcedure = Function->Procedure.Get().DynamicCast<VNativeProcedure>())
		{
			ProcName = NativeProcedure->Name->AsStringView();
		}
		const FUtf8StringView ScopePath = Names::GetScopePath(ProcName);
		if (ScopePath.IsEmpty())
		{
			return false;
		}
		if (UVerseModuleClass* ModuleClass = GlobalProgram->LookupModuleClass(ScopePath))
		{
			OutValue = Verse::FLegacyFunction(ModuleClass->GetDefaultObject(), FunctionName);
			return true;
		}
	}

	return false;
}

#endif // WITH_VERSE_VM
