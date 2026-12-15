// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
#include "ExecuteFunctionCommand.h"

#include "Containers/Queue.h"
#include "IVerseModule.h"
#include "VerseFunctionToCall.h"
#include "Containers/StringConv.h"
#include "HAL/PlatformMemory.h"
#include "ProfilingDebugging/ScopedTimers.h"
#include "TestUtils/PlaceholderObjectForContentScope.h"
#include "VerseCLRLog.h"
#include "VerseContentScope.h"
#include "VerseDiagnostic.h"
#include "VerseStm.h"
#include "VerseVM/VVMCoroutine.h"
#include "ULangUEUtils.h"
#include "UObject/GarbageCollection.h"
#include "UObject/ReachabilityAnalysis.h"
#include "UObject/UObjectGlobals.h"

#if WITH_VERSE_BPVM
#include "VerseFunctionTrigger.h"
#include "VersePrintHandler.h"
#include "VerseTask.h"
#include "ILocalizableMessageModule.h"
#include "LocalizableMessage.h"
#include "LocalizableMessageProcessor.h"
#include "LocalizationContext.h"
#include "Localization/VerseLocalizationProcessor.h"
#include "Localization/VerseMessage.h"
#include "UObject/StrongObjectPtr.h"
#endif

#if !WITH_VERSE_BPVM
#include "VerseVM/VVMContext.h"
#include "VerseVM/VVMFunction.h"
#include "VerseVM/VVMGlobalProgram.h"
#include "VerseVM/VVMInt.h"
#include "VerseVM/VVMValue.h"
#include "VerseVM/VVMValuePrinting.h"
#include "VerseVM/VVMSamplingProfiler.h"
#include "VerseVM/VVMTask.h"
#endif

#include "Misc/ScopeExit.h"

#if WITH_VERSE_BPVM
namespace _Verse_Private___ {
template <> void CopyProperty(const FProperty* Property, char* Buffer, CmdRunner::DummyArgument&) {}
template <> void CopyProperty(const FProperty* Property, char* Buffer, CmdRunner::DummyArgument&&) {}

template <>
void CopyProperty(const FProperty* Property, char* Buffer, const uLang::TArray<CmdRunner::VerseArgument>& Arguments)
{
    const FProperty* CurrentProperty = Property;
    for (const CmdRunner::VerseArgument& Arg : Arguments)
    {
        CurrentProperty->CopyCompleteValue(Buffer + CurrentProperty->GetOffset_ForUFunction(), Arg._Bytes.Get());
        CurrentProperty = static_cast<const FProperty*>(CurrentProperty->Next);
    }
}
}  // namespace _Verse_Private___
#endif

namespace CmdRunner {
namespace {

struct DecoratedArgumentsReader
{
    const uLang::TArray<CmdRunner::VerseArgument>& Args;
    const uLang::CUTF8String& operator[](int i) const { return Args[i]._DecoratedType; }
    int Num() const { return Args.Num(); }
};

uLang::CUTF8String BuildDecoratedFunctionName(const CmdRunner::FunctionToCall& Function,
                                              const uLang::TArray<CmdRunner::VerseArgument>& Arguments)
{
    uLang::CUTF8StringBuilder DecoratedStringBuilder;
    DecoratedStringBuilder.Append(CreateDecoratedString(Function));
    BuildArgumentsList(DecoratedStringBuilder, DecoratedArgumentsReader{Arguments});
    return DecoratedStringBuilder.ToStringView();
}

bool AreArgumentsCorrect(const uLang::TArray<CmdRunner::VerseArgument>& Arguments,
                         const CmdRunner::FunctionToCall& Function)
{
    if (Function.Arguments.Num() != Arguments.Num())
    {
        return false;
    }

    for (int i = 0; i < Arguments.Num(); ++i)
    {
        if (Function.Arguments[i] != Arguments[i]._VerseType)
        {
            return false;
        }
    }

    return true;
}

uLang::CUTF8String VerseFunctionNotFoundMessage(const uLang::CUTF8String& Name)
{
    uLang::CUTF8StringBuilder ResultStringBuilder;
    static const char* Divider = "-------";
    ResultStringBuilder.AppendFormat(
        "%s: No verse function to launch has been found: %s :%s", Divider, Name.AsCString(), Divider);
    return ResultStringBuilder.ToStringView();
}

uLang::CUTF8String VerseFunctionTriggerMessage(const CmdRunner::FunctionToCall& Function)
{
    uLang::CUTF8StringBuilder ResultStringBuilder;
    ResultStringBuilder.AppendFormat("Running: %s", CreateBeautifiedString(Function).AsCString());
    if (Function.Doc.IsFilled())
    {
        ResultStringBuilder.Append(Function.Doc);
    }

    return ResultStringBuilder.ToStringView();
}
}  // namespace

FTickQueue ExecuteFunctionCommand::CallsToTick = {};

RunResult ExecuteFunctionCommand::Invoke(uLang::TSRef<CommandContext>& RunContext)
{
    using ReturnCode = ExecuteFunctionReturnCode;

    if (uLang::TSPtr<Context> ThisContext = RunContext.As<Context>())
    {
#if WITH_VERSE_BPVM
        // This is the handler that prints the output from VerseCLR to console
        // If --log=none was specified, this is the ONLY logging that gets printed besides warnings/errors
        CmdRunner::VersePrintHandler PrintHandler(
            [](verse::string const& Message) { VerseCLRLog::AlwaysLog((const char*)*Message);},
            [](TNonNullPtr<verse::message> Message, const UObject* WorldContext)
            {
                FLocalizationContext LocContext(WorldContext);
                IVerseModule& VerseModule = IVerseModule::Get();
                ILocalizableMessageModule& LocalizableMessageModule = ILocalizableMessageModule::Get();
                FLocalizableMessage LocMessage = VerseModule.GetLocalizationProcessor().ToLocalizableMessage(Message, WorldContext);
                FText LocalizedFText = LocalizableMessageModule.GetLocalizableMessageProcessor().Localize(LocMessage, LocContext);
                FString LocalizedFString = LocalizedFText.ToString();
                verse::string LocalizedVerseString = FStringToVerseString(LocalizedFString);
                VerseCLRLog::AlwaysLog((const char*)*LocalizedVerseString);
            }
        );
#endif

        const auto& AllVerseFunctions = ThisContext->_ProjectContext->GetVstFilterHandler().GetVerseFunctions();
        if (!AllVerseFunctions.IsFilled())
        {
            _PrintFunction(
                {ReturnCode::ErrorVerseFunctionListEmpty, "No verse functions have been found in vproject."});
            return RunResult::InvalidProject;
        }

        int ErrorsNum = 0;
        int FunctionDNENum = 0;
        for (const TInputTarget& UserTarget : ThisContext->_UserTargets)
        {
            if (!UserTarget.IsValid())
            {
                _PrintFunction({ReturnCode::ErrorInvalidTarget,
                                uLang::CUTF8String{"Function call is invalid %s\n",
                                                   UserTarget.GetFunctionCallString().AsCString()}});
                ErrorsNum += 1;
                continue;
            }

            bool IsAnyFunctionExecuted = false;
            for (const FunctionToCall& VerseFunction : AllVerseFunctions)
            {
                if (UserTarget.MatchesVerseFunction(VerseFunction.Name))
                {
                    IsAnyFunctionExecuted = true;
                    _PrintFunction({ReturnCode::NotifyTriggeringFunction, VerseFunctionTriggerMessage(VerseFunction)});
                    ExecuteFunctionResult Result = InvokeFunction(VerseFunction, UserTarget.GetArguments());
                    _PrintFunction(Result);
                    ErrorsNum += Result.IsError() ? 1 : 0;
                }
            }
            if (!IsAnyFunctionExecuted)
            {
                _PrintFunction(
                    {ReturnCode::ErrorVerseFunctionNotFound, VerseFunctionNotFoundMessage(UserTarget.GetName())});
                FunctionDNENum++;
            }
        }

        if (ErrorsNum)
        {
            return CmdRunner::RunResult::ErrorInExecute;
        }
        else if (FunctionDNENum)
        {
            return CmdRunner::RunResult::FunctionDoesNotExist;
        }
        return CmdRunner::RunResult::Ok;
    }
    return CmdRunner::RunResult::InvalidArguments;
}

#if !WITH_VERSE_BPVM
static Verse::VValue ArgumentToValue(uLang::CUTF8StringBuilder& ResultStringBuilder, const CmdRunner::VerseArgument& Argument)
{
    if (Argument._VerseType == "int")
    {
        return Verse::VInt(FPlatformString::Atoi(*Argument._StringValue));
    }
    else if (Argument._VerseType == "float")
    {
        return Verse::VFloat(FPlatformString::Atod(*Argument._StringValue));
    }
    else
    {
        ResultStringBuilder.AppendFormat("Argumenttype %s is not implemented", Argument._VerseType.AsCString());
        return Verse::VValue();
    }
}
#endif

// The run time and the process's peak resident set, in fixed formats that RunVBench.py parses.
AUTORTFM_DISABLE static void LogRunStats(double Seconds)
{
    VerseCLRLog::AlwaysLog("Ran function in %f seconds", Seconds);
    VerseCLRLog::AlwaysLog("Peak resident set size: %.3f MiB", double(FPlatformMemory::GetStats().PeakUsedPhysical) / (1024.0 * 1024.0));
}

AUTORTFM_DISABLE static void BeginGCIfNeededOrContinueAnIncrementalTick()
{
    const int32 ObjectArrayFreeSlots = GUObjectArray.GetObjectArrayEstimatedAvailable();

    if (IsIncrementalReachabilityAnalysisPending())
    {
        PerformIncrementalReachabilityAnalysis(GetReachabilityAnalysisTimeLimit());
    }
    else if (IsIncrementalPurgePending())
    {
        IncrementalPurgeGarbage(true);
    }
#if WITH_VERSE_BPVM
    else if (ObjectArrayFreeSlots < 10000)
#else
    else if (ObjectArrayFreeSlots < 10000 || UE::GC::ShouldFrankenGCRun())
#endif
    {
        CollectGarbage(GARBAGE_COLLECTION_KEEPFLAGS, /*bPerformFullPurge*/false);
    }
}

ExecuteFunctionResult ExecuteFunctionCommand::InvokeFunction(const CmdRunner::FunctionToCall& VerseFunction,
                                                             const uLang::TArray<CmdRunner::VerseArgument>& Arguments)
{
    if (!AreArgumentsCorrect(Arguments, VerseFunction))
    {
        uLang::CUTF8StringBuilder ResultStringBuilder;
        uLang::CUTF8String DecoratedString = BuildDecoratedFunctionName(VerseFunction, Arguments);
        ResultStringBuilder.AppendFormat("target %s is not compatible with function %s%s",
                                         DecoratedString.AsCString(),
                                         VerseFunction.Name.AsCString(),
                                         CreateBeautifiedString(VerseFunction).AsCString());

        return {ExecuteFunctionReturnCode::WarnWrongArguments, ResultStringBuilder.ToStringView()};
    }

    // We don't have an actual UWorld to use as the outer for our FContentScope, so we
    // synthesize an empty placeholder object.
    static UPlaceholderObjectForContentScope* PlaceholderObject = UPlaceholderObjectForContentScope::MakeRooted();
    TSharedRef<verse::FContentScope> ContentScope = verse::MakeContentScope(PlaceholderObject);

    ExecuteFunctionResult Result = InvokeFunctionWithContentScope(ContentScope, VerseFunction, Arguments);

    verse::FContentScopeGuard::ScheduleTerminateContentScope(ContentScope);
    return Result;
}

#if WITH_VERSE_BPVM

// Runs the calls that suspended code queued until none are left. Returns false if a runtime error ended the content scope.
AUTORTFM_DISABLE static bool RunQueuedCalls(FTickQueue& CallsToTick, const TSharedRef<verse::FContentScope>& ContentScope)
{
    TVerseCall<void> Call;
    while (CallsToTick.Dequeue(Call))
    {
        BeginGCIfNeededOrContinueAnIncrementalTick();
        Call.Return(verse::FExecutionContext::GetActiveContext());
        if (ContentScope->WasTerminated())
        {
            CallsToTick.Empty();
            return false;
        }
    }
    return true;
}

ExecuteFunctionResult ExecuteFunctionCommand::InvokeFunctionWithContentScope(TSharedRef<verse::FContentScope> ContentScope,
                                                                             const CmdRunner::FunctionToCall& VerseFunction,
                                                                             const uLang::TArray<CmdRunner::VerseArgument>& Arguments)
{
    using ReturnCode = ExecuteFunctionReturnCode;
    uLang::CUTF8StringBuilder ResultStringBuilder;
    uLang::CUTF8String DecoratedString = BuildDecoratedFunctionName(VerseFunction, Arguments);

    // The BPVM path can't pass arguments yet (see the TODO in TriggerRetFunction).
    if (Arguments.Num() != 0)
    {
        ResultStringBuilder.AppendFormat("Skip a function: passing arguments is not supported on the BPVM yet: %s",
                                         DecoratedString.AsCString());
        return {ReturnCode::ErrorInvalidTarget, ResultStringBuilder.ToStringView()};
    }

    const UClass* PackageClass = FindObject<UClass>(nullptr, *GetFunctionAssetPath(VerseFunction));
    if (PackageClass == nullptr)
    {
        ResultStringBuilder.AppendFormat("Skip a function: could not find an asset path for the function: %s",
                                         VerseFunction.Name.AsCString());
        return {ReturnCode::ErrorUClassNotFound, ResultStringBuilder.ToStringView()};
    }

    FName UEName = Verse::Names::VerseFuncToUEFName(FULangConversionUtils::ULangStrToFString(DecoratedString));
    UFunction* UFunctionToCall = PackageClass->GetDefaultObject(false)->FindFunction(UEName);
    if (UFunctionToCall == nullptr)
	{
		UEName = Verse::Names::VerseFuncToUEFName(FULangConversionUtils::ULangStrToFString(VerseFunction.Name));
		UFunctionToCall = PackageClass->GetDefaultObject(false)->FindFunction(UEName);
	}
    if (UFunctionToCall == nullptr)
    {
        ResultStringBuilder.AppendFormat("Skip a function: could not find a function in package: %s",
                                         DecoratedString.AsCString());
        return {ReturnCode::ErrorFunctionNotFound, ResultStringBuilder.ToStringView()};
    }

    TriggerResult Result;
    const bool bSuspends = VerseFunction.Effects.ContainsByPredicate(
        [](const uLang::CUTF8String& Effect) { return Effect == "suspends"; });
    if (bSuspends)
    {
        FAutoScopedDurationTimer Timer;

        // Calling a <suspends> function's UFunction directly only creates its task, so start it the way spawn does.
        FVerseTask Task;
        {
            verse::FContentScopeGuard ContentScopeGuard(ContentScope);
            TVerseFunction<FVerseResult(TVerseCall<void>)> Coroutine(PackageClass->GetDefaultObject(false), UFunctionToCall->GetFName());

            const AutoRTFM::ETransactionResult TransactionResult =
                AutoRTFM::Transact([&] { Task = Coroutine(verse::FExecutionContext::GetActiveContext()); });

            if (AutoRTFM::ETransactionResult::Committed != TransactionResult)
            {
                ResultStringBuilder.AppendFormat("Runtime error occurred in %s", VerseFunction.Name.AsCString());
                return {ReturnCode::ErrorInRuntime, ResultStringBuilder.ToStringView()};
            }
        }

        // Keep the task alive through garbage collection while the queued calls run.
        TStrongObjectPtr<verse::task> TaskRoot(Task._Task.Get());

        if (!RunQueuedCalls(CallsToTick, ContentScope))
        {
            ResultStringBuilder.AppendFormat("Runtime error occurred in %s", VerseFunction.Name.AsCString());
            return {ReturnCode::ErrorInRuntime, ResultStringBuilder.ToStringView()};
        }
        LogRunStats(Timer.GetTime());

        if (!Task || !Task.Completed().IsSet())
        {
            ResultStringBuilder.AppendFormat("%s did not complete", VerseFunction.Name.AsCString());
            return {ReturnCode::ErrorInRuntime, ResultStringBuilder.ToStringView()};
        }

        Result.StringResult = VerseFunction.ReturnType == "void"
                            ? VerseDataTypeTraits<void>::ToString()
                            : uLang::CUTF8String{"Return argument type is not supported yet: %s", VerseFunction.ReturnType.AsCString()};
        Result.IsRuntimeError = false;
    }
    else if (CmdRunner::TriggerFunctionPtr TriggerFunction = CmdRunner::FindTriggerFunction(VerseFunction.ReturnType))
    {
        FAutoScopedDurationTimer Timer;

        {
            // We only apply the content scope during the initial function trigger.
            // Enqueued calls should remember and automatically re-apply the content scope.
            verse::FContentScopeGuard ContentScopeGuard(ContentScope);

            const AutoRTFM::ETransactionResult TransactionResult =
                AutoRTFM::Transact([&] { Result = TriggerFunction(PackageClass, UFunctionToCall, Arguments); });

            if (AutoRTFM::ETransactionResult::Committed != TransactionResult)
            {
                Result.IsRuntimeError = true;
            }
        }

        if (!RunQueuedCalls(CallsToTick, ContentScope))
        {
            ResultStringBuilder.AppendFormat("Runtime error occurred in %s", VerseFunction.Name.AsCString());
            return {ReturnCode::ErrorInRuntime, ResultStringBuilder.ToStringView()};
        }
        LogRunStats(Timer.GetTime());
    }
    else
    {
        CmdRunner::CreateAndTriggerVerseFunction<FVerseIgnoredResult>(PackageClass, UFunctionToCall, Arguments);
        Result.StringResult = uLang::CUTF8String{"Return argument type is not supported yet: %s",
                                                 VerseFunction.ReturnType.AsCString()};
        Result.IsRuntimeError = false;
    }

    ULANG_ASSERTF(Verse::Stm::IsStmEmpty(),
                  "Software Transactional Memory is out of sync after: %s",
                  VerseFunction.Name.AsCString());

    ResultStringBuilder.Append(Result.StringResult);
    ReturnCode OutCode = Result.IsRuntimeError ? ReturnCode::ErrorInRuntime : ReturnCode::Ok;
    return {OutCode, ResultStringBuilder.ToStringView()};
}

#else // !WITH_VERSE_BPVM

ExecuteFunctionResult ExecuteFunctionCommand::InvokeFunctionWithContentScope(TSharedRef<verse::FContentScope> ContentScope, 
                                                                             const CmdRunner::FunctionToCall& VerseFunction,
                                                                             const uLang::TArray<CmdRunner::VerseArgument>& Arguments)
{
    using ReturnCode = ExecuteFunctionReturnCode;
    uLang::CUTF8StringBuilder ResultStringBuilder;
    uLang::CUTF8String DecoratedString = BuildDecoratedFunctionName(VerseFunction, Arguments);

    Verse::FRunningContext Context = verse::FExecutionContext::GetActiveContext().GetContext();

    const uLang::CUTF8String Path = VerseFunction.ModuleName.IsEmpty()
                                  ? VerseFunction.VersePath
                                  : uLang::CUTF8String("%s/%s",
                                                       VerseFunction.VersePath.AsCString(),
                                                       VerseFunction.ModuleName.AsCString());

    Verse::VPackage* Package = Verse::GlobalProgram->LookupPackage(
        FULangConversionUtils::ULangStrToFUtf8StringView(VerseFunction.PackageName));
    if (Package == nullptr)
    {
        ResultStringBuilder.AppendFormat("Skip a function: could not find an asset path for the function: (%s:)%s. The package %s does not exist.\n",
                                         Path.AsCString(),
                                         VerseFunction.Name.AsCString(),
                                         VerseFunction.PackageName.AsCString());
        ResultStringBuilder.Append("Available packages are:");
        for (uint32 Index = 0; Index < Verse::GlobalProgram->NumPackages(); ++Index)
        {
            ResultStringBuilder.AppendFormat(" %s", *Verse::GlobalProgram->GetPackageName(Index).AsString());
        }
        return {ReturnCode::ErrorUClassNotFound, ResultStringBuilder.ToStringView()};
    }

    // Function names are decorated twice: Once with the scope path they are defined in,
    // and once with the scope path of their base definition (usually these two are the same).
    // <suspends> functions only seem to be decorated once, so let's look for that as well
    FUtf8StringView DecoratedView = FULangConversionUtils::ULangStrToFUtf8StringView(DecoratedString);
    Verse::VFunction* Function = Package->LookupDefinition<Verse::VFunction>(
        Verse::Names::GetDecoratedName(FULangConversionUtils::ULangStrToFUtf8StringView(Path), DecoratedView));
    if (Function == nullptr)
    {
        Function = Package->LookupDefinition<Verse::VFunction>(DecoratedView);
    }
    if (Function == nullptr)
    {
        ResultStringBuilder.AppendFormat(
            "Skip a function: could not find function %s in %s\n", DecoratedString.AsCString(), Path.AsCString());
        ResultStringBuilder.Append("Available definitions are:");
        for (uint32 Index = 0; Index < Package->NumDefinitions(); ++Index)
        {
            ResultStringBuilder.AppendFormat(" %s", *Package->GetDefinitionName(Index).AsString());
        }
        return {ReturnCode::ErrorFunctionNotFound, ResultStringBuilder.ToStringView()};
    }

    {
        Verse::VFunction::Args Args;
        Args.Reserve(Arguments.Num());
        for (int32 Index = 0; Index < Arguments.Num(); ++Index)
        {
            Args.Add(ArgumentToValue(ResultStringBuilder, Arguments[Index]));
        }

        FAutoScopedDurationTimer Timer;

        Verse::FOpResult SpawnResult{Verse::FOpResult::Error};
        {
            // We only apply the content scope during the initial function trigger.
            // Enqueued calls should remember and automatically re-apply the content scope.
            verse::FContentScopeGuard ContentScopeGuard(ContentScope);
            Context.EnterVM([&] { SpawnResult = Function->Spawn(Context, MoveTemp(Args), {}, {}); });
        }
        if (SpawnResult.IsError())
        {
            ResultStringBuilder.AppendFormat("Runtime error occurred in %s", VerseFunction.Name.AsCString());
            return {ReturnCode::ErrorInRuntime, ResultStringBuilder.ToStringView()};
        }
        Verse::VTask* Task = SpawnResult.Value.DynamicCast<Verse::VTask>();
        Task->AddRef(Verse::FAccessContextPromise{});
        ON_SCOPE_EXIT
        {
            Task->ReleaseRef();
        };

        TVerseCall<void> Call;
        while (CallsToTick.Dequeue(Call))
        {
            BeginGCIfNeededOrContinueAnIncrementalTick();
            if (Call.Return(verse::FExecutionContext::GetActiveContext()).IsError())
            {
                CallsToTick.Empty();
                ResultStringBuilder.AppendFormat("Runtime error occurred in %s", VerseFunction.Name.AsCString());
                return {ReturnCode::ErrorInRuntime, ResultStringBuilder.ToStringView()};
            }
        }

        LogRunStats(Timer.GetTime());
        if (auto* SamplingProfiler = Verse::GetSamplingProfiler())
        {
            SamplingProfiler->Stop();
        }

        check(Task->Completed());
        Verse::VValue Value = Task->Result.Get();
        ResultStringBuilder.AppendFormat("%s returned %s",
                                         VerseFunction.Name.AsCString(),
                                         *Value.ToString(Context, Verse::EValueStringFormat::VerseSyntax));
        return {ReturnCode::Ok, ResultStringBuilder.ToStringView()};
    }
}

#endif // WITH_VERSE_BPVM

} // namespace CmdRunner
