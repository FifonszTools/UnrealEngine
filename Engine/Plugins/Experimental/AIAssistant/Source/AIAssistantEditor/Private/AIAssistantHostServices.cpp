// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "AIAssistantHostServices.h"

#include "AssetRegistry/AssetData.h"
#include "AssetRegistry/IAssetRegistry.h"
#include "AssetToolsModule.h"
#include "ContentBrowserDataDragDropOp.h"
#include "ContentBrowserDataSubsystem.h"
#include "ContentBrowserItem.h"
#include "CoreGlobals.h"
#include "DragAndDrop/AssetDragDropOp.h"
#include "Editor.h"
#include "Editor/EditorEngine.h"
#include "Engine/Blueprint.h"
#include "Engine/World.h"
#include "EditorScriptingHelpers.h"
#include "EditorShowObject.h"
#include "EngineAnalytics.h"
#include "Framework/Notifications/NotificationManager.h"
#include "GeneralProjectSettings.h"
#include "HAL/FileManager.h"
#include "HAL/IConsoleManager.h"
#include "HAL/PlatformProcess.h"
#include "IAnalyticsProviderET.h"
#include "IContentBrowserDataModule.h"
#include "IContentBrowserSingleton.h"
#include "ImageUtils.h"
#include "IModelContextProtocolModule.h"
#include "ISourceCodeAccessModule.h"
#include "ISourceCodeAccessor.h"
#include "ISettingsCategory.h"
#include "ISettingsContainer.h"
#include "ISettingsEditorModule.h"
#include "ISettingsModule.h"
#include "ISettingsSection.h"
#include "Misc/Base64.h"
#include "Misc/DateTime.h"
#include "Misc/FileHelper.h"
#include "Misc/NamePermissionList.h"
#include "Misc/ObjectThumbnail.h"
#include "Misc/Paths.h"
#include "ModelContextProtocol.h"
#include "ModelContextProtocolServer.h"
#include "Modules/ModuleManager.h"
#include "ObjectTools.h"
#include "PlatformHttp.h"
#include "Policies/CondensedJsonPrintPolicy.h"
#include "Serialization/Archive.h"
#include "Serialization/JsonReader.h"
#include "Serialization/JsonSerializer.h"
#include "Serialization/JsonWriter.h"
#include "String/Find.h"
#include "Templates/Greater.h"
#include "Templates/UniquePtr.h"
#include "Templates/UnrealTemplate.h"
#include "UObject/Class.h"
#include "UObject/SoftObjectPath.h"
#include "UObject/StructOnScope.h"
#include "UObject/UObjectGlobals.h"
#include "UObject/UnrealType.h"
#include "UObject/WeakObjectPtrTemplates.h"
#include "Widgets/Notifications/SNotificationList.h"

#include "AIAssistantActorLink.h"
#include "AIAssistantAgentUndoStagingBackend.h"
#include "AIAssistantEditorHostAccessToken.h"
#include "AIAssistantEditorHostSignIn.h"
#include "AIAssistantExternalAgent.h"
#include "AIAssistantLog.h"
#include "AIAssistantPropertyLink.h"
#include "AIAssistantSandboxManager.h"
#include "AIAssistantToolset.h"
#include "ToolsetRegistry/AgentUndoRecorder.h"
#include "ToolsetRegistry/AgentUndoSubsystem.h"
#include "ToolsetRegistry/DelegateHandle.h"

namespace UE::AIAssistant
{
	namespace
	{
		TOptional<TArray<FAssistantAssetRef>> GetDroppedAssets(const FDragDropEvent& DragDropEvent)
		{
			TArray<FAssetData> AssetData;
			if (TSharedPtr<FContentBrowserDataDragDropOp> ContentOperation = DragDropEvent.GetOperationAs<FContentBrowserDataDragDropOp>())
			{
				for (const FContentBrowserItem& Item : ContentOperation->GetDraggedFiles())
				{
					FAssetData Data;
					if (Item.Legacy_TryGetAssetData(Data))
					{
						AssetData.Add(MoveTemp(Data));
					}
				}
			}
			else if (TSharedPtr<FAssetDragDropOp> AssetOperation = DragDropEvent.GetOperationAs<FAssetDragDropOp>())
			{
				AssetData = AssetOperation->GetAssets();
			}
			else
			{
				const TSharedPtr<FDragDropOperation> Operation = DragDropEvent.GetOperation();
				return Operation ? GetDraggedActors(*Operation) : TOptional<TArray<FAssistantAssetRef>>();
			}

			TArray<FAssistantAssetRef> Assets;
			Assets.Reserve(AssetData.Num());
			for (const FAssetData& Data : AssetData)
			{
				FAssistantAssetRef& Asset = Assets.AddDefaulted_GetRef();
				Asset.Name = Data.AssetName.ToString();
				Asset.Path = Data.GetSoftObjectPath().ToString();
				Asset.AssetType = Data.AssetClassPath.GetAssetName().ToString();
			}
			return Assets;
		}

		// The name comes from a link the agent wrote, so it is cut short before it sets the notice's size.
		constexpr int32 MaxNoticeNameLength = 100;

		void ShowCouldntShowNotice(const FString& Name)
		{
			ShowNotice(FText::Format(NSLOCTEXT("AIAssistantHostServices", "ShowFailed", "Couldn't show {0}."),
				FText::FromString(Name.Left(MaxNoticeNameLength))));
		}

		void ShowCouldntLocateNotice(const FString& Name)
		{
			ShowNotice(FText::Format(NSLOCTEXT("AIAssistantHostServices", "LocateFailed", "Couldn't show {0} in the Content Browser."),
				FText::FromString(Name.Left(MaxNoticeNameLength))));
		}

		// bOpenEditor opens the editor of an asset that showing it would only reveal in the Content Browser, other than a map.
		void ShowObjectPath(const FSoftObjectPath& ObjectPath, bool bOpenEditor)
		{
			FString FailureReason;
			if (bOpenEditor ? UE::Editor::OpenObjectEditor(ObjectPath, &FailureReason) : UE::Editor::ShowObject(ObjectPath, &FailureReason))
			{
				return;
			}
			UE_LOGF(LogAIAssistant, Warning, "%ls", *FailureReason);
			const FText Notice = GetMissingSubobjectNotice(ObjectPath);
			if (Notice.IsEmpty())
			{
				ShowCouldntShowNotice(ObjectPath.GetAssetName());
				return;
			}
			ShowNotice(Notice);
		}

		// Where a link's asset path ends: at its query, fragment or subobject. A subobject name can hold a ?, so only a query
		// before the subobject counts.
		int32 FindLinkPathEnd(const FString& Link)
		{
			return UE::String::FindFirstOfAnyChar(Link, { TEXT('?'), TEXT('#'), SUBOBJECT_DELIMITER_CHAR });
		}

		// A query or fragment isn't part of the object path.
		FSoftObjectPath ConvertLinkToObjectPath(const FString& Link, FString& OutFailureReason)
		{
			const int32 PathEnd = FindLinkPathEnd(Link);
			const FString Path = PathEnd != INDEX_NONE && Link[PathEnd] != SUBOBJECT_DELIMITER_CHAR ? Link.Left(PathEnd) : Link;
			const FString ObjectPath = EditorScriptingHelpers::ConvertAnyPathToSubObjectPath(Path, OutFailureReason);
			// An FName of NAME_SIZE or more is fatal, and long path support lets the conversion accept one.
			int32 SubobjectStart = INDEX_NONE;
			const FStringView AssetPath = ObjectPath.FindChar(SUBOBJECT_DELIMITER_CHAR, SubobjectStart)
				? FStringView(ObjectPath).Left(SubobjectStart)
				: FStringView(ObjectPath);
			int32 AssetNameStart = INDEX_NONE;
			AssetPath.FindChar(TEXT('.'), AssetNameStart);
			if (AssetNameStart >= NAME_SIZE || AssetPath.Len() - AssetNameStart - 1 >= NAME_SIZE)
			{
				OutFailureReason = FString::Printf(TEXT("A package or asset name is longer than %d characters: %s"), NAME_SIZE - 1, *Link);
				return FSoftObjectPath();
			}
			return FSoftObjectPath(ObjectPath);
		}

		// Whether a link's query has an open parameter, with any value, which asks for the asset's editor.
		bool LinkAsksToOpen(const FString& Link)
		{
			const int32 PathEnd = FindLinkPathEnd(Link);
			return PathEnd != INDEX_NONE && Link[PathEnd] == TEXT('?')
				&& FPlatformHttp::GetUrlParameter(FStringView(Link).RightChop(PathEnd), TEXT("open")).IsSet();
		}

		/**
		 * Converts a chat link to the object path it names, without its ?property=.
		 * Agents emit short package paths and full object paths, optionally with a subobject such as a Blueprint
		 * graph or node. They percent-encode spaces in names, which a markdown link cannot contain.
		 * @param OutPropertyName Set to the link's ?property= name, or empty when it has none.
		 * @param OutFailureReason Set to why, when a null path is returned.
		 * @return The path, or a null path when the link isn't an asset path.
		 */
		FSoftObjectPath ConvertLinkToDecodedObjectPath(const FString& Link, FString& OutPropertyName, FString& OutFailureReason)
		{
			FString AssetPath;
			OutPropertyName = SplitPropertyLink(Link, AssetPath);
			const FSoftObjectPath ObjectPath = ConvertLinkToObjectPath(AssetPath, OutFailureReason);
			if (ObjectPath.IsNull())
			{
				return ObjectPath;
			}
			// Only the subobject is decoded, after the conversion, which rejects a path that contains a space.
			return FSoftObjectPath(ObjectPath.GetAssetPath(), FPlatformHttp::UrlDecode(ObjectPath.GetSubPathString()));
		}

		void RevealAsset(const FString& Link)
		{
			FString PropertyName;
			FString FailureReason;
			const FSoftObjectPath DecodedPath = ConvertLinkToDecodedObjectPath(Link, PropertyName, FailureReason);
			if (DecodedPath.IsNull())
			{
				UE_LOGF(LogAIAssistant, Warning, "Can't reveal asset: %ls", *FailureReason);
				ShowCouldntShowNotice(Link);
				return;
			}
			if (!PropertyName.IsEmpty() && ShowBlueprintProperty(DecodedPath, PropertyName))
			{
				return;
			}
			if (ShowLinkedActor(DecodedPath))
			{
				return;
			}
			ShowObjectPath(DecodedPath, LinkAsksToOpen(Link));
		}

		void LocateAsset(const FString& Link)
		{
			// Shows the asset a link is in. A loaded actor's link shows what the Outliner's Browse to Asset(s) shows, and
			// otherwise the actor's level.
			FString PropertyName;
			FString FailureReason;
			const FSoftObjectPath DecodedPath = ConvertLinkToDecodedObjectPath(Link, PropertyName, FailureReason);
			if (DecodedPath.IsNull())
			{
				UE_LOGF(LogAIAssistant, Warning, "Can't locate asset: %ls", *FailureReason);
				ShowCouldntLocateNotice(Link);
				return;
			}
			if (const AActor* Actor = FindLinkedActor(DecodedPath))
			{
				if (const TArray<FAssetData> Assets = GetBrowseToAssets(*Actor); !Assets.IsEmpty())
				{
					GEditor->SyncBrowserToObjects(Assets);
					return;
				}
			}
			if (!UE::Editor::RevealObjectInContentBrowser(DecodedPath, &FailureReason))
			{
				UE_LOGF(LogAIAssistant, Warning, "%ls", *FailureReason);
				ShowCouldntLocateNotice(DecodedPath.GetAssetName());
			}
		}

		void RevealFolder(const FString& FolderPath)
		{
			FString Path = FolderPath;
			Path.RemoveFromEnd(TEXT("/"));
			// Asset registry paths already have names. FNAME_Find avoids adding names for unknown paths from the page
			// and returns None for an overlong path, where FNAME_Add asserts.
			const FName PathName(*Path, FNAME_Find);
			if (PathName.IsNone() || !IAssetRegistry::GetChecked().PathExists(PathName))
			{
				UE_LOGF(LogAIAssistant, Warning, "Content Browser folder not found: %ls", *FolderPath);
				ShowCouldntLocateNotice(FolderPath);
				return;
			}
			// The Content Browser drops a folder its permission list hides, as UEFN's does for content other than the project's.
			if (!FAssetToolsModule::GetModule().Get().GetFolderPermissionList()->PassesStartsWithFilter(Path))
			{
				UE_LOGF(LogAIAssistant, Warning, "The Content Browser hides folder %ls", *FolderPath);
				ShowCouldntLocateNotice(FolderPath);
				return;
			}
			IContentBrowserSingleton::Get().SyncBrowserToFolders({ Path });
		}

		// Match a settings category or section by its registered name, then by the name the window
		// shows, so the page can name a section the way the user sees it.
		template<typename SettingsItemType>
		TSharedPtr<SettingsItemType> FindSettingsItem(
			const TArray<TSharedPtr<SettingsItemType>>& Items, const FString& Name)
		{
			// FNAME_Find returns None for a name never registered, where FNAME_Add would add it.
			const FName RegisteredName(*Name, FNAME_Find);
			if (!RegisteredName.IsNone())
			{
				for (const TSharedPtr<SettingsItemType>& Item : Items)
				{
					if (Item->GetName() == RegisteredName)
					{
						return Item;
					}
				}
			}
			for (const TSharedPtr<SettingsItemType>& Item : Items)
			{
				if (Item->GetDisplayName().ToString().Equals(Name, ESearchCase::IgnoreCase))
				{
					return Item;
				}
			}
			return nullptr;
		}

		void OpenSettings(const FOpenSettingsRequest& Request)
		{
			const TOptional<FSettingsSectionPath> Path = FindSettingsSection(Request);
			if (!Path.IsSet())
			{
				UE_LOGF(
					LogAIAssistant, Warning, "Settings section not found: %ls > %ls > %ls",
					*Request.Container, *Request.Category, *Request.Section);
				return;
			}
			// The viewer selects nothing for a section the host hides, as UEFN's restrictive mode
			// does for Editor Preferences sections off its allow-list, so opening it would leave
			// the user on an empty page. Tell them instead.
			if (!Path->bVisible)
			{
				UE_LOGF(
					LogAIAssistant, Warning,
					"Settings section %ls > %ls > %ls is hidden in this editor",
					*Request.Container, *Request.Category, *Request.Section);
				FNotificationInfo Notification(NSLOCTEXT(
					"AIAssistantHostServices", "SettingsSectionHidden",
					"The requested settings are not available in this editor."));
				Notification.ExpireDuration = 4.0f;
				FSlateNotificationManager::Get().AddNotification(Notification);
				return;
			}
			FModuleManager::GetModuleChecked<ISettingsModule>("Settings").ShowViewer(
				Path->Container, Path->Category, Path->Section);
		}

		// In UEFN, open a Verse file the way its Content Browser does: in the user's Verse editor, normally VS Code with the
		// project's workspace. UEFN's Solaris plugin provides that and other editors lack it, so it is called by name.
		// Solaris opens a file its editors cannot with the file's default application, so only Verse files go to it.
		// Return false for any other file, or when Solaris is not loaded or does not open the file.
		bool OpenWithUefnVerseEditor(const FString& Path)
		{
			if (!FPaths::GetExtension(Path).Equals(TEXT("verse"), ESearchCase::IgnoreCase)
				|| !FModuleManager::Get().IsModuleLoaded(TEXT("SolarisEditor")))
			{
				return false;
			}
			const UClass* const Library =
				FindObject<UClass>(nullptr, TEXT("/Script/SolarisEditor.VerseEditorAccessLibrary"));
			UFunction* const Function = Library ? Library->FindFunctionByName(TEXT("OpenVerseFile")) : nullptr;
			FStrProperty* const PathProperty = Function ? FindFProperty<FStrProperty>(Function, TEXT("FilePath")) : nullptr;
			FBoolProperty* const ResultProperty = Function ? FindFProperty<FBoolProperty>(Function, TEXT("ReturnValue")) : nullptr;
			if (!PathProperty || !ResultProperty)
			{
				static bool bWarned = false;
				if (!bWarned)
				{
					bWarned = true;
					UE_LOGF(LogAIAssistant, Warning, "Solaris is loaded, but VerseEditorAccessLibrary.OpenVerseFile(FilePath) was not found, so Verse files open in the Source Code editor");
				}
				return false;
			}
			FStructOnScope Parameters(Function);
			PathProperty->SetPropertyValue_InContainer(Parameters.GetStructMemory(), Path);
			Library->GetDefaultObject()->ProcessEvent(Function, Parameters.GetStructMemory());
			return ResultProperty->GetPropertyValue_InContainer(Parameters.GetStructMemory());
		}

		// Return false when no code editor opens the file.
		bool TryOpenFileInCodeEditor(const FString& Path)
		{
			if (OpenWithUefnVerseEditor(Path))
			{
				return true;
			}
			// The accessor is the editor the user picked in Editor Preferences, such as Visual Studio Code. Unlike
			// FSourceCodeNavigation, it does not require Visual Studio to be installed. The file is never opened with its
			// default application, which could run a script.
			if (ISourceCodeAccessModule* const SourceCodeAccess =
				FModuleManager::LoadModulePtr<ISourceCodeAccessModule>("SourceCodeAccess"))
			{
				ISourceCodeAccessor& Accessor = SourceCodeAccess->GetAccessor();
				if (Accessor.CanAccessSourceCode() && Accessor.OpenFileAtLine(Path, 0))
				{
					return true;
				}
			}
			return false;
		}

		// Opens a file link from the chat. An HTML file opens in the browser and another text file in the code editor.
		// Binary files, such as images and assets, show as noise in a code editor, so they, folders, and files the code
		// editor can't take open in the file browser, as file links did before.
		void OpenFile(const FString& FilePath)
		{
			// Page scripts can call this directly, so validate paths here.
			if (FPaths::IsRelative(FilePath))
			{
				UE_LOGF(LogAIAssistant, Warning, "Can't show a relative path: %ls", *FilePath);
				return;
			}
			if (!IsLocalPath(FilePath))
			{
				UE_LOGF(LogAIAssistant, Warning, "Can't show a network or device path: %ls", *FilePath);
				return;
			}
			FString Path = FPaths::ConvertRelativePathToFull(FilePath);
			IFileManager& FileManager = IFileManager::Get();
			const bool bIsFile = FileManager.FileExists(*Path);
			if (!bIsFile && !FileManager.DirectoryExists(*Path))
			{
				UE_LOGF(LogAIAssistant, Warning, "File not found: %ls", *Path);
				return;
			}
			// Without a browser for the file, it falls through to the code editor or the file browser, not an Open With
			// dialog.
			if (bIsFile && ShouldOpenInBrowser(Path)
				&& FPlatformProcess::LaunchFileInDefaultExternalApplication(
					*Path, nullptr, ELaunchVerb::Open, /*bPromptToOpenOnFailure*/ false))
			{
				return;
			}
			ISourceCodeAccessModule* const SourceCodeAccess =
				FModuleManager::LoadModulePtr<ISourceCodeAccessModule>("SourceCodeAccess");
			if (bIsFile && ShouldOpenInCodeEditor(Path, SourceCodeAccess ? SourceCodeAccess->GetAccessor().GetFName() : NAME_None))
			{
				if (TryOpenFileInCodeEditor(Path))
				{
					return;
				}
				// The user still sees the file they asked for.
				UE_LOGF(LogAIAssistant, Warning, "No code editor could open %ls, so it is shown in its folder", *Path);
				FNotificationInfo Notification(NSLOCTEXT(
					"AIAssistantHostServices", "CodeEditorFailedShowingFolder",
					"No code editor could open the file, so it is shown in its folder."));
				Notification.ExpireDuration = 4.0f;
				FSlateNotificationManager::Get().AddNotification(Notification);
			}
			// On Windows, ExploreFolder passes files in an unquoted "/select," argument. For paths containing commas,
			// open the containing directory to avoid Explorer interpreting part of the path as another argument.
			if (bIsFile && Path.Contains(TEXT(",")))
			{
				Path = FPaths::GetPath(Path);
			}
			FPaths::MakePlatformFilename(Path);
			FPlatformProcess::ExploreFolder(*Path);
		}

		void OpenInCodeEditor(const FOpenInCodeEditorRequest& Request)
		{
			ISourceCodeAccessModule* const SourceCodeAccess =
				FModuleManager::LoadModulePtr<ISourceCodeAccessModule>("SourceCodeAccess");
			const FString Path = WriteCodeEditorSnippet(
				Request.Content, Request.Language, SourceCodeAccess ? SourceCodeAccess->GetAccessor().GetFName() : NAME_None);
			if (Path.IsEmpty())
			{
				UE_LOGF(LogAIAssistant, Warning, "Can't save the code snippet to open it in the code editor");
				return;
			}
			if (!TryOpenFileInCodeEditor(Path))
			{
				UE_LOGF(LogAIAssistant, Warning, "No code editor could open %ls", *Path);
				FNotificationInfo Notification(NSLOCTEXT(
					"AIAssistantHostServices", "CodeEditorFailed",
					"No code editor could open the snippet."));
				Notification.ExpireDuration = 4.0f;
				FSlateNotificationManager::Get().AddNotification(Notification);
			}
		}

		// The asset's thumbnail as a PNG data URL, or empty when it has none. A loaded asset uses its in-memory thumbnail, as
		// the Content Browser shows, which can be newer than the saved one and is the only one an unsaved asset has; otherwise
		// it is read from the package file. Neither loads the asset.
		FString GetThumbnailDataUrl(const FAssetData& Data)
		{
			const FObjectThumbnail* Thumbnail = nullptr;
			if (UObject* LoadedAsset = Data.FastGetAsset(false))
			{
				Thumbnail = ThumbnailTools::GetThumbnailForObject(LoadedAsset);
			}
			const FName FullName(*Data.GetFullName());
			FThumbnailMap Thumbnails;
			if ((!Thumbnail || Thumbnail->IsEmpty()) && ThumbnailTools::ConditionallyLoadThumbnailsForObjects({ FullName }, Thumbnails))
			{
				Thumbnail = Thumbnails.Find(FullName);
			}
			if (!Thumbnail || Thumbnail->IsEmpty())
			{
				return FString();
			}
			// The image data is BGRA, which is FColor's layout. Some thumbnails leave alpha at zero, which a PNG would
			// show as fully transparent.
			const TArray<uint8>& ImageData = Thumbnail->GetUncompressedImageData();
			TArray<FColor> Pixels;
			Pixels.SetNumUninitialized(ImageData.Num() / sizeof(FColor));
			FMemory::Memcpy(Pixels.GetData(), ImageData.GetData(), Pixels.Num() * sizeof(FColor));
			for (FColor& Pixel : Pixels)
			{
				Pixel.A = 255;
			}
			TArray64<uint8> Png;
			FImageUtils::PNGCompressImageArray(Thumbnail->GetImageWidth(), Thumbnail->GetImageHeight(), Pixels, Png);
			if (Png.IsEmpty())
			{
				return FString();
			}
			return TEXT("data:image/png;base64,") + FBase64::Encode(Png.GetData(), static_cast<uint32>(Png.Num()));
		}

		// The registry's entry for the asset a link's path is in, which for an actor is its level.
		FAssetData FindLinkedAssetData(const FSoftObjectPath& DecodedPath)
		{
			IAssetRegistry& AssetRegistry = IAssetRegistry::GetChecked();
			return AssetRegistry.GetAssetByObjectPath(AssetRegistry.GetRedirectedObjectPath(DecodedPath).GetWithoutSubPath());
		}

		// Whether a click on the link would show its asset in the Content Browser, which hides it. A click that goes
		// elsewhere isn't affected: a loaded actor is selected, an actor's level is only shown while it isn't open, and a
		// Blueprint or anything inside an asset opens an editor, as RevealAsset decides. A link that asks to open is
		// affected, because whether the asset's editor can open, rather than the asset being shown in the Content Browser
		// after all, is only known by loading it.
		bool IsLinkHiddenInContentBrowser(const FSoftObjectPath& DecodedPath, const FAssetData& Data)
		{
			if (!Data.IsValid() || FAssetToolsModule::GetModule().Get().IsAssetVisible(Data))
			{
				return false;
			}
			if (Data.IsInstanceOf<UWorld>())
			{
				return !FindLinkedActor(DecodedPath) && !(NamesActorInLevel(DecodedPath) && IsLinkedLevelOpen(DecodedPath));
			}
			return DecodedPath.GetSubPathString().IsEmpty() && !Data.IsInstanceOf<UBlueprint>();
		}

		// Keeps one of the Content Browser's permission lists alive while its changes are followed, so that the
		// registration can still be removed after the module that owns the list has shut down.
		template <typename PermissionListType>
		class TPermissionListSubscription final : public UE::ToolsetRegistry::FDelegateHandleRaiiBase
		{
		public:
			TPermissionListSubscription(const TSharedRef<PermissionListType>& InPermissionList, FDelegateHandle&& Handle)
				: FDelegateHandleRaiiBase(MoveTemp(Handle))
				, PermissionList(InPermissionList)
			{
			}

			virtual ~TPermissionListSubscription() override { Reset(); }

			virtual void Reset() override
			{
				if (Get().IsValid())
				{
					PermissionList->OnFilterChanged().Remove(Get());
					FDelegateHandleRaiiBase::Reset();
				}
			}

		private:
			TSharedRef<PermissionListType> PermissionList;
		};

		template <typename PermissionListType>
		UE::ToolsetRegistry::FDelegateHandleRaii SubscribeToPermissionList(
			const TSharedRef<PermissionListType>& PermissionList, const TFunction<void()>& OnChanged)
		{
			return UE::ToolsetRegistry::FDelegateHandleRaii(new TPermissionListSubscription<PermissionListType>(
				PermissionList, PermissionList->OnFilterChanged().AddLambda(OnChanged)));
		}

		// Removes a registration from the Content Browser's data subsystem, which can be gone by then.
		class FContentBrowserDataSubscription final : public UE::ToolsetRegistry::FDelegateHandleRaiiBase
		{
		public:
			using FRemove = TFunction<void(UContentBrowserDataSubsystem&, const FDelegateHandle&)>;

			FContentBrowserDataSubscription(UContentBrowserDataSubsystem& InContentBrowserData, FDelegateHandle&& Handle, FRemove&& InRemove)
				: FDelegateHandleRaiiBase(MoveTemp(Handle))
				, ContentBrowserData(&InContentBrowserData)
				, Remove(MoveTemp(InRemove))
			{
			}

			virtual ~FContentBrowserDataSubscription() override { Reset(); }

			virtual void Reset() override
			{
				if (Get().IsValid())
				{
					if (UContentBrowserDataSubsystem* Subsystem = ContentBrowserData.Get())
					{
						Remove(*Subsystem, Get());
					}
					FDelegateHandleRaiiBase::Reset();
				}
			}

		private:
			TWeakObjectPtr<UContentBrowserDataSubsystem> ContentBrowserData;
			FRemove Remove;
		};

		// bOutNamesActor is set when the link names an actor, whose answer changes when its level opens or closes.
		TOptional<FAssistantAssetInfo> GetAssetInfo(const FString& Link, bool& bOutNamesActor)
		{
			bOutNamesActor = false;
			// Accepts the same links as RevealAsset. A link to an actor, its component or its property reports the actor's type,
			// or an empty type when the actor isn't loaded. Any other link reports its asset's details.
			FString PropertyName;
			FString FailureReason;
			const FSoftObjectPath DecodedPath = ConvertLinkToDecodedObjectPath(Link, PropertyName, FailureReason);
			if (DecodedPath.IsNull())
			{
				return {};
			}
			if (const AActor* Actor = FindLinkedActor(DecodedPath))
			{
				bOutNamesActor = true;
				FAssistantAssetInfo Info;
				Info.FullPath = Link;
				Info.AssetType = GetActorTypeName(*Actor);
				return Info;
			}
			// The type of an actor that isn't loaded is unknown, and its level's type would misdescribe it. An answer without a
			// thumbnail, rather than none, lets the page ask again for the next chip that shows the path, by when the actor
			// may have loaded.
			const FAssetData Data = FindLinkedAssetData(DecodedPath);
			const bool bHiddenInContentBrowser = IsLinkHiddenInContentBrowser(DecodedPath, Data);
			if (NamesActorInLevel(DecodedPath))
			{
				bOutNamesActor = true;
				FAssistantAssetInfo Info;
				Info.FullPath = Link;
				Info.bHiddenInContentBrowser = bHiddenInContentBrowser;
				// RevealAsset shows a level that isn't open in the Content Browser, where the user can open it.
				Info.bOpensInContentBrowser = !bHiddenInContentBrowser && !IsLinkedLevelOpen(DecodedPath);
				return Info;
			}
			if (!Data.IsValid())
			{
				return {};
			}
			FAssistantAssetInfo Info;
			Info.FullPath = Link;
			Info.AssetType = Data.AssetClassPath.GetAssetName().ToString();
			Info.Thumbnail = GetThumbnailDataUrl(Data);
			Info.bHiddenInContentBrowser = bHiddenInContentBrowser;
			Info.bOpensInContentBrowser = UE::Editor::ShowsObjectInContentBrowser(DecodedPath);
			if (Info.bOpensInContentBrowser)
			{
				if (const TOptional<FText> EditorName = UE::Editor::GetObjectEditorName(DecodedPath))
				{
					// RevealAsset opens the editor of a link that asks for it, so its chip says so instead of offering it.
					if (LinkAsksToOpen(Link))
					{
						Info.bOpensInContentBrowser = false;
					}
					else
					{
						Info.EditorName = EditorName->ToString();
					}
				}
			}
			return Info;
		}
	}

	FWebHostServices CreateEditorWebApplicationHostServices()
	{
		FWebHostServices HostServices;
		HostServices.ToolCallClientName = TEXT("EpicDeveloperAssistantEmbedded");
		HostServices.GetDefaultToolAccessPreference = []() { return GetDefault<UAIAssistantContextUser>()->DefaultToolAccessPreference; };
		HostServices.CreateStagingBackend = [](const FString& DevOptionsRawJson) -> TSharedPtr<IAgentStagingBackend>
		{
			bool bEnableSandbox = false;
			bool bEnableAgentUndoQueue = DefaultEnableAgentUndoQueue;
			TSharedPtr<FJsonObject> DevOptions;
			const TSharedRef<TJsonReader<>> Reader = TJsonReaderFactory<>::Create(DevOptionsRawJson);
			if (FJsonSerializer::Deserialize(Reader, DevOptions) && DevOptions.IsValid())
			{
				// Only a JSON boolean counts. TryGetBoolField also accepts a string, converted
				// with FString::ToBool, so a value such as "off" would silently turn the
				// option off.
				if (DevOptions->HasTypedField<EJson::Boolean>(TEXT("EnableSandbox")))
				{
					bEnableSandbox = DevOptions->GetBoolField(TEXT("EnableSandbox"));
				}
				if (DevOptions->HasTypedField<EJson::Boolean>(TEXT("EnableAgentUndoQueue")))
				{
					bEnableAgentUndoQueue = DevOptions->GetBoolField(TEXT("EnableAgentUndoQueue"));
				}
			}

			TSharedPtr<IAgentStagingBackend> StagingBackend;
			if (bEnableSandbox)
			{
				StagingBackend = MakeShared<FAgentSandboxManager>();
			}
			if (bEnableAgentUndoQueue)
			{
				const UAgentUndoSubsystem* AgentUndoSubsystem =
					GEditor ? GEditor->GetEditorSubsystem<UAgentUndoSubsystem>() : nullptr;
				const TSharedPtr<UE::ToolsetRegistry::FAgentUndoRecorder> UndoRecorder =
					AgentUndoSubsystem ? AgentUndoSubsystem->GetRecorder() : nullptr;
				if (UndoRecorder)
				{
					StagingBackend = MakeShared<FAgentUndoStagingBackend>(
						UndoRecorder.ToSharedRef(), StagingBackend);
				}
				else
				{
					UE_LOGF(LogAIAssistant, Warning,
						"Agent undo: the agent undo subsystem is unavailable; "
						"tool calls run without rollback support");
				}
			}
			return StagingBackend;
		};
		HostServices.GetDroppedAssets = GetDroppedAssets;
		HostServices.RevealAsset = RevealAsset;
		HostServices.LocateAsset = LocateAsset;
		const TSharedRef<FEditorHostSignIn> HostSignIn = MakeShared<FEditorHostSignIn>();
		HostServices.HostSignIn = HostSignIn;
		HostServices.HostAccessToken = MakeShared<FEditorHostAccessToken>(HostSignIn);
		HostServices.FindEditorMcpServers = FindEditorMcpServersRawJson;
		HostServices.RevealFolder = RevealFolder;
		HostServices.OpenFile = OpenFile;
		// The page is told again about the actor links it asked about when the editor's levels change, and about the
		// links whose visibility changes when the Content Browser's permissions do, as when UEFN opens a project.
		const TSharedRef<TSet<FString>> AnsweredActorLinks = MakeShared<TSet<FString>>();
		const TSharedRef<TMap<FString, bool>> AnsweredLinkIsHidden = MakeShared<TMap<FString, bool>>();
		HostServices.GetAssetInfo = [AnsweredActorLinks, AnsweredLinkIsHidden](const FString& Link) -> TOptional<FAssistantAssetInfo>
		{
			bool bNamesActor = false;
			TOptional<FAssistantAssetInfo> Info = GetAssetInfo(Link, bNamesActor);
			if (bNamesActor)
			{
				AnsweredActorLinks->Add(Link);
			}
			if (Info.IsSet())
			{
				AnsweredLinkIsHidden->Add(Link, Info->bHiddenInContentBrowser);
			}
			return Info;
		};
		HostServices.SubscribeToAssetInfoChanges = [AnsweredActorLinks, AnsweredLinkIsHidden](TFunction<void(const TArray<FString>&)> OnChanged)
			-> TArray<UE::ToolsetRegistry::FDelegateHandleRaii>
		{
			const TFunction<void()> OnVisibilityChanged = [AnsweredLinkIsHidden, OnChanged]() -> void
			{
				if (IsEngineExitRequested())
				{
					return;
				}
				TArray<FString> ChangedLinks;
				for (const TPair<FString, bool>& Answered : *AnsweredLinkIsHidden)
				{
					FString PropertyName;
					FString FailureReason;
					const FSoftObjectPath DecodedPath = ConvertLinkToDecodedObjectPath(Answered.Key, PropertyName, FailureReason);
					if (IsLinkHiddenInContentBrowser(DecodedPath, FindLinkedAssetData(DecodedPath)) != Answered.Value)
					{
						ChangedLinks.Add(Answered.Key);
					}
				}
				// The page asks again about each of these, which records its new answer.
				if (!ChangedLinks.IsEmpty())
				{
					OnChanged(ChangedLinks);
				}
			};
			auto OnLevelsChanged = [AnsweredActorLinks, OnChanged = MoveTemp(OnChanged)]() -> void
			{
				if (!AnsweredActorLinks->IsEmpty())
				{
					OnChanged(AnsweredActorLinks->Array());
				}
			};
			auto OnEditorLevelChanged = [OnLevelsChanged](ULevel*, UWorld* World) -> void
			{
				if (World && World->WorldType == EWorldType::Editor)
				{
					OnLevelsChanged();
				}
			};
			TArray<UE::ToolsetRegistry::FDelegateHandleRaii> Subscriptions;
			Subscriptions.Add(UE::ToolsetRegistry::FDelegateHandleRaii::Create(FEditorDelegates::MapChange,
				FEditorDelegates::MapChange.AddLambda([OnLevelsChanged](uint32) -> void { OnLevelsChanged(); })));
			Subscriptions.Add(UE::ToolsetRegistry::FDelegateHandleRaii::Create(FWorldDelegates::LevelAddedToWorld,
				FWorldDelegates::LevelAddedToWorld.AddLambda(OnEditorLevelChanged)));
			Subscriptions.Add(UE::ToolsetRegistry::FDelegateHandleRaii::Create(FWorldDelegates::LevelRemovedFromWorld,
				FWorldDelegates::LevelRemovedFromWorld.AddLambda(OnEditorLevelChanged)));
			// The lists IAssetTools::IsAssetVisible reads.
			IAssetTools& AssetTools = FAssetToolsModule::GetModule().Get();
			Subscriptions.Add(SubscribeToPermissionList(AssetTools.GetFolderPermissionList(), OnVisibilityChanged));
			Subscriptions.Add(SubscribeToPermissionList(AssetTools.GetAssetPermissionList(), OnVisibilityChanged));
			Subscriptions.Add(SubscribeToPermissionList(
				AssetTools.GetAssetClassPathPermissionList(EAssetClassAction::ViewAsset), OnVisibilityChanged));
			// IsAssetVisible also shows an asset through an alias in a visible folder, and no list changes when a data
			// source adds or removes one. It changes the Content Browser's items: UEFN adds its aliases once the asset
			// registry has loaded, and again after it has changed the lists.
			if (UContentBrowserDataSubsystem* ContentBrowserData = IContentBrowserDataModule::Get().GetSubsystem())
			{
				Subscriptions.Add(UE::ToolsetRegistry::FDelegateHandleRaii(new FContentBrowserDataSubscription(
					*ContentBrowserData,
					ContentBrowserData->OnItemDataUpdated().AddLambda(
						[OnVisibilityChanged](TArrayView<const FContentBrowserItemDataUpdate>) -> void { OnVisibilityChanged(); }),
					[](UContentBrowserDataSubsystem& Subsystem, const FDelegateHandle& Handle) -> void
					{
						Subsystem.OnItemDataUpdated().Remove(Handle);
					})));
				Subscriptions.Add(UE::ToolsetRegistry::FDelegateHandleRaii(new FContentBrowserDataSubscription(
					*ContentBrowserData,
					ContentBrowserData->OnItemDataRefreshed().AddLambda(OnVisibilityChanged),
					[](UContentBrowserDataSubsystem& Subsystem, const FDelegateHandle& Handle) -> void
					{
						Subsystem.OnItemDataRefreshed().Remove(Handle);
					})));
			}
			return Subscriptions;
		};

		HostServices.GetAvailableAgents = [](const TOptional<FExternalAgentLaunch>& RunningAgent) -> FAvailableAgents
		{
			return GetAvailableAgents(RunningAgent);
		};
		// The page can only ask: an external agent starts once the user confirms it in the editor.
		HostServices.SelectAgent = [](const FString& AgentId)
		{
			RequestAgentSelection(AgentId);
		};
		HostServices.OpenSettings = OpenSettings;
		HostServices.OpenInCodeEditor = OpenInCodeEditor;
		// Reads the same app id, session id and project id the editor's own analytics events
		// carry, so the backend can join the assistant's turns to them.
		HostServices.GetAnalyticsContext = []() -> FWebHostAnalyticsContext
		{
			FWebHostAnalyticsContext AnalyticsContext;
			if (FEngineAnalytics::IsAvailable())
			{
				const IAnalyticsProviderET& AnalyticsProvider = FEngineAnalytics::GetProvider();
				AnalyticsContext.AppId = AnalyticsProvider.GetAppID();
				AnalyticsContext.SessionId = AnalyticsProvider.GetSessionID();
			}
			const UGeneralProjectSettings* ProjectSettings = GetDefault<UGeneralProjectSettings>();
			AnalyticsContext.ProjectId = ProjectSettings->ProjectID.ToString();
			return AnalyticsContext;
		};
		// Turning usage data off or on shuts engine analytics down or starts a new session.
		HostServices.SubscribeToAnalyticsContextChanges =
			[](TFunction<void()> OnChanged) -> TArray<UE::ToolsetRegistry::FDelegateHandleRaii>
		{
			TArray<UE::ToolsetRegistry::FDelegateHandleRaii> AnalyticsSubscriptions;
			AnalyticsSubscriptions.Add(UE::ToolsetRegistry::FDelegateHandleRaii::Create(
				FEngineAnalytics::OnInitializeEngineAnalytics,
				FEngineAnalytics::OnInitializeEngineAnalytics.AddLambda(
					[OnChanged]() -> void { OnChanged(); })));
			AnalyticsSubscriptions.Add(UE::ToolsetRegistry::FDelegateHandleRaii::Create(
				FEngineAnalytics::OnShutdownEngineAnalytics,
				FEngineAnalytics::OnShutdownEngineAnalytics.AddLambda(
					[OnChanged]() -> void { OnChanged(); })));
			AnalyticsSubscriptions.Add(UE::ToolsetRegistry::FDelegateHandleRaii::Create(
				FCoreUObjectDelegates::OnObjectPropertyChanged,
				FCoreUObjectDelegates::OnObjectPropertyChanged.AddLambda(
					[OnChanged](UObject* ChangedObject, FPropertyChangedEvent& PropertyChangedEvent)
						-> void
					{
						const FName ProjectIdName =
							GET_MEMBER_NAME_CHECKED(UGeneralProjectSettings, ProjectID);
						if (ChangedObject == GetDefault<UGeneralProjectSettings>()
							&& PropertyChangedEvent.GetMemberPropertyName() == ProjectIdName)
						{
							OnChanged();
						}
					})));
			return AnalyticsSubscriptions;
		};
		return HostServices;
	}

	bool IsTextFile(const FString& FilePath)
	{
		const TUniquePtr<FArchive> Reader(IFileManager::Get().CreateFileReader(*FilePath));
		if (!Reader)
		{
			return false;
		}
		TArray<uint8> Bytes;
		Bytes.SetNumUninitialized(static_cast<int32>(FMath::Min<int64>(Reader->TotalSize(), 8 * 1024)));
		Reader->Serialize(Bytes.GetData(), Bytes.Num());
		if (!Reader->Close())
		{
			return false;
		}
		// UTF-16 text holds zero bytes, and a byte-order mark names it. Without one, a zero byte means binary, as git
		// decides: text files do not hold one, and image and asset formats hold them in their first bytes.
		const bool bUtf16 = Bytes.Num() >= 2
			&& ((Bytes[0] == 0xff && Bytes[1] == 0xfe) || (Bytes[0] == 0xfe && Bytes[1] == 0xff));
		return bUtf16 || !Bytes.Contains(0);
	}

	bool IsLocalPath(const FString& FilePath)
	{
		// Only a path that starts at a local drive's root is accepted. That leaves out a network path, which makes Windows
		// connect to its server even to check that a file exists, which can send the user's credentials, and a device path,
		// such as \\.\pipe\x, which can block a read.
#if PLATFORM_WINDOWS
		// The drive letter's colon must be the only one: any other starts an alternate data stream.
		int32 LastColon = INDEX_NONE;
		FilePath.FindLastChar(TEXT(':'), LastColon);
		return LastColon == 1 && FilePath.Len() >= 3 && FChar::IsAlpha(FilePath[0])
			&& (FilePath[2] == TEXT('/') || FilePath[2] == TEXT('\\'));
#else
		return FilePath.StartsWith(TEXT("/")) && !FilePath.StartsWith(TEXT("//"));
#endif
	}

	bool MightRunFromCodeEditor(const FString& Path, FName SourceCodeAccessor)
	{
		// Visual Studio's accessor opens the file with its default application when Visual Studio is still unreachable
		// 300 seconds after the click started it, and Xcode's does when xed fails. Visual Studio also registers a wrapper
		// for each version, such as VisualStudio2022, that forwards to the same accessor. VS Code's has no fallback. Once
		// those two accessors stop falling back to the default application, this check can go.
		const FString Accessor = SourceCodeAccessor.ToString();
		const bool bVisualStudio = Accessor.StartsWith(TEXT("VisualStudio")) && Accessor != TEXT("VisualStudioCode");
		if (!bVisualStudio && SourceCodeAccessor != TEXT("XCodeSourceCodeAccessor"))
		{
			return false;
		}
		// With those two, only the known code and text types below reach the code editor, so a script type nobody listed
		// cannot run.
		const FString Extension = FPaths::GetExtension(Path);
		static const TCHAR* const SafeExtensions[] = {
			TEXT("verse"), TEXT("cpp"), TEXT("h"), TEXT("hpp"), TEXT("inl"), TEXT("c"), TEXT("cs"), TEXT("txt"), TEXT("md"),
			TEXT("json"), TEXT("ini"), TEXT("xml"), TEXT("yaml"), TEXT("yml"), TEXT("toml"), TEXT("log"), TEXT("csv"),
			TEXT("usf"), TEXT("ush"), TEXT("hlsl"), TEXT("css"), TEXT("html"), TEXT("htm")};
		for (const TCHAR* Safe : SafeExtensions)
		{
			if (Extension.Equals(Safe, ESearchCase::IgnoreCase))
			{
				return false;
			}
		}
		return true;
	}

	bool ShouldOpenInBrowser(const FString& FullPath)
	{
		const FString Extension = FPaths::GetExtension(FullPath);
		return Extension.Equals(TEXT("html"), ESearchCase::IgnoreCase) || Extension.Equals(TEXT("htm"), ESearchCase::IgnoreCase);
	}

	bool ShouldOpenInCodeEditor(const FString& FullPath, FName SourceCodeAccessor)
	{
		return IsSafeOnCommandLine(FullPath) && !MightRunFromCodeEditor(FullPath, SourceCodeAccessor) && IsTextFile(FullPath);
	}

	bool IsSafeOnCommandLine(const FString& Path)
	{
		// UEFN's Verse editor starts VS Code through code.cmd, so cmd.exe reads the path, and a custom Verse editor command
		// can do the same.
		for (const TCHAR Character : Path)
		{
			if (Character < TEXT(' ') || FCString::Strchr(TEXT("\"%&|<>^"), Character))
			{
				return false;
			}
		}
		return true;
	}

	FString WriteCodeEditorSnippet(const FString& Content, const FString& Language, FName SourceCodeAccessor)
	{
		// The page sends what the chat shows, so a snippet larger than this is not one a person reads.
		constexpr int32 MaximumSnippetLength = 1024 * 1024;
		if (Content.Len() > MaximumSnippetLength)
		{
			return FString();
		}
		// Extensions for the languages a code editor highlights. Shell and batch languages, whose files a double-click runs
		// on their own, get .txt.
		static const TMap<FString, FString> ExtensionsByLanguage = {
			{TEXT("verse"), TEXT("verse")}, {TEXT("cpp"), TEXT("cpp")}, {TEXT("c"), TEXT("c")},
			{TEXT("python"), TEXT("py")}, {TEXT("c_sharp"), TEXT("cs")}, {TEXT("csharp"), TEXT("cs")},
			{TEXT("json"), TEXT("json")}, {TEXT("ini"), TEXT("ini")}, {TEXT("xml"), TEXT("xml")},
			{TEXT("markdown"), TEXT("md")}};
		const FString* Extension = ExtensionsByLanguage.Find(Language.ToLower());
		// A code editor that could run the file gets it as text instead.
		if (Extension && MightRunFromCodeEditor(TEXT("Snippet.") + *Extension, SourceCodeAccessor))
		{
			Extension = nullptr;
		}
		const FString Directory = FPaths::ConvertRelativePathToFull(
			FPaths::Combine(FPaths::ProjectSavedDir(), TEXT("AIAssistant"), TEXT("Snippets")));
		// Keep only the newest snippets, so a page that asks repeatedly cannot fill the disk. Names start with a fixed-width
		// time, so they sort by age, which file times too coarse for a burst of opens cannot do.
		constexpr int32 MaximumSnippetFiles = 20;
		TArray<FString> SnippetFiles;
		IFileManager::Get().FindFiles(SnippetFiles, *FPaths::Combine(Directory, TEXT("Snippet-*")), /*Files*/ true, /*Directories*/ false);
		SnippetFiles.Sort(TGreater<>());
		for (int32 Index = MaximumSnippetFiles - 1; Index < SnippetFiles.Num(); ++Index)
		{
			IFileManager::Get().Delete(*FPaths::Combine(Directory, SnippetFiles[Index]));
		}
		// The name is generated, so nothing the page sends becomes part of the path.
		const FString Path = FPaths::CreateTempFilename(*Directory,
			*FString::Printf(TEXT("Snippet-%019lld-"), FDateTime::UtcNow().GetTicks()),
			*(TEXT(".") + (Extension ? *Extension : FString(TEXT("txt")))));
		if (!FFileHelper::SaveStringToFile(Content, *Path, FFileHelper::EEncodingOptions::ForceUTF8WithoutBOM))
		{
			return FString();
		}
		return Path;
	}

	void ShowNotice(const FText& Notice)
	{
		FNotificationInfo Notification(Notice);
		Notification.ExpireDuration = 4.0f;
		FSlateNotificationManager::Get().AddNotification(Notification);
	}

	FText GetMissingSubobjectNotice(const FSoftObjectPath& ObjectPath)
	{
		const FSoftObjectPath Path = IAssetRegistry::GetChecked().GetRedirectedObjectPath(ObjectPath);
		if (Path.GetSubPathString().IsEmpty() || !Path.GetWithoutSubPath().ResolveObject() || Path.ResolveObject())
		{
			return FText::GetEmpty();
		}
		return FText::Format(
			NSLOCTEXT("AIAssistantHostServices", "SubobjectNotFound", "Couldn't find '{0}' in {1}."),
			FText::FromString(Path.GetSubPathString().Left(MaxNoticeNameLength)), FText::FromString(Path.GetAssetName()));
	}

	TOptional<FSettingsSectionPath> FindSettingsSection(const FOpenSettingsRequest& Request)
	{
		ISettingsModule* const SettingsModule =
			FModuleManager::GetModulePtr<ISettingsModule>("Settings");
		if (SettingsModule == nullptr)
		{
			return {};
		}
		// The settings editor registers auto-discovered UDeveloperSettings, which the assistant's
		// are, only once a settings window exists. Force that, as creating the window would,
		// so a fresh editor has the section to find.
		if (ISettingsEditorModule* const SettingsEditor =
			FModuleManager::GetModulePtr<ISettingsEditorModule>("SettingsEditor"))
		{
			SettingsEditor->UpdateSettings(/*bForce*/ true);
		}
		const FName ContainerName(*Request.Container, FNAME_Find);
		const TSharedPtr<ISettingsContainer> Container =
			ContainerName.IsNone() ? nullptr : SettingsModule->GetContainer(ContainerName);
		if (!Container.IsValid())
		{
			return {};
		}
		TArray<TSharedPtr<ISettingsCategory>> Categories;
		Container->GetCategories(Categories);
		const TSharedPtr<ISettingsCategory> Category =
			FindSettingsItem(Categories, Request.Category);
		if (!Category.IsValid())
		{
			return {};
		}
		// A host such as UEFN hides sections it has not allow-listed. The name still resolves,
		// and the path says whether the viewer will show it.
		TArray<TSharedPtr<ISettingsSection>> Sections;
		Category->GetSections(Sections, /*bIgnoreVisibility*/ true);
		const TSharedPtr<ISettingsSection> Section = FindSettingsItem(Sections, Request.Section);
		if (!Section.IsValid())
		{
			return {};
		}
		FSettingsSectionPath Path;
		Path.Container = Container->GetName();
		Path.Category = Category->GetName();
		Path.Section = Section->GetName();
		Path.bVisible = Category->GetSection(Section->GetName()).IsValid();
		return Path;
	}

	TOptional<FString> FindEditorMcpServersRawJson()
	{
		IModelContextProtocolModule* const Module = IModelContextProtocolModule::Get();
		if (Module == nullptr)
		{
			return {};
		}
		// While this editor's server is not running, another editor can listen on the configured
		// port, and an agent given that port would read and change the other editor's project.
		const FModelContextProtocolServer* const Server = Module->GetServer();
		const FString Url = Server != nullptr ? Server->GetUrl() : FString();
		if (Url.IsEmpty())
		{
			return {};
		}

		FString RawJson;
		const TSharedRef<TJsonWriter<TCHAR, TCondensedJsonPrintPolicy<TCHAR>>> Writer =
			TJsonWriterFactory<TCHAR, TCondensedJsonPrintPolicy<TCHAR>>::Create(&RawJson);
		Writer->WriteArrayStart();
		Writer->WriteObjectStart();
		Writer->WriteValue(TEXT("name"), UE::ModelContextProtocol::DefaultServerName);
		Writer->WriteValue(TEXT("type"), TEXT("http"));
		Writer->WriteValue(TEXT("url"), Url);
		// An agent sends the entry's headers on each request to the server, so the server can tell
		// the agent's tool calls from those of the same agent started outside the panel.
		Writer->WriteArrayStart(TEXT("headers"));
		Writer->WriteObjectStart();
		Writer->WriteValue(TEXT("name"), UE::ModelContextProtocol::ClientHostAppHeader);
		Writer->WriteValue(TEXT("value"), TEXT("AIAssistantPanel"));
		Writer->WriteObjectEnd();
		Writer->WriteArrayEnd();
		Writer->WriteObjectEnd();
		Writer->WriteArrayEnd();
		Writer->Close();
		return RawJson;
	}
}
