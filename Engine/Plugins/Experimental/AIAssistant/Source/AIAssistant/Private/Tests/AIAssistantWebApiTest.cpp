// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Containers/Array.h"
#include "Containers/UnrealString.h"
#include "Delegates/Delegate.h"
#include "Misc/AutomationTest.h"
#include "Templates/Tuple.h"

#include "AIAssistantFakeWebApi.h"
#include "AIAssistantFakeWebJavaScriptExecutor.h"
#include "AIAssistantFakeWebJavaScriptDelegateBinder.h"
#include "AIAssistantMessageUtils.h"
#include "AIAssistantTestFlags.h"
#include "AIAssistantWebApi.h"
#include "AIAssistantWebJavaScriptResultDelegateAccessor.h"

#if WITH_DEV_AUTOMATION_TESTS

using namespace UE::AIAssistant;

namespace UE::AIAssistant
{
	struct FFakeWebApiContainer
	{
		FFakeWebApiContainer() :
			WebApi(WebJavaScriptExecutor, WebJavaScriptDelegateBinder, UnbindDelegate) {}

		FFakeWebJavaScriptExecutor WebJavaScriptExecutor;
		FFakeWebJavaScriptDelegateBinder WebJavaScriptDelegateBinder;
		FSimpleMulticastDelegate UnbindDelegate;
		FFakeWebApi WebApi;

		FFakeWebApi& operator*() { return WebApi; }
		FFakeWebApi* operator->() { return &WebApi; }
	};

	class FWebApiAccessor
	{
	public:
		static FString FormatFunctionCall(
			FWebApi& WebApi, const TCHAR* InstanceName,
			const TCHAR* FunctionName, const TCHAR* Arguments = TEXT(""),
			const FString& HandlerId = FString())
		{
			return WebApi.FormatFunctionCall(InstanceName, FunctionName, Arguments, HandlerId);
		}

		static FString FormatFunctionCallback(
			FWebApi& WebApi, const FString& HandlerId) {
			return WebApi.FormatFunctionCallback(HandlerId);
		}

		static FString FormatReplyingFunctionCallback(
			FWebApi& WebApi, const FString& HandlerId)
		{
			return WebApi.FormatReplyingFunctionCallback(HandlerId);
		}

		static TPair<FString, FString> FormatResultAndErrorHandlers(
			FWebApi& WebApi, const FString& HandlerId)
		{
			return WebApi.FormatResultAndErrorHandlers(HandlerId);
		}

		static UAIAssistantWebJavaScriptResultDelegate& GetJavaScriptResultDelegate(
			FWebApi& WebApi)
		{
			return *WebApi.WebJavaScriptResultDelegate;
		}

		static const FString& GetConvertErrorToString()
		{
			return FWebApi::ConvertErrorToString;
		}

		static const FString& GetWebApiAvailableFunction()
		{
			return FWebApi::WebApiAvailableFunction;
		}
	};
}


BEGIN_DEFINE_SPEC(FAIAssistantWebApiTest, "AIAssistant.Assistant.WebApi", AIAssistantTest::Flags);
	FConversation Conversation;
END_DEFINE_SPEC(FAIAssistantWebApiTest)

void FAIAssistantWebApiTest::Define()
{
	Describe("GetConversation", [this]
		{
			It("passes the ConversationId to getConversation when supplied", [this]
				{
					FFakeWebApiContainer WebApi;
					TOptional<FConversationId> ConversationId = MakeConversationId(123);
					auto Result = WebApi->GetConversation(ConversationId);
					return WebApi->TestExpectAsyncFunctionCallAndComplete(
						*this, nullptr, TEXT("getConversation"),
						TEXT(R"json({"id":"Conversation123","type":"ConversationId"})json"),
						Result, *Conversation.ToJson(false), false);
				});
			It("passes null to getConversation when the optional is a nullopt", [this]
				{
					FFakeWebApiContainer WebApi;
					TOptional<FConversationId> ConversationId;
					auto Result = WebApi->GetConversation(ConversationId);
					return WebApi->TestExpectAsyncFunctionCallAndComplete(
						*this, nullptr, TEXT("getConversation"),
						TEXT(R"json(null)json"), Result, *Conversation.ToJson(false), false);
				});
			It(TEXT("Passes the options to getConversation as a second argument when one is set"), [this]
				{
					FFakeWebApiContainer WebApi;
					const TOptional<FConversationId> ConversationId = MakeConversationId(123);
					FGetConversationOptions Options;
					Options.PendingToolCallsOnly = true;
					TFuture<TValueOrError<FConversation, FString>> Result =
						WebApi->GetConversation(ConversationId, Options);
					return WebApi->TestExpectAsyncFunctionCallAndComplete(
						*this, nullptr, TEXT("getConversation"),
						TEXT(R"json({"id":"Conversation123","type":"ConversationId"}, {"pendingToolCallsOnly":true})json"),
						Result, *Conversation.ToJson(false), false);
				});
		});

	Describe(TEXT("UnbindDelegate"), [this]
		{
			It(TEXT("Should cancel callbacks on broadcast"), [this]
				{
					FFakeWebApiContainer WebApi;
					auto Result = WebApi->CreateConversation(FCreateConversationOptions{});
					WebApi.UnbindDelegate.Broadcast();
					auto NothingOrError = Result.Consume();
					if (!TestTrue(TEXT("HasError"), NothingOrError.HasError())) return;
					(void)TestEqual(
						TEXT("Canceled"), NothingOrError.GetError(),
						UAIAssistantWebJavaScriptResultDelegate::CanceledError);
				});

			It(TEXT("Should cancel calls made after the broadcast"), [this]
				{
					FFakeWebApiContainer WebApi;
					WebApi.UnbindDelegate.Broadcast();
					auto Result = WebApi->AddAgentEnvironment(FAgentEnvironment{});
					TestTrue(
						TEXT("NothingDispatchedToJavaScript"),
						WebApi->ExecutedAsyncFunctions.IsEmpty());
					if (!TestTrue(TEXT("ResultIsReady"), Result.IsReady()))
					{
						return;
					}
					auto HandleOrError = Result.Consume();
					if (!TestTrue(TEXT("HasError"), HandleOrError.HasError()))
					{
						return;
					}
					TestEqual(
						TEXT("Canceled"), HandleOrError.GetError(),
						UAIAssistantWebJavaScriptResultDelegate::CanceledError);
				});

			It(TEXT("Should cancel event callback registration after the broadcast"), [this]
				{
					FFakeWebApiContainer WebApi;
					WebApi.UnbindDelegate.Broadcast();
					auto Result = WebApi->RegisterOnConversationUpdate(
						[](FConversationUpdateEvent Event)
						{
							return UAIAssistantWebJavaScriptResultDelegate::
								EHandlerStatus::Unregister;
						});
					TestTrue(
						TEXT("NothingDispatchedToJavaScript"),
						WebApi->ExecutedAsyncFunctions.IsEmpty());
					if (!TestTrue(TEXT("ResultIsReady"), Result.IsReady()))
					{
						return;
					}
					auto HandleOrError = Result.Consume();
					if (!TestTrue(TEXT("HasError"), HandleOrError.HasError()))
					{
						return;
					}
					TestEqual(
						TEXT("Canceled"), HandleOrError.GetError(),
						UAIAssistantWebJavaScriptResultDelegate::CanceledError);
				});
		}
	);

	Describe(TEXT("CreateConversation"), [this]
		{
			It(TEXT("serializes the system prompt into the options object"), [this]
				{
					FFakeWebApiContainer WebApi;
					FCreateConversationOptions Options;
					Options.SystemPrompt = TEXT("Be helpful");
					auto Result = WebApi->CreateConversation(Options);
					(void)WebApi->TestExpectAsyncFunctionCallAndComplete(
						*this, nullptr, TEXT("createConversation"),
						TEXT(R"json({"systemPrompt":"Be helpful"})json"),
						Result, TEXT(""), false);
				});

			It(TEXT("embeds dev options as raw JSON in the options object"), [this]
				{
					FFakeWebApiContainer WebApi;
					FCreateConversationOptions Options;
					Options.DevOptionsRawJson = TEXT(R"json({"model":"x"})json");
					auto Result = WebApi->CreateConversation(Options);
					(void)WebApi->TestExpectAsyncFunctionCallAndComplete(
						*this, nullptr, TEXT("createConversation"),
						TEXT(R"json({"devOptions":{"model":"x"}})json"),
						Result, TEXT(""), false);
				});

			It(TEXT("serializes both fields with the system prompt first"), [this]
				{
					FFakeWebApiContainer WebApi;
					FCreateConversationOptions Options;
					Options.SystemPrompt = TEXT("Be helpful");
					Options.DevOptionsRawJson = TEXT(R"json({"model":"x"})json");
					auto Result = WebApi->CreateConversation(Options);
					(void)WebApi->TestExpectAsyncFunctionCallAndComplete(
						*this, nullptr, TEXT("createConversation"),
						TEXT(R"json({"systemPrompt":"Be helpful","devOptions":{"model":"x"}})json"),
						Result, TEXT(""), false);
				});
		});

	Describe("UpdatePendingFileList", [this]
	{
		It("calls updatePendingFileList with options", [this]
		{
			FFakeWebApiContainer WebApi;
			FUpdatePendingFileListOptions Options;
			Options.ConversationId.Emplace();
			Options.ConversationId->Id = TEXT("conv-1");
			Options.ConversationId->Type = TEXT("ConversationId");

			FPendingFileMetadata& File = Options.Files.AddDefaulted_GetRef();
			File.DisplayName = TEXT("main.cpp");
			File.FullPath = TEXT("/src/main.cpp");
			File.Status = EPendingFileStatus::Modified;

			WebApi->UpdatePendingFileList(Options);
			TestTrue(TEXT("Expected updatePendingFileList call"),
				WebApi->TestExpectAsyncFunctionCall(
					*this, nullptr, TEXT("updatePendingFileList"), *Options.ToJson(false)).IsValid());
		});
	});

	Describe("RegisterOnPendingFileDecision", [this]
	{
		It("registers callback without invoking", [this]
		{
			FFakeWebApiContainer WebApi;
			int CallCount = 0;
			auto Future =
				WebApi->RegisterOnPendingFileDecision(
					[&CallCount](FOnPendingFileDecisionOptions Options)
					{
						CallCount += 1;
						return FPendingFileDecisionResult();
					});
			const FString& HandlerId = WebApi->RegisteredCallbackHandlerIds.Last();
			WebApi->TestExpectAsyncFunctionCallAndComplete(
				*this,
				nullptr,
				TEXT("registerOnPendingFileDecision"),
				*FWebApiAccessor::FormatReplyingFunctionCallback(*WebApi, *HandlerId),
				TEXT(""),
				false);
			TestEqual(TEXT("RegisterOnPendingFileDecision_NoCalls"), CallCount, 0);
		});

		It("invokes callback with accepted decision", [this]
		{
			FFakeWebApiContainer WebApi;
			FString ActualConversationId;
			bool bActualAccepted = false;
			int CallCount = 0;
			auto Result = WebApi->RegisterOnPendingFileDecision(
				[&ActualConversationId, &bActualAccepted, &CallCount](FOnPendingFileDecisionOptions Options)
				{
					ActualConversationId = Options.ConversationId.Id;
					bActualAccepted = Options.bAccepted;
					CallCount += 1;
					return FPendingFileDecisionResult();
				});
			const FString& HandlerId = WebApi->RegisteredCallbackHandlerIds.Last();
			if (!WebApi->TestExpectAsyncFunctionCallAndComplete(
				*this,
				nullptr,
				TEXT("registerOnPendingFileDecision"),
				*FWebApiAccessor::FormatReplyingFunctionCallback(*WebApi, *HandlerId),
				TEXT(""),
				false))
			{
				return;
			}

			FString ExpectedConversationId = TEXT("conv-123");
			WebApi->InvokeCallback(
				HandlerId,
				TEXT(R"js({ "conversationId": { "id": "conv-123", "type": "ConversationId" }, "accepted": true })js"),
				false);
			TestEqual(
				TEXT("RegisterOnPendingFileDecision_ConversationId"),
				ActualConversationId,
				ExpectedConversationId);
			TestTrue(TEXT("RegisterOnPendingFileDecision_Accepted"), bActualAccepted);
			TestEqual(TEXT("RegisterOnPendingFileDecision_CallCount"), CallCount, 1);
		});

		It("invokes callback with rejected decision", [this]
		{
			FFakeWebApiContainer WebApi;
			bool bActualAccepted = true;
			auto Result = WebApi->RegisterOnPendingFileDecision(
				[&bActualAccepted](FOnPendingFileDecisionOptions Options)
				{
					bActualAccepted = Options.bAccepted;
					return FPendingFileDecisionResult();
				});
			const FString& HandlerId = WebApi->RegisteredCallbackHandlerIds.Last();
			if (!WebApi->TestExpectAsyncFunctionCallAndComplete(
				*this,
				nullptr,
				TEXT("registerOnPendingFileDecision"),
				*FWebApiAccessor::FormatReplyingFunctionCallback(*WebApi, *HandlerId),
				TEXT(""),
				false))
			{
				return;
			}

			WebApi->InvokeCallback(
				HandlerId,
				TEXT(R"js({ "conversationId": { "id": "conv-1", "type": "ConversationId" }, "accepted": false })js"),
				false);
			TestFalse(TEXT("RegisterOnPendingFileDecision_Rejected"), bActualAccepted);
		});

		It(TEXT("returns the callback's result to the frontend as JSON"), [this]
		{
			FFakeWebApiContainer WebApi;
			TFuture<TValueOrError<FWebApi::FEventCallbackHandle, FString>> Result =
				WebApi->RegisterOnPendingFileDecision(
					[](FOnPendingFileDecisionOptions Options)
					{
						FPendingFileDecisionResult Refused;
						Refused.bApplied = false;
						Refused.ReasonCode = PendingFileDecisionReasonCode::ToolCallRunning;
						return Refused;
					});
			const FString HandlerId = WebApi->RegisteredCallbackHandlerIds.Last();
			if (!WebApi->TestExpectAsyncFunctionCallAndComplete(
				*this,
				nullptr,
				TEXT("registerOnPendingFileDecision"),
				*FWebApiAccessor::FormatReplyingFunctionCallback(*WebApi, *HandlerId),
				TEXT(""),
				false))
			{
				return;
			}

			const FString Reply = WebApi->InvokeReplyingCallback(
				HandlerId,
				TEXT(R"js({ "conversationId": { "id": "conv-1", "type": "ConversationId" }, )js")
				TEXT(R"js("accepted": false })js"),
				false);

			TestEqualSensitive(
				TEXT("Reply"), Reply,
				FString(TEXT(R"json({"applied":false,"reasonCode":"toolCallRunning"})json")));
		});

		It(TEXT("unregisters via UnregisterOnPendingFileDecision"), [this]
		{
			FFakeWebApiContainer WebApi;

			// Register a callback.
			int CallCount = 0;
			auto Result = WebApi->RegisterOnPendingFileDecision(
				[&CallCount](FOnPendingFileDecisionOptions Options)
				{
					CallCount += 1;
					return FPendingFileDecisionResult();
				});
			const FString& HandlerId = WebApi->RegisteredCallbackHandlerIds.Last();
			if (!WebApi->TestExpectAsyncFunctionCallAndComplete(
				*this,
				nullptr,
				TEXT("registerOnPendingFileDecision"),
				*FWebApiAccessor::FormatReplyingFunctionCallback(*WebApi, *HandlerId),
				TEXT(""),
				false))
			{
				return;
			}

			auto& Registration = Result.Get().GetValue();
			auto& CallbackHandle = Registration.Get<1>();

			// Invoke callback once.
			WebApi->InvokeCallback(
				HandlerId,
				TEXT(R"js({ "conversationId": { "id": "conv-1", "type": "ConversationId" }, "accepted": true })js"),
				false);

			// Unregister the callback.
			WebApi->UnregisterOnPendingFileDecision(Registration);
			if (!WebApi->TestExpectAsyncFunctionCall(
				*this, nullptr, TEXT("unregisterOnPendingFileDecision"),
				*FString::Printf(TEXT("%s"), *CallbackHandle)).IsValid())
			{
				return;
			}

			// Try to invoke callback again.
			WebApi->InvokeCallback(
				HandlerId,
				TEXT(R"js({ "conversationId": { "id": "conv-2", "type": "ConversationId" }, "accepted": false })js"),
				false);

			// Ensure callback was only called the first time.
			TestEqual(TEXT("UnregisterOnPendingFileDecision_CallCount"), CallCount, 1);
		});
	});

	Describe(TEXT("RegisterOnNotificationCounts"), [this]
	{
		It(TEXT("delivers the counts the frontend reports"), [this]
		{
			FFakeWebApiContainer WebApi;
			int32 ActualUnread = -1;
			int32 ActualAttention = -1;
			int CallCount = 0;
			auto Result = WebApi->RegisterOnNotificationCounts(
				[&ActualUnread, &ActualAttention, &CallCount](FOnNotificationCountsOptions Options)
				{
					ActualUnread = Options.UnreadConversationCount;
					ActualAttention = Options.AttentionConversationCount;
					CallCount += 1;
				});
			const FString& HandlerId = WebApi->RegisteredCallbackHandlerIds.Last();
			if (!WebApi->TestExpectAsyncFunctionCallAndComplete(
				*this,
				nullptr,
				TEXT("registerOnNotificationCounts"),
				*FWebApiAccessor::FormatFunctionCallback(*WebApi, *HandlerId),
				TEXT(""),
				false))
			{
				return;
			}

			WebApi->InvokeCallback(
				HandlerId,
				TEXT(R"js({ "unreadConversationCount": 3, "attentionConversationCount": 1 })js"),
				false);
			TestEqual(TEXT("RegisterOnNotificationCounts_Unread"), ActualUnread, 3);
			TestEqual(TEXT("RegisterOnNotificationCounts_Attention"), ActualAttention, 1);
			TestEqual(TEXT("RegisterOnNotificationCounts_CallCount"), CallCount, 1);
		});

		It(TEXT("stops delivering after UnregisterOnNotificationCounts"), [this]
		{
			FFakeWebApiContainer WebApi;
			int CallCount = 0;
			auto Result = WebApi->RegisterOnNotificationCounts(
				[&CallCount](FOnNotificationCountsOptions Options)
				{
					CallCount += 1;
				});
			const FString& HandlerId = WebApi->RegisteredCallbackHandlerIds.Last();
			if (!WebApi->TestExpectAsyncFunctionCallAndComplete(
				*this,
				nullptr,
				TEXT("registerOnNotificationCounts"),
				*FWebApiAccessor::FormatFunctionCallback(*WebApi, *HandlerId),
				TEXT(""),
				false))
			{
				return;
			}

			auto& Registration = Result.Get().GetValue();
			auto& CallbackHandle = Registration.Get<1>();

			WebApi->InvokeCallback(
				HandlerId,
				TEXT(R"js({ "unreadConversationCount": 1, "attentionConversationCount": 0 })js"),
				false);

			WebApi->UnregisterOnNotificationCounts(Registration);
			if (!WebApi->TestExpectAsyncFunctionCall(
				*this, nullptr, TEXT("unregisterOnNotificationCounts"),
				*FString::Printf(TEXT("%s"), *CallbackHandle)).IsValid())
			{
				return;
			}

			WebApi->InvokeCallback(
				HandlerId,
				TEXT(R"js({ "unreadConversationCount": 2, "attentionConversationCount": 0 })js"),
				false);
			TestEqual(TEXT("UnregisterOnNotificationCounts_CallCount"), CallCount, 1);
		});
	});

	Describe(TEXT("SetHostActive"), [this]
	{
		It(TEXT("tells the frontend the host is active"), [this]
		{
			FFakeWebApiContainer WebApi;
			WebApi->SetHostActive(true);
			TestTrue(
				TEXT("Expected setHostActive call"),
				WebApi->TestExpectAsyncFunctionCall(
					*this, nullptr, TEXT("setHostActive"), TEXT("true")).IsValid());
		});

		It(TEXT("tells the frontend the host is not active"), [this]
		{
			FFakeWebApiContainer WebApi;
			WebApi->SetHostActive(false);
			TestTrue(
				TEXT("Expected setHostActive call"),
				WebApi->TestExpectAsyncFunctionCall(
					*this, nullptr, TEXT("setHostActive"), TEXT("false")).IsValid());
		});
	});

	Describe(TEXT("ConsumeDragAndDropPayload"), [this]
	{
		// The expected JSON is spelled out rather than derived from Payload.ToJson(), so
		// this pins the key names the frontend actually reads (AssetReference in
		// interfaces/unreal_asset.ts). Comparing against the serializer under test would
		// pass no matter what those keys were called.
		It(TEXT("calls consumeDragAndDropPayload with the dropped assets"), [this]
		{
			FFakeWebApiContainer WebApi;
			FDragAndDropPayload Payload;
			FAssistantAssetRef& Asset = Payload.Assets.AddDefaulted_GetRef();
			Asset.Name = TEXT("MyMaterial");
			Asset.Path = TEXT("/Game/Materials/MyMaterial.MyMaterial");
			Asset.AssetType = TEXT("Material");

			WebApi->ConsumeDragAndDropPayload(Payload);
			TestTrue(TEXT("Expected consumeDragAndDropPayload call"),
				WebApi->TestExpectAsyncFunctionCall(
					*this, nullptr, TEXT("consumeDragAndDropPayload"),
					TEXT(R"json({"assets":[{"name":"MyMaterial",)json")
					TEXT(R"json("path":"/Game/Materials/MyMaterial.MyMaterial",)json")
					TEXT(R"json("assetType":"Material"}],"files":[]})json")).IsValid());
		});

		It(TEXT("preserves the order of multiple dropped assets"), [this]
		{
			FFakeWebApiContainer WebApi;
			FDragAndDropPayload Payload;
			FAssistantAssetRef& First = Payload.Assets.AddDefaulted_GetRef();
			First.Name = TEXT("A");
			First.Path = TEXT("/Game/A.A");
			First.AssetType = TEXT("Material");
			FAssistantAssetRef& Second = Payload.Assets.AddDefaulted_GetRef();
			Second.Name = TEXT("B");
			Second.Path = TEXT("/Game/B.B");
			Second.AssetType = TEXT("Texture2D");

			WebApi->ConsumeDragAndDropPayload(Payload);
			TestTrue(TEXT("Expected consumeDragAndDropPayload call"),
				WebApi->TestExpectAsyncFunctionCall(
					*this, nullptr, TEXT("consumeDragAndDropPayload"),
					TEXT(R"json({"assets":[)json")
					TEXT(R"json({"name":"A","path":"/Game/A.A","assetType":"Material"},)json")
					TEXT(R"json({"name":"B","path":"/Game/B.B","assetType":"Texture2D"}],"files":[]})json"))
					.IsValid());
		});
	});

	struct FPathLinkCase
	{
		using FRegister = TFuture<TValueOrError<FWebApi::FEventCallbackHandle, FString>> (
			FWebApi::*)(FWebApi::FOnPathLinkCallback);
		using FUnregister = void (FWebApi::*)(const FWebApi::FEventCallbackHandle&);

		const TCHAR* Description;
		FRegister Register;
		FUnregister Unregister;
		const TCHAR* RegisterFunctionName;
		const TCHAR* UnregisterFunctionName;
		const TCHAR* FirstPath;
		const TCHAR* SecondPath;
	};

	const FPathLinkCase PathLinkCases[] = {
		{TEXT("RegisterOnAssetOpen"), &FWebApi::RegisterOnAssetOpen, &FWebApi::UnregisterOnAssetOpen,
			TEXT("registerOnAssetOpen"), TEXT("unregisterOnAssetOpen"),
			TEXT("/Game/Materials/MyMaterial.MyMaterial"), TEXT("/Game/B.B")},
		{TEXT("RegisterOnFolderOpen"), &FWebApi::RegisterOnFolderOpen, &FWebApi::UnregisterOnFolderOpen,
			TEXT("registerOnFolderOpen"), TEXT("unregisterOnFolderOpen"),
			TEXT("/Game/Materials"), TEXT("/Game/B")},
		{TEXT("RegisterOnAssetLocate"), &FWebApi::RegisterOnAssetLocate, &FWebApi::UnregisterOnAssetLocate,
			TEXT("registerOnAssetLocate"), TEXT("unregisterOnAssetLocate"),
			TEXT("/Game/Materials/MyMaterial.MyMaterial"), TEXT("/Game/B.B")},
		{TEXT("RegisterOnFileOpen"), &FWebApi::RegisterOnFileOpen, &FWebApi::UnregisterOnFileOpen,
			TEXT("registerOnFileOpen"), TEXT("unregisterOnFileOpen"),
			TEXT("C:/Projects/Lyra/Saved/Logs/Lyra.log"), TEXT("C:/Projects/Lyra/Saved/B.txt")},
	};

	for (const FPathLinkCase& Case : PathLinkCases)
	{
		Describe(Case.Description, [this, Case]
		{
			It(TEXT("registers the callback without invoking it"), [this, Case]
			{
				FFakeWebApiContainer WebApi;
				int CallCount = 0;
				const TFuture<TValueOrError<FWebApi::FEventCallbackHandle, FString>> Result =
					(WebApi.WebApi.*Case.Register)(
						[&CallCount](FString Path)
						{
							CallCount += 1;
						});
				const FString& HandlerId = WebApi->RegisteredCallbackHandlerIds.Last();
				WebApi->TestExpectAsyncFunctionCallAndComplete(
					*this,
					nullptr,
					Case.RegisterFunctionName,
					*FWebApiAccessor::FormatFunctionCallback(*WebApi, *HandlerId),
					TEXT(""),
					false);
				TestEqual(TEXT("CallCount"), CallCount, 0);
			});

			It(TEXT("delivers the path when the callback is invoked"), [this, Case]
			{
				FFakeWebApiContainer WebApi;
				FString ActualPath;
				int CallCount = 0;
				const TFuture<TValueOrError<FWebApi::FEventCallbackHandle, FString>> Result =
					(WebApi.WebApi.*Case.Register)(
						[&ActualPath, &CallCount](FString Path)
						{
							ActualPath = MoveTemp(Path);
							CallCount += 1;
						});
				const FString& HandlerId = WebApi->RegisteredCallbackHandlerIds.Last();
				if (!WebApi->TestExpectAsyncFunctionCallAndComplete(
					*this,
					nullptr,
					Case.RegisterFunctionName,
					*FWebApiAccessor::FormatFunctionCallback(*WebApi, *HandlerId),
					TEXT(""),
					false))
				{
					return;
				}

				// The frontend wraps the path in an object so it parses as FOnAssetOpenOptions.
				WebApi->InvokeCallback(
					HandlerId,
					FString::Printf(TEXT(R"js({"fullPath":"%s"})js"), Case.FirstPath),
					false);
				TestEqual(TEXT("Path"), ActualPath, FString(Case.FirstPath));
				TestEqual(TEXT("CallCount"), CallCount, 1);
			});

			It(TEXT("stops delivering after the callback is unregistered"), [this, Case]
			{
				FFakeWebApiContainer WebApi;
				int CallCount = 0;
				const TFuture<TValueOrError<FWebApi::FEventCallbackHandle, FString>> Result =
					(WebApi.WebApi.*Case.Register)(
						[&CallCount](FString Path)
						{
							CallCount += 1;
						});
				const FString& HandlerId = WebApi->RegisteredCallbackHandlerIds.Last();
				if (!WebApi->TestExpectAsyncFunctionCallAndComplete(
					*this,
					nullptr,
					Case.RegisterFunctionName,
					*FWebApiAccessor::FormatFunctionCallback(*WebApi, *HandlerId),
					TEXT(""),
					false))
				{
					return;
				}

				const FWebApi::FEventCallbackHandle& Registration = Result.Get().GetValue();
				const FString& CallbackHandle = Registration.Get<1>();

				WebApi->InvokeCallback(
					HandlerId,
					FString::Printf(TEXT(R"js({"fullPath":"%s"})js"), Case.FirstPath),
					false);

				(WebApi.WebApi.*Case.Unregister)(Registration);
				if (!WebApi->TestExpectAsyncFunctionCall(
					*this, nullptr, Case.UnregisterFunctionName, *CallbackHandle).IsValid())
				{
					return;
				}

				WebApi->InvokeCallback(
					HandlerId,
					FString::Printf(TEXT(R"js({"fullPath":"%s"})js"), Case.SecondPath),
					false);
				TestEqual(TEXT("CallCount"), CallCount, 1);
			});
		});
	}

	Describe(TEXT("RegisterOnAssetInfoRequest"), [this]
	{
		It(TEXT("registers the callback without invoking it"), [this]
		{
			FFakeWebApiContainer WebApi;
			int CallCount = 0;
			auto Future = WebApi->RegisterOnAssetInfoRequest(
				[&CallCount](TArray<FString> AssetPaths)
				{
					CallCount += 1;
				});
			const FString& HandlerId = WebApi->RegisteredCallbackHandlerIds.Last();
			WebApi->TestExpectAsyncFunctionCallAndComplete(
				*this,
				nullptr,
				TEXT("registerOnAssetInfoRequest"),
				*FWebApiAccessor::FormatFunctionCallback(*WebApi, *HandlerId),
				TEXT(""),
				false);
			TestEqual(TEXT("RegisterOnAssetInfoRequest_NoCalls"), CallCount, 0);
		});

		It(TEXT("delivers the requested paths when the callback is invoked"), [this]
		{
			FFakeWebApiContainer WebApi;
			TArray<FString> ActualPaths;
			auto Result = WebApi->RegisterOnAssetInfoRequest(
				[&ActualPaths](TArray<FString> AssetPaths)
				{
					ActualPaths = MoveTemp(AssetPaths);
				});
			const FString& HandlerId = WebApi->RegisteredCallbackHandlerIds.Last();
			if (!WebApi->TestExpectAsyncFunctionCallAndComplete(
				*this,
				nullptr,
				TEXT("registerOnAssetInfoRequest"),
				*FWebApiAccessor::FormatFunctionCallback(*WebApi, *HandlerId),
				TEXT(""),
				false))
			{
				return;
			}

			WebApi->InvokeCallback(
				HandlerId, TEXT(R"js({"fullPaths":["/Game/A.A","/Game/B"]})js"), false);
			TestEqual(
				TEXT("RegisterOnAssetInfoRequest_Paths"),
				ActualPaths,
				TArray<FString>{ TEXT("/Game/A.A"), TEXT("/Game/B") });
		});

		It(TEXT("stops delivering after UnregisterOnAssetInfoRequest"), [this]
		{
			FFakeWebApiContainer WebApi;
			int CallCount = 0;
			auto Result = WebApi->RegisterOnAssetInfoRequest(
				[&CallCount](TArray<FString> AssetPaths)
				{
					CallCount += 1;
				});
			const FString& HandlerId = WebApi->RegisteredCallbackHandlerIds.Last();
			if (!WebApi->TestExpectAsyncFunctionCallAndComplete(
				*this,
				nullptr,
				TEXT("registerOnAssetInfoRequest"),
				*FWebApiAccessor::FormatFunctionCallback(*WebApi, *HandlerId),
				TEXT(""),
				false))
			{
				return;
			}

			auto& Registration = Result.Get().GetValue();
			auto& CallbackHandle = Registration.Get<1>();

			WebApi->InvokeCallback(
				HandlerId, TEXT(R"js({"fullPaths":["/Game/A.A"]})js"), false);

			WebApi->UnregisterOnAssetInfoRequest(Registration);
			if (!WebApi->TestExpectAsyncFunctionCall(
				*this, nullptr, TEXT("unregisterOnAssetInfoRequest"),
				*FString::Printf(TEXT("%s"), *CallbackHandle)).IsValid())
			{
				return;
			}

			WebApi->InvokeCallback(
				HandlerId, TEXT(R"js({"fullPaths":["/Game/B.B"]})js"), false);
			TestEqual(TEXT("UnregisterOnAssetInfoRequest_CallCount"), CallCount, 1);
		});
	});

	Describe(TEXT("SetAssetInfo"), [this]
	{
		// The expected JSON is spelled out, as for ConsumeDragAndDropPayload, so this pins the key
		// names the frontend reads (AssetInfo in interfaces/eda_api.ts).
		It(TEXT("calls setAssetInfo with each asset's path, type, thumbnail, and where it opens"), [this]
		{
			FFakeWebApiContainer WebApi;
			FAssetInfoPayload Payload;
			FAssistantAssetInfo& Info = Payload.Assets.AddDefaulted_GetRef();
			Info.FullPath = TEXT("/Game/Materials/MyMaterial");
			Info.AssetType = TEXT("Material");
			Info.Thumbnail = TEXT("data:image/png;base64,AAAA");
			Info.bOpensInContentBrowser = true;

			WebApi->SetAssetInfo(Payload);
			TestTrue(TEXT("Expected setAssetInfo call"),
				WebApi->TestExpectAsyncFunctionCall(
					*this, nullptr, TEXT("setAssetInfo"),
					TEXT(R"json({"assets":[{"fullPath":"/Game/Materials/MyMaterial",)json")
					TEXT(R"json("assetType":"Material",)json")
					TEXT(R"json("thumbnail":"data:image/png;base64,AAAA",)json")
					TEXT(R"json("opensInContentBrowser":true,)json")
					TEXT(R"json("hiddenInContentBrowser":false}]})json")).IsValid());
		});

		It(TEXT("sends the editor's name when the asset details have one"), [this]
		{
			FFakeWebApiContainer WebApi;
			FAssetInfoPayload Payload;
			FAssistantAssetInfo& Info = Payload.Assets.AddDefaulted_GetRef();
			Info.FullPath = TEXT("/Game/Canvases/MyCanvas");
			Info.AssetType = TEXT("CanvasAsset");
			Info.bOpensInContentBrowser = true;
			Info.EditorName = TEXT("Canvas");

			WebApi->SetAssetInfo(Payload);
			TestTrue(TEXT("Expected setAssetInfo call"),
				WebApi->TestExpectAsyncFunctionCall(
					*this, nullptr, TEXT("setAssetInfo"),
					TEXT(R"json({"assets":[{"fullPath":"/Game/Canvases/MyCanvas",)json")
					TEXT(R"json("assetType":"CanvasAsset",)json")
					TEXT(R"json("thumbnail":"",)json")
					TEXT(R"json("opensInContentBrowser":true,)json")
					TEXT(R"json("hiddenInContentBrowser":false,)json")
					TEXT(R"json("editorName":"Canvas"}]})json")).IsValid());
		});

		It(TEXT("says when the Content Browser hides the asset"), [this]
		{
			FFakeWebApiContainer WebApi;
			FAssetInfoPayload Payload;
			FAssistantAssetInfo& Info = Payload.Assets.AddDefaulted_GetRef();
			Info.FullPath = TEXT("/Game/Materials/MyMaterial");
			Info.AssetType = TEXT("Material");
			Info.bHiddenInContentBrowser = true;

			WebApi->SetAssetInfo(Payload);
			TestTrue(TEXT("Expected setAssetInfo call"),
				WebApi->TestExpectAsyncFunctionCall(
					*this, nullptr, TEXT("setAssetInfo"),
					TEXT(R"json({"assets":[{"fullPath":"/Game/Materials/MyMaterial",)json")
					TEXT(R"json("assetType":"Material",)json")
					TEXT(R"json("thumbnail":"",)json")
					TEXT(R"json("opensInContentBrowser":false,)json")
					TEXT(R"json("hiddenInContentBrowser":true}]})json")).IsValid());
		});
	});
	Describe(TEXT("SetHostSignInState"), [this]
	{
		// The expected JSON is spelled out so this pins the key names the frontend reads.
		It(TEXT("calls setHostSignInState with the state"), [this]
		{
			FFakeWebApiContainer WebApi;
			FHostSignInState State;
			State.bIsSignedIn = true;
			State.bCanSignIn = false;
			auto Result = WebApi->SetHostSignInState(State);
			WebApi->TestExpectAsyncFunctionCallAndComplete(
				*this, nullptr, TEXT("setHostSignInState"),
				TEXT(R"json({"isSignedIn":true,"canSignIn":false})json"),
				Result, TEXT(""), false);
		});

		It(TEXT("reports an error when the frontend fails to take the state"), [this]
		{
			FFakeWebApiContainer WebApi;
			FHostSignInState State;
			State.bCanSignIn = true;
			auto Result = WebApi->SetHostSignInState(State);
			WebApi->TestExpectAsyncFunctionCallAndComplete(
				*this, nullptr, TEXT("setHostSignInState"),
				TEXT(R"json({"isSignedIn":false,"canSignIn":true})json"),
				Result, TEXT("window.eda.setHostSignInState is not a function"), true);
		});
	});

	Describe(TEXT("RegisterOnHostSignInRequest"), [this]
	{
		It(TEXT("registers the callback without invoking it"), [this]
		{
			FFakeWebApiContainer WebApi;
			int CallCount = 0;
			auto Future = WebApi->RegisterOnHostSignInRequest(
				[&CallCount]()
				{
					CallCount += 1;
				});
			const FString& HandlerId = WebApi->RegisteredCallbackHandlerIds.Last();
			WebApi->TestExpectAsyncFunctionCallAndComplete(
				*this,
				nullptr,
				TEXT("registerOnHostSignInRequest"),
				*FWebApiAccessor::FormatFunctionCallback(*WebApi, *HandlerId),
				TEXT(""),
				false);
			TestEqual(TEXT("RegisterOnHostSignInRequest_NoCalls"), CallCount, 0);
		});

		It(TEXT("invokes the callback when the frontend passes an object"), [this]
		{
			FFakeWebApiContainer WebApi;
			int CallCount = 0;
			auto Result = WebApi->RegisterOnHostSignInRequest(
				[&CallCount]()
				{
					CallCount += 1;
				});
			const FString& HandlerId = WebApi->RegisteredCallbackHandlerIds.Last();
			if (!WebApi->TestExpectAsyncFunctionCallAndComplete(
				*this,
				nullptr,
				TEXT("registerOnHostSignInRequest"),
				*FWebApiAccessor::FormatFunctionCallback(*WebApi, *HandlerId),
				TEXT(""),
				false))
			{
				return;
			}

			WebApi->InvokeCallback(HandlerId, TEXT("{}"), false);
			TestEqual(TEXT("RegisterOnHostSignInRequest_CallCount"), CallCount, 1);
		});

		It(TEXT("ignores fields it does not know"), [this]
		{
			FFakeWebApiContainer WebApi;
			int CallCount = 0;
			auto Result = WebApi->RegisterOnHostSignInRequest(
				[&CallCount]()
				{
					CallCount += 1;
				});
			const FString& HandlerId = WebApi->RegisteredCallbackHandlerIds.Last();
			if (!WebApi->TestExpectAsyncFunctionCallAndComplete(
				*this,
				nullptr,
				TEXT("registerOnHostSignInRequest"),
				*FWebApiAccessor::FormatFunctionCallback(*WebApi, *HandlerId),
				TEXT(""),
				false))
			{
				return;
			}

			WebApi->InvokeCallback(HandlerId, TEXT(R"js({"source":"createAccount"})js"), false);
			TestEqual(TEXT("RegisterOnHostSignInRequest_CallCount"), CallCount, 1);
		});

		// This is why the frontend must call callback({}) and not callback(): JSON.stringify of
		// a missing argument is not an object, and a payload that is not one drops the
		// registration for the rest of the page.
		It(TEXT("drops the registration when the frontend passes something other than an object"), [this]
		{
			FFakeWebApiContainer WebApi;
			int CallCount = 0;
			auto Result = WebApi->RegisterOnHostSignInRequest(
				[&CallCount]()
				{
					CallCount += 1;
				});
			const FString& HandlerId = WebApi->RegisteredCallbackHandlerIds.Last();
			if (!WebApi->TestExpectAsyncFunctionCallAndComplete(
				*this,
				nullptr,
				TEXT("registerOnHostSignInRequest"),
				*FWebApiAccessor::FormatFunctionCallback(*WebApi, *HandlerId),
				TEXT(""),
				false))
			{
				return;
			}

			AddExpectedMessage(TEXT("Failed to parse Json"), ELogVerbosity::Warning);
			AddExpectedMessage(TEXT("Javascript Error running callback"), ELogVerbosity::Error);
			WebApi->InvokeCallback(HandlerId, TEXT(""), false);
			WebApi->InvokeCallback(HandlerId, TEXT("{}"), false);
			TestEqual(TEXT("RegisterOnHostSignInRequest_CallCount"), CallCount, 0);
		});

		It(TEXT("stops delivering after UnregisterOnHostSignInRequest"), [this]
		{
			FFakeWebApiContainer WebApi;
			int CallCount = 0;
			auto Result = WebApi->RegisterOnHostSignInRequest(
				[&CallCount]()
				{
					CallCount += 1;
				});
			const FString& HandlerId = WebApi->RegisteredCallbackHandlerIds.Last();
			if (!WebApi->TestExpectAsyncFunctionCallAndComplete(
				*this,
				nullptr,
				TEXT("registerOnHostSignInRequest"),
				*FWebApiAccessor::FormatFunctionCallback(*WebApi, *HandlerId),
				TEXT(""),
				false))
			{
				return;
			}

			auto& Registration = Result.Get().GetValue();
			auto& CallbackHandle = Registration.Get<1>();

			WebApi->InvokeCallback(HandlerId, TEXT("{}"), false);

			WebApi->UnregisterOnHostSignInRequest(Registration);
			if (!WebApi->TestExpectAsyncFunctionCall(
				*this, nullptr, TEXT("unregisterOnHostSignInRequest"),
				*FString::Printf(TEXT("%s"), *CallbackHandle)).IsValid())
			{
				return;
			}

			WebApi->InvokeCallback(HandlerId, TEXT("{}"), false);
			TestEqual(TEXT("UnregisterOnHostSignInRequest_CallCount"), CallCount, 1);
		});
	});

	Describe(TEXT("SetAvailableAgents"), [this]
	{
		// The expected JSON is spelled out so this pins the key names the frontend reads.
		It(TEXT("calls setAvailableAgents with the agents, the selection and the lock"), [this]
		{
			FFakeWebApiContainer WebApi;
			FAvailableAgents Agents;
			FAvailableAgent& Service = Agents.Agents.AddDefaulted_GetRef();
			Service.Id = TEXT("eda");
			Service.Label = TEXT("Epic Developer Assistant");
			Service.Kind = TEXT("eda");
			Service.bSelectable = true;
			FAvailableAgent& Codex = Agents.Agents.AddDefaulted_GetRef();
			Codex.Id = TEXT("codex");
			Codex.Label = TEXT("Codex");
			Codex.Kind = TEXT("acp");
			Codex.bSelectable = false;
			Codex.StatusText = TEXT("Install it");
			Codex.Status = TEXT("not_found");
			Agents.SelectedId = TEXT("codex");
			Agents.RequestedAgentId = TEXT("claude-code");
			Agents.LockedReason = TEXT("Locked");

			WebApi->SetAvailableAgents(Agents);
			TestTrue(TEXT("Expected setAvailableAgents call"),
				WebApi->TestExpectAsyncFunctionCall(
					*this, nullptr, TEXT("setAvailableAgents"),
					TEXT(R"json({"agents":[)json")
					TEXT(R"json({"id":"eda","label":"Epic Developer Assistant","kind":"eda","selectable":true},)json")
					TEXT(R"json({"id":"codex","label":"Codex","kind":"acp","selectable":false,"statusText":"Install it","status":"not_found"}],)json")
					TEXT(R"json("selectedId":"codex","requestedAgentId":"claude-code","lockedReason":"Locked"})json")).IsValid());
		});

		It(TEXT("omits the lock when the selector is not locked"), [this]
		{
			FFakeWebApiContainer WebApi;
			FAvailableAgents Agents;
			Agents.SelectedId = TEXT("eda");
			Agents.RequestedAgentId = TEXT("eda");

			WebApi->SetAvailableAgents(Agents);
			TestTrue(TEXT("Expected setAvailableAgents call"),
				WebApi->TestExpectAsyncFunctionCall(
					*this, nullptr, TEXT("setAvailableAgents"),
					TEXT(R"json({"agents":[],"selectedId":"eda","requestedAgentId":"eda"})json")).IsValid());
		});
	});

	Describe(TEXT("RegisterOnAgentSelect"), [this]
	{
		It(TEXT("registers the callback without invoking it"), [this]
		{
			FFakeWebApiContainer WebApi;
			int CallCount = 0;
			auto Result = WebApi->RegisterOnAgentSelect(
				[&CallCount](FString AgentId)
				{
					CallCount += 1;
				});
			const FString& HandlerId = WebApi->RegisteredCallbackHandlerIds.Last();
			WebApi->TestExpectAsyncFunctionCallAndComplete(
				*this,
				nullptr,
				TEXT("registerOnAgentSelect"),
				*FWebApiAccessor::FormatFunctionCallback(*WebApi, *HandlerId),
				TEXT(""),
				false);
			TestEqual(TEXT("CallCount"), CallCount, 0);
		});

		It(TEXT("delivers the agent the user picks"), [this]
		{
			FFakeWebApiContainer WebApi;
			TArray<FString> AgentIds;
			auto Result = WebApi->RegisterOnAgentSelect(
				[&AgentIds](FString AgentId)
				{
					AgentIds.Add(MoveTemp(AgentId));
				});
			const FString& HandlerId = WebApi->RegisteredCallbackHandlerIds.Last();
			if (!WebApi->TestExpectAsyncFunctionCallAndComplete(
				*this,
				nullptr,
				TEXT("registerOnAgentSelect"),
				*FWebApiAccessor::FormatFunctionCallback(*WebApi, *HandlerId),
				TEXT(""),
				false))
			{
				return;
			}

			WebApi->InvokeCallback(HandlerId, TEXT(R"js({"id":"codex"})js"), false);
			WebApi->InvokeCallback(HandlerId, TEXT(R"js({"id":"eda"})js"), false);
			if (TestEqual(TEXT("NumAgentIds"), AgentIds.Num(), 2))
			{
				TestEqual(TEXT("AgentIds[0]"), AgentIds[0], FString(TEXT("codex")));
				TestEqual(TEXT("AgentIds[1]"), AgentIds[1], FString(TEXT("eda")));
			}
		});

		It(TEXT("stops delivering after UnregisterOnAgentSelect"), [this]
		{
			FFakeWebApiContainer WebApi;
			int CallCount = 0;
			auto Result = WebApi->RegisterOnAgentSelect(
				[&CallCount](FString AgentId)
				{
					CallCount += 1;
				});
			const FString& HandlerId = WebApi->RegisteredCallbackHandlerIds.Last();
			if (!WebApi->TestExpectAsyncFunctionCallAndComplete(
				*this,
				nullptr,
				TEXT("registerOnAgentSelect"),
				*FWebApiAccessor::FormatFunctionCallback(*WebApi, *HandlerId),
				TEXT(""),
				false))
			{
				return;
			}

			auto& Registration = Result.Get().GetValue();
			auto& CallbackHandle = Registration.Get<1>();

			WebApi->InvokeCallback(HandlerId, TEXT(R"js({"id":"codex"})js"), false);

			WebApi->UnregisterOnAgentSelect(Registration);
			if (!WebApi->TestExpectAsyncFunctionCall(
				*this, nullptr, TEXT("unregisterOnAgentSelect"), *CallbackHandle).IsValid())
			{
				return;
			}

			WebApi->InvokeCallback(HandlerId, TEXT(R"js({"id":"eda"})js"), false);
			TestEqual(TEXT("CallCount"), CallCount, 1);
		});
	});

	Describe(TEXT("RegisterOnOpenSettings"), [this]
	{
		It(TEXT("registers the callback without invoking it"), [this]
		{
			FFakeWebApiContainer WebApi;
			int CallCount = 0;
			auto Result = WebApi->RegisterOnOpenSettings(
				[&CallCount](FOpenSettingsRequest Request)
				{
					CallCount += 1;
				});
			const FString& HandlerId = WebApi->RegisteredCallbackHandlerIds.Last();
			WebApi->TestExpectAsyncFunctionCallAndComplete(
				*this,
				nullptr,
				TEXT("registerOnOpenSettings"),
				*FWebApiAccessor::FormatFunctionCallback(*WebApi, *HandlerId),
				TEXT(""),
				false);
			TestEqual(TEXT("CallCount"), CallCount, 0);
		});

		It(TEXT("delivers the section the user asks for"), [this]
		{
			FFakeWebApiContainer WebApi;
			TArray<FOpenSettingsRequest> Requests;
			auto Result = WebApi->RegisterOnOpenSettings(
				[&Requests](FOpenSettingsRequest Request)
				{
					Requests.Add(MoveTemp(Request));
				});
			const FString& HandlerId = WebApi->RegisteredCallbackHandlerIds.Last();
			if (!WebApi->TestExpectAsyncFunctionCallAndComplete(
				*this,
				nullptr,
				TEXT("registerOnOpenSettings"),
				*FWebApiAccessor::FormatFunctionCallback(*WebApi, *HandlerId),
				TEXT(""),
				false))
			{
				return;
			}

			WebApi->InvokeCallback(
				HandlerId,
				TEXT(R"js({"container":"Editor","category":"General",)js")
				TEXT(R"js("section":"Unreal Assistant"})js"),
				false);
			if (TestEqual(TEXT("NumRequests"), Requests.Num(), 1))
			{
				TestEqual(TEXT("Container"), Requests[0].Container, FString(TEXT("Editor")));
				TestEqual(TEXT("Category"), Requests[0].Category, FString(TEXT("General")));
				TestEqual(TEXT("Section"), Requests[0].Section, FString(TEXT("Unreal Assistant")));
			}
		});

		It(TEXT("stops delivering after UnregisterOnOpenSettings"), [this]
		{
			FFakeWebApiContainer WebApi;
			int CallCount = 0;
			auto Result = WebApi->RegisterOnOpenSettings(
				[&CallCount](FOpenSettingsRequest Request)
				{
					CallCount += 1;
				});
			const FString& HandlerId = WebApi->RegisteredCallbackHandlerIds.Last();
			if (!WebApi->TestExpectAsyncFunctionCallAndComplete(
				*this,
				nullptr,
				TEXT("registerOnOpenSettings"),
				*FWebApiAccessor::FormatFunctionCallback(*WebApi, *HandlerId),
				TEXT(""),
				false))
			{
				return;
			}

			auto& Registration = Result.Get().GetValue();
			auto& CallbackHandle = Registration.Get<1>();

			WebApi->InvokeCallback(
				HandlerId,
				TEXT(R"js({"container":"Editor","category":"General",)js")
				TEXT(R"js("section":"Unreal Assistant"})js"),
				false);

			WebApi->UnregisterOnOpenSettings(Registration);
			if (!WebApi->TestExpectAsyncFunctionCall(
				*this, nullptr, TEXT("unregisterOnOpenSettings"), *CallbackHandle).IsValid())
			{
				return;
			}

			WebApi->InvokeCallback(
				HandlerId,
				TEXT(R"js({"container":"Project","category":"Editor",)js")
				TEXT(R"js("section":"Unreal Assistant"})js"),
				false);
			TestEqual(TEXT("CallCount"), CallCount, 1);
		});
	});

	Describe(TEXT("RegisterOnOpenInCodeEditor"), [this]
	{
		It(TEXT("registers the callback without invoking it"), [this]
		{
			FFakeWebApiContainer WebApi;
			int CallCount = 0;
			auto Result = WebApi->RegisterOnOpenInCodeEditor(
				[&CallCount](FOpenInCodeEditorRequest Request)
				{
					CallCount += 1;
				});
			const FString& HandlerId = WebApi->RegisteredCallbackHandlerIds.Last();
			WebApi->TestExpectAsyncFunctionCallAndComplete(
				*this,
				nullptr,
				TEXT("registerOnOpenInCodeEditor"),
				*FWebApiAccessor::FormatFunctionCallback(*WebApi, *HandlerId),
				TEXT(""),
				false);
			TestEqual(TEXT("CallCount"), CallCount, 0);
		});

		It(TEXT("delivers a code snippet and its language"), [this]
		{
			FFakeWebApiContainer WebApi;
			TArray<FOpenInCodeEditorRequest> Requests;
			auto Result = WebApi->RegisterOnOpenInCodeEditor(
				[&Requests](FOpenInCodeEditorRequest Request)
				{
					Requests.Add(MoveTemp(Request));
				});
			const FString& HandlerId = WebApi->RegisteredCallbackHandlerIds.Last();
			if (!WebApi->TestExpectAsyncFunctionCallAndComplete(
				*this,
				nullptr,
				TEXT("registerOnOpenInCodeEditor"),
				*FWebApiAccessor::FormatFunctionCallback(*WebApi, *HandlerId),
				TEXT(""),
				false))
			{
				return;
			}

			WebApi->InvokeCallback(
				HandlerId, TEXT(R"js({"content":"print(\"hi\")\n","language":"python"})js"), false);
			if (TestEqual(TEXT("NumRequests"), Requests.Num(), 1))
			{
				TestEqual(TEXT("Content"), Requests[0].Content, FString(TEXT("print(\"hi\")\n")));
				TestEqual(TEXT("Language"), Requests[0].Language, FString(TEXT("python")));
			}
		});

		It(TEXT("stops delivering after UnregisterOnOpenInCodeEditor"), [this]
		{
			FFakeWebApiContainer WebApi;
			int CallCount = 0;
			auto Result = WebApi->RegisterOnOpenInCodeEditor(
				[&CallCount](FOpenInCodeEditorRequest Request)
				{
					CallCount += 1;
				});
			const FString& HandlerId = WebApi->RegisteredCallbackHandlerIds.Last();
			if (!WebApi->TestExpectAsyncFunctionCallAndComplete(
				*this,
				nullptr,
				TEXT("registerOnOpenInCodeEditor"),
				*FWebApiAccessor::FormatFunctionCallback(*WebApi, *HandlerId),
				TEXT(""),
				false))
			{
				return;
			}

			auto& Registration = Result.Get().GetValue();
			auto& CallbackHandle = Registration.Get<1>();

			WebApi->InvokeCallback(HandlerId, TEXT(R"js({"content":"Print(\"Hi\")","language":"verse"})js"), false);

			WebApi->UnregisterOnOpenInCodeEditor(Registration);
			if (!WebApi->TestExpectAsyncFunctionCall(
				*this, nullptr, TEXT("unregisterOnOpenInCodeEditor"), *CallbackHandle).IsValid())
			{
				return;
			}

			WebApi->InvokeCallback(HandlerId, TEXT(R"js({"content":"Print(\"Bye\")","language":"verse"})js"), false);
			TestEqual(TEXT("CallCount"), CallCount, 1);
		});
	});


	Describe(TEXT("FormatFunctionCall"), [this]
	{
		It(TEXT("formats a call to a global function without arguments"), [this]
		{
			FFakeWebApiContainer WebApi;
			TestEqual(
				TEXT("FormatFunctionCallGlobalNoArgs"),
				FWebApiAccessor::FormatFunctionCall(*WebApi, nullptr, TEXT("test"), TEXT("")),
				TEXT(R"js(
try {
  Promise.resolve(test()).then(
    (result) => {
      
    },
    (error) => {
      
    });
} catch (error) {
  
}
)js"));
		});

		It(TEXT("formats a call to an instance function without arguments"), [this]
		{
			FFakeWebApiContainer WebApi;
			TestEqual(
				TEXT("FormatFunctionCallNoArgs"),
				FWebApiAccessor::FormatFunctionCall(
					*WebApi, TEXT("window.eda"), TEXT("test"), TEXT("")),
				TEXT(R"js(
try {
  Promise.resolve(window.eda.test()).then(
    (result) => {
      
    },
    (error) => {
      
    });
} catch (error) {
  
}
)js"));
		});

		It(TEXT("formats a call with arguments"), [this]
		{
			FFakeWebApiContainer WebApi;
			TestEqual(
				TEXT("FormatFunctionCallWithArgs"),
				FWebApiAccessor::FormatFunctionCall(
					*WebApi, TEXT("window.eda"), TEXT("test"), TEXT("{foo: 'bar'}")),
				TEXT(R"js(
try {
  Promise.resolve(window.eda.test({foo: 'bar'})).then(
    (result) => {
      
    },
    (error) => {
      
    });
} catch (error) {
  
}
)js"));
		});

		It(TEXT("routes the call's result and error to a handler"), [this]
		{
			FFakeWebApiContainer WebApi;
			const FString FakeHandlerId = TEXT("foobar");
			const auto Handlers =
				FWebApiAccessor::FormatResultAndErrorHandlers(*WebApi, FakeHandlerId);
			TestEqual(
				TEXT("FormatFunctionCallWithResultHandler"),
				FWebApiAccessor::FormatFunctionCall(
					*WebApi, TEXT("window.eda"), TEXT("test"), TEXT(""), FakeHandlerId),
				FString::Format(
					TEXT(R"js(
try {
  Promise.resolve(window.eda.test()).then(
    (result) => {
      {HandleResult}
    },
    (error) => {
      {HandleError}
    });
} catch (error) {
  {HandleError}
}
)js"),
					{
						{ TEXT("HandleResult"), *Handlers.Key },
						{ TEXT("HandleError"), *Handlers.Value },
					}));
		});
	});

	Describe(TEXT("FormatResultAndErrorHandlers"), [this]
	{
		It(TEXT("formats the result and error handlers for a handler id"), [this]
		{
			FFakeWebApiContainer WebApi;
			const FString FakeHandlerId = TEXT("foobar");
			const auto Handlers =
				FWebApiAccessor::FormatResultAndErrorHandlers(*WebApi, FakeHandlerId);
			const auto& JavaScriptResultDelegate =
				FWebApiAccessor::GetJavaScriptResultDelegate(*WebApi);
			TestEqual(
				TEXT("ResultHandler"),
				Handlers.Key,
				FString::Format(
					*JavaScriptResultDelegate.FormatJavaScriptHandler(FakeHandlerId),
					{ TEXT("result"), TEXT("false") }));
			TestEqual(
				TEXT("ErrorHandler"),
				Handlers.Value,
				FString::Format(
					*JavaScriptResultDelegate.FormatJavaScriptHandler(FakeHandlerId),
					{ *FWebApiAccessor::GetConvertErrorToString(), TEXT("true")}));
		});
	});

	Describe(TEXT("FormatFunctionCallback"), [this]
	{
		It(TEXT("formats an empty callback when there is no handler"), [this]
		{
			FFakeWebApiContainer WebApi;
			TestEqual(
				TEXT("FormatFunctionCallback"),
				FWebApiAccessor::FormatFunctionCallback(*WebApi, TEXT("")),
				TEXT(R"js(
(result) => {
  
}
)js"));
		});

		It(TEXT("routes the callback's result to a handler"), [this]
		{
			FFakeWebApiContainer WebApi;
			const FString FakeHandlerId = TEXT("foobar");
			const auto Handlers =
				FWebApiAccessor::FormatResultAndErrorHandlers(*WebApi, FakeHandlerId);
			TestEqual(
				TEXT("FormatFunctionCallWithResultHandler"),
				FWebApiAccessor::FormatFunctionCallback(*WebApi, FakeHandlerId),
				FString::Format(
					TEXT(R"js(
(result) => {
  {HandleResult}
}
)js"),
					{
						{ TEXT("HandleResult"), *Handlers.Key },
						{ TEXT("HandleError"), *Handlers.Value },
					}));
		});
	});

	Describe(TEXT("FormatReplyingFunctionCallback"), [this]
	{
		It(TEXT("returns the parsed reply of the handler's bound reply function"), [this]
		{
			FFakeWebApiContainer WebApi;
			const FString FakeHandlerId = TEXT("foobar");
			UAIAssistantWebJavaScriptResultDelegate& JavaScriptResultDelegate =
				FWebApiAccessor::GetJavaScriptResultDelegate(*WebApi);
			const FString CallHandler = FString::Format(
				*JavaScriptResultDelegate.FormatJavaScriptReplyingHandler(FakeHandlerId),
				FStringFormatOrderedArguments{ TEXT("result"), TEXT("false") });
			TestEqual(
				TEXT("FormatReplyingFunctionCallback"),
				FWebApiAccessor::FormatReplyingFunctionCallback(*WebApi, FakeHandlerId),
				FString::Format(
					TEXT(R"js(
(result) => {
  return {CallHandler}.then((reply) => reply ? JSON.parse(reply) : undefined);
}
)js"),
					FStringFormatNamedArguments{ { TEXT("CallHandler"), CallHandler } }));
		});
	});

	Describe(TEXT("IsAvailable"), [this]
	{
		It(TEXT("resolves with the availability the page reports"), [this]
		{
			FFakeWebApiContainer WebApi;
			auto Result = WebApi->IsAvailable();
			FWebApiAvailability ExpectedResult;
			ExpectedResult.bValue = true;
			WebApi->TestExpectAsyncFunctionCallAndComplete(
				*this, TEXT(""),
				*FWebApiAccessor::GetWebApiAvailableFunction(),
				TEXT(""), Result, *ExpectedResult.ToJson(false), false);
		});
	});

	Describe(TEXT("CreateConversation"), [this]
	{
		It(TEXT("sends empty options by default"), [this]
		{
			FFakeWebApiContainer WebApi;
			auto Result = WebApi->CreateConversation(FCreateConversationOptions{});
			WebApi->TestExpectAsyncFunctionCallAndComplete(
				*this, nullptr, TEXT("createConversation"), TEXT("{}"), Result, TEXT(""), false);
		});
	});

	Describe(TEXT("AddMessageToConversation"), [this]
	{
		It(TEXT("resolves with the id of the conversation it added to"), [this]
		{
			FFakeWebApiContainer WebApi;
			FAddMessageToConversationOptions Options;
			Options.ConversationId.Emplace().Id = TEXT("convo");
			Options.Message.MessageRole = EMessageRole::User;
			FMessageContent& MessageContent = Options.Message.MessageContent.AddDefaulted_GetRef();
			MessageContent.ContentType = EMessageContentType::Text;
			MessageContent.Content.Emplace<FTextMessageContent>();
			MessageContent.Content.Get<FTextMessageContent>().Text = TEXT("Hello");
			TFuture<TValueOrError<FConversationId, FString>> Result =
				WebApi->AddMessageToConversation(Options);
			FConversationId ExpectedId;
			ExpectedId.Id = TEXT("convo");
			WebApi->TestExpectAsyncFunctionCallAndComplete(
				*this, nullptr, TEXT("addMessageToConversation"), *Options.ToJson(false),
				Result, *ExpectedId.ToJson(false), false);
		});

		It(TEXT("resolves with the id the frontend mints for a new conversation"), [this]
		{
			FFakeWebApiContainer WebApi;
			FAddMessageToConversationOptions Options;
			Options.NewConversation = true;
			Options.Message.MessageRole = EMessageRole::User;
			FMessageContent& MessageContent = Options.Message.MessageContent.AddDefaulted_GetRef();
			MessageContent.ContentType = EMessageContentType::Text;
			MessageContent.Content.Emplace<FTextMessageContent>();
			MessageContent.Content.Get<FTextMessageContent>().Text = TEXT("Hello");
			TFuture<TValueOrError<FConversationId, FString>> Result =
				WebApi->AddMessageToConversation(Options);
			// The frontend mints a fresh ID and resolves with it.
			FConversationId NewId;
			NewId.Id = TEXT("freshly-minted");
			WebApi->TestExpectAsyncFunctionCallAndComplete(
				*this, nullptr, TEXT("addMessageToConversation"), *Options.ToJson(false),
				Result, *NewId.ToJson(false), false);
		});
	});

	Describe(TEXT("AddAgentEnvironment"), [this]
	{
		It(TEXT("resolves with the handle of the added environment"), [this]
		{
			FFakeWebApiContainer WebApi;
			FAgentEnvironment AgentEnvironment;
			AgentEnvironment.Descriptor.EnvironmentName = TEXT("UE");
			AgentEnvironment.Descriptor.EnvironmentVersion = TEXT("5.7.0");
			auto Result = WebApi->AddAgentEnvironment(AgentEnvironment);

			FAgentEnvironmentHandle AgentEnvironmentHandle;
			AgentEnvironmentHandle.Id.Id = TEXT("fakeId");
			AgentEnvironmentHandle.Hash.Hash = TEXT("fakeHash");

			WebApi->TestExpectAsyncFunctionCallAndComplete(
				*this, nullptr, TEXT("addAgentEnvironment"), *AgentEnvironment.ToJson(false),
				Result, *AgentEnvironmentHandle.ToJson(false), false);
		});

		It(TEXT("resolves with the error the page reports"), [this]
		{
			FFakeWebApiContainer WebApi;
			FAgentEnvironment AgentEnvironment;
			auto Result = WebApi->AddAgentEnvironment(AgentEnvironment);

			WebApi->TestExpectAsyncFunctionCallAndComplete(
				*this, nullptr, TEXT("addAgentEnvironment"), *AgentEnvironment.ToJson(false),
				Result, TEXT("failed"), true);
		});
	});

	Describe(TEXT("SetAgentEnvironment"), [this]
	{
		It(TEXT("sends the environment id to the page"), [this]
		{
			FFakeWebApiContainer WebApi;
			FAgentEnvironmentId Id;
			Id.Id = TEXT("fakeId");
			WebApi->SetAgentEnvironment(Id);
			WebApi->TestExpectAsyncFunctionCall(
				*this, nullptr, TEXT("setAgentEnvironment"), *Id.ToJson(false));
		});
	});

	Describe(TEXT("BypassSignInRequirement"), [this]
	{
		It(TEXT("sends true to the page"), [this]
		{
			FFakeWebApiContainer WebApi;
			WebApi->BypassSignInRequirement(true);
			WebApi->TestExpectAsyncFunctionCall(
				*this, nullptr, TEXT("bypassSignInRequirement"), TEXT("true"));
		});

		It(TEXT("sends false to the page"), [this]
		{
			FFakeWebApiContainer WebApi;
			WebApi->BypassSignInRequirement(false);
			WebApi->TestExpectAsyncFunctionCall(
				*this, nullptr, TEXT("bypassSignInRequirement"), TEXT("false"));
		});
	});

	Describe(TEXT("UpdateGlobalLocale"), [this]
	{
		It(TEXT("sends the locale to the page as a JSON string"), [this]
		{
			FFakeWebApiContainer WebApi;
			FString LocaleFromSetting = TEXT("fr");
			WebApi->UpdateGlobalLocale(LocaleFromSetting);
			WebApi->TestExpectAsyncFunctionCall(
				*this, nullptr, TEXT("updateGlobalLocale"), *FString::Printf(TEXT("\"%s\""),
				*LocaleFromSetting));
		});
	});

	Describe(TEXT("RegisterOnConversationUpdate"), [this]
	{
		It(TEXT("registers a callback without invoking it"), [this]
		{
			FFakeWebApiContainer WebApi;
			int CallCount = 0;
			auto Future =
				WebApi->RegisterOnConversationUpdate([&CallCount](FConversationUpdateEvent Event)
				{
					CallCount += 1;
					return UAIAssistantWebJavaScriptResultDelegate::EHandlerStatus::Continue;
				});
			const FString& HandlerId = WebApi->RegisteredCallbackHandlerIds.Last();
			if (WebApi->TestExpectAsyncFunctionCallAndComplete(
				*this,
				nullptr,
				TEXT("registerOnConversationUpdate"),
				*FWebApiAccessor::FormatFunctionCallback(*WebApi, *HandlerId),
				TEXT(""),
				false))
			{
				TestEqual(TEXT("RegisterOnConversationUpdate_NoCalls"), CallCount, 0);
			}
		});

		It(TEXT("invokes the callback with the updated conversation"), [this]
		{
			FFakeWebApiContainer WebApi;
			FString ActualConversationId;
			int CallCount = 0;
			auto Result = WebApi->RegisterOnConversationUpdate(
				[&ActualConversationId, &CallCount](FConversationUpdateEvent Event)
				{
					ActualConversationId = Event.ConversationId.Id;
					CallCount += 1;
					return UAIAssistantWebJavaScriptResultDelegate::EHandlerStatus::Continue;
				});
			const FString& HandlerId = WebApi->RegisteredCallbackHandlerIds.Last();
			if (!WebApi->TestExpectAsyncFunctionCallAndComplete(
				*this,
				nullptr,
				TEXT("registerOnConversationUpdate"),
				*FWebApiAccessor::FormatFunctionCallback(*WebApi, *HandlerId),
				TEXT(""),
				false))
			{
				return;
			}

			auto& Registration = Result.Get().GetValue();
			auto& CallbackHandle = Registration.Get<1>();

			FString ExpectedConversationId = TEXT("foobar");
			WebApi->InvokeCallback(
				HandlerId,
				*MakeConversationUpdateEventJson(*ExpectedConversationId),
				false);
			if (TestEqual(
				TEXT("RegisterOnConversationUpdate_ConversationId"),
				ActualConversationId,
				ExpectedConversationId))
			{
				TestEqual(TEXT("RegisterOnConversationUpdate_CallCount"), CallCount, 1);
			}
		});

		It(TEXT("invokes the callback once per update"), [this]
		{
			FFakeWebApiContainer WebApi;
			TArray<FString> ActualConversationIds;
			int CallCount = 0;
			auto Result = WebApi->RegisterOnConversationUpdate(
				[&ActualConversationIds, &CallCount](FConversationUpdateEvent Event)
				{
					ActualConversationIds.Push(Event.ConversationId.Id);
					CallCount += 1;
					return UAIAssistantWebJavaScriptResultDelegate::EHandlerStatus::Continue;
				});

			const FString& HandlerId = WebApi->RegisteredCallbackHandlerIds.Last();

			if (!WebApi->TestExpectAsyncFunctionCallAndComplete(
				*this,
				nullptr,
				TEXT("registerOnConversationUpdate"),
				*FWebApiAccessor::FormatFunctionCallback(*WebApi, *HandlerId),
				TEXT(""),
				false))
			{
				return;
			}

			auto& Registration = Result.Get().GetValue();
			auto& CallbackHandle = Registration.Get<1>();

			TArray<FString> ExpectedConversationIds = { TEXT("foo"), TEXT("bar") };
			for (const auto& ConversationId : ExpectedConversationIds)
			{
				WebApi->InvokeCallback(
					HandlerId,
					*MakeConversationUpdateEventJson(*ConversationId),
					false);
			}
			if (TestEqual(
				TEXT("RegisterOnConversationUpdateTwice_ConversationIds"),
				ActualConversationIds,
				ExpectedConversationIds))
			{
				TestEqual(TEXT("RegisterOnConversationUpdateTwice_CallCount"), CallCount, 2);
			}
		});

		It(TEXT("stops invoking a callback that asks to be unregistered"), [this]
		{
			FFakeWebApiContainer WebApi;
			TArray<FString> ActualConversationIds;
			int CallCount = 0;
			auto Result = WebApi->RegisterOnConversationUpdate(
				[&ActualConversationIds, &CallCount](FConversationUpdateEvent Event)
				{
					ActualConversationIds.Push(Event.ConversationId.Id);
					CallCount += 1;
					return UAIAssistantWebJavaScriptResultDelegate::EHandlerStatus::Unregister;
				});
			const FString& HandlerId = WebApi->RegisteredCallbackHandlerIds.Last();
			if (!WebApi->TestExpectAsyncFunctionCallAndComplete(
				*this,
				nullptr,
				TEXT("registerOnConversationUpdate"),
				*FWebApiAccessor::FormatFunctionCallback(*WebApi, *HandlerId),
				TEXT(""),
				false))
			{
				return;
			}

			auto& Registration = Result.Get().GetValue();
			auto& CallbackHandle = Registration.Get<1>();

			TArray<FString> ExpectedConversationIds = { TEXT("foo") };
			for (const auto& ConversationId : ExpectedConversationIds)
			{
				WebApi->InvokeCallback(
					*HandlerId,
					*MakeConversationUpdateEventJson(*ConversationId),
					false);
			}
			if (TestEqual(
				TEXT("RegisterOnConversationUpdateTwice_ConversationIds"),
				ActualConversationIds,
				ExpectedConversationIds))
			{
				TestEqual(TEXT("RegisterOnConversationUpdateTwice_CallCount"), CallCount, 1);
			}
		});
	});

	Describe(TEXT("UnregisterOnConversationUpdate"), [this]
	{
		It(TEXT("stops invoking the unregistered callback"), [this]
		{
			FFakeWebApiContainer WebApi;

			// Register a callback.
			TArray<FString> ActualConversationIds;
			int CallCount = 0;
			auto Result = WebApi->RegisterOnConversationUpdate(
				[&ActualConversationIds, &CallCount](FConversationUpdateEvent Event)
				{
					ActualConversationIds.Push(Event.ConversationId.Id);
					CallCount += 1;
					return UAIAssistantWebJavaScriptResultDelegate::EHandlerStatus::Continue;
				});
			const FString& HandlerId = WebApi->RegisteredCallbackHandlerIds.Last();
			if (!WebApi->TestExpectAsyncFunctionCallAndComplete(
				*this,
				nullptr,
				TEXT("registerOnConversationUpdate"),
				*FWebApiAccessor::FormatFunctionCallback(*WebApi, *HandlerId),
				TEXT(""),
				false))
			{
				return;
			}

			auto& Registration = Result.Get().GetValue();
			auto& CallbackHandle = Registration.Get<1>();

			// Invoke callback once.
			WebApi->InvokeCallback(
				HandlerId,
				*MakeConversationUpdateEventJson(TEXT("foo")),
				false);

			// Unregister the callback.
			WebApi->UnregisterOnConversationUpdate(Registration);
			if (!WebApi->TestExpectAsyncFunctionCall(
				*this, nullptr, TEXT("unregisterOnConversationUpdate"),
				*FString::Printf(TEXT("%s"), *CallbackHandle)).IsValid())
			{
				return;
			}

			// Try to invoke callback again.
			WebApi->InvokeCallback(
				HandlerId,
				*MakeConversationUpdateEventJson(TEXT("bar")),
				false);

			// Ensure callback was only called the first time.
			TArray<FString> ExpectedConversationIds = { TEXT("foo") };
			if (TestEqual(
				TEXT("UnregisterOnConversationUpdate_IdsMatch"),
				ActualConversationIds,
				ExpectedConversationIds))
			{
				TestEqual(TEXT("UnregisterOnConversationUpdate_CallCount"), CallCount, 1);
			}
		});
	});
}



#endif  // WITH_DEV_AUTOMATION_TESTS
