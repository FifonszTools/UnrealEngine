// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
#pragma once

#include "Containers/Array.h"
#include "Containers/UnrealString.h"
#include "CoreTypes.h"
#include "Misc/AutomationTest.h"
#include "Misc/SourceLocation.h"
#include "NetPhysTestChecks.h"
#include "NetPhysTestFixture.h"
#include "NetPhysTestPending.h"
#include "Templates/Function.h"
#include "UObject/NameTypes.h"

#include <initializer_list>

#if WITH_EDITOR
#if WITH_AUTOMATION_WORKER

/**
 * The spec base of the networked physics cases: one case table defined once per registered driver and registered under
 * two automation roots, checks with ids, and controls that pass when exactly the named checks fail.
 */
namespace UE::NetPhysics::Tests
{

/** Which variant of a case is being defined; a case body captures it by value. */
struct FNetPhysCaseContext
{
	FName Driver;
	/** NAME_None for a case that names no host. */
	FName Host;
};

class FNetPhysSpecBase : public FAutomationSpecBase, public INetPhysChecks
{
public:
	NETPHYSICSTESTKIT_API FNetPhysSpecBase(const FString& InName, ENetPhysRoot InRoot, const TCHAR* InPath);

	NETPHYSICSTESTKIT_API virtual void GetTests(TArray<FString>& OutBeautifiedNames, TArray<FString>& OutTestCommands) const override;
	NETPHYSICSTESTKIT_API virtual bool RunTest(const FString& InParameters) override;

	/** A warning logged during a case fails it unless the case declared it with AddExpectedMessagePlain. */
	virtual bool ElevateLogWarningsToErrors() override
	{
		return true;
	}

	/** An automation error in a case; in a control, a failure to hold against the list the control expects. */
	NETPHYSICSTESTKIT_API virtual bool Check(const TCHAR* Id, bool bCondition, const FString& Message) override;

	/** While one is alive a failed check is logged and answered but is no error of the case: for a case that runs a scene another case judges. */
	class FScopedUnjudgedChecks
	{
	public:
		explicit FScopedUnjudgedChecks(FNetPhysSpecBase& InSpec)
			: Spec(InSpec)
		{
			++Spec.NumUnjudgedScopes;
		}

		~FScopedUnjudgedChecks()
		{
			--Spec.NumUnjudgedScopes;
		}

		FScopedUnjudgedChecks(const FScopedUnjudgedChecks&) = delete;
		FScopedUnjudgedChecks& operator=(const FScopedUnjudgedChecks&) = delete;

	private:
		FNetPhysSpecBase& Spec;
	};

	FNetPhysFixture Fixture;

protected:
	NETPHYSICSTESTKIT_API virtual FString GetBeautifiedTestName() const override;

	/** One Describe per registered driver, each defining InnerTests for that driver and tearing the fixture down after every test. */
	NETPHYSICSTESTKIT_API void ForEachDriver(TFunction<void(const FNetPhysCaseContext&)> InnerTests);

	/** One Describe per registered host and, inside it, one per registered driver: the cases of a spec with bodies. */
	NETPHYSICSTESTKIT_API void ForEachHostAndDriver(TFunction<void(const FNetPhysCaseContext&)> InnerTests);

	/** As ForEachDriver for the named drivers that are registered, the ones registered on request included. */
	NETPHYSICSTESTKIT_API void ForEachDriverOf(TConstArrayView<FName> DriverNames, TFunction<void(const FNetPhysCaseContext&)> InnerTests);

	/** As ForEachHostAndDriver for the named drivers that are registered, the ones registered on request included. */
	NETPHYSICSTESTKIT_API void ForEachHostAndDriverOf(TConstArrayView<FName> DriverNames, TFunction<void(const FNetPhysCaseContext&)> InnerTests);

	/** Defines a test without a case id. It is never pending, so only the instance of the gating root defines it. */
	NETPHYSICSTESTKIT_API void It(const FString& InDescription, TFunction<void()> Body, UE::FSourceLocation Location = UE::FSourceLocation::Current());

	/** Defines a case whose name starts with its id ("RSM-02 One forced divergence"), in the root the pending selection gives this variant. */
	NETPHYSICSTESTKIT_API void Case(const FString& Name, TFunction<void()> Body, ENetPhysHostCapability Needs = ENetPhysHostCapability::None, UE::FSourceLocation Location = UE::FSourceLocation::Current());

	/** Defines the sibling test "<CaseId> Control": Body runs the case with a mechanism off and passes when exactly ExpectedFailures failed. */
	NETPHYSICSTESTKIT_API void Control(const FString& CaseId, std::initializer_list<const TCHAR*> ExpectedFailures, TFunction<void()> Body, ENetPhysHostCapability Needs = ENetPhysHostCapability::None, UE::FSourceLocation Location = UE::FSourceLocation::Current());

	/** Fixture options for one variant: its driver and host, and the running test's name on the worlds. */
	NETPHYSICSTESTKIT_API FNetPhysFixtureOptions MakeFixtureOptions(const FNetPhysCaseContext& Context) const;

	/** Logs a judged or reported number as a key=value row under the running case's path. */
	NETPHYSICSTESTKIT_API void LogValue(const TCHAR* Key, double Value);

	/** What the running case feeds its recorder rows into; logged as one RecorderHash line when the case ends. */
	FNetPhysRecorderHash RecorderHash;

private:
	struct FFailedCheck
	{
		FString Id;
		FString Message;
	};

	void RedefineIfRegistriesChanged();
	void DefineRouted(const FString& CaseId, const FString& Name, ENetPhysHostCapability Needs, TFunction<void()> RunBody, UE::FSourceLocation Location);
	void BeginCase(bool bIsControl);
	void EndCase(bool bWasControl);
	void EndControl(const TArray<FString>& ExpectedFailures);

	ENetPhysRoot Root = ENetPhysRoot::Main;
	FString Path;
	/** The driver and host registry generations the cases were defined for. */
	uint32 DefinedGeneration = 0;
	bool bHasDefinedGeneration = false;

	/** Set while ForEachDriver defines the tests of one driver. */
	FNetPhysCaseContext DefiningContext;
	ENetPhysHostCapability DefiningHostCapabilities = ENetPhysHostCapability::None;

	FString RunningCasePath;
	double RunningCaseStartSeconds = 0.0;
	bool bRunningControl = false;
	int32 NumUnjudgedScopes = 0;
	TArray<FString> EvaluatedCheckIds;
	TArray<FFailedCheck> FailedChecks;
};

} // namespace UE::NetPhysics::Tests

/** Declares a spec on FNetPhysSpecBase under the path Path below both roots ("Flow.Resim" gives NetPhysics.Flow.Resim and NetPhysicsPending.Flow.Resim). Close with END_DEFINE_NETPHYSICS_SPEC. */
#define BEGIN_DEFINE_NETPHYSICS_SPEC(TClass, Path, TFlags) \
	class TClass : public UE::NetPhysics::Tests::FNetPhysSpecBase \
	{ \
	public: \
		TClass(const FString& InName, UE::NetPhysics::Tests::ENetPhysRoot InRoot) \
			: FNetPhysSpecBase(InName, InRoot, TEXT(Path)) \
		{ \
			static_assert(!!((TFlags) & EAutomationTestFlags_ApplicationContextMask), "AutomationTest has no application flag. It shouldn't run. See AutomationTest.h."); \
		} \
		virtual EAutomationTestFlags GetTestFlags() const override { return (TFlags); } \
		using FNetPhysSpecBase::GetTestSourceFileName; \
		virtual FString GetTestSourceFileName() const override { return TEXT(__FILE__); } \
		using FNetPhysSpecBase::GetTestSourceFileLine; \
		virtual int32 GetTestSourceFileLine() const override { return __LINE__; } \
	protected: \
		virtual void Define() override;

/** Registers the spec twice from the one Define body: a variant is defined by the instance whose root the pending selection gives it. */
#define END_DEFINE_NETPHYSICS_SPEC(TClass) \
	}; \
	namespace \
	{ \
		TClass TClass##AutomationSpecInstance(TEXT(#TClass), UE::NetPhysics::Tests::ENetPhysRoot::Main); \
		TClass TClass##PendingAutomationSpecInstance(TEXT(#TClass "Pending"), UE::NetPhysics::Tests::ENetPhysRoot::Pending); \
	}

#endif // WITH_AUTOMATION_WORKER
#endif // WITH_EDITOR
