// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "A2UIVerseSurfaceProvider.h"

#include "A2UISurfaces.h"
#include "A2UIVerseLayout.h"
#include "Containers/Set.h"
#include "Dom/JsonObject.h"
#include "Dom/JsonValue.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"
#include "Nodes/VerseCodeModelClass.h"
#include "Styling/AppStyle.h"
#include "Types/VerseCodeModelPath.h"
#include "VerseCodeModel.h"
#include "VerseCodeModelTransactionContext.h"
#include "VerseEditScope.h"

#define LOCTEXT_NAMESPACE "A2UIVerseSurfaceProvider"

namespace UE::A2UI
{

namespace VerseSurfacePrivate
{

static TArray<FVerseLayoutSurfaceProvider*>& GetInstances()
{
	static TArray<FVerseLayoutSurfaceProvider*> Instances;
	return Instances;
}

static TArray<TSharedPtr<FJsonValue>> MakeStringArray(const TArray<FString>& Strings)
{
	TArray<TSharedPtr<FJsonValue>> Values;
	for (const FString& String : Strings)
	{
		Values.Add(MakeShared<FJsonValueString>(String));
	}
	return Values;
}

/** The class and every supertype above it, each once. */
static TArray<FString> CollectClassChain(const FVerseCodeModel& CodeModel, const UE::Core::FVersePath& ClassVersePath)
{
	TArray<FString> Chain;
	TArray<UE::Core::FVersePath> Pending = { ClassVersePath };
	TSet<FString> Seen;
	while (!Pending.IsEmpty())
	{
		const UE::Core::FVersePath VersePath = Pending.Pop();
		bool bSeen = false;
		Seen.Add(VersePath.ToString(), &bSeen);
		if (bSeen)
		{
			continue;
		}
		Chain.Add(VersePath.ToString());
		if (const TSharedPtr<FVerseCodeModelClass> Class = CodeModel.FindClass(VersePath).Pin())
		{
			for (const FVerseCodeModelSupertype& Supertype : Class->GetSupertypes())
			{
				Pending.Add(Supertype.GetVersePath());
			}
		}
	}
	return Chain;
}

} // namespace VerseSurfacePrivate

FVerseLayoutSurfaceProvider::FVerseLayoutSurfaceProvider(FName InSurfaceId, FGetTransactions InGetTransactions, const TSharedRef<FVerseLayoutStore>& InStore, const FString& InResourcesDirectory)
	: SurfaceId(InSurfaceId)
	, GetTransactions(MoveTemp(InGetTransactions))
	, Store(InStore)
	, ResourcesDirectory(InResourcesDirectory)
{
	VerseSurfacePrivate::GetInstances().Add(this);
}

FVerseLayoutSurfaceProvider::~FVerseLayoutSurfaceProvider()
{
	VerseSurfacePrivate::GetInstances().Remove(this);
}

FVerseLayoutSurfaceProvider* FVerseLayoutSurfaceProvider::FindInstance(const IA2UISurfaceProvider& Provider)
{
	for (FVerseLayoutSurfaceProvider* Instance : VerseSurfacePrivate::GetInstances())
	{
		if (static_cast<const IA2UISurfaceProvider*>(Instance) == &Provider)
		{
			return Instance;
		}
	}
	return nullptr;
}

const TSharedRef<FVerseLayoutStore>& FVerseLayoutSurfaceProvider::GetStore() const
{
	return Store;
}

FVerseResolvedLayout FVerseLayoutSurfaceProvider::FindLayout(const FString& Key) const
{
	const TSharedPtr<FVerseCodeModelTransactionContext> Transactions = GetTransactions();
	return Transactions.IsValid() ? Store->Find(Transactions->GetCodeModel(), MakeVersePath(Key)) : FVerseResolvedLayout();
}

FString FVerseLayoutSurfaceProvider::RunStockAction(const FString& Key, const FString& ActionName, const FJsonObject& Context)
{
	const TSharedPtr<FVerseCodeModelTransactionContext> Transactions = GetTransactions();
	if (!Transactions.IsValid())
	{
		return TEXT("There is no code model to edit.");
	}
	const FVerseResolvedLayout Layout = FindLayout(Key);
	// Into a map of its own: the edit's announcement may run another action before this one returns.
	FVerseLayoutErrors Errors;
	const FString Message = FVerseLayoutBindings::RunAction(Transactions.ToSharedRef(), MakeVersePath(Key), Layout.File.Get(), ActionName, Context, Errors);
	ErrorsByKey.Add(Key, MoveTemp(Errors));
	return Message;
}

const FVerseLayoutErrors& FVerseLayoutSurfaceProvider::GetErrors(const FString& Key) const
{
	static const FVerseLayoutErrors None;
	const FVerseLayoutErrors* Errors = ErrorsByKey.Find(Key);
	return Errors != nullptr ? *Errors : None;
}

FName FVerseLayoutSurfaceProvider::GetSurfaceId() const
{
	return SurfaceId;
}

FString FVerseLayoutSurfaceProvider::GetKeyField() const
{
	return TEXT("classPath");
}

FText FVerseLayoutSurfaceProvider::GetDisplayName() const
{
	return LOCTEXT("DisplayName", "Verse Class Layout");
}

FSlateIcon FVerseLayoutSurfaceProvider::GetIcon() const
{
	return FindSlateIcon(TEXT("SolarisEditor.VerseIcon"), FSlateIcon(FAppStyle::GetAppStyleSetName(), "Icons.Settings"));
}

FName FVerseLayoutSurfaceProvider::GetMenuName() const
{
	return TEXT("LevelEditor.MainMenu.Verse");
}

FName FVerseLayoutSurfaceProvider::GetMenuSection() const
{
	return TEXT("Tools");
}

FString FVerseLayoutSurfaceProvider::GetDefaultLayoutFilename() const
{
	return ResourcesDirectory / TEXT("NoLayout.json");
}

FString FVerseLayoutSurfaceProvider::GetActionsDirectory() const
{
	return ResourcesDirectory / TEXT("Actions");
}

FString FVerseLayoutSurfaceProvider::GetAuthoringGuideText() const
{
	FString Guide;
	FFileHelper::LoadFileToString(Guide, *(ResourcesDirectory / TEXT("Guide.txt")));
	return Guide;
}

TValueOrError<TSharedRef<FJsonObject>, FString> FVerseLayoutSurfaceProvider::BuildDataModel(const FString& Key, const TArray<FString>& ValuePaths) const
{
	using namespace VerseSurfacePrivate;

	const TSharedPtr<FVerseCodeModelTransactionContext> Transactions = GetTransactions();
	if (!Transactions.IsValid())
	{
		return MakeError(FString(TEXT("There is no code model.")));
	}
	const UE::Core::FVersePath ClassVersePath = MakeVersePath(Key);
	const FVerseCodeModel& CodeModel = Transactions->GetCodeModel();
	if (!CodeModel.FindClass(ClassVersePath).IsValid())
	{
		return MakeError(FString::Printf(TEXT("The code model holds no class '%s'."), *Key));
	}

	const FVerseResolvedLayout Layout = FindLayout(Key);
	const TSharedRef<FJsonObject> DataModel = MakeShared<FJsonObject>();
	DataModel->SetStringField(GetKeyField(), Key);
	DataModel->SetStringField(TEXT("className"), GetVersePathLeaf(ClassVersePath));
	DataModel->SetArrayField(TEXT("dependsOn"), MakeStringArray(CollectClassChain(CodeModel, ClassVersePath)));

	const TSharedRef<FJsonObject> LayoutInfo = MakeShared<FJsonObject>();
	LayoutInfo->SetBoolField(TEXT("found"), Layout.IsValid());
	LayoutInfo->SetStringField(TEXT("file"), Layout.IsValid() ? Layout.File->Filename : FString());
	LayoutInfo->SetStringField(TEXT("className"), Layout.IsValid() ? GetVersePathLeaf(Layout.LayoutClassVersePath) : FString());
	LayoutInfo->SetBoolField(TEXT("inherited"), Layout.IsValid() && Layout.LayoutClassVersePath != ClassVersePath);
	const TSharedPtr<FVerseCodeModelClass> Class = CodeModel.FindClass(ClassVersePath).Pin();
	LayoutInfo->SetStringField(TEXT("expectedFile"), Class.IsValid() ? FVerseLayoutStore::GetLayoutFilename(*Class) : FString());
	DataModel->SetObjectField(TEXT("layout"), LayoutInfo);

	TArray<FString> Problems;
	if (Layout.IsValid())
	{
		Problems = Layout.File->Problems;
		Problems.Append(FVerseLayoutBindings::Check(CodeModel, ClassVersePath, *Layout.File));
		DataModel->SetObjectField(TEXT("bindings"), FVerseLayoutBindings::Build(Transactions.ToSharedRef(), ClassVersePath, *Layout.File, GetErrors(Key)));
	}
	else
	{
		DataModel->SetObjectField(TEXT("bindings"), MakeShared<FJsonObject>());
	}
	DataModel->SetArrayField(TEXT("layoutErrors"), MakeStringArray(Problems));
	DataModel->SetStringField(TEXT("layoutErrorText"), FString::Join(Problems, TEXT("\n")));
	return MakeValue(DataModel);
}

void FVerseLayoutSurfaceProvider::ApplyNewFieldName(FJsonObject& DataModel, const FString& NewFieldName) const
{
}

FString FVerseLayoutSurfaceProvider::DescribeActionError(const FString& ErrorText) const
{
	return ErrorText;
}

FString FVerseLayoutSurfaceProvider::GetTextSummary(const FString& Key, const FJsonObject& DataModel) const
{
	return Key;
}

void FVerseLayoutSurfaceProvider::RegisterComponents(FA2UICatalog& Catalog) const
{
}

void FVerseLayoutSurfaceProvider::RunInActionScope(const FString& Key, const FText& Description, TFunctionRef<bool()> Action) const
{
	const TSharedPtr<FVerseCodeModelTransactionContext> Transactions = GetTransactions();
	if (!Transactions.IsValid())
	{
		Action();
		return;
	}

	FVerseEditScope Scope(Transactions.ToSharedRef(), Key.IsEmpty() ? UE::Core::FVersePath() : MakeVersePath(Key), Description);
	Scope.ContainNestedFailures();
	if (!Action())
	{
		Scope.Fail(LOCTEXT("ScriptRaised", "The script raised; its edits were put back."));
	}
}

bool FVerseLayoutSurfaceProvider::FindKeyLayout(const FString& Key, FA2UIKeyLayout& OutLayout) const
{
	const FVerseResolvedLayout Layout = FindLayout(Key);
	if (!Layout.IsValid() || Layout.File->Components.IsEmpty())
	{
		return false;
	}

	OutLayout.Uri = FString::Printf(TEXT("%s/%s?v=%d"), *GetTemplateUri(SurfaceId), *FPaths::GetCleanFilename(Layout.File->Filename), Layout.Serial);
	OutLayout.Components = Layout.File->Components;
	OutLayout.ValuePaths = Layout.File->ValuePaths;
	return true;
}

FVerseSurfaceRelay::FVerseSurfaceRelay(FVerseCodeModel& InCodeModel, TSharedPtr<FVerseLayoutStore> InStore)
	: CodeModel(InCodeModel)
	, Store(MoveTemp(InStore))
{
	ModelChangedHandle = CodeModel.Event().OnModelChanged().AddLambda([]()
	{
		NotifySurfaceDataChanged();
	});
	ClassEditedHandle = CodeModel.Event().OnModelEdited().AddLambda([](const UE::Core::FVersePath& VersePath)
	{
		NotifyKeysChanged({ VersePath.ToString() });
	});
	ClassSavedHandle = CodeModel.Event().OnClassSaved().AddLambda([](const UE::Core::FVersePath& VersePath)
	{
		NotifyKeysChanged({ VersePath.ToString() });
	});
	ClassRenamedHandle = CodeModel.Event().OnClassRenamed().AddLambda([this](const UE::Core::FVersePath& OldVersePath, const UE::Core::FVersePath& NewVersePath)
	{
		if (Store.IsValid())
		{
			Store->HandleClassRenamed(CodeModel, OldVersePath, NewVersePath);
		}
		NotifyKeysChanged({ OldVersePath.ToString(), NewVersePath.ToString() });
	});
}

FVerseSurfaceRelay::~FVerseSurfaceRelay()
{
	CodeModel.Event().OnModelChanged().Remove(ModelChangedHandle);
	CodeModel.Event().OnModelEdited().Remove(ClassEditedHandle);
	CodeModel.Event().OnClassSaved().Remove(ClassSavedHandle);
	CodeModel.Event().OnClassRenamed().Remove(ClassRenamedHandle);
}

} // namespace UE::A2UI

#undef LOCTEXT_NAMESPACE
