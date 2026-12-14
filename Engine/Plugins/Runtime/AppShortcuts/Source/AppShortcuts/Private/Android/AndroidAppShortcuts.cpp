// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "AppShortcutsPlatform.h"

#if USE_ANDROID_JNI

#include "Android/AndroidApplication.h"
#include "Android/AndroidJavaEnv.h"
#include "Android/AndroidJNI.h"
#include "Dom/JsonObject.h"
#include "HAL/IConsoleManager.h"
#include "Misc/EnumRange.h"
#include "Serialization/JsonReader.h"
#include "Serialization/JsonSerializer.h"

namespace UE::AppShortcuts::Private
{
	/** AppShortcutsBridge / AppShortcutsLaunch statics. Looked up once; a missing class (stripped Java) fails calls, not startup. */
	struct FJavaBridge
	{
		jclass Bridge = nullptr;
		jclass Launch = nullptr;
		jmethodID RequestAdd = nullptr;
		jmethodID GetPresence = nullptr;
		jmethodID GetAvailability = nullptr;
		jmethodID Update = nullptr;
		jmethodID Remove = nullptr;
		jmethodID PeekResults = nullptr;
		jmethodID AckResults = nullptr;
		jmethodID DrainLaunches = nullptr;

		bool IsValid() const
		{
			return Bridge && Launch && RequestAdd && GetPresence && GetAvailability && Update && Remove && PeekResults && AckResults && DrainLaunches;
		}
	};

	const FJavaBridge& GetJava()
	{
		static FJavaBridge Java = []()
		{
			FJavaBridge Out;
			JNIEnv* Env = FAndroidApplication::GetJavaEnv();
			if (!Env)
			{
				return Out;
			}
			// Asserts in development builds if the class is missing: that is a packaging error and should fail loudly.
			Out.Bridge = FAndroidApplication::FindJavaClassGlobalRef("com/epicgames/unreal/appshortcuts/AppShortcutsBridge");
			Out.Launch = FAndroidApplication::FindJavaClassGlobalRef("com/epicgames/unreal/appshortcuts/AppShortcutsLaunch");
			if (Out.Bridge)
			{
				Out.RequestAdd = FJavaWrapper::FindStaticMethod(Env, Out.Bridge, "requestAdd",
					"(Ljava/lang/String;Ljava/lang/String;Ljava/lang/String;Ljava/lang/String;JLjava/lang/String;[BI)V", true);
				Out.GetPresence = FJavaWrapper::FindStaticMethod(Env, Out.Bridge, "getPresence", "(Ljava/lang/String;)I", true);
				Out.GetAvailability = FJavaWrapper::FindStaticMethod(Env, Out.Bridge, "getAvailability", "(I)I", true);
				Out.Update = FJavaWrapper::FindStaticMethod(Env, Out.Bridge, "update",
					"(Ljava/lang/String;Ljava/lang/String;Ljava/lang/String;Ljava/lang/String;Ljava/lang/String;[B)Z", true);
				Out.Remove = FJavaWrapper::FindStaticMethod(Env, Out.Bridge, "remove", "(Ljava/lang/String;I)Z", true);
				Out.PeekResults = FJavaWrapper::FindStaticMethod(Env, Out.Bridge, "peekResultsJson", "(J)Ljava/lang/String;", true);
				Out.AckResults = FJavaWrapper::FindStaticMethod(Env, Out.Bridge, "ackResults", "(J)V", true);
			}
			if (Out.Launch)
			{
				Out.DrainLaunches = FJavaWrapper::FindStaticMethod(Env, Out.Launch, "drainLaunchesJson", "()Ljava/lang/String;", true);
			}
			if (!Out.IsValid())
			{
				UE_LOGF(LogAppShortcuts, Error, "AppShortcuts Java bridge unavailable; is AppShortcuts_UPL.xml applied?");
			}
			return Out;
		}();
		return Java;
	}

	bool ClearException(JNIEnv* Env, const TCHAR* What)
	{
		if (Env->ExceptionCheck())
		{
			Env->ExceptionDescribe();
			Env->ExceptionClear();
			UE_LOGF(LogAppShortcuts, Error, "AppShortcuts Java %ls threw", What);
			return true;
		}
		return false;
	}

	// Not FJavaHelper::ToJavaString: it uses NewStringUTF, which takes modified UTF-8, so an emoji's standard 4-byte
	// sequence is invalid there (CheckJNI aborts). UTF-16 has no such variant.
	// Allocation failures leave an OutOfMemoryError pending, and no JNI call but exception handling is valid until it is
	// cleared, so these skip allocating once one is pending. Callers check ClearException after their last allocation.
	FScopedJavaObject<jstring> ToJavaString(JNIEnv* Env, const FString& Text)
	{
		if (Env->ExceptionCheck())
		{
			return NewScopedJavaObject(Env, static_cast<jstring>(nullptr));
		}
		const auto Utf16 = StringCast<UTF16CHAR>(*Text, Text.Len());
		return NewScopedJavaObject(Env, Env->NewString(reinterpret_cast<const jchar*>(Utf16.Get()), Utf16.Length()));
	}

	FScopedJavaObject<jbyteArray> ToJavaBytes(JNIEnv* Env, const TArray<uint8>& Bytes)
	{
		if (Env->ExceptionCheck())
		{
			return NewScopedJavaObject(Env, static_cast<jbyteArray>(nullptr));
		}
		// Size already capped at 20 MB by validation, so the int32 length cannot overflow jsize.
		jbyteArray Array = Env->NewByteArray(Bytes.Num());
		if (Array && Bytes.Num() > 0)
		{
			Env->SetByteArrayRegion(Array, 0, Bytes.Num(), reinterpret_cast<const jbyte*>(Bytes.GetData()));
		}
		return NewScopedJavaObject(Env, Array);
	}

	template <typename... ArgTypes>
	FString CallDrain(JNIEnv* Env, jclass Class, jmethodID Method, const TCHAR* What, ArgTypes... Args)
	{
		jstring Json = static_cast<jstring>(Env->CallStaticObjectMethod(Class, Method, Args...));
		if (ClearException(Env, What) || !Json)
		{
			return FString();
		}
		FString Out = FJavaHelper::FStringFromLocalRef(Env, Json);
		// Reading the chars can fail too (out of memory); a pending exception would break the next JNI call.
		return ClearException(Env, What) ? FString() : Out;
	}

	TArray<TSharedPtr<FJsonValue>> ParseArray(const FString& Json)
	{
		TArray<TSharedPtr<FJsonValue>> Values;
		if (!Json.IsEmpty())
		{
			TSharedRef<TJsonReader<>> Reader = TJsonReaderFactory<>::Create(Json);
			FJsonSerializer::Deserialize(Reader, Values);
		}
		return Values;
	}

	template <typename EnumType>
	bool EnumFromName(const FString& Name, EnumType& Out)
	{
		const int64 Value = StaticEnum<EnumType>()->GetValueByNameString(Name);
		if (Value == INDEX_NONE)
		{
			return false;
		}
		Out = static_cast<EnumType>(Value);
		return true;
	}
}

class FAndroidAppShortcuts final : public IAppShortcutsPlatform
{
public:
	virtual void RequestAdd(const FAppShortcutRequest& Request) override
	{
		using namespace UE::AppShortcuts::Private;
		const FJavaBridge& Java = GetJava();
		JNIEnv* Env = FAndroidApplication::GetJavaEnv();
		if (!Env || !Java.IsValid())
		{
			QueueErrors(Request, TEXT("java_bridge_unavailable"));
			return;
		}
		auto Id = ToJavaString(Env, Request.Id);
		auto Label = ToJavaString(Env, Request.Label.ToString());
		auto LongLabel = ToJavaString(Env, Request.LongLabel.ToString());
		auto Link = ToJavaString(Env, Request.Link);
		auto Resource = ToJavaString(Env, Request.Icon.ResourceName);
		auto Image = ToJavaBytes(Env, Request.Icon.ImageData);
		if (ClearException(Env, TEXT("argument allocation")))
		{
			QueueErrors(Request, TEXT("java_exception"));
			return;
		}
		Env->CallStaticVoidMethod(Java.Bridge, Java.RequestAdd, *Id, *Label, *LongLabel, *Link,
			static_cast<jlong>(Request.IconVersion), *Resource, *Image, static_cast<jint>(Request.Placement));
		if (ClearException(Env, TEXT("requestAdd")))
		{
			QueueErrors(Request, TEXT("java_exception"));
		}
	}

	virtual EAppShortcutPresence GetPresence(const FString& InId) const override
	{
		using namespace UE::AppShortcuts::Private;
		const FJavaBridge& Java = GetJava();
		JNIEnv* Env = FAndroidApplication::GetJavaEnv();
		// Unknown, not None, on failure: None tells callers the shortcut is gone and they may delete the record.
		if (!Env || !Java.IsValid())
		{
			return EAppShortcutPresence::Unknown;
		}
		auto Id = ToJavaString(Env, InId);
		if (ClearException(Env, TEXT("argument allocation")))
		{
			return EAppShortcutPresence::Unknown;
		}
		const jint Bits = Env->CallStaticIntMethod(Java.Bridge, Java.GetPresence, *Id);
		// Java returns -1 when the shortcut service failed to answer.
		if (ClearException(Env, TEXT("getPresence")) || Bits < 0)
		{
			return EAppShortcutPresence::Unknown;
		}
		return static_cast<EAppShortcutPresence>(Bits & 0x3);
	}

	virtual EAppShortcutAvailability GetAvailability(EAppShortcutPlacement Placement) const override
	{
		using namespace UE::AppShortcuts::Private;
		const FJavaBridge& Java = GetJava();
		JNIEnv* Env = FAndroidApplication::GetJavaEnv();
		if (!Env || !Java.IsValid())
		{
			return EAppShortcutAvailability::Unsupported;
		}
		const jint Value = Env->CallStaticIntMethod(Java.Bridge, Java.GetAvailability, static_cast<jint>(Placement));
		if (ClearException(Env, TEXT("getAvailability")) || Value < 0 || Value > static_cast<jint>(EAppShortcutAvailability::Unsupported))
		{
			return EAppShortcutAvailability::Unsupported;
		}
		return static_cast<EAppShortcutAvailability>(Value);
	}

	virtual bool Update(const FAppShortcutRecord& Record, const FAppShortcutIcon& Icon) override
	{
		using namespace UE::AppShortcuts::Private;
		const FJavaBridge& Java = GetJava();
		JNIEnv* Env = FAndroidApplication::GetJavaEnv();
		if (!Env || !Java.IsValid())
		{
			return false;
		}
		auto Id = ToJavaString(Env, Record.Id);
		auto Label = ToJavaString(Env, Record.Label.ToString());
		auto LongLabel = ToJavaString(Env, Record.LongLabel.ToString());
		auto Link = ToJavaString(Env, Record.Link);
		auto Resource = ToJavaString(Env, Icon.ResourceName);
		auto Image = ToJavaBytes(Env, Icon.ImageData);
		if (ClearException(Env, TEXT("argument allocation")))
		{
			return false;
		}
		const jboolean bOk = Env->CallStaticBooleanMethod(Java.Bridge, Java.Update, *Id, *Label, *LongLabel, *Link, *Resource, *Image);
		return !ClearException(Env, TEXT("update")) && bOk == JNI_TRUE;
	}

	virtual bool Remove(const FString& InId, EAppShortcutPlacement Placements) override
	{
		using namespace UE::AppShortcuts::Private;
		const FJavaBridge& Java = GetJava();
		JNIEnv* Env = FAndroidApplication::GetJavaEnv();
		if (!Env || !Java.IsValid())
		{
			return false;
		}
		auto Id = ToJavaString(Env, InId);
		if (ClearException(Env, TEXT("argument allocation")))
		{
			return false;
		}
		const jboolean bOk = Env->CallStaticBooleanMethod(Java.Bridge, Java.Remove, *Id, static_cast<jint>(Placements));
		return !ClearException(Env, TEXT("remove")) && bOk == JNI_TRUE;
	}

	virtual int64 Poll(int64 AfterSeq, TArray<FAppShortcutResult>& OutResults, TArray<FAppShortcutLaunch>& OutLaunches) override
	{
		using namespace UE::AppShortcuts::Private;
		OutResults.Append(MoveTemp(Local));
		Local.Reset();

		const FJavaBridge& Java = GetJava();
		JNIEnv* Env = FAndroidApplication::GetJavaEnv();
		if (!Env || !Java.IsValid())
		{
			return 0;
		}

		// {"Seq": highest queued, "Results": [those after AfterSeq]}
		int64 ThroughSeq = 0;
		const TArray<TSharedPtr<FJsonValue>>* Queued = nullptr;
		TSharedPtr<FJsonObject> Peeked;
		const FString PeekedJson = CallDrain(Env, Java.Bridge, Java.PeekResults, TEXT("peekResultsJson"), static_cast<jlong>(AfterSeq));
		TSharedRef<TJsonReader<>> Reader = TJsonReaderFactory<>::Create(PeekedJson);
		if (!PeekedJson.IsEmpty() && FJsonSerializer::Deserialize(Reader, Peeked) && Peeked.IsValid())
		{
			Peeked->TryGetNumberField(TEXT("Seq"), ThroughSeq);
			Peeked->TryGetArrayField(TEXT("Results"), Queued);
		}
		static const TArray<TSharedPtr<FJsonValue>> NoneQueued;
		for (const TSharedPtr<FJsonValue>& Value : Queued ? *Queued : NoneQueued)
		{
			const TSharedPtr<FJsonObject>* Object = nullptr;
			FAppShortcutResult Result;
			FString Outcome;
			FString Placement;
			EAppShortcutPlacement PlacementValue = EAppShortcutPlacement::None;
			if (!Value.IsValid() || !Value->TryGetObject(Object)
				|| !(*Object)->TryGetStringField(TEXT("Id"), Result.Id)
				|| !(*Object)->TryGetStringField(TEXT("Outcome"), Outcome) || !EnumFromName(Outcome, Result.Outcome)
				|| !(*Object)->TryGetStringField(TEXT("Placement"), Placement) || !EnumFromName(Placement, PlacementValue))
			{
				UE_LOGF(LogAppShortcuts, Warning, "Malformed result from Java skipped");
				continue;
			}
			Result.Placement = static_cast<uint8>(PlacementValue);
			(*Object)->TryGetNumberField(TEXT("LatencyMs"), Result.LatencyMs);
			(*Object)->TryGetBoolField(TEXT("bCorrection"), Result.bCorrection);
			(*Object)->TryGetBoolField(TEXT("bAfterRestart"), Result.bAfterRestart);
			(*Object)->TryGetStringField(TEXT("Detail"), Result.Detail);
			OutResults.Add(MoveTemp(Result));
		}

		for (const TSharedPtr<FJsonValue>& Value : ParseArray(CallDrain(Env, Java.Launch, Java.DrainLaunches, TEXT("drainLaunchesJson"))))
		{
			const TSharedPtr<FJsonObject>* Object = nullptr;
			FAppShortcutLaunch Launch;
			FString Source;
			if (!Value.IsValid() || !Value->TryGetObject(Object)
				|| !(*Object)->TryGetStringField(TEXT("Id"), Launch.Id)
				|| !(*Object)->TryGetStringField(TEXT("Source"), Source) || !EnumFromName(Source, Launch.Source))
			{
				UE_LOGF(LogAppShortcuts, Warning, "Malformed launch from Java skipped");
				continue;
			}
			(*Object)->TryGetStringField(TEXT("Link"), Launch.Link);
			(*Object)->TryGetBoolField(TEXT("bColdStart"), Launch.bColdStart);
			OutLaunches.Add(MoveTemp(Launch));
		}
		return ThroughSeq;
	}

	virtual void AcknowledgeResults(int64 ThroughSeq) override
	{
		using namespace UE::AppShortcuts::Private;
		const FJavaBridge& Java = GetJava();
		JNIEnv* Env = FAndroidApplication::GetJavaEnv();
		if (Env && Java.IsValid())
		{
			// A failed ack only means the results are offered again and skipped by sequence.
			Env->CallStaticVoidMethod(Java.Bridge, Java.AckResults, static_cast<jlong>(ThroughSeq));
			ClearException(Env, TEXT("ackResults"));
		}
	}

private:
	void QueueErrors(const FAppShortcutRequest& Request, const TCHAR* Detail)
	{
		for (EAppShortcutPlacement Placement : MakeFlagsRange(Request.GetPlacement()))
		{
			FAppShortcutResult& Result = Local.AddDefaulted_GetRef();
			Result.Id = Request.Id;
			Result.Outcome = EAppShortcutOutcome::Error;
			Result.Placement = static_cast<uint8>(Placement);
			Result.Detail = Detail;
		}
		UE::AppShortcuts::NotifyEventsAvailable();
	}

	TArray<FAppShortcutResult> Local;
};

TSharedPtr<IAppShortcutsPlatform> CreateAppShortcutsPlatform()
{
	// The engine drops intent links unless this is set, so taps would report OnLaunch but never route the link.
	const IConsoleVariable* BroadcastIntentData = IConsoleManager::Get().FindConsoleVariable(TEXT("android.BroadcastIntentData"));
	if (!BroadcastIntentData || !BroadcastIntentData->GetBool())
	{
		UE_LOGF(LogAppShortcuts, Warning, "android.BroadcastIntentData is off: shortcut links will not reach OnActivatedByProtocol. Set it in [ConsoleVariables].");
	}
	return MakeShared<FAndroidAppShortcuts>();
}

// Static native on AppShortcutsBridge; resolved by name, so no RegisterNatives step. Any thread.
JNI_METHOD void Java_com_epicgames_unreal_appshortcuts_AppShortcutsBridge_nativeOnEventsAvailable(JNIEnv* Env, jclass Clazz)
{
	UE::AppShortcuts::NotifyEventsAvailable();
}

#endif
