// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "InterchangeTranslatorBase.h"

#include "Algo/Find.h"
#include "Async/Async.h"
#include "HAL/Platform.h"
#include "InterchangeLogPrivate.h"
#include "Misc/ConfigCacheIni.h"
#include "UObject/WeakObjectPtrTemplates.h"

#include UE_INLINE_GENERATED_CPP_BY_NAME(InterchangeTranslatorBase)

namespace UE::Interchange::TranslatorPrivate
{
	FString CreateConfigSectionName(UClass* TranslatorClass)
	{
		FString Section = TEXT("Interchange_Translator_ClassName_") + TranslatorClass->GetName();
		return Section;
	}
}

void UInterchangeTranslatorSettings::LoadSettings()
{
	const FString& ConfigFilename = GEditorPerProjectIni;
	int32 PortFlags = 0;
	UClass* Class = this->GetClass();
	FString SectionName = UE::Interchange::TranslatorPrivate::CreateConfigSectionName(Class);
	for (FProperty* Property = Class->PropertyLink; Property; Property = Property->PropertyLinkNext)
	{
		//Do not load a transient property
		if (Property->HasAnyPropertyFlags(CPF_Transient))
		{
			continue;
		}
		FString Key = Property->GetName();
		FArrayProperty* Array = CastField<FArrayProperty>(Property);
		if (Array)
		{
			if (GConfig->DoesSectionExist(*SectionName, ConfigFilename))
			{
				TArray<FString> List;
				GConfig->GetArray(*SectionName, *Key, List, ConfigFilename);

				FScriptArrayHelper_InContainer ArrayHelper(Array, this);
				// Only override default properties if there is something to override them with.
				if (List.Num() > 0)
				{
					ArrayHelper.EmptyAndAddValues(List.Num());
					for (int32 i = 0; i < List.Num(); i++)
					{
						Array->Inner->ImportText_Direct(*List[i], ArrayHelper.GetRawPtr(i), this, PortFlags);
					}
				}
				else
				{
					int32 Index = 0;
					bool bFoundElement = false;
					do
					{
						// Add array index number to end of key
						FString IndexedKey = FString::Printf(TEXT("%s[%i]"), *Key, Index);

						// Try to find value of key
						const FName IndexedName(*IndexedKey, FNAME_Find);
						if (IndexedName == NAME_None)
						{
							break;
						}
						FString ElementValue;
						bFoundElement = GConfig->GetString(*SectionName, *IndexedKey, ElementValue, ConfigFilename);

						// If found, import the element
						if (bFoundElement)
						{
							// expand the array if necessary so that Index is a valid element
							ArrayHelper.ExpandForIndex(Index);
							Array->Inner->ImportText_Direct(*ElementValue, ArrayHelper.GetRawPtr(Index), this, PortFlags);
						}

						Index++;
					} while (bFoundElement || Index < ArrayHelper.Num());
				}
			}
		}
		else
		{
			for (int32 i = 0; i < Property->ArrayDim; i++)
			{
				if (Property->ArrayDim != 1)
				{
					Key = FString::Printf(TEXT("%s[%i]"), *Property->GetName(), i);
				}

				FString Value;
				bool bFoundValue = GConfig->GetString(*SectionName, *Key, Value, ConfigFilename);

				if (bFoundValue)
				{
					if (Property->ImportText_Direct(*Value, Property->ContainerPtrToValuePtr<uint8>(this, i), this, PortFlags) == NULL)
					{
						// this should be an error as the properties from the .ini / .int file are not correctly being read in and probably are affecting things in subtle ways
						UE_LOGF(LogInterchangeCore, Error, "UInterchangeTranslatorSettings (class:%ls) failed to load settings. Property: %ls Value: %ls", *this->GetClass()->GetName(), *Property->GetName(), *Value);
					}
				}
			}
		}
	}

	PostLoadSettings();
}

void UInterchangeTranslatorSettings::SaveSettings()
{
	const FString& ConfigFilename = GEditorPerProjectIni;
	int32 PortFlags = 0;
	UClass* Class = this->GetClass();
	FString SectionName = UE::Interchange::TranslatorPrivate::CreateConfigSectionName(Class);

	for (FProperty* Property = Class->PropertyLink; Property; Property = Property->PropertyLinkNext)
	{
		//Do not save a transient property
		if (Property->HasAnyPropertyFlags(CPF_Transient))
		{
			continue;
		}

		FString Key = Property->GetName();
		FObjectProperty* SubObject = CastField<FObjectProperty>(Property);
		FArrayProperty* Array = CastField<FArrayProperty>(Property);
		if (Array)
		{
			GConfig->RemoveKeyFromSection(*SectionName, *Key, ConfigFilename);

			FScriptArrayHelper_InContainer ArrayHelper(Array, this);
			for (int32 i = 0; i < ArrayHelper.Num(); i++)
			{
				FString	Buffer;
				Array->Inner->ExportTextItem_Direct(Buffer, ArrayHelper.GetRawPtr(i), ArrayHelper.GetRawPtr(i), this, PortFlags);
				GConfig->AddToSection(*SectionName, *Key, Buffer, ConfigFilename);
			}
		}
		else
		{
			TCHAR TempKey[MAX_SPRINTF] = TEXT("");
			for (int32 Index = 0; Index < Property->ArrayDim; Index++)
			{
				if (Property->ArrayDim != 1)
				{
					FCString::Sprintf(TempKey, TEXT("%s[%i]"), *Property->GetName(), Index);
					Key = TempKey;
				}

				FString	Value;
				Property->ExportText_InContainer(Index, Value, this, this, this, PortFlags);
				GConfig->SetString(*SectionName, *Key, *Value, ConfigFilename);
			}
		}
	}
	GConfig->Flush(0);
}

bool UInterchangeTranslatorBase::CanImportSourceData(const UInterchangeSourceData* InSourceData) const
{
	const bool bIncludeDot = false;
	const FString Extension = FPaths::GetExtension(InSourceData->GetFilename(), bIncludeDot);

	const bool bExtensionMatches =
		Algo::FindByPredicate( GetSupportedFormats(),
		[ &Extension ]( const FString& Format )
		{
			return Format.StartsWith( Extension );
		}) != nullptr;

	return bExtensionMatches;
}

void UInterchangeCancellableTranslator::WaitCancellationToComplete()
{
#if PLATFORM_DESKTOP
	if (bCancelRequested.load())
	{
		bCancelRequested.wait(true);
	}
#endif //PLATFORM_DESKTOP
}

void UInterchangeCancellableTranslator::ResetCancelRequest()
{
	bCancelRequested.store(false);
#if PLATFORM_DESKTOP
	bCancelRequested.notify_all();
#endif //PLATFORM_DESKTOP
}

TFuture<bool> UInterchangeCancellableTranslator::CancellableTranslate(UInterchangeBaseNodeContainer& BaseNodeContainer)
{
	// Lock and unlock on the worker thread that actually runs DoTranslate() below - FCriticalSection
	// must be released by the same thread that acquired it, so the lock can't be taken here and handed
	// off to be released elsewhere.
	TWeakObjectPtr<UInterchangeCancellableTranslator> WeakThis(this);
	TFunction<bool(void)> AsyncTranslate = [WeakThis, &BaseNodeContainer]() mutable -> bool
		{
			// Guard-then-lock, matching FTaskTranslator::ExecuteTranslation()'s off-game-thread order
			// (GC guard, then TranslationLock via Translate()) - taking them in opposite orders on the
			// two paths would deadlock. BaseNodeContainer's lifetime is the caller's responsibility (see
			// CancellableTranslate()'s header doc), not validated here.
			// Held for the whole DoTranslate() call, however long that takes: RequestCancel() only sets a
			// flag (it can't force DoTranslate() to return), so a translator that polls
			// GetCancelRequested() rarely keeps this guard - and the game thread's next GC pass - blocked
			// until DoTranslate() actually returns, even after CancelTask() has told its caller the
			// cancel succeeded.
			// Known, narrow gap not fixed here: a translator driven synchronously on the game thread
			// while its own earlier CancellableTranslate() is still winding down can deadlock against
			// this guard-then-lock order, since Translate() takes TranslationLock with no GC guard of its
			// own and GC on the game thread waits for every outstanding guard regardless of thread. Not
			// reachable through FTaskTranslator alone (bExecuting serializes it), only if something calls
			// Translate() directly on a translator already running CancellableTranslate() in the background.
			FGCScopeGuard GCScopeGuard;

			UInterchangeCancellableTranslator* PinnedThis = WeakThis.Get();
			if (!PinnedThis)
			{
				return false;
			}

			FScopeLock ScopeLock(&PinnedThis->TranslationLock);

			// Last-chance check: narrows, but can't fully close, the gap between this read and
			// DoTranslate() starting, where a RequestCancel() (lock-free by design) could land and be
			// missed by a DoTranslate() that relies on the CancelRequested() hook instead of polling
			// GetCancelRequested() itself.
			if (PinnedThis->IsCancelRequested())
			{
				return false;
			}

			return PinnedThis->DoTranslate(BaseNodeContainer);
		};

	// A dedicated thread, not GThreadPool: translations can run long and block on file/SDK I/O while
	// holding FGCScopeGuard for their whole duration. GThreadPool is small and shared with the rest of
	// the engine - queuing long-blocking work on it risks starving unrelated work, and queuing delay
	// also widens the window before the translate actually starts touching BaseNodeContainer.
	return Async(EAsyncExecution::Thread, MoveTemp(AsyncTranslate));
}
