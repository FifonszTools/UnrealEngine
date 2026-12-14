// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

using System;
using System.Collections.Concurrent;
using System.Collections.Generic;
using System.Linq;
using System.Threading;
using EpicGames.Core;
using Microsoft.VisualStudio.TestTools.UnitTesting;
using UnrealBuildTool.Tests.TestUtilities;

namespace UnrealBuildTool.Tests;

/// <summary>
/// Tests for the bound, the order, the merge and the failure scope of the project target pipeline
/// </summary>
[TestClass]
public class ProjectTargetPipelineTests
{
	private static readonly TimeSpan s_timeout = TimeSpan.FromSeconds(30);

	private int _globalStepCount;
	private readonly ConcurrentQueue<NullActionGraphBuilder> _globalStepBuilders = new();

	/// <summary>
	/// Checks that eight keys with -MaxConcurrentTargets=1 have one Create in flight at most
	/// </summary>
	[TestMethod]
	public void RunPeaksAtOneCreateInFlightForEightKeysWithMaxConcurrentTargets1()
	{
		(int bound, int peak) = RunKeysWithCreatesWaitingForBound(["-MaxConcurrentTargets=1"], 8);

		Assert.AreEqual(1, bound);
		Assert.AreEqual(bound, peak);
	}

	/// <summary>
	/// Checks that eight keys with -MaxConcurrentTargets=2 reach two Creates in flight and no more
	/// </summary>
	[TestMethod]
	public void RunPeaksAtTwoCreatesInFlightForEightKeysWithMaxConcurrentTargets2()
	{
		(int bound, int peak) = RunKeysWithCreatesWaitingForBound(["-MaxConcurrentTargets=2"], 8);

		Assert.AreEqual(2, bound);
		Assert.AreEqual(bound, peak);
	}

	/// <summary>
	/// Checks that DefaultMaxConcurrentTargets + 1 keys without the option reach DefaultMaxConcurrentTargets Creates in flight and no more (4 to 16, from the processor count)
	/// </summary>
	[TestMethod]
	public void RunPeaksAtDefaultCreatesInFlightWithoutOption()
	{
		(int bound, int peak) = RunKeysWithCreatesWaitingForBound([], ProjectTargetPipeline.DefaultMaxConcurrentTargets + 1);

		Assert.AreEqual(ProjectTargetPipeline.DefaultMaxConcurrentTargets, bound);
		Assert.AreEqual(bound, peak);
	}

	/// <summary>
	/// Checks that the bound is DefaultMaxConcurrentTargets (4 to 16, from the processor count) without the option
	/// </summary>
	[TestMethod]
	public void MaxConcurrentTargetsIsDefaultWithoutOption()
	{
		Assert.AreEqual(ProjectTargetPipeline.DefaultMaxConcurrentTargets, new ProjectTargetPipeline(new CommandLineArguments([])).MaxConcurrentTargets);
	}

	/// <summary>
	/// Checks that -MaxConcurrentTargets=2 sets the bound to 2
	/// </summary>
	[TestMethod]
	public void MaxConcurrentTargetsIs2WithOption2()
	{
		Assert.AreEqual(2, new ProjectTargetPipeline(new CommandLineArguments(["-MaxConcurrentTargets=2"])).MaxConcurrentTargets);
	}

	/// <summary>
	/// Checks that -MaxConcurrentTargets=0 throws a BuildException that names the option
	/// </summary>
	[TestMethod]
	public void MaxConcurrentTargets0ThrowsBuildException()
	{
		BuildException exception = Assert.ThrowsExactly<BuildException>(() => new ProjectTargetPipeline(new CommandLineArguments(["-MaxConcurrentTargets=0"])));

		StringAssert.Contains(exception.Message, "-MaxConcurrentTargets", StringComparison.Ordinal);
	}

	/// <summary>
	/// Checks that a caller default of MaxDefaultMaxConcurrentTargets + 1 (17) is the bound without the option
	/// </summary>
	[TestMethod]
	public void MaxConcurrentTargetsIsCallerDefaultWithoutOption()
	{
		int callerDefault = ProjectTargetPipeline.MaxDefaultMaxConcurrentTargets + 1;

		Assert.AreEqual(callerDefault, new ProjectTargetPipeline(new CommandLineArguments([]), callerDefault).MaxConcurrentTargets);
	}

	/// <summary>
	/// Checks that -MaxConcurrentTargets=2 overrides a caller default of 5
	/// </summary>
	[TestMethod]
	public void MaxConcurrentTargetsIs2WithCallerDefault5AndOption2()
	{
		Assert.AreEqual(2, new ProjectTargetPipeline(new CommandLineArguments(["-MaxConcurrentTargets=2"]), 5).MaxConcurrentTargets);
	}

	/// <summary>
	/// Checks that DefaultMaxConcurrentTargets is GetDefaultMaxConcurrentTargets of the processor count of this machine
	/// </summary>
	[TestMethod]
	public void DefaultMaxConcurrentTargetsFollowsTheProcessorCount()
	{
		Assert.AreEqual(ProjectTargetPipeline.GetDefaultMaxConcurrentTargets(Environment.ProcessorCount), ProjectTargetPipeline.DefaultMaxConcurrentTargets);
	}

	/// <summary>
	/// Checks that 1 to MinDefaultMaxConcurrentTargets * ProcessorsPerDefaultTarget - 1 (15) processors give MinDefaultMaxConcurrentTargets (4)
	/// </summary>
	[TestMethod]
	public void GetDefaultMaxConcurrentTargetsIsMinimumForFewProcessors()
	{
		for (int processorCount = 1; processorCount < ProjectTargetPipeline.MinDefaultMaxConcurrentTargets * ProjectTargetPipeline.ProcessorsPerDefaultTarget; processorCount++)
		{
			Assert.AreEqual(ProjectTargetPipeline.MinDefaultMaxConcurrentTargets, ProjectTargetPipeline.GetDefaultMaxConcurrentTargets(processorCount), $"{processorCount} processors");
		}
	}

	/// <summary>
	/// Checks that MinDefaultMaxConcurrentTargets * ProcessorsPerDefaultTarget (16) to (MaxDefaultMaxConcurrentTargets + 1) * ProcessorsPerDefaultTarget - 1 (67) processors give the processor count divided by ProcessorsPerDefaultTarget (4)
	/// </summary>
	[TestMethod]
	public void GetDefaultMaxConcurrentTargetsIsQuotientInsideTheRange()
	{
		for (int processorCount = ProjectTargetPipeline.MinDefaultMaxConcurrentTargets * ProjectTargetPipeline.ProcessorsPerDefaultTarget; processorCount < (ProjectTargetPipeline.MaxDefaultMaxConcurrentTargets + 1) * ProjectTargetPipeline.ProcessorsPerDefaultTarget; processorCount++)
		{
			Assert.AreEqual(processorCount / ProjectTargetPipeline.ProcessorsPerDefaultTarget, ProjectTargetPipeline.GetDefaultMaxConcurrentTargets(processorCount), $"{processorCount} processors");
		}
	}

	/// <summary>
	/// Checks that (MaxDefaultMaxConcurrentTargets + 1) * ProcessorsPerDefaultTarget (68) to (MaxDefaultMaxConcurrentTargets + 2) * ProcessorsPerDefaultTarget - 1 (71) processors and Int32.MaxValue processors give MaxDefaultMaxConcurrentTargets (16)
	/// </summary>
	[TestMethod]
	public void GetDefaultMaxConcurrentTargetsIsMaximumForManyProcessors()
	{
		int[] processorCounts = [.. Enumerable.Range((ProjectTargetPipeline.MaxDefaultMaxConcurrentTargets + 1) * ProjectTargetPipeline.ProcessorsPerDefaultTarget, ProjectTargetPipeline.ProcessorsPerDefaultTarget), Int32.MaxValue];
		foreach (int processorCount in processorCounts)
		{
			Assert.AreEqual(ProjectTargetPipeline.MaxDefaultMaxConcurrentTargets, ProjectTargetPipeline.GetDefaultMaxConcurrentTargets(processorCount), $"{processorCount} processors");
		}
	}

	/// <summary>
	/// Checks that the results of four keys are in request order when the first key finishes after the consumers of the other three return
	/// </summary>
	[TestMethod]
	public void RunReturnsFourSlotsInRequestOrderWhenFirstKeyFinishesLast()
	{
		using SafeTestDirectory testRootDirectory = TestDirs.Create();
		UEBuildTarget target = CreateEmptyStubTarget(testRootDirectory);
		using CountdownEvent otherConsumersReturned = new(3);
		ProjectTargetPipeline pipeline = CreatePipeline(["-MaxConcurrentTargets=4"], key => key.TargetName != "Target0" || otherConsumersReturned.Wait(s_timeout) ? target : throw new TimeoutException("The consumers of the other keys did not return"));
		List<ProjectTargetRequest<string>> requests = [.. Enumerable.Range(0, 4).Select(index => new ProjectTargetRequest<string>(TestStubTargets.CreateKey($"Target{index}", [], []), null, (model, modules) =>
		{
			string value = model.Key.TargetName;
			if (index > 0)
			{
				otherConsumersReturned.Signal();
			}
			return value;
		}))];

		IReadOnlyList<ProjectTargetResult<string>> results = Run(pipeline, requests);

		Assert.AreEqual(requests.Count, results.Count);
		for (int index = 0; index < requests.Count; index++)
		{
			Assert.IsTrue(results[index].Succeeded, $"Slot {index}: {results[index].CreateException ?? results[index].ConsumerException}");
			Assert.AreSame(requests[index], results[index].Request);
			Assert.AreEqual($"Target{index}", results[index].Value);
		}
	}

	/// <summary>
	/// Checks that two requests with equal keys in new lists and architectures share one target and are served in request order
	/// </summary>
	[TestMethod]
	public void RunCreatesOneTargetForTwoRequestsWithEqualKeysAndServesThemInRequestOrder()
	{
		using SafeTestDirectory testRootDirectory = TestDirs.Create();
		UEBuildTarget target = CreateEmptyStubTarget(testRootDirectory);
		int createCount = 0;
		ProjectTargetPipeline pipeline = CreatePipeline([], key =>
		{
			Interlocked.Increment(ref createCount);
			return target;
		});
		List<int> consumerOrder = [];
		ProjectTargetRequest<int>[] requests =
		[
			new(TestStubTargets.CreateKey("Target", ["-Alpha", "-Beta"], [1]), null, (model, modules) =>
			{
				consumerOrder.Add(0);
				return 0;
			}),
			new(TestStubTargets.CreateKey("Target", ["-Alpha", "-Beta"], [1]), null, (model, modules) =>
			{
				consumerOrder.Add(1);
				return 1;
			}),
		];
		Assert.AreNotSame(requests[0].Key.Arguments, requests[1].Key.Arguments);
		Assert.AreNotSame(requests[0].Key.Architectures, requests[1].Key.Architectures);

		IReadOnlyList<ProjectTargetResult<int>> results = Run(pipeline, requests);

		Assert.AreEqual(1, createCount);
		List<int> expectedOrder = [0, 1];
		CollectionAssert.AreEqual(expectedOrder, consumerOrder);
		Assert.IsTrue(results.All(x => x.Succeeded));
	}

	/// <summary>
	/// Checks that keys that differ only in the order of their arguments create two targets
	/// </summary>
	[TestMethod]
	public void RunCreatesTwoTargetsForKeysThatDifferOnlyInArgumentOrder()
	{
		Assert.AreEqual(2, CountCreates(TestStubTargets.CreateKey("Target", ["-Alpha", "-Beta"], []), TestStubTargets.CreateKey("Target", ["-Beta", "-Alpha"], [])));
	}

	/// <summary>
	/// Checks that keys that differ only in their used argument indices create two targets
	/// </summary>
	[TestMethod]
	public void RunCreatesTwoTargetsForKeysThatDifferOnlyInUsedArgumentIndices()
	{
		Assert.AreEqual(2, CountCreates(TestStubTargets.CreateKey("Target", ["-Alpha", "-Beta"], []), TestStubTargets.CreateKey("Target", ["-Alpha", "-Beta"], [0])));
	}

	/// <summary>
	/// Checks that two requests of one key with filters for Alpha and Beta run the global step once and get only their own module
	/// </summary>
	[TestMethod]
	public void RunGivesAlphaToFirstAndBetaToSecondRequestOfOneKeyWithOneGlobalStep()
	{
		using SafeTestDirectory testRootDirectory = TestDirs.Create();
		UEBuildTarget target = TestStubTargets.CreateStubTarget(new DirectoryReference(testRootDirectory.TemporaryDirectory), [(UEBuildBinaryType.DynamicLinkLibrary, ["Alpha", "Beta"])], out _);
		UEBuildModuleCPP alpha = GetModule(target, "Alpha");
		UEBuildModuleCPP beta = GetModule(target, "Beta");
		ProjectTargetPipeline pipeline = CreatePipeline([], key => target);
		List<UEBuildTarget> factoryTargets = [];
		TargetKey key = TestStubTargets.CreateKey("Target", [], []);
		ProjectTargetRequest<List<UEBuildModuleCPP>>[] requests =
		[
			new(key, model =>
			{
				factoryTargets.Add(model.Target);
				return (binary, module) => module == alpha;
			}, (model, modules) => [.. modules.Select(x => x.Module)]),
			new(key, model =>
			{
				factoryTargets.Add(model.Target);
				return (binary, module) => module == beta;
			}, (model, modules) => [.. modules.Select(x => x.Module)]),
		];

		IReadOnlyList<ProjectTargetResult<List<UEBuildModuleCPP>>> results = Run(pipeline, requests);

		Assert.AreEqual(1, _globalStepCount);
		List<UEBuildTarget> expectedFactoryTargets = [target, target];
		CollectionAssert.AreEqual(expectedFactoryTargets, factoryTargets);
		List<UEBuildModuleCPP> expectedFirst = [alpha];
		CollectionAssert.AreEqual(expectedFirst, results[0].Value);
		List<UEBuildModuleCPP> expectedSecond = [beta];
		CollectionAssert.AreEqual(expectedSecond, results[1].Value);
	}

	/// <summary>
	/// Checks that a Create that throws for the second of four keys fails both of its requests without calling their consumers, and that the other three keys succeed
	/// </summary>
	[TestMethod]
	public void RunFailsBothRequestsOfSecondOfFourKeysWhenItsCreateThrows()
	{
		using SafeTestDirectory testRootDirectory = TestDirs.Create();
		UEBuildTarget target = CreateEmptyStubTarget(testRootDirectory);
		InvalidOperationException createException = new("Create failed");
		ProjectTargetPipeline pipeline = CreatePipeline([], key => key.TargetName == "Target1" ? throw createException : target);
		string[] targetNames = ["Target0", "Target1", "Target1", "Target2", "Target3"];
		int[] consumerCalls = new int[targetNames.Length];
		List<ProjectTargetRequest<string>> requests = [.. targetNames.Select((targetName, index) => new ProjectTargetRequest<string>(TestStubTargets.CreateKey(targetName, [], []), null, (model, modules) =>
		{
			Interlocked.Increment(ref consumerCalls[index]);
			return model.Key.TargetName;
		}))];

		IReadOnlyList<ProjectTargetResult<string>> results = Run(pipeline, requests);

		foreach (int index in (int[])[0, 3, 4])
		{
			Assert.IsTrue(results[index].Succeeded, $"Slot {index}");
			Assert.AreEqual(targetNames[index], results[index].Value);
			Assert.AreEqual(1, consumerCalls[index]);
		}
		foreach (int index in (int[])[1, 2])
		{
			Assert.AreSame(createException, results[index].CreateException);
			Assert.IsNull(results[index].ConsumerException);
			Assert.IsNull(results[index].Value);
			Assert.AreEqual(0, consumerCalls[index]);
		}
	}

	/// <summary>
	/// Checks that a consumer that throws for the first of two requests of a key fails only its own slot
	/// </summary>
	[TestMethod]
	public void RunFailsOnlyTheFirstOfTwoRequestsOfAKeyWhenItsConsumerThrows()
	{
		using SafeTestDirectory testRootDirectory = TestDirs.Create();
		UEBuildTarget target = CreateEmptyStubTarget(testRootDirectory);
		ProjectTargetPipeline pipeline = CreatePipeline([], key => target);
		InvalidOperationException consumerException = new("Consumer failed");
		TargetKey key = TestStubTargets.CreateKey("Target", [], []);
		ProjectTargetRequest<int>[] requests =
		[
			new(key, null, (model, modules) => throw consumerException),
			new(key, null, (model, modules) => 1),
		];

		IReadOnlyList<ProjectTargetResult<int>> results = Run(pipeline, requests);

		Assert.AreSame(consumerException, results[0].ConsumerException);
		Assert.IsNull(results[0].CreateException);
		Assert.IsTrue(results[1].Succeeded);
		Assert.AreEqual(1, results[1].Value);
	}

	/// <summary>
	/// Checks that a second request whose filter throws for Beta fails without its consumer, and that the first request still gets Alpha
	/// </summary>
	[TestMethod]
	public void RunFailsOnlyTheSecondRequestWhenItsFilterThrowsForBeta()
	{
		InvalidOperationException filterException = new("Filter failed");
		AssertFirstGetsAlphaAndSecondFails(beta => model => (binary, module) => module == beta ? throw filterException : false, filterException);
	}

	/// <summary>
	/// Checks that a second request whose filter factory throws fails without its consumer, and that the first request still gets Alpha
	/// </summary>
	[TestMethod]
	public void RunFailsOnlyTheSecondRequestWhenItsFilterFactoryThrows()
	{
		InvalidOperationException factoryException = new("Filter factory failed");
		AssertFirstGetsAlphaAndSecondFails(beta => model => throw factoryException, factoryException);
	}

	/// <summary>
	/// Checks that a module step whose progress callback throws fails the request with a filter and still serves the request of the same key without a filter
	/// </summary>
	[TestMethod]
	public void RunFailsOnlyTheFilteredRequestWhenTheModuleStepThrows()
	{
		using SafeTestDirectory testRootDirectory = TestDirs.Create();
		UEBuildTarget target = TestStubTargets.CreateStubTarget(new DirectoryReference(testRootDirectory.TemporaryDirectory), [(UEBuildBinaryType.DynamicLinkLibrary, ["Alpha"])], out _);
		ProjectTargetPipeline pipeline = CreatePipeline([], key => target);
		InvalidOperationException progressException = new("Progress failed");
		TargetKey key = TestStubTargets.CreateKey("Target", [], []);
		ProjectTargetRequest<int>[] requests =
		[
			new(key, model => (binary, module) => true, (model, modules) => modules.Count),
			new(key, null, (model, modules) => modules.Count),
		];

		IReadOnlyList<ProjectTargetResult<int>> results = pipeline.Run(requests, new NullActionGraphBuilder(new TestLogger()), () => throw progressException, new TestLogger());

		Assert.AreSame(progressException, results[0].ConsumerException);
		Assert.IsNull(results[0].CreateException);
		Assert.IsTrue(results[1].Succeeded, $"{results[1].ConsumerException}");
		Assert.AreEqual(0, results[1].Value);
	}

	/// <summary>
	/// Checks that the global step of each of two keys receives the builder given to Run
	/// </summary>
	[TestMethod]
	public void RunPassesItsBuilderToTheGlobalStepOfEachOfTwoKeys()
	{
		using SafeTestDirectory testRootDirectory = TestDirs.Create();
		UEBuildTarget target = CreateEmptyStubTarget(testRootDirectory);
		ProjectTargetPipeline pipeline = CreatePipeline([], key => target);
		ProjectTargetRequest<UEToolChain>[] requests =
		[
			new(TestStubTargets.CreateKey("Target0", [], []), null, (model, modules) => model.ToolChain),
			new(TestStubTargets.CreateKey("Target1", [], []), null, (model, modules) => model.ToolChain),
		];
		NullActionGraphBuilder builder = new(new TestLogger());

		IReadOnlyList<ProjectTargetResult<UEToolChain>> results = pipeline.Run(requests, builder, null, new TestLogger());

		Assert.IsTrue(results.All(x => x.Succeeded));
		Assert.AreEqual(2, _globalStepBuilders.Count);
		Assert.IsTrue(_globalStepBuilders.All(x => x == builder));
	}

	/// <summary>
	/// Runs keys whose Create waits until the smaller of the bound and the number of unfinished keys are in flight
	/// </summary>
	/// <param name="arguments">The command line of the pipeline</param>
	/// <param name="keyCount">The number of keys</param>
	/// <returns>The bound of the pipeline and the highest number of Creates in flight</returns>
	private (int Bound, int Peak) RunKeysWithCreatesWaitingForBound(string[] arguments, int keyCount)
	{
		using SafeTestDirectory testRootDirectory = TestDirs.Create();
		UEBuildTarget target = CreateEmptyStubTarget(testRootDirectory);
		Lock counterLock = new();
		int inFlight = 0;
		int finished = 0;
		int peak = 0;
		bool timedOut = false;
		int bound = 0;
		ProjectTargetPipeline pipeline = CreatePipeline(arguments, key =>
		{
			lock (counterLock)
			{
				inFlight++;
				peak = Math.Max(peak, inFlight);
			}
			bool reached = SpinWait.SpinUntil(() =>
			{
				lock (counterLock)
				{
					return timedOut || inFlight >= Math.Min(bound, keyCount - finished);
				}
			}, s_timeout);
			lock (counterLock)
			{
				timedOut |= !reached;
				finished++;
				inFlight--;
				return reached && !timedOut ? target : throw new TimeoutException($"{key.TargetName} waited for {bound} Creates in flight");
			}
		});
		bound = pipeline.MaxConcurrentTargets;
		List<ProjectTargetRequest<int>> requests = [.. Enumerable.Range(0, keyCount).Select(index => new ProjectTargetRequest<int>(TestStubTargets.CreateKey($"Target{index}", [], []), null, (model, modules) => index))];

		IReadOnlyList<ProjectTargetResult<int>> results = Run(pipeline, requests);

		Assert.IsTrue(results.All(x => x.Succeeded), String.Join(", ", results.Select(x => x.CreateException?.Message)));
		return (bound, peak);
	}

	/// <summary>
	/// Runs two requests of one key on a target with Alpha and Beta: the first with a filter for Alpha, the second with a failing filter factory or filter
	/// </summary>
	/// <param name="createSecondFilterFactory">Creates the filter factory of the second request from the Beta module</param>
	/// <param name="expectedException">The exception that the second slot must hold</param>
	private void AssertFirstGetsAlphaAndSecondFails(Func<UEBuildModuleCPP, Func<TargetModel, Func<UEBuildBinary, UEBuildModuleCPP, bool>>> createSecondFilterFactory, Exception expectedException)
	{
		using SafeTestDirectory testRootDirectory = TestDirs.Create();
		UEBuildTarget target = TestStubTargets.CreateStubTarget(new DirectoryReference(testRootDirectory.TemporaryDirectory), [(UEBuildBinaryType.DynamicLinkLibrary, ["Alpha", "Beta"])], out _);
		UEBuildModuleCPP alpha = GetModule(target, "Alpha");
		UEBuildModuleCPP beta = GetModule(target, "Beta");
		ProjectTargetPipeline pipeline = CreatePipeline([], key => target);
		int secondConsumerCalls = 0;
		TargetKey key = TestStubTargets.CreateKey("Target", [], []);
		ProjectTargetRequest<List<UEBuildModuleCPP>>[] requests =
		[
			new(key, model => (binary, module) => module == alpha, (model, modules) => [.. modules.Select(x => x.Module)]),
			new(key, createSecondFilterFactory(beta), (model, modules) =>
			{
				secondConsumerCalls++;
				return [.. modules.Select(x => x.Module)];
			}),
		];

		IReadOnlyList<ProjectTargetResult<List<UEBuildModuleCPP>>> results = Run(pipeline, requests);

		Assert.IsTrue(results[0].Succeeded, $"{results[0].ConsumerException}");
		List<UEBuildModuleCPP> expectedFirst = [alpha];
		CollectionAssert.AreEqual(expectedFirst, results[0].Value);
		Assert.AreSame(expectedException, results[1].ConsumerException);
		Assert.IsNull(results[1].CreateException);
		Assert.AreEqual(0, secondConsumerCalls);
	}

	/// <summary>
	/// Runs one request for each of two keys and counts the targets created
	/// </summary>
	/// <param name="firstKey">The key of the first request</param>
	/// <param name="secondKey">The key of the second request</param>
	/// <returns>The number of Create calls</returns>
	private int CountCreates(TargetKey firstKey, TargetKey secondKey)
	{
		using SafeTestDirectory testRootDirectory = TestDirs.Create();
		UEBuildTarget target = CreateEmptyStubTarget(testRootDirectory);
		int createCount = 0;
		ProjectTargetPipeline pipeline = CreatePipeline([], key =>
		{
			Interlocked.Increment(ref createCount);
			return target;
		});

		IReadOnlyList<ProjectTargetResult<int>> results = Run<int>(pipeline, [new(firstKey, null, (model, modules) => 0), new(secondKey, null, (model, modules) => 1)]);

		Assert.IsTrue(results.All(x => x.Succeeded));
		return createCount;
	}

	/// <summary>
	/// Creates a pipeline with the given Create and a global step that returns a stub environment and a test toolchain, and counts its calls and builders
	/// </summary>
	/// <param name="arguments">The command line of the pipeline</param>
	/// <param name="createTarget">Returns the target of a key</param>
	/// <returns>The pipeline</returns>
	private ProjectTargetPipeline CreatePipeline(string[] arguments, Func<TargetKey, UEBuildTarget> createTarget)
	{
		return new(new CommandLineArguments(arguments))
		{
			CreateTarget = (key, logger) => createTarget(key),
			CreateGlobalEnvironment = (target, builder, logger) =>
			{
				Interlocked.Increment(ref _globalStepCount);
				_globalStepBuilders.Enqueue(builder);
				return new(TestStubTargets.CreateGlobalCompileEnvironment(), new TestToolChain(logger));
			},
		};
	}

	/// <summary>
	/// Runs requests with a new builder and no progress callback
	/// </summary>
	/// <typeparam name="TResult">The type of the consumer values</typeparam>
	/// <param name="pipeline">The pipeline</param>
	/// <param name="requests">The requests</param>
	/// <returns>The results</returns>
	private static IReadOnlyList<ProjectTargetResult<TResult>> Run<TResult>(ProjectTargetPipeline pipeline, IReadOnlyList<ProjectTargetRequest<TResult>> requests)
	{
		return pipeline.Run(requests, new NullActionGraphBuilder(new TestLogger()), null, new TestLogger());
	}

	/// <summary>
	/// Creates a stub target without binaries
	/// </summary>
	/// <param name="testRootDirectory">Directory for the project and its intermediates</param>
	/// <returns>The target</returns>
	private static UEBuildTarget CreateEmptyStubTarget(SafeTestDirectory testRootDirectory)
	{
		return TestStubTargets.CreateStubTarget(new DirectoryReference(testRootDirectory.TemporaryDirectory), [], out _);
	}

	/// <summary>
	/// Gets a module of the first binary of a target by name
	/// </summary>
	/// <param name="target">The target</param>
	/// <param name="moduleName">The name of the module</param>
	/// <returns>The module</returns>
	private static UEBuildModuleCPP GetModule(UEBuildTarget target, string moduleName)
	{
		return target.Binaries[0].Modules.OfType<UEBuildModuleCPP>().Single(x => x.Name == moduleName);
	}
}
