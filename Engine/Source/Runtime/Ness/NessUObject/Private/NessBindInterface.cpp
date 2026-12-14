// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "NessBindInterface.h"
#include "NessBindContainerHelper.h"
#include "NessBindStruct.h"
#include "NessPropertyBindingFactories.h"
#include "NessUObjectGlobals.h"
#include "UObject/UnrealType.h"

namespace Ness::UE
{

////////////////////////////////////////////////////////////////////////////////////////////////

struct FInterfaceBinding final : FRefCountedCustomBinding
{
	explicit FInterfaceBinding(UClass* Class) : InterfaceClass(Class) {}

	const TObjectPtr<UClass> InterfaceClass;

	virtual void SaveCustom(FMemberBuilder& Dst, const void* Src, FBaseline Base, const FSaveContext& Ctx) override
	{
		const void* Default = Base.Get();
		if (!Default || DiffCustom(Src, Default, Ctx))
		{
			Save(Dst, *static_cast<const FScriptInterface*>(Src), Ctx);
		}
	}

	virtual void LoadCustom(void* Dst, FStructLoadView Src, ECustomLoadMethod Method) const override
	{
		check(Method == ECustomLoadMethod::Assign);
		Load(*static_cast<FScriptInterface*>(Dst), Src);
	}

	virtual bool DiffCustom(const void* A, const void* B, const FBindContext&) const override
	{
		return *static_cast<const FScriptInterface*>(A) != *static_cast<const FScriptInterface*>(B);
	}

	void Save(FMemberBuilder& Dst, const FScriptInterface& Src, const FSaveContext& Ctx) const
	{
		const TObjectPtr<UObject>& ObjectRef = const_cast<FScriptInterface&>(Src).GetObjectRef();
		Dst.AddStruct(GIds.Members.Object, GIds.Structs.ObjectPtr, SaveStruct(&ObjectRef, GIds.Structs.ObjectPtr, Ctx));
	}

	void Load(FScriptInterface& Dst, FStructLoadView Src) const
	{
		LoadSoleStruct(&Dst.GetObjectRef(), Src);
		UObject* Object = Dst.GetObject();
		Dst.SetInterface(Object ? Object->GetInterfaceAddress(InterfaceClass) : nullptr);
	}
};

FInterfaceBindings::FInterfaceBindings()
: ScriptInterface(GIds.Indexer.Resolve(GIds.Structs.ScriptInterface))
, Declaration(Declare({GIds.Structs.ScriptInterface, NoId, 0, EMemberPresence::RequireAll, {GIds.Members.Object}, {FMemberSpec(GIds.Structs.ObjectPtr)}}))
{}

FInterfaceBindings::~FInterfaceBindings() = default;

FBindId FInterfaceBindings::Bind(FInterfaceProperty* Property)
{
	FType Class = IndexType(Property->InterfaceClass);
	FType UniqueBindName = GIds.Indexer.MakeParametricType(ScriptInterface, {Class});
	FBindId BindId = GIds.Indexer.IndexBindId(UniqueBindName);

	if (TUniquePtr<FRefCountedCustomBinding>* Cached = Bindings.Find(BindId))
	{
		++(*Cached)->RefCount;
		return BindId;
	}

	FRefCountedCustomBinding* New = new FInterfaceBinding(Property->InterfaceClass);
	GUE.Customs.BindStruct(BindId, *New, FStructDeclarationPtr(Declaration), {});
	GUE.Defaults.BindZeroes(BindId, Property->GetElementSize(), Property->GetMinAlignment());
	Bindings.Emplace(BindId, TUniquePtr<FRefCountedCustomBinding>(New));
	return BindId;
}

void FInterfaceBindings::Unbind(FBindId Id)
{
	TUniquePtr<FRefCountedCustomBinding>& Cached = Bindings.FindChecked(Id);
	if (--Cached->RefCount == 0)
	{
		GUE.Customs.DropStruct(Id);
		GUE.Defaults.Drop(Id);
		GUE.Factories->ExpiredBindings.Push(MoveTemp(Cached));
		Bindings.Remove(Id);
	}
}

} // namespace Ness::UE
