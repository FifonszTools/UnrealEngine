// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

using System;
using System.Collections.Generic;
using System.Linq;
using Microsoft.Extensions.Logging;

namespace UnrealGameSync
{
	partial class PerforceSyncSettingsWindow : ThemedForm
	{
		/// <summary>
		/// An entry in the server-side sync filter list. A null mode follows Deployment.json.
		/// </summary>
		sealed record LimitMapChoice(LimitMapMode? Mode, string Text)
		{
			public override string ToString() => Text;
		}

		readonly UserSettings _settings;
		readonly ILogger _logger;

		public PerforceSyncSettingsWindow(UserSettings settings, ILogger logger)
		{
			_settings = settings;
			_logger = logger;

			InitializeComponent();
			Font = new System.Drawing.Font("Segoe UI", 8.25F, System.Drawing.FontStyle.Regular, System.Drawing.GraphicsUnit.Point, ((byte)(0)));
		}

		private void PerforceSettingsWindow_Load(object sender, EventArgs e)
		{
			PerforceSyncOptions syncOptions = _settings.SyncOptions;
			numericUpDownMaxCommandsPerBatch.Value = syncOptions.MaxCommandsPerBatch ?? PerforceSyncOptions.DefaultMaxCommandsPerBatch;
			numericUpDownMaxSizePerBatch.Value = (syncOptions.MaxSizePerBatch ?? PerforceSyncOptions.DefaultMaxSizePerBatch) / 1024 / 1024;
			numericUpDownRetriesOnSyncError.Value = syncOptions.NumSyncErrorRetries ?? PerforceSyncOptions.DefaultNumSyncErrorRetries;
			numericUpDownSyncErrorRetryDelay.Value = syncOptions.SyncErrorRetryDelay ?? PerforceSyncOptions.DefaultSyncErrorRetryDelay;

			FastSyncCheckBox.Checked = syncOptions.UseFastSync ?? false;
			UseNativeLibraryCheckBox.Checked = syncOptions.UseNativeClient ?? PerforceSyncOptions.DefaultUseNativeLibrary;

			// Default follows Deployment.json, so a change there reaches everyone who hasn't chosen otherwise; the mode it resolves to isn't
			// offered again, so nobody can pin it by accident. Aggressive sends rules that cost the server more, so it is only listed when it
			// was already chosen elsewhere (Global.json).
			LimitMapMode deploymentMode = DeploymentSettings.Instance.LimitMap;
			LimitMapComboBox.Items.Add(new LimitMapChoice(null, $"Default ({deploymentMode})"));
			foreach (LimitMapMode mode in new[] { LimitMapMode.Off, LimitMapMode.Conservative }.Where(x => x != deploymentMode))
			{
				LimitMapComboBox.Items.Add(new LimitMapChoice(mode, mode.ToString()));
			}
			if (syncOptions.LimitMap == LimitMapMode.Aggressive && deploymentMode != LimitMapMode.Aggressive)
			{
				LimitMapComboBox.Items.Add(new LimitMapChoice(LimitMapMode.Aggressive, "Aggressive"));
			}
			LimitMapComboBox.SelectedItem = LimitMapComboBox.Items.Cast<LimitMapChoice>().FirstOrDefault(x => x.Mode == syncOptions.LimitMap) ?? LimitMapComboBox.Items[0];
			UpdateLimitMapStatus();

			CrossBranchCacheEnabledCheckBox.Checked = _settings.CrossBranchCacheEnabled;
			// Round (not truncating integer division) and clamp: a saved value from outside the
			// control's 1..1,048,576 KB range (e.g. hand-edited ini, or a value from a future version
			// with different limits) would otherwise throw from NumericUpDown's setter and crash the
			// dialog on open. Rounding matters too -- a saved byte value not on a whole-KB boundary
			// (e.g. a hand-edited 1536) would otherwise always truncate down to the same KB value
			// (here, 1 instead of 2), and OK writes that back as 1024 bytes, silently shrinking the
			// user's configured threshold on a mere open+OK round trip.
			decimal minFileSizeKB = Math.Round(_settings.CrossBranchCacheMinFileSize / 1024m, MidpointRounding.AwayFromZero);
			numericUpDownCrossBranchCacheMinFileSizeKB.Value = Math.Clamp(minFileSizeKB, numericUpDownCrossBranchCacheMinFileSizeKB.Minimum, numericUpDownCrossBranchCacheMinFileSizeKB.Maximum);
			textBoxCrossBranchCacheExtraRoots.Lines = _settings.CrossBranchCacheExtraRoots.ToArray();
			CrossBranchCacheAdoptExistingCheckBox.Checked = _settings.CrossBranchCacheAdoptExisting;
			CrossBranchCacheIncludeTextCheckBox.Checked = _settings.CrossBranchCacheIncludeText;
		}

		private void OkButton_Click(object sender, EventArgs e)
		{
			_settings.SyncOptions.MaxCommandsPerBatch = GetValueIfNotDefault((int)numericUpDownMaxCommandsPerBatch.Value, PerforceSyncOptions.DefaultMaxCommandsPerBatch);
			_settings.SyncOptions.MaxSizePerBatch = GetValueIfNotDefault((int)numericUpDownMaxSizePerBatch.Value, PerforceSyncOptions.DefaultMaxSizePerBatch) * 1024 * 1024;
			_settings.SyncOptions.NumSyncErrorRetries = GetValueIfNotDefault((int)numericUpDownRetriesOnSyncError.Value, PerforceSyncOptions.DefaultNumSyncErrorRetries);
			_settings.SyncOptions.SyncErrorRetryDelay = GetValueIfNotDefault((int)numericUpDownSyncErrorRetryDelay.Value, PerforceSyncOptions.DefaultSyncErrorRetryDelay);
			_settings.SyncOptions.UseFastSync = FastSyncCheckBox.Checked;
			_settings.SyncOptions.UseNativeClient = UseNativeLibraryCheckBox.Checked;
			_settings.SyncOptions.LimitMap = ((LimitMapChoice)LimitMapComboBox.SelectedItem!).Mode;

			_settings.CrossBranchCacheEnabled = CrossBranchCacheEnabledCheckBox.Checked;
			_settings.CrossBranchCacheMinFileSize = (int)numericUpDownCrossBranchCacheMinFileSizeKB.Value * 1024;
			_settings.CrossBranchCacheExtraRoots.Clear();
			_settings.CrossBranchCacheExtraRoots.AddRange(textBoxCrossBranchCacheExtraRoots.Lines.Select(x => x.Trim()).Where(x => x.Length > 0));
			_settings.CrossBranchCacheAdoptExisting = CrossBranchCacheAdoptExistingCheckBox.Checked;
			_settings.CrossBranchCacheIncludeText = CrossBranchCacheIncludeTextCheckBox.Checked;

			_settings.Save(_logger);

			DialogResult = System.Windows.Forms.DialogResult.OK;
			Close();
		}

		/// <summary>
		/// Shows on one line what the latest server check in this session found; every server checked, with reasons, is in the tooltip
		/// </summary>
		void UpdateLimitMapStatus()
		{
			IReadOnlyList<LimitMapServerStatus> statuses = LimitMapSupport.GetServerStatuses();
			if (statuses.Count == 0)
			{
				labelLimitMapStatus.Text = "No server checked yet in this session; UGS checks before each sync.";
				LimitMapToolTip.SetToolTip(labelLimitMapStatus, null);
				return;
			}

			// A failed check doesn't prove the server lacks support, so anything but a pass reads "not used"
			static string Describe(LimitMapServerStatus status) => $"{status.ServerAndPort}: {(status.Supported ? "supported" : "not used")} (checked {status.CheckedUtc.ToLocalTime():HH:mm})";

			LimitMapServerStatus latest = statuses.MaxBy(x => x.CheckedUtc)!;
			labelLimitMapStatus.Text = (statuses.Count == 1) ? Describe(latest) : $"{Describe(latest)}; {statuses.Count - 1} more in the tooltip";
			LimitMapToolTip.SetToolTip(labelLimitMapStatus, String.Join(Environment.NewLine, statuses.Select(x => (x.Reason == null) ? Describe(x) : $"{Describe(x)}: {x.Reason}")));
		}

		private static int? GetValueIfNotDefault(int value, int defaultValue)
		{
			return (value == defaultValue) ? (int?)null : value;
		}

		private void CancButton_Click(object sender, EventArgs e)
		{
			DialogResult = System.Windows.Forms.DialogResult.Cancel;
			Close();
		}

		private void ResetButton_Click(object sender, EventArgs e)
		{
			numericUpDownMaxCommandsPerBatch.Value = PerforceSyncOptions.DefaultMaxCommandsPerBatch;
			numericUpDownMaxSizePerBatch.Value = PerforceSyncOptions.DefaultMaxSizePerBatch / 1024 / 1024;
			numericUpDownRetriesOnSyncError.Value = PerforceSyncOptions.DefaultNumSyncErrorRetries;
			numericUpDownSyncErrorRetryDelay.Value = PerforceSyncOptions.DefaultSyncErrorRetryDelay;
			FastSyncCheckBox.Checked = PerforceSyncOptions.DefaultUseFastSync;
			UseNativeLibraryCheckBox.Checked = PerforceSyncOptions.DefaultUseNativeLibrary;
			LimitMapComboBox.SelectedIndex = 0;

			CrossBranchCacheEnabledCheckBox.Checked = false;
			numericUpDownCrossBranchCacheMinFileSizeKB.Value = UserSettings.DefaultCrossBranchCacheMinFileSize / 1024;
			textBoxCrossBranchCacheExtraRoots.Clear();
			CrossBranchCacheAdoptExistingCheckBox.Checked = false;
			CrossBranchCacheIncludeTextCheckBox.Checked = false;
		}
	}
}
