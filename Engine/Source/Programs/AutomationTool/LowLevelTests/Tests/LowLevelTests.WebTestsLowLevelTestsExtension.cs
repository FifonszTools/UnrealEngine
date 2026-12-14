// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

using System;
using System.Collections.Generic;
using System.Diagnostics;
using System.IO;
using System.Linq;
using EpicGames.Core;
using UnrealBuildTool;
using Gauntlet;
using UnrealBuildBase;
using System.Net.Sockets;
using AutomationTool;

namespace LowLevelTests
{
	public class WebTestsLowLevelTestsExtension : ILowLevelTestsExtension
	{
		private Process ServerProcess;
		private StreamWriter ServerLogWriter;

		private static readonly int[] WebServerPorts = { 8000, 8001 };

		// The TLS test ports of the server: one per scenario from its default -ssl_base_port=8443 and then the direct
		// https and wss ports, see WebTestsServer/Private/WebTestsTlsProxy.h. A device that reaches the server on its own
		// loopback needs them forwarded too.
		private static readonly int[] TlsTestPorts = { 8443, 8444, 8445, 8446, 8447, 8448, 8449, 8450, 8451, 8452, 8453, 8454 };

		private static IEnumerable<int> PortsToForward => WebServerPorts.Concat(TlsTestPorts);

		// Passed to the server so the tests are given the path it actually listens on. Kept in the temp dir because Unix
		// socket paths are limited to about 100 bytes, and named per user because the temp dir can be shared (/tmp) and a
		// socket file left by another user's run cannot be removed there.
		private static readonly string UnixSocketPath = Path.Combine(Path.GetTempPath(), $"WebTestsServer-{Environment.UserName}.sock");
		private const int MaxUnixSocketPathBytes = 107;

		// Decided from this host alone, as PreRunTests, which starts the server, is not given the test platform. The server
		// exits when it cannot serve a path it was given, so this also gates runs whose tests never use the socket. The
		// tests are only given the path when the server was.
		private static readonly Lazy<bool> ShouldServeUnixSocket = new Lazy<bool>(CanServeUnixSocket);

		// Set once the test command line points an Android device at its own loopback, so the forwards it relies on are
		// set up again for every later pass: the command line is built once, but the forwards are removed after each pass.
		private bool bForwardPortsToAndroidDevices = false;

		// Forwards added by this run, as device serial and port. A forward that was already there is left alone.
		private List<(string Serial, int Port)> AndroidPortForwards = new List<(string Serial, int Port)>();

		public bool IsSupported(UnrealTargetPlatform InPlatform, string InTestApp)
		{
			return InTestApp == "WebTests";
		}

		public string ExtraCommandLine(UnrealTargetPlatform InPlatform, string InTestApp, string InBuildPath)
		{
			string HostIp = UnrealHelpers.GetHostIpAddress();
			if (InPlatform == UnrealTargetPlatform.Android && ForwardWebServerPortsToAndroidDevices())
			{
				bForwardPortsToAndroidDevices = true;
				HostIp = "127.0.0.1";
			}
			Console.WriteLine($"[WebTests] ExtraCommandLine: web_server_ip={HostIp} platform={InPlatform}");

			// Also disable LogInit which is spamming for each test case, we are only interested in LogHttp channel
			string CommandLine = string.Format("--web_server_ip={0} -LogCmds=\"LogInit off\"", HostIp);
			// A Unix socket is only reachable from the machine that created it.
			bool bTestsRunOnThisHost = (InPlatform == UnrealTargetPlatform.Win64 && OperatingSystem.IsWindows())
				|| (InPlatform == UnrealTargetPlatform.Linux && OperatingSystem.IsLinux());
			if (bTestsRunOnThisHost && ShouldServeUnixSocket.Value)
			{
				CommandLine += $" --web_server_unix_socket=\"{UnixSocketPath}\"";
			}
			return CommandLine;
		}

		// The Http module only supports Unix sockets on Windows and Linux, so only tests run on those hosts can use one.
		private static bool CanServeUnixSocket()
		{
			if (!OperatingSystem.IsWindows() && !OperatingSystem.IsLinux())
			{
				return false;
			}
			// A containerized test cannot reach a socket file on the host.
			if (Globals.Params != null && Globals.Params.ParseParam("containerized"))
			{
				return false;
			}
			if (System.Text.Encoding.UTF8.GetByteCount(UnixSocketPath) > MaxUnixSocketPathBytes)
			{
				Console.WriteLine($"[WebTests] Unix socket path is too long, the Unix socket test will be skipped: {UnixSocketPath}");
				return false;
			}
			// The Http module hands the path to libcurl as ANSI, so other characters would point it at another path.
			if (UnixSocketPath.Any(Char => Char > 127))
			{
				Console.WriteLine($"[WebTests] Unix socket path is not ASCII, the Unix socket test will be skipped: {UnixSocketPath}");
				return false;
			}
			return true;
		}

		public void PreRunTests()
		{
			// A server left behind by an earlier run keeps 8000/8001 bound, so the new server fails to
			// start while WaitUntilWebServerPortOpen still sees the stale ports as open. The tests then
			// run against that stale server and fail with connection errors as soon as it goes away.
			EnsureWebServerPortsFree();

			BuildWebTestsServer();
			AsyncLaunchServerProcess();

			// If start WebTests right after launching web server process without waiting, it could get refused to connect, especially on Linux
			WaitUntilWebServerPortOpen();

			if (bForwardPortsToAndroidDevices && !ForwardWebServerPortsToAndroidDevices())
			{
				// A test that fails to start is not stopped, so nothing else would undo what this pass already set up.
				RemoveAndroidPortForwards();
				CloseWebServer();
				throw new Exception("Could not forward the web server ports to the Android device, which the test command line relies on.");
			}
		}

		// A device is not guaranteed a route to this host's ports: it can sit on another network or behind the host's
		// firewall. Forwarding the ports over the adb connection lets the device reach the server on its own loopback.
		private bool ForwardWebServerPortsToAndroidDevices()
		{
			IProcessResult DevicesResult = TargetDeviceAndroid.RunAdbGlobalCommand("devices");
			if (DevicesResult.ExitCode != 0)
			{
				Console.WriteLine($"[WebTests] Could not list Android devices (exit code {DevicesResult.ExitCode}), the device will connect to the host address.");
				return false;
			}

			bool bAllForwarded = true;
			int NumDevices = 0;
			foreach (string Line in DevicesResult.Output.Split('\n', StringSplitOptions.RemoveEmptyEntries))
			{
				string[] Fields = Line.Split((char[])null, StringSplitOptions.RemoveEmptyEntries);
				if (Fields.Length != 2 || Fields[1] != "device")
				{
					continue;
				}

				string Serial = Fields[0];
				++NumDevices;

				string ExistingForwards = TargetDeviceAndroid.RunAdbGlobalCommand($"-s {Serial} reverse --list", bPauseErrorParsing: true).Output;
				foreach (int Port in PortsToForward)
				{
					if (ExistingForwards.Contains($"tcp:{Port} tcp:{Port}"))
					{
						continue;
					}

					// Listed as "<transport> <device port> <host port>". Forwarding would replace a mapping that someone
					// else set up to another host port, so leave it and let the device use the host address instead.
					if (ExistingForwards.Contains($" tcp:{Port} "))
					{
						Console.WriteLine($"[WebTests] Port {Port} on {Serial} is already forwarded elsewhere, not replacing it.");
						bAllForwarded = false;
						continue;
					}

					IProcessResult ReverseResult = TargetDeviceAndroid.RunAdbGlobalCommand($"-s {Serial} reverse tcp:{Port} tcp:{Port}", bPauseErrorParsing: true);
					if (ReverseResult.ExitCode == 0)
					{
						AndroidPortForwards.Add((Serial, Port));
					}
					else
					{
						// This is handled by falling back to the host address, so keep adb's error text from failing the step.
						using (new ScopedSuspendECErrorParsing())
						{
							Console.WriteLine($"[WebTests] Could not forward port {Port} on {Serial}: {ReverseResult.Output}");
						}
						bAllForwarded = false;
					}
				}
			}

			Console.WriteLine($"[WebTests] Web server ports forwarded on {NumDevices} Android device(s): {bAllForwarded && NumDevices > 0}");
			return bAllForwarded && NumDevices > 0;
		}

		private void RemoveAndroidPortForwards()
		{
			foreach ((string Serial, int Port) in AndroidPortForwards)
			{
				TargetDeviceAndroid.RunAdbGlobalCommand($"-s {Serial} reverse --remove tcp:{Port}", bPauseErrorParsing: true);
			}
			AndroidPortForwards.Clear();
		}

		private string PlatformName()
		{
			return OperatingSystem.IsWindows() ? "Win64" : (OperatingSystem.IsMacOS() ? "Mac" : "Linux");
		}

		private string WebTestsServerBinary()
		{
			string ExeName = OperatingSystem.IsWindows() ? "WebTestsServer.exe" : "WebTestsServer";
			return Path.Combine(Unreal.EngineDirectory.FullName, "Binaries", PlatformName(), ExeName);
		}

		private void BuildWebTestsServer()
		{
			string BuildScript = OperatingSystem.IsWindows()
				? Path.Combine(Unreal.EngineDirectory.FullName, "Build", "BatchFiles", "Build.bat")
				: Path.Combine(Unreal.EngineDirectory.FullName, "Build", "BatchFiles", "RunUBT.sh");

			Console.WriteLine($"Building WebTestsServer: {BuildScript} WebTestsServer {PlatformName()} Development");

			ProcessStartInfo StartInfo = new ProcessStartInfo();
			StartInfo.FileName = OperatingSystem.IsWindows() ? BuildScript : "/bin/sh";
			StartInfo.Arguments = OperatingSystem.IsWindows()
				? $"WebTestsServer {PlatformName()} Development"
				: $"{BuildScript} WebTestsServer {PlatformName()} Development";
			StartInfo.UseShellExecute = false;
			StartInfo.CreateNoWindow = true;
			StartInfo.RedirectStandardOutput = true;
			StartInfo.RedirectStandardError = true;

			Process BuildProcess = new Process();
			BuildProcess.StartInfo = StartInfo;
			BuildProcess.Start();

			string Output = BuildProcess.StandardOutput.ReadToEnd();
			string Error = BuildProcess.StandardError.ReadToEnd();
			BuildProcess.WaitForExit();

			if (!string.IsNullOrWhiteSpace(Output)) Console.WriteLine(Output);
			if (!string.IsNullOrWhiteSpace(Error))  Console.WriteLine(Error);

			if (BuildProcess.ExitCode != 0)
			{
				throw new Exception($"Failed to build WebTestsServer (exit code {BuildProcess.ExitCode}).");
			}

			Console.WriteLine($"WebTestsServer built successfully. Binary: {WebTestsServerBinary()}");
		}

		private void AsyncLaunchServerProcess()
		{
			string Binary = WebTestsServerBinary();
			if (!File.Exists(Binary))
			{
				throw new FileNotFoundException($"WebTestsServer binary not found at: {Binary}");
			}

			Console.WriteLine($"Launching web server: {Binary} (platform: {PlatformName()}, exists: {File.Exists(Binary)})");

			// The server logs errors and warnings for client sockets the tests close or cancel on purpose, which
			// would be reported as errors of the test step if they went to its log, so it writes its log to the
			// saved logs instead (flushed on a crash, unlike its console output), and its console output is kept
			// out of the step log too. -unattended keeps a crash from waiting on a dialog.
			string ServerLogFile = WebTestsServerLogFile();
			Directory.CreateDirectory(Path.GetDirectoryName(ServerLogFile));

			ProcessStartInfo StartInfo = new ProcessStartInfo();
			StartInfo.FileName = Binary;
			string UnixSocketArg = ShouldServeUnixSocket.Value ? $"-unix_socket_path=\"{UnixSocketPath}\"" : "-unix_socket_disable";
			StartInfo.Arguments = $"-abslog=\"{ServerLogFile}\" {UnixSocketArg} -unattended";
			StartInfo.UseShellExecute = false;
			StartInfo.CreateNoWindow = true;

			// Read asynchronously so the server never blocks on a full pipe
			StartInfo.RedirectStandardOutput = true;
			StartInfo.RedirectStandardError = true;

			ServerLogWriter = new StreamWriter(Path.ChangeExtension(ServerLogFile, null) + "-Output.log") { AutoFlush = true };
			StreamWriter LogWriter = ServerLogWriter;
			DataReceivedEventHandler WriteServerLog = (Sender, Args) =>
			{
				if (Args.Data != null)
				{
					lock (LogWriter)
					{
						LogWriter.WriteLine(Args.Data);
					}
				}
			};

			ServerProcess = new Process();
			ServerProcess.StartInfo = StartInfo;
			ServerProcess.OutputDataReceived += WriteServerLog;
			ServerProcess.ErrorDataReceived += WriteServerLog;
			ServerProcess.Start();
			ServerProcess.BeginOutputReadLine();
			ServerProcess.BeginErrorReadLine();

			Console.WriteLine($"Web server process started (PID {ServerProcess.Id}), logging to {ServerLogFile}.");
		}

		private string WebTestsServerLogFile()
		{
			return Path.Combine(Unreal.EngineDirectory.FullName, "Programs", "AutomationTool", "Saved", "Logs", "WebTestsServer.log");
		}

		private void EnsureWebServerPortsFree()
		{
			foreach (int Port in WebServerPorts)
			{
				if (IsServerPortOpen("127.0.0.1", Port))
				{
					throw new Exception($"Port {Port} is already in use, most likely by a web server left running by an earlier test run. Stop that process before running WebTests.");
				}
			}
		}

		private void WaitUntilWebServerPortOpen()
		{
			// Use localhost for the port check — the server binds to 0.0.0.0/127.0.0.1 locally.
			// GetHostIpAddress() returns the LAN IP used by remote test devices, not for local checks.
			string IpAddress = "127.0.0.1";
			string HostIp = UnrealHelpers.GetHostIpAddress();
			Console.WriteLine($"Waiting for web server ports 8000 and 8001 on {IpAddress} (host LAN IP: {HostIp})...");

			Stopwatch sw = new Stopwatch();
			sw.Start();

			bool Port8000Open = false;
			bool Port8001Open = false;

			while (!Port8000Open || !Port8001Open)
			{
				if (ServerProcess.HasExited)
				{
					throw new Exception($"Web server process exited unexpectedly (exit code {ServerProcess.ExitCode}) before ports opened.");
				}

				if (sw.ElapsedMilliseconds > 60000)
				{
					sw.Stop();
					throw new TimeoutException($"Server ports did not open within the specified time. Port 8000 open: {Port8000Open}, Port 8001 open: {Port8001Open}.");
				}

				bool Was8000 = Port8000Open;
				bool Was8001 = Port8001Open;
				Port8000Open = Port8000Open || IsServerPortOpen(IpAddress, 8000);
				Port8001Open = Port8001Open || IsServerPortOpen(IpAddress, 8001);
				if (!Was8000 && Port8000Open) Console.WriteLine($"Port 8000 is now open ({sw.ElapsedMilliseconds}ms).");
				if (!Was8001 && Port8001Open) Console.WriteLine($"Port 8001 is now open ({sw.ElapsedMilliseconds}ms).");

				System.Threading.Thread.Sleep(1000);
			}

			sw.Stop();

			Console.WriteLine($"Web server ports 8000 and 8001 are now open (took {sw.ElapsedMilliseconds}ms).");
		}

		private bool IsServerPortOpen(string ipAddress, int port)
		{
			using (TcpClient client = new TcpClient())
			{
				try
				{
					client.Connect(ipAddress, port);
					return true;
				}
				catch
				{
					return false;
				}
			}
		}

		public void PostRunTests()
		{
			RemoveAndroidPortForwards();
			CloseWebServer();
		}

		private void CloseWebServer()
		{
			if (ServerProcess != null)
			{
				// The whole tree, in case the server ever starts helper processes that inherit its sockets.
				if (ServerProcess.HasExited)
				{
					Console.WriteLine($"Web server had already exited with code {ServerProcess.ExitCode} before the tests finished.");
				}
				else
				{
					ServerProcess.Kill(true);
				}
				ServerProcess.WaitForExit();
				ServerProcess = null;

				Console.WriteLine("Web server killed.");
			}

			if (ServerLogWriter != null)
			{
				lock (ServerLogWriter)
				{
					ServerLogWriter.Dispose();
				}
				ServerLogWriter = null;
			}
		}
	}
}
