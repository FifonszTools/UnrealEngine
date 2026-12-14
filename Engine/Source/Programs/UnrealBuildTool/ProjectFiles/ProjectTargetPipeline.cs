// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

using System.Collections.Concurrent;
using EpicGames.Core;
using Microsoft.Extensions.Logging;
using UnrealBuildBase;

namespace UnrealBuildTool;

/// <summary>
/// Request of a <see cref="ProjectTargetPipeline"/> run for one target
/// </summary>
/// <typeparam name="TResult">The type of the consumer value</typeparam>
/// <param name="Key">The target to create</param>
/// <param name="ModuleFilter">Creates the module filter of the request from the created target, or null if the request needs no module environments. It is called once, after the target is created, on the thread of the key. The filter it returns is called from several threads at once, so it must be thread-safe</param>
/// <param name="Consumer">Reads the target and the module environments that the filter of the request accepted, in binary then module order</param>
internal sealed record ProjectTargetRequest<TResult>(TargetKey Key, Func<TargetModel, Func<UEBuildBinary, UEBuildModuleCPP, bool>>? ModuleFilter, Func<TargetModel, IReadOnlyList<TargetModuleEnvironment>, TResult> Consumer);

/// <summary>
/// Result of one request of a <see cref="ProjectTargetPipeline"/> run
/// </summary>
/// <typeparam name="TResult">The type of the consumer value</typeparam>
/// <param name="Request">The request</param>
/// <param name="Value">The value of the consumer, or the default if the consumer was not called or failed</param>
/// <param name="CreateException">The exception of the target creation, after which the consumer was not called</param>
/// <param name="ConsumerException">The exception of the module step, the filter factory, the filter or the consumer of the request</param>
internal sealed record ProjectTargetResult<TResult>(ProjectTargetRequest<TResult> Request, TResult? Value, Exception? CreateException, Exception? ConsumerException)
{
	/// <summary>
	/// Whether the consumer returned a value
	/// </summary>
	public bool Succeeded => CreateException == null && ConsumerException == null;
}

/// <summary>
/// Creates the targets of project file generation, a bounded number at once, and serves the requests of each target
/// </summary>
internal sealed class ProjectTargetPipeline
{
	/// <summary>
	/// The number of processors for each target in flight by default
	/// </summary>
	public const int ProcessorsPerDefaultTarget = 4;

	/// <summary>
	/// The smallest default number of targets in flight
	/// </summary>
	public const int MinDefaultMaxConcurrentTargets = 4;

	/// <summary>
	/// The largest default number of targets in flight
	/// </summary>
	public const int MaxDefaultMaxConcurrentTargets = 16;

	/// <summary>
	/// The number of targets in flight when neither the caller nor the command line gives one
	/// </summary>
	public static int DefaultMaxConcurrentTargets { get; } = GetDefaultMaxConcurrentTargets(Environment.ProcessorCount);

	/// <summary>
	/// The maximum number of targets that a run creates and serves at once
	/// </summary>
	[CommandLine("-MaxConcurrentTargets=", Description = "Maximum number of targets that project file generation creates and reads at once.")]
	public int MaxConcurrentTargets { get; private set; }

	/// <summary>
	/// Creates the target of a key
	/// </summary>
	public Func<TargetKey, ILogger, UEBuildTarget> CreateTarget { get; init; } = (key, logger) => UEBuildTarget.Create(key.CreateDescriptor(), key.SkipRulesCompile, false, key.UsePrecompiled, key.RulesIntermediateEnvironment, logger);

	/// <summary>
	/// Runs the global step of a created target with the builder of the run
	/// </summary>
	public Func<UEBuildTarget, NullActionGraphBuilder, ILogger, TargetGlobalEnvironment> CreateGlobalEnvironment { get; init; } = (target, builder, logger) => TargetCompileEnvironments.CreateGlobalEnvironment(target, builder, TargetGlobalEnvironmentOptions.ForProjectFiles(target), logger);

	/// <summary>
	/// Returns the cached global environment of a key, or null to run the global step
	/// </summary>
	public Func<TargetKey, CppCompileEnvironment?>? FindCachedGlobalEnvironment { get; init; }

	/// <summary>
	/// Creates a pipeline with <see cref="DefaultMaxConcurrentTargets"/> targets in flight without the option
	/// </summary>
	/// <param name="arguments">The command line, whose -MaxConcurrentTargets= overrides the default</param>
	public ProjectTargetPipeline(CommandLineArguments arguments)
		: this(arguments, DefaultMaxConcurrentTargets)
	{
	}

	/// <summary>
	/// Creates a pipeline
	/// </summary>
	/// <param name="arguments">The command line, whose -MaxConcurrentTargets= overrides the default</param>
	/// <param name="defaultMaxConcurrentTargets">The number of targets in flight without the option</param>
	public ProjectTargetPipeline(CommandLineArguments arguments, int defaultMaxConcurrentTargets)
	{
		MaxConcurrentTargets = defaultMaxConcurrentTargets;
		arguments.ApplyTo(this);
		if (MaxConcurrentTargets < 1)
		{
			throw new BuildException("-MaxConcurrentTargets must be 1 or more, not {0}", MaxConcurrentTargets);
		}
	}

	/// <summary>
	/// Returns the default number of targets in flight for a processor count
	/// </summary>
	/// <param name="processorCount">The number of logical processors</param>
	/// <returns>The processor count divided by <see cref="ProcessorsPerDefaultTarget"/>, clamped to <see cref="MinDefaultMaxConcurrentTargets"/> and <see cref="MaxDefaultMaxConcurrentTargets"/></returns>
	public static int GetDefaultMaxConcurrentTargets(int processorCount)
	{
		return Math.Clamp(processorCount / ProcessorsPerDefaultTarget, MinDefaultMaxConcurrentTargets, MaxDefaultMaxConcurrentTargets);
	}

	/// <summary>
	/// Creates the target of every distinct key and serves its requests. Neither logs nor rethrows a failure; each key fails alone, and the results hold the exceptions
	/// </summary>
	/// <typeparam name="TResult">The type of the consumer values</typeparam>
	/// <param name="requests">The requests. Requests with equal keys share one target and are served in list order; keys run in the order of their first request</param>
	/// <param name="builder">The only builder of the run, which must be bound to the FileHashCache of the generator</param>
	/// <param name="moduleProgress">Called once for every C++ module of every binary of a key that runs the module step. It is called from several threads at once, so it must be thread-safe</param>
	/// <param name="logger">Logger for output</param>
	/// <returns>One result per request, in request order</returns>
	public IReadOnlyList<ProjectTargetResult<TResult>> Run<TResult>(IReadOnlyList<ProjectTargetRequest<TResult>> requests, NullActionGraphBuilder builder, System.Action? moduleProgress, ILogger logger)
	{
		Dictionary<TargetKey, List<int>> keyToRequestIndices = [];
		List<List<int>> keyRequestIndices = [];
		for (int index = 0; index < requests.Count; index++)
		{
			if (!keyToRequestIndices.TryGetValue(requests[index].Key, out List<int>? requestIndices))
			{
				requestIndices = [];
				keyToRequestIndices.Add(requests[index].Key, requestIndices);
				keyRequestIndices.Add(requestIndices);
			}
			requestIndices.Add(index);
		}

		ProjectTargetResult<TResult>[] results = new ProjectTargetResult<TResult>[requests.Count];
		Parallel2.For(0, keyRequestIndices.Count, keyIndex => RunKey(requests, keyRequestIndices[keyIndex], results, builder, moduleProgress, logger), MaxConcurrentTargets - 1);
		return results;
	}

	/// <summary>
	/// Creates the target of one key and serves its requests in list order
	/// </summary>
	/// <typeparam name="TResult">The type of the consumer values</typeparam>
	/// <param name="requests">The requests of the run</param>
	/// <param name="requestIndices">The indices of the requests of the key</param>
	/// <param name="results">Receives the result of each request of the key</param>
	/// <param name="builder">The builder of the run</param>
	/// <param name="moduleProgress">Called once for every C++ module of every binary in the module step</param>
	/// <param name="logger">Logger for output</param>
	private void RunKey<TResult>(IReadOnlyList<ProjectTargetRequest<TResult>> requests, List<int> requestIndices, ProjectTargetResult<TResult>[] results, NullActionGraphBuilder builder, System.Action? moduleProgress, ILogger logger)
	{
		TargetKey key = requests[requestIndices[0]].Key;
		UEBuildTarget target;
		try
		{
			target = CreateTarget(key, logger);
		}
		catch (Exception ex)
		{
			foreach (int index in requestIndices)
			{
				results[index] = new(requests[index], default, ex, null);
			}
			return;
		}

		TargetModel model = new(key, target, CreateGlobalEnvironment, FindCachedGlobalEnvironment, builder, logger);

		Exception?[] exceptions = new Exception?[requestIndices.Count];
		List<(int Slot, Func<UEBuildBinary, UEBuildModuleCPP, bool> Filter)> filters = [];
		for (int slot = 0; slot < requestIndices.Count; slot++)
		{
			try
			{
				if (requests[requestIndices[slot]].ModuleFilter?.Invoke(model) is Func<UEBuildBinary, UEBuildModuleCPP, bool> filter)
				{
					filters.Add((slot, filter));
				}
			}
			catch (Exception ex)
			{
				exceptions[slot] = ex;
			}
		}

		// Each request filter runs in its own try, because the module step fails as a whole on the first exception of its filter
		IReadOnlyList<TargetModuleEnvironment> moduleEnvironments = [];
		ConcurrentDictionary<(UEBuildBinary, UEBuildModuleCPP), bool[]> acceptingSlots = new();
		if (filters.Count > 0)
		{
			try
			{
				moduleEnvironments = model.CreateModuleEnvironments((binary, module) =>
				{
					bool[] accepted = new bool[requestIndices.Count];
					foreach ((int slot, Func<UEBuildBinary, UEBuildModuleCPP, bool> filter) in filters)
					{
						try
						{
							accepted[slot] = filter(binary, module);
						}
						catch (Exception ex)
						{
							Interlocked.CompareExchange(ref exceptions[slot], ex, null);
						}
					}
					acceptingSlots[(binary, module)] = accepted;
					return accepted.Contains(true);
				}, moduleProgress);
			}
			catch (Exception ex)
			{
				foreach ((int slot, _) in filters)
				{
					exceptions[slot] ??= ex;
				}
			}
		}

		for (int slot = 0; slot < requestIndices.Count; slot++)
		{
			ProjectTargetRequest<TResult> request = requests[requestIndices[slot]];
			if (exceptions[slot] != null)
			{
				results[requestIndices[slot]] = new(request, default, null, exceptions[slot]);
				continue;
			}

			try
			{
				List<TargetModuleEnvironment> view = [.. moduleEnvironments.Where(x => acceptingSlots[(x.Binary, x.Module)][slot])];
				results[requestIndices[slot]] = new(request, request.Consumer(model, view), null, null);
			}
			catch (Exception ex)
			{
				results[requestIndices[slot]] = new(request, default, null, ex);
			}
		}
	}
}
