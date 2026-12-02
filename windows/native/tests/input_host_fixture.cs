using System;
using System.Collections.Generic;
using System.Diagnostics;
using System.Drawing;
using System.IO;
using System.Runtime.InteropServices;
using System.Security.Cryptography;
using System.Text;
using System.Web.Script.Serialization;
using System.Windows.Forms;

internal sealed class InputHostOptions
{
    internal const string Schema = "liukai-input-host-run-v1";
    internal const string WinFormsTextBoxHostKind = "winforms_textbox";
    internal const string RichEdit50WHostKind = "richedit50w";
    internal const string WpfTextBoxHostKind = "wpf_textbox";
    internal const string ExpectedServiceClsid = "{5d7c4291-2b34-4ce8-8a11-39627105c42e}";
    internal const string ExpectedProfileGuid = "{7254a21f-6eb1-4217-a42c-c27301175d90}";
    internal const ushort ExpectedLanguage = 0x0404;
    internal const string ExpectedText = "\u4e2d\u5c0d\u5638";

    internal bool ContractOnly;
    internal string HostKind = WinFormsTextBoxHostKind;
    internal string Mode = "real";
    internal string ResultPath;
    internal string ExpectedDllSha256 = "";
    internal uint ExpectedSendCount = 18;
    internal string Sequence = "basic";
    internal string ProfileEntry = "default_or_hotkey";
    internal string FocusScenario = "steady";
    internal bool WpfFocusedViewReady;
    internal bool PrepareMicrosoftBopomofo;
    internal int KeyIntervalMs = 25;
    internal int TimeoutMs = 15000;
    internal string GuestOutputRoot = "";
    internal bool CapsLockOnAtStart;
    internal string ExpectedSequenceText = ExpectedText;

    internal static string TextForSequence(string sequence, bool capsLock)
    {
        if (sequence == "basic") { return ExpectedText; }
        if (sequence == "long_english") {
            return capsLock ? "ABCDEFGHIJK" : "abcdefghijk";
        }
        if (sequence == "homophone") { return "\u8766"; }
        if (sequence == "phonetic") { return "\u778e"; }
        if (sequence == "shift_english") {
            return capsLock ? "ABC" : "abc";
        }
        throw new ArgumentException("Unknown sequence: " + sequence);
    }

    internal static bool IsSupportedHostKind(string hostKind)
    {
        return hostKind == WinFormsTextBoxHostKind ||
            hostKind == RichEdit50WHostKind ||
            hostKind == WpfTextBoxHostKind;
    }
}

internal delegate int InputHostStarter(
    InputHostOptions options,
    Dictionary<string, object> result);

internal static class InputHostFixture
{
    [STAThread]
    private static int Main(string[] arguments)
    {
        string resultPath = FindValue(arguments, "--result-path");
        try
        {
            InputHostOptions options = Parse(arguments);
            if (options.ContractOnly)
            {
                return SetProcessExit(RunContracts(options));
            }
            Dictionary<string, object> initial = NewResult(options, "real");
            int exitCode = RunRealEntry(
                options,
                initial,
                Environment.UserName,
                StartHost,
                ResultJson.Write);
            return SetProcessExit(exitCode);
        }
        catch (Exception exception)
        {
            Dictionary<string, object> failure = MinimalFailure(exception);
            string requestedHostKind =
                FindValue(arguments, "--host-kind");
            failure["requested_host_kind"] =
                String.IsNullOrEmpty(requestedHostKind) ?
                    InputHostOptions.WinFormsTextBoxHostKind :
                    requestedHostKind;
            failure["actual_host_kind"] = "";
            if (!String.IsNullOrEmpty(resultPath))
            {
                ResultJson.WriteFailure(resultPath, failure);
            }
            return SetProcessExit(2);
        }
    }

    private static int RunRealEntry(
        InputHostOptions options,
        Dictionary<string, object> result,
        string userName,
        InputHostStarter startHost,
        InputHostJsonWriter writeResult)
    {
        string guestFailure = RejectNonGuest(options, result, userName);
        if (guestFailure != null)
        {
            SetFailure(result, guestFailure);
            writeResult(options.ResultPath, result);
            return 3;
        }
        if (options.PrepareMicrosoftBopomofo)
        {
            InputLanguage language = null;
            foreach (InputLanguage installed in InputLanguage.InstalledInputLanguages)
            {
                if ((installed.Handle.ToInt64() & 0xffff) == 0x0404)
                {
                    language = installed;
                    break;
                }
            }
            if (language == null)
            {
                throw new InvalidOperationException("Microsoft Bopomofo language missing");
            }
            InputLanguage.CurrentInputLanguage = language;
            NativeGuid service = NativeGuid.FromString(
                "{b115690a-ea02-48d5-a231-e3578d2fdf80}");
            NativeGuid msProfile = NativeGuid.FromString(
                "{b2f9c502-1742-11d4-9790-0080c882687e}");
            int activation = NativeMethods.LkhActivateProfile(
                ref service, 0x0404, ref msProfile, 0x20000000);
            NativeProfileObservation observed = new NativeProfileObservation();
            int read = NativeMethods.LkhReadActiveProfile(ref observed);
            ProfileSnapshot snapshot = ProfileSnapshot.FromNative(observed);
            result["microsoft_preparation"] = new Dictionary<string, object>
            {
                { "activation_hresult", activation },
                { "read_hresult", read },
                { "active_profile", snapshot.ToJson() }
            };
            if (activation != 0 || read != 0 || !snapshot.HasValue ||
                snapshot.ServiceClsid != "{b115690a-ea02-48d5-a231-e3578d2fdf80}" ||
                snapshot.ProfileGuid != "{b2f9c502-1742-11d4-9790-0080c882687e}")
            {
                throw new InvalidOperationException("Microsoft Bopomofo precondition failed");
            }
        }
        return startHost(options, result);
    }

    private static int StartHost(
        InputHostOptions options,
        Dictionary<string, object> result)
    {
        if (options.HostKind ==
            InputHostOptions.WinFormsTextBoxHostKind)
        {
            System.Windows.Forms.Application.EnableVisualStyles();
            System.Windows.Forms.Application
                .SetCompatibleTextRenderingDefault(false);
            InputHostForm form = new InputHostForm(options, result);
            return form.Run();
        }
        if (options.HostKind ==
            InputHostOptions.RichEdit50WHostKind)
        {
            System.Windows.Forms.Application.EnableVisualStyles();
            System.Windows.Forms.Application
                .SetCompatibleTextRenderingDefault(false);
            InputHostRichEditForm form =
                new InputHostRichEditForm(options, result);
            return form.Run();
        }
        if (options.HostKind ==
            InputHostOptions.WpfTextBoxHostKind)
        {
            InputHostWpfSurface surface =
                new InputHostWpfSurface(options, result);
            return surface.Run();
        }
        throw new ArgumentException(
            "Unknown host kind: " + options.HostKind);
    }

    private static int SetProcessExit(int code)
    {
        Environment.ExitCode = code;
        Environment.Exit(code);
        return code;
    }

    private static string RejectNonGuest(
        InputHostOptions options,
        Dictionary<string, object> result,
        string userName)
    {
        result["guest_user"] = userName;
        result["dotnet_os_version_compatibility"] =
            Environment.OSVersion.VersionString;
        result["process_path"] = Process.GetCurrentProcess().MainModule.FileName;
        if (!IsOwnedGuestAccount(userName))
        {
            return "guest_environment_required";
        }
        if (String.IsNullOrEmpty(options.GuestOutputRoot) ||
            !Directory.Exists(options.GuestOutputRoot))
        {
            return "guest_output_root_missing";
        }

        string outputRoot = Path.GetFullPath(options.GuestOutputRoot).TrimEnd('\\') + "\\";
        string executable = Path.GetFullPath(
            Process.GetCurrentProcess().MainModule.FileName);
        string resultFile = Path.GetFullPath(options.ResultPath);
        if (!PathIsUnder(executable, outputRoot) ||
            !PathIsUnder(resultFile, outputRoot))
        {
            return "guest_output_mapping_required";
        }
        return null;
    }

    private static bool PathIsUnder(string path, string rootWithSlash)
    {
        return path.StartsWith(rootWithSlash, StringComparison.OrdinalIgnoreCase);
    }

    private static InputHostOptions Parse(string[] arguments)
    {
        InputHostOptions options = new InputHostOptions();
        for (int index = 0; index < arguments.Length; ++index)
        {
            string argument = arguments[index];
            if (argument == "--contract-only")
            {
                options.ContractOnly = true;
                continue;
            }
            if (argument == "--wpf-focused-view-ready")
            {
                options.WpfFocusedViewReady = true;
                continue;
            }
            if (argument == "--prepare-ms-bopomofo")
            {
                options.PrepareMicrosoftBopomofo = true;
                continue;
            }
            if (!argument.StartsWith("--", StringComparison.Ordinal))
            {
                throw new ArgumentException("Unexpected argument: " + argument);
            }
            if (index + 1 >= arguments.Length)
            {
                throw new ArgumentException("Missing value for " + argument);
            }
            string value = arguments[++index];
            if (argument == "--mode")
            {
                options.Mode = value;
            }
            else if (argument == "--result-path")
            {
                options.ResultPath = value;
            }
            else if (argument == "--expected-dll-sha256")
            {
                options.ExpectedDllSha256 = value;
            }
            else if (argument == "--host-kind")
            {
                options.HostKind = value;
            }
            else if (argument == "--expected-send-count")
            {
                options.ExpectedSendCount = UInt32.Parse(value);
            }
            else if (argument == "--sequence")
            {
                options.Sequence = value;
            }
            else if (argument == "--profile-entry")
            {
                options.ProfileEntry = value;
            }
            else if (argument == "--focus-scenario")
            {
                options.FocusScenario = value;
            }
            else if (argument == "--timeout-ms")
            {
                options.TimeoutMs = Int32.Parse(value);
            }
            else if (argument == "--key-interval-ms")
            {
                options.KeyIntervalMs = Int32.Parse(value);
            }
            else if (argument == "--guest-output-root")
            {
                options.GuestOutputRoot = value;
            }
            else
            {
                throw new ArgumentException("Unknown argument: " + argument);
            }
        }

        if (!InputHostOptions.IsSupportedHostKind(options.HostKind))
        {
            throw new ArgumentException("Unknown host kind: " + options.HostKind);
        }
        if (String.IsNullOrEmpty(options.ResultPath))
        {
            throw new ArgumentException("--result-path is required");
        }
        if (options.ContractOnly)
        {
            return options;
        }
        if (options.Mode != "real")
        {
            throw new ArgumentException("Only --mode real is supported");
        }
        options.ExpectedSequenceText = InputHostOptions.TextForSequence(
            options.Sequence, false);
        if (options.ProfileEntry != "default_or_hotkey" &&
            options.ProfileEntry != "activate_profile_flags_0")
        {
            throw new ArgumentException("Unknown profile entry");
        }
        if (options.FocusScenario != "steady" &&
            options.FocusScenario != "focus_away_back")
        {
            throw new ArgumentException("Unknown focus scenario");
        }
        if (options.HostKind != InputHostOptions.WinFormsTextBoxHostKind &&
            (options.ProfileEntry != "default_or_hotkey" ||
                options.FocusScenario != "steady"))
        {
            throw new ArgumentException(
                "New hosts only support default_or_hotkey and steady");
        }
        if (options.WpfFocusedViewReady &&
            options.HostKind != InputHostOptions.WpfTextBoxHostKind)
        {
            throw new ArgumentException(
                "Focused-view readiness is WPF-only");
        }
        if (!IsLowerSha256(options.ExpectedDllSha256))
        {
            throw new ArgumentException(
                "--expected-dll-sha256 must be 64 lower-case hex characters");
        }
        if (options.ExpectedSendCount !=
            (uint)(KeyStroke.ForSequence(options.Sequence).Count * 2))
        {
            throw new ArgumentException(
                "SendInput count does not match the selected sequence");
        }
        if (options.KeyIntervalMs != 20 && options.KeyIntervalMs != 25 &&
            options.KeyIntervalMs != 40 && options.KeyIntervalMs != 80)
        {
            throw new ArgumentException("Unsupported key interval");
        }
        if (options.TimeoutMs < 1000 || options.TimeoutMs > 600000)
        {
            throw new ArgumentException(
                "--timeout-ms must be between 1000 and 600000");
        }
        options.CapsLockOnAtStart = Control.IsKeyLocked(Keys.CapsLock);
        options.ExpectedSequenceText = InputHostOptions.TextForSequence(
            options.Sequence, options.CapsLockOnAtStart);
        return options;
    }

    private static string FindValue(string[] arguments, string name)
    {
        for (int index = 0; index + 1 < arguments.Length; ++index)
        {
            if (arguments[index] == name)
            {
                return arguments[index + 1];
            }
        }
        return null;
    }

    private static Dictionary<string, object> NewResult(
        InputHostOptions options,
        string mode)
    {
        Dictionary<string, object> result = MinimalResult();
        result["mode"] = mode;
        result["requested_host_kind"] = options.HostKind;
        result["actual_host_kind"] = "";
        result["host_proof"] = new Dictionary<string, object>();
        result["sequence"] = options.Sequence;
        result["profile_entry"] = options.ProfileEntry;
        result["focus_scenario"] = options.FocusScenario;
        result["wpf_readiness_mode"] = options.WpfFocusedViewReady ?
            "focused_view_ready" : "immediate";
        result["key_interval_ms"] = options.KeyIntervalMs;
        result["caps_lock_on_at_start"] = options.CapsLockOnAtStart;
        result["timeout_ms"] = options.TimeoutMs;
        result["expected_text"] = options.ExpectedSequenceText;
        result["actual_text"] = "";
        result["expected_dll_sha256"] = options.ExpectedDllSha256;
        result["actual_dll_path"] = "";
        result["actual_dll_sha256"] = "";
        result["expected_service_clsid"] = InputHostOptions.ExpectedServiceClsid;
        result["actual_service_clsid"] = "";
        result["expected_profile_guid"] = InputHostOptions.ExpectedProfileGuid;
        result["actual_profile_guid"] = "";
        result["expected_language"] = InputHostOptions.ExpectedLanguage;
        result["actual_language"] = 0;
        result["expected_send_count"] = options.ExpectedSendCount;
        result["actual_send_count"] = 0;
        result["timed_out"] = false;
        result["manager"] = new Dictionary<string, object>();
        result["profile"] = new Dictionary<string, object>();
        result["profile_selection"] = new Dictionary<string, object>();
        result["focus"] = new Dictionary<string, object>();
        result["send"] = new Dictionary<string, object>();
        result["routing"] = new Dictionary<string, object>();
        result["loaded_modules"] = new List<object>();
        result["ui_thread_id"] = NativeMethods.GetCurrentThreadId();
        return result;
    }

    private static Dictionary<string, object> MinimalResult()
    {
        Dictionary<string, object> result =
            new Dictionary<string, object>(StringComparer.Ordinal);
        result["schema"] = InputHostOptions.Schema;
        result["run_id"] = Guid.NewGuid().ToString("N");
        result["pid"] = Process.GetCurrentProcess().Id;
        result["outcome"] = "FAIL";
        result["true_os_input"] = "NOT_COVERED";
        result["error_reason"] = "not_completed";
        result["utc_started"] = DateTime.UtcNow.ToString("o");
        return result;
    }

    private static Dictionary<string, object> MinimalFailure(Exception exception)
    {
        Dictionary<string, object> result = MinimalResult();
        result["mode"] = "argument_error";
        result["error_reason"] = "argument_or_startup_error";
        result["exception_type"] = exception.GetType().FullName;
        result["exception_message"] = exception.Message;
        result["exception_stack"] = exception.StackTrace ?? "";
        result["utc_finished"] = DateTime.UtcNow.ToString("o");
        return result;
    }

    private static void SetFailure(
        Dictionary<string, object> result,
        string reason)
    {
        result["outcome"] = "FAIL";
        result["error_reason"] = reason;
        result["utc_finished"] = DateTime.UtcNow.ToString("o");
    }

    private static int RunContracts(InputHostOptions options)
    {
        Dictionary<string, object> result = MinimalResult();
        result["mode"] = "contract_only";
        result["true_os_input"] = "NOT_COVERED";
        result["requested_host_kind"] = options.HostKind;
        result["actual_host_kind"] = "";
        result["host_proof"] = new Dictionary<string, object>();
        List<object> tests = new List<object>();

        ContractIdentity valid = ContractIdentity.Valid();
        bool allPassed = true;
        allPassed &= AddContract(
            tests,
            "accept_complete_identity",
            true,
            valid);

        ContractIdentity missingDll = valid.Clone();
        missingDll.ActualDllPath = "";
        missingDll.ActualDllSha256 = "";
        allPassed &= AddContract(
            tests,
            "reject_missing_dll",
            false,
            missingDll);

        ContractIdentity missingProfile = valid.Clone();
        missingProfile.ActualProfileGuid = "";
        allPassed &= AddContract(
            tests,
            "reject_missing_profile",
            false,
            missingProfile);

        ContractIdentity missingFocus = valid.Clone();
        missingFocus.EditorFocused = false;
        allPassed &= AddContract(
            tests,
            "reject_missing_focus",
            false,
            missingFocus);

        ContractIdentity missingSendData = valid.Clone();
        missingSendData.ActualSendCount = 17;
        allPassed &= AddContract(
            tests,
            "reject_missing_send_data",
            false,
            missingSendData);

        ContractIdentity timeout = valid.Clone();
        timeout.TimedOut = true;
        timeout.ErrorReason = "readiness_timeout";
        allPassed &= AddContract(
            tests,
            "reject_timeout",
            false,
            timeout);

        ContractIdentity failedActivation = valid.Clone();
        failedActivation.RequiresProfileActivationSOk = true;
        failedActivation.ProfileActivationHresult = 1;
        allPassed &= AddContract(
            tests,
            "reject_activate_profile_s_false",
            false,
            failedActivation);

        ContractIdentity missingFocusAway = valid.Clone();
        missingFocusAway.RequiresFocusAway = true;
        missingFocusAway.FocusAwayObserved = false;
        allPassed &= AddContract(
            tests,
            "reject_unobserved_focus_away",
            false,
            missingFocusAway);

        allPassed &= AddProfileSelectionContract(
            tests,
            "normal_profile_selection_wrong_foreground_guard");
        allPassed &= AddProfileSelectionContract(
            tests,
            "normal_profile_selection_no_focus_guard");
        allPassed &= AddProfileSelectionContract(
            tests,
            "normal_profile_selection_non_real_guard");
        allPassed &= AddProfileSelectionContract(
            tests,
            "normal_profile_selection_non_sandbox_guard");
        allPassed &= AddProfileSelectionContract(
            tests,
            "normal_profile_selection_held_modifier_guard");
        allPassed &= AddProfileSelectionContract(
            tests,
            "normal_profile_selection_already_selected_guard");
        allPassed &= AddProfileSelectionContract(
            tests,
            "normal_profile_selection_wrong_profile_guard");
        allPassed &= AddProfileSelectionContract(
            tests,
            "normal_profile_selection_partial_send_guard");
        allPassed &= AddProfileSelectionContract(
            tests,
            "normal_profile_selection_exhaustion_guard");
        allPassed &= AddProfileSelectionContract(
            tests,
            "normal_profile_selection_scripted_target_guard");

        allPassed &= AddHostKindContract(
            tests,
            "host_kind_default_is_ordinary");
        allPassed &= AddHostKindContract(
            tests,
            "host_kind_accepts_supported_values");
        allPassed &= AddHostKindContract(
            tests,
            "host_kind_rejects_unknown");
        allPassed &= AddHostKindContract(
            tests,
            "wpf_focused_view_mode_and_abi");

        allPassed &= AddGuestAccountContract(
            tests,
            "synthetic_guest_account_passes_guards");
        allPassed &= AddGuestAccountContract(
            tests,
            "malformed_and_non_test_guest_accounts_rejected");

        allPassed &= AddNonGuestHostContract(
            tests,
            "non_guest_ordinary_rejected_before_host_creation",
            InputHostOptions.WinFormsTextBoxHostKind);
        allPassed &= AddNonGuestHostContract(
            tests,
            "non_guest_richedit_rejected_before_host_creation",
            InputHostOptions.RichEdit50WHostKind);
        allPassed &= AddNonGuestHostContract(
            tests,
            "non_guest_wpf_rejected_before_host_creation",
            InputHostOptions.WpfTextBoxHostKind);

        InputHostOptions hostOptions = new InputHostOptions();
        Dictionary<string, object> hostResult =
            NewResult(hostOptions, "control_contract");
        InputHostForm controlForm =
            new InputHostForm(hostOptions, hostResult);
        TextBox control =
            controlForm.Controls["ordinary_text_box"] as TextBox;
        bool hiddenClickGuard = false;
        if (control != null)
        {
            control.Visible = false;
            uint processId =
                (uint)Process.GetCurrentProcess().Id;
            FocusClickTargetSafety hiddenSafety =
                FocusClickTargetSafety.Assess(
                    true,
                    control.Visible,
                    false,
                    control.Width,
                    control.Height,
                    true,
                    IntPtr.Zero,
                    IntPtr.Zero,
                    processId,
                    processId);
            hiddenClickGuard =
                !hiddenSafety.CanSend &&
                hiddenSafety.Reason == "editor_not_visible";
        }
        bool controlPassed =
            control != null &&
            control.GetType() == typeof(TextBox) &&
            controlForm.EditorImeModeConfiguration ==
                System.Windows.Forms.ImeMode.Inherit &&
            controlForm.ParentImeModeConfiguration ==
                System.Windows.Forms.ImeMode.Inherit &&
            hostResult.ContainsKey("routing") &&
            hostResult["routing"] is Dictionary<string, object> &&
            hiddenClickGuard;
        controlForm.Dispose();
        Dictionary<string, object> controlRow =
            new Dictionary<string, object>(StringComparer.Ordinal);
        controlRow["name"] = "ordinary_textbox_ime_inherit";
        controlRow["expected_accepted"] = true;
        controlRow["actual_accepted"] = controlPassed;
        controlRow["passed"] = controlPassed;
        tests.Add(controlRow);
        allPassed &= controlPassed;

        allPassed &= AddHostProofContract(
            tests,
            "richedit_name_without_native_proof_rejected");
        allPassed &= AddHostProofContract(
            tests,
            "richedit_wrong_class_or_missing_ctf_readback_rejected");
        allPassed &= AddHostProofContract(
            tests,
            "wpf_name_without_window_textbox_proof_rejected");
        allPassed &= AddHostProofContract(
            tests,
            "wpf_native_focus_without_actual_editor_focus_rejected");
        allPassed &= AddHostProofContract(
            tests,
            "wpf_startup_allows_pending_focus");
        allPassed &= AddHostProofContract(
            tests,
            "wpf_startup_rejects_invalid_structure");
        allPassed &= AddHostProofContract(
            tests,
            "requested_actual_host_mismatch_rejected");

        allPassed &= AddPostResultTeardownContract(
            tests,
            "post_result_teardown_once_after_result_close");
        allPassed &= AddPostResultTeardownContract(
            tests,
            "post_result_teardown_absent_manager");
        allPassed &= AddPostResultTeardownContract(
            tests,
            "post_result_teardown_failure_separate");
        allPassed &= AddPostResultTeardownContract(
            tests,
            "post_result_teardown_skips_test_mode");
        allPassed &= AddWpfFrameworkTeardownContract(
            tests,
            "wpf_framework_owns_tsf_teardown");
        allPassed &= AddPostResultFailurePreservesPrimaryContract(
            tests,
            "post_result_failure_preserves_primary",
            options.ResultPath);

        allPassed &= AddForegroundObservationContract(
            tests,
            "foreground_observation_s_ok_clsid");
        allPassed &= AddForegroundObservationContract(
            tests,
            "foreground_observation_s_false_none");
        allPassed &= AddForegroundObservationContract(
            tests,
            "foreground_observation_failure_recorded");
        allPassed &= AddForegroundObservationContract(
            tests,
            "foreground_observation_once");
        allPassed &= AddForegroundObservationContract(
            tests,
            "foreground_observation_failure_does_not_gate_readiness");

        result["tests"] = tests;
        result["test_count"] = tests.Count;
        result["outcome"] = allPassed ? "PASS" : "FAIL";
        result["error_reason"] = allPassed ? null : "contract_failed";
        result["utc_finished"] = DateTime.UtcNow.ToString("o");
        ResultJson.Write(options.ResultPath, result);
        return allPassed ? 0 : 1;
    }

    private static bool AddHostKindContract(
        List<object> tests,
        string name)
    {
        bool passed = false;
        Dictionary<string, object> evidence =
            new Dictionary<string, object>(StringComparer.Ordinal);

        if (name == "host_kind_default_is_ordinary")
        {
            InputHostOptions options = Parse(new string[] {
                "--contract-only",
                "--result-path",
                "host-kind-contract.json"
            });
            passed =
                options.HostKind ==
                    InputHostOptions.WinFormsTextBoxHostKind &&
                options.Mode == "real" &&
                options.ExpectedDllSha256 == "" &&
                options.ExpectedSendCount == 18 &&
                options.Sequence == "basic" &&
                options.ProfileEntry == "default_or_hotkey" &&
                options.FocusScenario == "steady" &&
                options.TimeoutMs == 15000 &&
                options.GuestOutputRoot == "";
            evidence["host_kind"] = options.HostKind;
        }
        else if (name == "host_kind_accepts_supported_values")
        {
            string[] supported = new string[] {
                InputHostOptions.WinFormsTextBoxHostKind,
                InputHostOptions.RichEdit50WHostKind,
                InputHostOptions.WpfTextBoxHostKind
            };
            passed = true;
            List<object> parsed = new List<object>();
            foreach (string hostKind in supported)
            {
                InputHostOptions options = Parse(new string[] {
                    "--contract-only",
                    "--result-path",
                    "host-kind-contract.json",
                    "--host-kind",
                    hostKind
                });
                bool exact = options.HostKind == hostKind;
                passed &= exact;
                parsed.Add(options.HostKind);
            }
            evidence["parsed_host_kinds"] = parsed;
        }
        else if (name == "host_kind_rejects_unknown")
        {
            bool unknownRejected = false;
            try
            {
                Parse(new string[] {
                    "--contract-only",
                    "--result-path",
                    "host-kind-contract.json",
                    "--host-kind",
                    "unknown_editor"
                });
            }
            catch (ArgumentException)
            {
                unknownRejected = true;
            }

            bool missingRejected = false;
            try
            {
                Parse(new string[] {
                    "--contract-only",
                    "--result-path",
                    "host-kind-contract.json",
                    "--host-kind"
                });
            }
            catch (ArgumentException)
            {
                missingRejected = true;
            }
            passed = unknownRejected && missingRejected;
            evidence["unknown_rejected"] = unknownRejected;
            evidence["missing_value_rejected"] = missingRejected;
        }
        else if (name == "wpf_focused_view_mode_and_abi")
        {
            InputHostOptions immediate = Parse(new string[] {
                "--contract-only", "--result-path", "mode-contract.json",
                "--host-kind", "wpf_textbox"
            });
            InputHostOptions ready = Parse(new string[] {
                "--contract-only", "--result-path", "mode-contract.json",
                "--host-kind", "wpf_textbox",
                "--wpf-focused-view-ready"
            });
            bool otherHostRejected = false;
            try
            {
                Parse(new string[] {
                    "--result-path", "mode-contract.json",
                    "--expected-dll-sha256", new string('a', 64),
                    "--wpf-focused-view-ready"
                });
            }
            catch (ArgumentException)
            {
                otherHostRejected = true;
            }
            bool abi = IntPtr.Size == 8 &&
                Marshal.SizeOf(typeof(NativeFocusedViewObservation)) == 64 &&
                Marshal.OffsetOf(typeof(NativeFocusedViewObservation),
                    "WindowHandle").ToInt32() == 40 &&
                Marshal.OffsetOf(typeof(NativeFocusedViewObservation),
                    "DocumentIdentity").ToInt32() == 48 &&
                Marshal.OffsetOf(typeof(NativeFocusedViewObservation),
                    "ContextIdentity").ToInt32() == 56;
            passed = !immediate.WpfFocusedViewReady &&
                ready.WpfFocusedViewReady &&
                NewResult(immediate, "control_contract")[
                    "wpf_readiness_mode"].ToString() == "immediate" &&
                NewResult(ready, "control_contract")[
                    "wpf_readiness_mode"].ToString() ==
                    "focused_view_ready" &&
                otherHostRejected && abi;
            evidence["non_wpf_rejected"] = otherHostRejected;
            evidence["x64_abi_valid"] = abi;
        }
        else
        {
            throw new ArgumentException("Unknown host-kind contract");
        }

        Dictionary<string, object> row =
            new Dictionary<string, object>(StringComparer.Ordinal);
        row["name"] = name;
        row["expected_accepted"] = true;
        row["actual_accepted"] = passed;
        row["passed"] = passed;
        row["failure_reason"] =
            passed ? null : "host_kind_contract_failed";
        row["evidence"] = evidence;
        tests.Add(row);
        return passed;
    }

    private static bool AddGuestAccountContract(
        List<object> tests,
        string name)
    {
        bool expectedAccepted;
        string[] userNames;
        if (name == "synthetic_guest_account_passes_guards")
        {
            expectedAccepted = true;
            userNames = new string[] { "LKDWF_5ff8c88c" };
        }
        else if (name == "malformed_and_non_test_guest_accounts_rejected")
        {
            expectedAccepted = false;
            userNames = new string[] {
                null,
                "",
                "ordinary_host_user",
                "wdagutilityaccount",
                "WDAGUtilityAccount_extra",
                "LKDWF_",
                "LKDWF_5ff8c88",
                "LKDWF_5ff8c88cc",
                "LKDWF_5FF8C88C",
                "LKDWF_5ff8c88g",
                "lkdwf_5ff8c88c",
                "LKDWF_5ff8c88c_extra"
            };
        }
        else
        {
            throw new ArgumentException("Unknown guest-account contract");
        }

        bool passed = true;
        bool actualAccepted = false;
        List<object> accountEvidence = new List<object>();
        foreach (string userName in userNames)
        {
            InputHostOptions options = new InputHostOptions();
            options.ResultPath = "unused-guest-account-result.json";
            Dictionary<string, object> hostResult =
                NewResult(options, "control_contract");
            string hostFailure =
                RejectNonGuest(options, hostResult, userName);

            ProfileSelectionContractState state =
                new ProfileSelectionContractState();
            state.UserName = userName;
            state.Profiles.Add(
                ProfileSelectionContractState.ExpectedProfile());
            NormalProfileSelection selection =
                new NormalProfileSelection(
                    state.Mode,
                    "default_or_hotkey",
                    state.UserName,
                    state.ObserveProfile,
                    state.IsHeld,
                    state.Send);
            ProfileSelectionDecision decision = selection.Advance(
                new FocusSnapshot(
                    "foreground", "editor", "top", true, true),
                state.ObserveProfile(),
                0,
                5000);

            bool hostAccepted =
                hostFailure != "guest_environment_required";
            bool profileAccepted =
                decision.ErrorReason !=
                    "profile_selection_guest_environment_required";
            bool hostPassed = expectedAccepted ?
                hostFailure == "guest_output_root_missing" :
                hostFailure == "guest_environment_required";
            bool profilePassed = expectedAccepted ?
                decision.CorpusAllowed && !decision.Terminal :
                !decision.CorpusAllowed && decision.Terminal &&
                    decision.ErrorReason ==
                        "profile_selection_guest_environment_required";
            bool accountPassed = hostPassed &&
                profilePassed &&
                state.PrimarySendCalls == 0 &&
                state.CleanupSendCalls == 0;
            passed &= accountPassed;
            actualAccepted |= hostAccepted || profileAccepted;

            Dictionary<string, object> row =
                new Dictionary<string, object>(
                    StringComparer.Ordinal);
            row["user_name"] = userName;
            row["host_account_accepted"] = hostAccepted;
            row["host_failure"] = hostFailure;
            row["profile_account_accepted"] = profileAccepted;
            row["profile_corpus_allowed"] =
                decision.CorpusAllowed;
            row["profile_terminal"] = decision.Terminal;
            row["profile_error_reason"] = decision.ErrorReason;
            row["passed"] = accountPassed;
            accountEvidence.Add(row);
        }

        Dictionary<string, object> evidence =
            new Dictionary<string, object>(StringComparer.Ordinal);
        evidence["accounts"] = accountEvidence;
        Dictionary<string, object> result =
            new Dictionary<string, object>(StringComparer.Ordinal);
        result["name"] = name;
        result["expected_accepted"] = expectedAccepted;
        result["actual_accepted"] = actualAccepted;
        result["passed"] = passed;
        result["failure_reason"] =
            passed ? null : "guest_account_contract_failed";
        result["evidence"] = evidence;
        tests.Add(result);
        return passed;
    }

    private static bool AddNonGuestHostContract(
        List<object> tests,
        string name,
        string hostKind)
    {
        InputHostOptions options = new InputHostOptions();
        options.Mode = "real";
        options.HostKind = hostKind;
        options.ResultPath = "unused-non-guest-result.json";
        options.ExpectedDllSha256 = new string('a', 64);
        Dictionary<string, object> result = NewResult(options, "real");
        HostStartContractState state = new HostStartContractState();

        int exitCode = RunRealEntry(
            options,
            result,
            "ordinary_host_user",
            state.Start,
            state.Write);
        bool passed =
            exitCode == 3 &&
            result["outcome"].ToString() == "FAIL" &&
            result["error_reason"].ToString() ==
                "guest_environment_required" &&
            result["true_os_input"].ToString() == "NOT_COVERED" &&
            result["requested_host_kind"].ToString() == hostKind &&
            result["actual_host_kind"].ToString() == "" &&
            state.FactoryCreationCount == 0 &&
            state.UiRunCount == 0 &&
            state.SendInputCount == 0 &&
            state.ResultWriteCount == 1;

        Dictionary<string, object> evidence =
            new Dictionary<string, object>(StringComparer.Ordinal);
        evidence["exit_code"] = exitCode;
        evidence["error_reason"] = result["error_reason"];
        evidence["factory_creation_count"] = state.FactoryCreationCount;
        evidence["ui_run_count"] = state.UiRunCount;
        evidence["send_input_count"] = state.SendInputCount;
        evidence["result_write_count"] = state.ResultWriteCount;
        Dictionary<string, object> row =
            new Dictionary<string, object>(StringComparer.Ordinal);
        row["name"] = name;
        row["expected_accepted"] = false;
        row["actual_accepted"] = state.FactoryCreationCount != 0;
        row["passed"] = passed;
        row["failure_reason"] =
            passed ? null : "host_started_before_guest_guard_rejected";
        row["evidence"] = evidence;
        tests.Add(row);
        return passed;
    }

    private static bool AddHostProofContract(
        List<object> tests,
        string name)
    {
        bool negativeRejected = true;
        bool positiveAccepted = false;
        Dictionary<string, object> evidence =
            new Dictionary<string, object>(StringComparer.Ordinal);

        if (name == "richedit_name_without_native_proof_rejected")
        {
            HostRuntimeProof labelOnly = new HostRuntimeProof();
            labelOnly.ActualHostKind =
                InputHostOptions.RichEdit50WHostKind;
            bool labelRejected =
                !HostProofAcceptance.Evaluate(
                    InputHostOptions.RichEdit50WHostKind,
                    labelOnly);
            negativeRejected = labelRejected;
            positiveAccepted = HostProofAcceptance.Evaluate(
                InputHostOptions.RichEdit50WHostKind,
                HostRuntimeProof.SyntheticValidRichEdit50W());
            evidence["label_without_native_proof_rejected"] = labelRejected;
        }
        else if (name ==
            "richedit_wrong_class_or_missing_ctf_readback_rejected")
        {
            HostRuntimeProof valid =
                HostRuntimeProof.SyntheticValidRichEdit50W();
            HostRuntimeProof wrongClass = valid.Clone();
            wrongClass.NativeClassName = "Edit";
            HostRuntimeProof missingClassReadback = valid.Clone();
            missingClassReadback.NativeClassReadbackPresent = false;
            HostRuntimeProof missingStyleReadback = valid.Clone();
            missingStyleReadback.EditStyleReadbackPresent = false;
            HostRuntimeProof absentCtfBit = valid.Clone();
            absentCtfBit.EditStyleReadbackHasSesUseCtf = false;
            HostRuntimeProof wrongStyleMask = valid.Clone();
            wrongStyleMask.EditStyleWriteUsesOnlySesUseCtf = false;
            HostRuntimeProof missingSystemModule = valid.Clone();
            missingSystemModule.RichEditSystemModuleLoaded = false;
            missingSystemModule.RichEditSystemModulePath = "";
            HostRuntimeProof missingNativeHwnd = valid.Clone();
            missingNativeHwnd.RichEditNativeHwndPresent = false;

            bool wrongClassRejected =
                !HostProofAcceptance.Evaluate(
                    InputHostOptions.RichEdit50WHostKind,
                    wrongClass);
            bool missingClassRejected =
                !HostProofAcceptance.Evaluate(
                    InputHostOptions.RichEdit50WHostKind,
                    missingClassReadback);
            bool missingStyleRejected =
                !HostProofAcceptance.Evaluate(
                    InputHostOptions.RichEdit50WHostKind,
                    missingStyleReadback);
            bool absentCtfRejected =
                !HostProofAcceptance.Evaluate(
                    InputHostOptions.RichEdit50WHostKind,
                    absentCtfBit);
            bool wrongStyleMaskRejected =
                !HostProofAcceptance.Evaluate(
                    InputHostOptions.RichEdit50WHostKind,
                    wrongStyleMask);
            bool missingSystemModuleRejected =
                !HostProofAcceptance.Evaluate(
                    InputHostOptions.RichEdit50WHostKind,
                    missingSystemModule);
            bool missingNativeHwndRejected =
                !HostProofAcceptance.Evaluate(
                    InputHostOptions.RichEdit50WHostKind,
                    missingNativeHwnd);
            negativeRejected =
                wrongClassRejected &&
                missingClassRejected &&
                missingStyleRejected &&
                absentCtfRejected &&
                wrongStyleMaskRejected &&
                missingSystemModuleRejected &&
                missingNativeHwndRejected;
            positiveAccepted = HostProofAcceptance.Evaluate(
                InputHostOptions.RichEdit50WHostKind,
                valid);
            evidence["wrong_class_rejected"] = wrongClassRejected;
            evidence["missing_class_readback_rejected"] =
                missingClassRejected;
            evidence["missing_style_readback_rejected"] =
                missingStyleRejected;
            evidence["absent_ses_usectf_rejected"] = absentCtfRejected;
            evidence["nonexclusive_ses_usectf_mask_rejected"] =
                wrongStyleMaskRejected;
            evidence["missing_system_msftedit_rejected"] =
                missingSystemModuleRejected;
            evidence["missing_native_hwnd_rejected"] =
                missingNativeHwndRejected;
        }
        else if (name ==
            "wpf_name_without_window_textbox_proof_rejected")
        {
            HostRuntimeProof labelOnly = new HostRuntimeProof();
            labelOnly.ActualHostKind =
                InputHostOptions.WpfTextBoxHostKind;
            HostRuntimeProof valid =
                HostRuntimeProof.SyntheticValidWpfTextBox();
            HostRuntimeProof missingApplication = valid.Clone();
            missingApplication.WpfApplicationExact = false;
            HostRuntimeProof missingWindow = valid.Clone();
            missingWindow.WpfWindowExact = false;
            HostRuntimeProof missingTextBox = valid.Clone();
            missingTextBox.WpfTextBoxExact = false;
            HostRuntimeProof interopWrapper = valid.Clone();
            interopWrapper.WpfInteropWrapperPresent = true;

            bool labelRejected =
                !HostProofAcceptance.Evaluate(
                    InputHostOptions.WpfTextBoxHostKind,
                    labelOnly);
            bool missingApplicationRejected =
                !HostProofAcceptance.Evaluate(
                    InputHostOptions.WpfTextBoxHostKind,
                    missingApplication);
            bool missingWindowRejected =
                !HostProofAcceptance.Evaluate(
                    InputHostOptions.WpfTextBoxHostKind,
                    missingWindow);
            bool missingTextBoxRejected =
                !HostProofAcceptance.Evaluate(
                    InputHostOptions.WpfTextBoxHostKind,
                    missingTextBox);
            bool interopRejected =
                !HostProofAcceptance.Evaluate(
                    InputHostOptions.WpfTextBoxHostKind,
                    interopWrapper);
            negativeRejected =
                labelRejected &&
                missingApplicationRejected &&
                missingWindowRejected &&
                missingTextBoxRejected &&
                interopRejected;
            positiveAccepted = HostProofAcceptance.Evaluate(
                InputHostOptions.WpfTextBoxHostKind,
                valid);
            evidence["label_without_objects_rejected"] = labelRejected;
            evidence["missing_application_rejected"] =
                missingApplicationRejected;
            evidence["missing_window_rejected"] = missingWindowRejected;
            evidence["missing_textbox_rejected"] = missingTextBoxRejected;
            evidence["interop_wrapper_rejected"] = interopRejected;
        }
        else if (name ==
            "wpf_native_focus_without_actual_editor_focus_rejected")
        {
            HostRuntimeProof nativeOnly =
                HostRuntimeProof.SyntheticValidWpfTextBox();
            nativeOnly.WpfNativeForegroundOwnsWindow = true;
            nativeOnly.WpfEditorIsKeyboardFocusedElement = false;
            nativeOnly.WpfEditorIsKeyboardFocused = false;
            HostRuntimeProof missingFocusedElement =
                HostRuntimeProof.SyntheticValidWpfTextBox();
            missingFocusedElement.WpfEditorIsKeyboardFocusedElement = false;
            HostRuntimeProof missingIsKeyboardFocused =
                HostRuntimeProof.SyntheticValidWpfTextBox();
            missingIsKeyboardFocused.WpfEditorIsKeyboardFocused = false;
            bool nativeOnlyRejected =
                !HostProofAcceptance.Evaluate(
                    InputHostOptions.WpfTextBoxHostKind,
                    nativeOnly);
            bool focusedElementRejected =
                !HostProofAcceptance.Evaluate(
                    InputHostOptions.WpfTextBoxHostKind,
                    missingFocusedElement);
            bool keyboardFocusedRejected =
                !HostProofAcceptance.Evaluate(
                    InputHostOptions.WpfTextBoxHostKind,
                    missingIsKeyboardFocused);
            negativeRejected =
                nativeOnlyRejected &&
                focusedElementRejected &&
                keyboardFocusedRejected;
            positiveAccepted = HostProofAcceptance.Evaluate(
                InputHostOptions.WpfTextBoxHostKind,
                HostRuntimeProof.SyntheticValidWpfTextBox());
            evidence["native_foreground_only_rejected"] =
                nativeOnlyRejected;
            evidence["missing_keyboard_focused_element_rejected"] =
                focusedElementRejected;
            evidence["missing_is_keyboard_focused_rejected"] =
                keyboardFocusedRejected;
        }
        else if (name == "wpf_startup_allows_pending_focus")
        {
            HostRuntimeProof allPending =
                HostRuntimeProof.SyntheticValidWpfTextBox();
            allPending.WpfEditorIsKeyboardFocusedElement = false;
            allPending.WpfEditorIsKeyboardFocused = false;
            allPending.WpfNativeForegroundOwnsWindow = false;
            HostRuntimeProof pendingFocusedElement =
                HostRuntimeProof.SyntheticValidWpfTextBox();
            pendingFocusedElement.WpfEditorIsKeyboardFocusedElement = false;
            HostRuntimeProof pendingKeyboardFocus =
                HostRuntimeProof.SyntheticValidWpfTextBox();
            pendingKeyboardFocus.WpfEditorIsKeyboardFocused = false;
            HostRuntimeProof pendingForeground =
                HostRuntimeProof.SyntheticValidWpfTextBox();
            pendingForeground.WpfNativeForegroundOwnsWindow = false;

            bool allPendingAllowed = HostProofAcceptance.EvaluateStartup(
                InputHostOptions.WpfTextBoxHostKind,
                allPending);
            bool focusedElementPendingAllowed =
                HostProofAcceptance.EvaluateStartup(
                    InputHostOptions.WpfTextBoxHostKind,
                    pendingFocusedElement);
            bool keyboardFocusPendingAllowed =
                HostProofAcceptance.EvaluateStartup(
                    InputHostOptions.WpfTextBoxHostKind,
                    pendingKeyboardFocus);
            bool foregroundPendingAllowed =
                HostProofAcceptance.EvaluateStartup(
                    InputHostOptions.WpfTextBoxHostKind,
                    pendingForeground);
            bool finalRejectsPending = !HostProofAcceptance.Evaluate(
                InputHostOptions.WpfTextBoxHostKind,
                allPending);

            negativeRejected =
                allPendingAllowed &&
                focusedElementPendingAllowed &&
                keyboardFocusPendingAllowed &&
                foregroundPendingAllowed &&
                finalRejectsPending;
            positiveAccepted = negativeRejected;
            evidence["all_focus_pending_startup_allowed"] =
                allPendingAllowed;
            evidence["focused_element_pending_startup_allowed"] =
                focusedElementPendingAllowed;
            evidence["keyboard_focus_pending_startup_allowed"] =
                keyboardFocusPendingAllowed;
            evidence["foreground_pending_startup_allowed"] =
                foregroundPendingAllowed;
            evidence["pending_focus_rejected_at_final_evaluation"] =
                finalRejectsPending;
        }
        else if (name == "wpf_startup_rejects_invalid_structure")
        {
            HostRuntimeProof valid =
                HostRuntimeProof.SyntheticValidWpfTextBox();
            HostRuntimeProof applicationNotRunning = valid.Clone();
            applicationNotRunning.WpfApplicationRunObserved = false;
            HostRuntimeProof wrongApplication = valid.Clone();
            wrongApplication.WpfApplicationExact = false;
            HostRuntimeProof wrongWindow = valid.Clone();
            wrongWindow.WpfWindowExact = false;
            HostRuntimeProof wrongTextBox = valid.Clone();
            wrongTextBox.WpfTextBoxExact = false;
            HostRuntimeProof wrongDispatcher = valid.Clone();
            wrongDispatcher.WpfDispatcherTimerOnWindowDispatcher = false;
            HostRuntimeProof wrongInterval = valid.Clone();
            wrongInterval.WpfDispatcherTimerIntervalMs = 24;
            HostRuntimeProof missingHwndSource = valid.Clone();
            missingHwndSource.WpfHwndSourcePresent = false;
            HostRuntimeProof missingHwndSourceHandle = valid.Clone();
            missingHwndSourceHandle.WpfHwndSourceHandle = "";
            HostRuntimeProof interopWrapper = valid.Clone();
            interopWrapper.WpfInteropWrapperPresent = true;

            bool applicationNotRunningRejected =
                !HostProofAcceptance.EvaluateStartup(
                    InputHostOptions.WpfTextBoxHostKind,
                    applicationNotRunning);
            bool wrongApplicationRejected =
                !HostProofAcceptance.EvaluateStartup(
                    InputHostOptions.WpfTextBoxHostKind,
                    wrongApplication);
            bool wrongWindowRejected =
                !HostProofAcceptance.EvaluateStartup(
                    InputHostOptions.WpfTextBoxHostKind,
                    wrongWindow);
            bool wrongTextBoxRejected =
                !HostProofAcceptance.EvaluateStartup(
                    InputHostOptions.WpfTextBoxHostKind,
                    wrongTextBox);
            bool wrongDispatcherRejected =
                !HostProofAcceptance.EvaluateStartup(
                    InputHostOptions.WpfTextBoxHostKind,
                    wrongDispatcher);
            bool wrongIntervalRejected =
                !HostProofAcceptance.EvaluateStartup(
                    InputHostOptions.WpfTextBoxHostKind,
                    wrongInterval);
            bool missingHwndSourceRejected =
                !HostProofAcceptance.EvaluateStartup(
                    InputHostOptions.WpfTextBoxHostKind,
                    missingHwndSource);
            bool missingHwndSourceHandleRejected =
                !HostProofAcceptance.EvaluateStartup(
                    InputHostOptions.WpfTextBoxHostKind,
                    missingHwndSourceHandle);
            bool interopWrapperRejected =
                !HostProofAcceptance.EvaluateStartup(
                    InputHostOptions.WpfTextBoxHostKind,
                    interopWrapper);
            bool validFullyFocusedAccepted =
                HostProofAcceptance.Evaluate(
                    InputHostOptions.WpfTextBoxHostKind,
                    valid);
            HostRuntimeProof missingFocusedElement = valid.Clone();
            missingFocusedElement.WpfEditorIsKeyboardFocusedElement = false;
            HostRuntimeProof missingKeyboardFocus = valid.Clone();
            missingKeyboardFocus.WpfEditorIsKeyboardFocused = false;
            HostRuntimeProof missingForeground = valid.Clone();
            missingForeground.WpfNativeForegroundOwnsWindow = false;
            bool missingFocusedElementRejected =
                !HostProofAcceptance.Evaluate(
                    InputHostOptions.WpfTextBoxHostKind,
                    missingFocusedElement);
            bool missingKeyboardFocusRejected =
                !HostProofAcceptance.Evaluate(
                    InputHostOptions.WpfTextBoxHostKind,
                    missingKeyboardFocus);
            bool missingForegroundRejected =
                !HostProofAcceptance.Evaluate(
                    InputHostOptions.WpfTextBoxHostKind,
                    missingForeground);

            negativeRejected =
                applicationNotRunningRejected &&
                wrongApplicationRejected &&
                wrongWindowRejected &&
                wrongTextBoxRejected &&
                wrongDispatcherRejected &&
                wrongIntervalRejected &&
                missingHwndSourceRejected &&
                missingHwndSourceHandleRejected &&
                interopWrapperRejected &&
                validFullyFocusedAccepted &&
                missingFocusedElementRejected &&
                missingKeyboardFocusRejected &&
                missingForegroundRejected;
            positiveAccepted = negativeRejected;
            evidence["application_not_running_rejected"] =
                applicationNotRunningRejected;
            evidence["wrong_application_rejected"] =
                wrongApplicationRejected;
            evidence["wrong_window_rejected"] = wrongWindowRejected;
            evidence["wrong_textbox_rejected"] = wrongTextBoxRejected;
            evidence["wrong_dispatcher_rejected"] =
                wrongDispatcherRejected;
            evidence["wrong_timer_interval_rejected"] =
                wrongIntervalRejected;
            evidence["missing_hwnd_source_rejected"] =
                missingHwndSourceRejected;
            evidence["missing_hwnd_source_handle_rejected"] =
                missingHwndSourceHandleRejected;
            evidence["interop_wrapper_rejected"] =
                interopWrapperRejected;
            evidence["valid_fully_focused_accepted"] =
                validFullyFocusedAccepted;
            evidence["missing_focused_element_rejected_final"] =
                missingFocusedElementRejected;
            evidence["missing_keyboard_focus_rejected_final"] =
                missingKeyboardFocusRejected;
            evidence["missing_foreground_rejected_final"] =
                missingForegroundRejected;
        }
        else if (name == "requested_actual_host_mismatch_rejected")
        {
            HostRuntimeProof ordinary =
                HostRuntimeProof.SyntheticValidWinFormsTextBox();
            bool wpfMismatchRejected =
                !HostProofAcceptance.Evaluate(
                    InputHostOptions.WpfTextBoxHostKind,
                    ordinary);
            bool richEditMismatchRejected =
                !HostProofAcceptance.Evaluate(
                    InputHostOptions.RichEdit50WHostKind,
                    ordinary);
            bool ordinaryAccepted =
                HostProofAcceptance.Evaluate(
                    InputHostOptions.WinFormsTextBoxHostKind,
                    ordinary);
            negativeRejected =
                wpfMismatchRejected &&
                richEditMismatchRejected &&
                ordinaryAccepted;
            positiveAccepted =
                HostProofAcceptance.Evaluate(
                    InputHostOptions.RichEdit50WHostKind,
                    HostRuntimeProof.SyntheticValidRichEdit50W()) &&
                HostProofAcceptance.Evaluate(
                    InputHostOptions.WpfTextBoxHostKind,
                    HostRuntimeProof.SyntheticValidWpfTextBox());
            evidence["wpf_request_with_ordinary_actual_rejected"] =
                wpfMismatchRejected;
            evidence["richedit_request_with_ordinary_actual_rejected"] =
                richEditMismatchRejected;
            evidence["ordinary_actual_accepted"] = ordinaryAccepted;
        }
        else
        {
            throw new ArgumentException("Unknown host-proof contract");
        }

        bool passed = negativeRejected && positiveAccepted;
        evidence["positive_synthetic_proof_accepted"] = positiveAccepted;
        Dictionary<string, object> row =
            new Dictionary<string, object>(StringComparer.Ordinal);
        row["name"] = name;
        row["expected_accepted"] = true;
        row["actual_accepted"] = positiveAccepted;
        row["passed"] = passed;
        row["failure_reason"] = passed ? null :
            (name == "wpf_startup_allows_pending_focus" ?
                "wpf_startup_rejected_pending_focus" :
                (positiveAccepted ?
                    "negative_host_proof_accepted" :
                    "positive_synthetic_host_proof_rejected"));
        row["evidence"] = evidence;
        tests.Add(row);
        return passed;
    }

    private sealed class HostStartContractState
    {
        internal int FactoryCreationCount;
        internal int UiRunCount;
        internal int SendInputCount;
        internal int ResultWriteCount;

        internal int Start(
            InputHostOptions options,
            Dictionary<string, object> result)
        {
            ++FactoryCreationCount;
            ++UiRunCount;
            ++SendInputCount;
            return 0;
        }

        internal void Write(
            string path,
            Dictionary<string, object> result)
        {
            ++ResultWriteCount;
        }
    }

    private static bool AddForegroundObservationContract(
        List<object> tests,
        string name)
    {
        int calls = 0;
        NativeGuid expectedClsid =
            NativeGuid.FromString(InputHostOptions.ExpectedServiceClsid);
        ForegroundNativeReader reader = null;

        if (name == "foreground_observation_s_ok_clsid")
        {
            reader = delegate(ref NativeForegroundObservation observation)
            {
                calls++;
                observation.GetManagerResult = 0;
                observation.ManagerPresent = 1;
                observation.QueryResult = 0;
                observation.ReadResult = 0;
                observation.HasValue = 1;
                observation.ProductModulePresent = 1;
                observation.Clsid = expectedClsid;
                return 0;
            };
        }
        else if (name == "foreground_observation_s_false_none")
        {
            reader = delegate(ref NativeForegroundObservation observation)
            {
                calls++;
                observation.GetManagerResult = 0;
                observation.ManagerPresent = 1;
                observation.QueryResult = 0;
                observation.ReadResult = 1;
                observation.HasValue = 1;
                observation.ProductModulePresent = 1;
                observation.Clsid = expectedClsid;
                return 1;
            };
        }
        else if (name == "foreground_observation_failure_recorded" ||
            name == "foreground_observation_failure_does_not_gate_readiness")
        {
            reader = delegate(ref NativeForegroundObservation observation)
            {
                calls++;
                throw new DllNotFoundException("foreground observer unavailable");
            };
        }
        else if (name == "foreground_observation_once")
        {
            reader = delegate(ref NativeForegroundObservation observation)
            {
                calls++;
                observation.GetManagerResult = 0;
                observation.ManagerPresent = 1;
                observation.QueryResult = 0;
                observation.ReadResult = 1;
                return 1;
            };
        }
        else
        {
            throw new ArgumentException("Unknown foreground observation contract");
        }

        NativeGuid expectedProfile =
            NativeGuid.FromString(InputHostOptions.ExpectedProfileGuid);
        bool editorFocused = true;
        bool foregroundOwnsEditor = true;
        bool identityValid =
            expectedClsid.HasValue() &&
            expectedProfile.HasValue() &&
            InputHostOptions.ExpectedLanguage != 0;
        bool readyBeforeObservation =
            editorFocused &&
            foregroundOwnsEditor &&
            identityValid;

        ForegroundObservationOnce probe =
            new ForegroundObservationOnce(reader);
        Dictionary<string, object> evidence = probe.ObserveOnce();
        bool passed = false;

        if (name == "foreground_observation_s_ok_clsid")
        {
            passed =
                calls == 1 &&
                (int)evidence["call_result"] == 0 &&
                (int)evidence["get_manager_result"] == 0 &&
                (int)evidence["query_result"] == 0 &&
                (int)evidence["read_result"] == 0 &&
                (bool)evidence["manager_present"] &&
                (bool)evidence["has_value"] &&
                (string)evidence["clsid"] ==
                    expectedClsid.ToGuid().ToString("D") &&
                (bool)evidence["product_module_present"];
        }
        else if (name == "foreground_observation_s_false_none")
        {
            passed =
                calls == 1 &&
                (int)evidence["call_result"] == 1 &&
                (int)evidence["read_result"] == 1 &&
                !(bool)evidence["has_value"] &&
                (string)evidence["clsid"] == String.Empty;
        }
        else if (name == "foreground_observation_failure_recorded")
        {
            passed =
                calls == 1 &&
                (bool)evidence["caught_native_failure"] &&
                (bool)evidence["failure_recorded"] &&
                (string)evidence["native_failure_type"] ==
                    typeof(DllNotFoundException).FullName;
        }
        else if (name == "foreground_observation_once")
        {
            Dictionary<string, object> repeated = probe.ObserveOnce();
            passed =
                calls == 1 &&
                object.ReferenceEquals(evidence, repeated);
        }
        else if (
            name ==
            "foreground_observation_failure_does_not_gate_readiness")
        {
            bool readyAfterObservation =
                editorFocused &&
                foregroundOwnsEditor &&
                identityValid;
            passed =
                (bool)evidence["caught_native_failure"] &&
                (bool)evidence["failure_recorded"] &&
                readyBeforeObservation &&
                readyAfterObservation;
        }

        Dictionary<string, object> row =
            new Dictionary<string, object>(StringComparer.Ordinal);
        row["name"] = name;
        row["expected_accepted"] = true;
        row["actual_accepted"] = passed;
        row["passed"] = passed;
        row["evidence"] = evidence;
        tests.Add(row);
        return passed;
    }

    private static bool AddProfileSelectionContract(
        List<object> tests,
        string name)
    {
        ProfileSelectionContractState state =
            new ProfileSelectionContractState();
        FocusSnapshot focus = new FocusSnapshot(
            "foreground", "editor", "top", true, true);
        ProfileSnapshot wrong =
            ProfileSelectionContractState.WrongProfile();
        ProfileSnapshot expected =
            ProfileSelectionContractState.ExpectedProfile();
        ProfileSelectionDecision decision = null;
        bool passed = false;

        if (name == "normal_profile_selection_wrong_foreground_guard")
        {
            state.Profiles.Add(wrong);
            focus = new FocusSnapshot(
                "other", "editor", "top", true, false);
        }
        else if (name == "normal_profile_selection_no_focus_guard")
        {
            state.Profiles.Add(wrong);
            focus = new FocusSnapshot(
                "top", "other", "top", false, true);
        }
        else if (name == "normal_profile_selection_non_real_guard")
        {
            state.Mode = "contract_only";
            state.Profiles.Add(wrong);
        }
        else if (name == "normal_profile_selection_non_sandbox_guard")
        {
            state.UserName = "ordinary_host_user";
            state.Profiles.Add(wrong);
        }
        else if (name == "normal_profile_selection_held_modifier_guard")
        {
            state.HeldModifier = 0x10;
            state.Profiles.Add(wrong);
        }
        else if (name == "normal_profile_selection_already_selected_guard")
        {
            state.Profiles.Add(expected);
        }
        else if (name == "normal_profile_selection_wrong_profile_guard")
        {
            state.Profiles.Add(wrong);
            state.Profiles.Add(wrong);
        }
        else if (name == "normal_profile_selection_partial_send_guard")
        {
            state.Profiles.Add(wrong);
            state.Profiles.Add(wrong);
            state.PrimarySendCounts.Add(1);
        }
        else if (name == "normal_profile_selection_exhaustion_guard")
        {
            state.Profiles.Add(wrong);
        }
        else if (name == "normal_profile_selection_scripted_target_guard")
        {
            state.Profiles.Add(wrong);
            state.Profiles.Add(wrong);
            state.Profiles.Add(wrong);
            state.Profiles.Add(wrong);
            state.Profiles.Add(expected);
        }
        else
        {
            throw new ArgumentException(
                "Unknown profile selection contract");
        }

        NormalProfileSelection selection =
            new NormalProfileSelection(
                state.Mode,
                "default_or_hotkey",
                state.UserName,
                state.ObserveProfile,
                state.IsHeld,
                state.Send);

        if (name == "normal_profile_selection_exhaustion_guard")
        {
            for (int round = 0; round < NormalProfileSelection.MaximumRounds;
                ++round)
            {
                decision = selection.Advance(
                    focus,
                    state.ObserveProfile(),
                    round *
                        NormalProfileSelection.MinimumIntervalMs,
                    5000);
            }
            decision = selection.Advance(
                focus,
                state.ObserveProfile(),
                NormalProfileSelection.MaximumRounds *
                    NormalProfileSelection.MinimumIntervalMs,
                5000);
            passed =
                decision.Terminal &&
                decision.ErrorReason ==
                    "profile_selection_exhausted" &&
                !decision.CorpusAllowed &&
                state.PrimarySendCalls ==
                    NormalProfileSelection.MaximumRounds &&
                state.InputShapeValid &&
                Convert.ToUInt32(
                    selection.Evidence["actual_send_count"]) ==
                        (uint)(NormalProfileSelection.MaximumRounds * 4);
        }
        else if (name == "normal_profile_selection_scripted_target_guard")
        {
            ProfileSelectionDecision first = selection.Advance(
                focus,
                state.ObserveProfile(),
                0,
                5000);
            ProfileSelectionDecision early = selection.Advance(
                focus,
                state.ObserveProfile(),
                NormalProfileSelection.MinimumIntervalMs - 1,
                5000);
            decision = selection.Advance(
                focus,
                state.ObserveProfile(),
                NormalProfileSelection.MinimumIntervalMs,
                5000);
            passed =
                !first.CorpusAllowed &&
                !early.CorpusAllowed &&
                !early.Terminal &&
                decision.CorpusAllowed &&
                !decision.Terminal &&
                decision.Profile.MatchesExpected &&
                state.PrimarySendCalls == 2 &&
                state.InputShapeValid &&
                Convert.ToInt32(selection.Evidence["rounds_attempted"]) == 2 &&
                (bool)selection.Evidence["selected_by_hotkey"] &&
                !(bool)selection.Evidence["started_on_expected_profile"];
        }
        else
        {
            decision = selection.Advance(
                focus,
                state.ObserveProfile(),
                0,
                5000);
            if (name == "normal_profile_selection_wrong_foreground_guard" ||
                name == "normal_profile_selection_no_focus_guard")
            {
                passed =
                    !decision.CorpusAllowed &&
                    !decision.Terminal &&
                    state.PrimarySendCalls == 0 &&
                    state.CleanupSendCalls == 0;
            }
            else if (name == "normal_profile_selection_non_real_guard" ||
                name == "normal_profile_selection_non_sandbox_guard")
            {
                passed =
                    decision.Terminal &&
                    !decision.CorpusAllowed &&
                    state.PrimarySendCalls == 0 &&
                    state.CleanupSendCalls == 0;
            }
            else if (name ==
                "normal_profile_selection_held_modifier_guard")
            {
                passed =
                    !decision.CorpusAllowed &&
                    !decision.Terminal &&
                    state.PrimarySendCalls == 0 &&
                    state.CleanupSendCalls == 0 &&
                    Convert.ToInt32(
                        selection.Evidence[
                            "blocked_modifier_virtual_key"]) == 0x10;
            }
            else if (name ==
                "normal_profile_selection_already_selected_guard")
            {
                passed =
                    decision.CorpusAllowed &&
                    !decision.Terminal &&
                    state.PrimarySendCalls == 0 &&
                    (bool)selection.Evidence[
                        "started_on_expected_profile"] &&
                    !(bool)selection.Evidence["selected_by_hotkey"] &&
                    selection.Evidence["status"].ToString() ==
                        "already_selected" &&
                    Convert.ToInt32(
                        selection.Evidence["rounds_attempted"]) == 0;
            }
            else if (name ==
                "normal_profile_selection_wrong_profile_guard")
            {
                passed =
                    !decision.CorpusAllowed &&
                    !decision.Terminal &&
                    state.PrimarySendCalls == 1 &&
                    state.InputShapeValid &&
                    Convert.ToUInt32(
                        selection.Evidence["actual_send_count"]) == 4;
            }
            else if (name ==
                "normal_profile_selection_partial_send_guard")
            {
                passed =
                    decision.Terminal &&
                    !decision.CorpusAllowed &&
                    decision.ErrorReason ==
                        "profile_selection_partial_send" &&
                    state.PrimarySendCalls == 1 &&
                    state.CleanupSendCalls == 1 &&
                    state.InputShapeValid &&
                    state.CleanupVirtualKeys.Count == 1 &&
                    state.CleanupVirtualKeys[0] == 0x5b &&
                    Convert.ToUInt32(
                        selection.Evidence["actual_send_count"]) == 1;
            }
        }

        Dictionary<string, object> row =
            new Dictionary<string, object>(StringComparer.Ordinal);
        row["name"] = name;
        row["expected_accepted"] = true;
        row["actual_accepted"] = passed;
        row["passed"] = passed;
        row["corpus_allowed"] =
            decision != null && decision.CorpusAllowed;
        row["evidence"] = selection.Evidence;
        tests.Add(row);
        return passed;
    }

    private static bool AddContract(
        List<object> tests,
        string name,
        bool expectedAccepted,
        ContractIdentity identity)
    {
        bool actualAccepted = Acceptance.Evaluate(identity);
        bool passed = actualAccepted == expectedAccepted;
        Dictionary<string, object> row =
            new Dictionary<string, object>(StringComparer.Ordinal);
        row["name"] = name;
        row["expected_accepted"] = expectedAccepted;
        row["actual_accepted"] = actualAccepted;
        row["passed"] = passed;
        tests.Add(row);
        return passed;
    }

    private static bool AddPostResultTeardownContract(
        List<object> tests,
        string name)
    {
        TeardownContractState state = new TeardownContractState();
        Dictionary<string, object> original =
            new Dictionary<string, object>(StringComparer.Ordinal);
        original["outcome"] = "FAIL";
        original["error_reason"] = "oracle_failure";
        string mode = "real";
        int originalExit = 1;

        if (name == "post_result_teardown_absent_manager")
        {
            state.ManagerPresent = false;
            state.ManagerWasNull = true;
            state.DeactivateCalled = false;
        }
        else if (name == "post_result_teardown_failure_separate")
        {
            state.DeactivateResult = unchecked((int)0x80004005u);
        }
        else if (name == "post_result_teardown_skips_test_mode")
        {
            mode = "contract_only";
            originalExit = 0;
        }
        else if (name != "post_result_teardown_once_after_result_close")
        {
            throw new ArgumentException("Unknown teardown contract");
        }

        int returnedExit = PostResultTeardown.WriteThenTeardown(
            mode,
            "fixture-result.json",
            original,
            originalExit,
            state.Write,
            state.Call);

        bool passed = returnedExit == originalExit &&
            original["outcome"].ToString() == "FAIL" &&
            original["error_reason"].ToString() == "oracle_failure";
        if (mode == "contract_only")
        {
            passed &= state.Order.Count == 1 &&
                state.Order[0] == "result" &&
                state.CallCount == 0 &&
                state.Receipt == null;
        }
        else
        {
            passed &= state.Order.Count == 3 &&
                state.Order[0] == "result" &&
                state.Order[1] == "deactivate" &&
                state.Order[2] == "receipt" &&
                state.CallCount == 1 &&
                state.Receipt != null &&
                state.Receipt["schema"].ToString() ==
                    "liukai-input-host-teardown-v1";
            if (state.Receipt != null)
            {
                bool called = state.DeactivateCalled &&
                    Convert.ToInt32(state.Receipt["deactivate_called"]) == 1;
                bool managerPresent =
                    Convert.ToInt32(state.Receipt["manager_present"]) ==
                        (state.ManagerPresent ? 1 : 0);
                bool managerNull =
                    Convert.ToInt32(state.Receipt["manager_was_null"]) ==
                        (state.ManagerWasNull ? 1 : 0);
                bool expectedFailure =
                    name != "post_result_teardown_failure_separate" ||
                    Convert.ToInt32(
                        state.Receipt["deactivate_hresult"]) ==
                            unchecked((int)0x80004005u);
                if (name == "post_result_teardown_absent_manager")
                {
                    called = !state.DeactivateCalled &&
                        Convert.ToInt32(
                            state.Receipt["deactivate_called"]) == 0;
                }
                passed &= called && managerPresent &&
                    managerNull && expectedFailure;
            }
        }

        Dictionary<string, object> row =
            new Dictionary<string, object>(StringComparer.Ordinal);
        row["name"] = name;
        row["expected_accepted"] = true;
        row["actual_accepted"] = passed;
        row["passed"] = passed;
        tests.Add(row);
        return passed;
    }

    private static bool AddWpfFrameworkTeardownContract(
        List<object> tests,
        string name)
    {
        TeardownContractState state = new TeardownContractState();
        Dictionary<string, object> original =
            new Dictionary<string, object>(StringComparer.Ordinal);
        original["outcome"] = "FAIL";
        original["error_reason"] = "oracle_failure";
        original["requested_host_kind"] =
            InputHostOptions.WpfTextBoxHostKind;

        int returnedExit = PostResultTeardown.WriteThenTeardown(
            "real",
            "fixture-result.json",
            original,
            1,
            state.Write,
            state.Call);

        bool receiptRecordsFrameworkOwnership =
            state.Receipt != null &&
            state.Receipt.ContainsKey("helper_called") &&
            state.Receipt["helper_called"] is bool &&
            !(bool)state.Receipt["helper_called"] &&
            Convert.ToInt32(state.Receipt["original_exit_code"]) == 1;
        bool passed =
            returnedExit == 1 &&
            original["outcome"].ToString() == "FAIL" &&
            original["error_reason"].ToString() == "oracle_failure" &&
            original["requested_host_kind"].ToString() ==
                InputHostOptions.WpfTextBoxHostKind &&
            state.Order.Count == 2 &&
            state.Order[0] == "result" &&
            state.Order[1] == "receipt" &&
            state.CallCount == 0 &&
            receiptRecordsFrameworkOwnership;

        Dictionary<string, object> evidence =
            new Dictionary<string, object>(StringComparer.Ordinal);
        evidence["returned_exit_code"] = returnedExit;
        evidence["result_write_first"] =
            state.Order.Count > 0 && state.Order[0] == "result";
        evidence["write_order"] = state.Order;
        evidence["native_delegate_call_count"] = state.CallCount;
        evidence["helper_called"] =
            state.Receipt != null &&
                state.Receipt.ContainsKey("helper_called") ?
                    state.Receipt["helper_called"] : null;
        evidence["true_os_input"] = "NOT_COVERED";
        Dictionary<string, object> row =
            new Dictionary<string, object>(StringComparer.Ordinal);
        row["name"] = name;
        row["expected_accepted"] = true;
        row["actual_accepted"] = passed;
        row["passed"] = passed;
        row["failure_reason"] =
            passed ? null : "wpf_teardown_helper_called";
        row["evidence"] = evidence;
        tests.Add(row);
        return passed;
    }

    private static bool AddPostResultFailurePreservesPrimaryContract(
        List<object> tests,
        string name,
        string contractResultPath)
    {
        string directory = Path.GetDirectoryName(
            Path.GetFullPath(contractResultPath));
        string token = Guid.NewGuid().ToString("N");
        string primaryPath = Path.Combine(
            directory,
            "post-result-primary-" + token + ".json");
        string failurePath = Path.Combine(
            directory,
            "post-result-error.json");
        bool primaryBytesPreserved = false;
        bool failureSidecarRecorded = false;
        bool missingPrimaryWritten = false;
        string testExceptionType = "";
        string testExceptionMessage = "";

        try
        {
            Dictionary<string, object> primary =
                new Dictionary<string, object>(StringComparer.Ordinal);
            primary["schema"] = InputHostOptions.Schema;
            primary["mode"] = "real";
            primary["outcome"] = "FAIL";
            primary["true_os_input"] = "NOT_COVERED";
            primary["error_reason"] = "oracle_failure";
            primary["requested_host_kind"] =
                InputHostOptions.WpfTextBoxHostKind;
            primary["actual_host_kind"] = "";
            primary["run_id"] = "primary-" + token;
            ResultJson.Write(primaryPath, primary);
            byte[] primaryBefore = File.ReadAllBytes(primaryPath);

            Dictionary<string, object> failure =
                MinimalFailure(
                    new InvalidOperationException(
                        "synthetic late result failure"));
            failure["error_reason"] =
                "synthetic_late_result_failure";
            failure["exception_type"] =
                "System.Runtime.InteropServices.COMException";
            failure["exception_message"] =
                "synthetic WPF dispatcher shutdown failure";
            failure["exception_stack"] =
                "synthetic-late-failure-stack";
            failure["requested_host_kind"] =
                InputHostOptions.WpfTextBoxHostKind;
            failure["actual_host_kind"] = "";
            failure["true_os_input"] = "NOT_COVERED";

            ResultJson.WriteFailure(primaryPath, failure);
            byte[] primaryAfter = File.ReadAllBytes(primaryPath);
            primaryBytesPreserved =
                primaryBefore.Length == primaryAfter.Length;
            if (primaryBytesPreserved)
            {
                for (int index = 0; index < primaryBefore.Length; ++index)
                {
                    if (primaryBefore[index] != primaryAfter[index])
                    {
                        primaryBytesPreserved = false;
                        break;
                    }
                }
            }

            if (File.Exists(failurePath))
            {
                JavaScriptSerializer serializer =
                    new JavaScriptSerializer();
                Dictionary<string, object> recordedFailure =
                    serializer.Deserialize<Dictionary<string, object>>(
                        File.ReadAllText(
                            failurePath,
                            new UTF8Encoding(false, true)));
                failureSidecarRecorded =
                    recordedFailure["error_reason"].ToString() ==
                        "synthetic_late_result_failure" &&
                    recordedFailure["exception_stack"].ToString() ==
                        "synthetic-late-failure-stack" &&
                    recordedFailure["true_os_input"].ToString() ==
                        "NOT_COVERED";
            }

            File.Delete(primaryPath);
            ResultJson.WriteFailure(primaryPath, failure);
            if (File.Exists(primaryPath))
            {
                JavaScriptSerializer serializer =
                    new JavaScriptSerializer();
                Dictionary<string, object> missingResult =
                    serializer.Deserialize<Dictionary<string, object>>(
                        File.ReadAllText(
                            primaryPath,
                            new UTF8Encoding(false, true)));
                missingPrimaryWritten =
                    missingResult["error_reason"].ToString() ==
                        "synthetic_late_result_failure" &&
                    missingResult["exception_stack"].ToString() ==
                        "synthetic-late-failure-stack" &&
                    missingResult["true_os_input"].ToString() ==
                        "NOT_COVERED";
            }
        }
        catch (Exception exception)
        {
            testExceptionType = exception.GetType().FullName;
            testExceptionMessage = exception.Message;
        }
        finally
        {
            if (File.Exists(primaryPath))
            {
                File.Delete(primaryPath);
            }
            if (File.Exists(failurePath))
            {
                File.Delete(failurePath);
            }
        }

        bool passed =
            primaryBytesPreserved &&
            failureSidecarRecorded &&
            missingPrimaryWritten &&
            String.IsNullOrEmpty(testExceptionType);
        Dictionary<string, object> evidence =
            new Dictionary<string, object>(StringComparer.Ordinal);
        evidence["primary_bytes_preserved"] = primaryBytesPreserved;
        evidence["failure_sidecar_recorded"] =
            failureSidecarRecorded;
        evidence["missing_primary_written"] =
            missingPrimaryWritten;
        evidence["test_exception_type"] = testExceptionType;
        evidence["test_exception_message"] = testExceptionMessage;
        evidence["true_os_input"] = "NOT_COVERED";
        Dictionary<string, object> row =
            new Dictionary<string, object>(StringComparer.Ordinal);
        row["name"] = name;
        row["expected_accepted"] = true;
        row["actual_accepted"] = passed;
        row["passed"] = passed;
        row["failure_reason"] =
            passed ? null : "primary_result_overwritten_or_unpreserved";
        row["evidence"] = evidence;
        tests.Add(row);
        return passed;
    }

    private sealed class TeardownContractState
    {
        internal readonly List<string> Order = new List<string>();
        internal bool ManagerPresent = true;
        internal bool ManagerWasNull;
        internal int GetManagerResult = 0;
        internal int DeactivateResult = 0;
        internal bool DeactivateCalled = true;
        internal int CallCount = 0;
        internal Dictionary<string, object> Receipt = null;

        internal void Write(
            string path,
            Dictionary<string, object> value)
        {
            if (path.EndsWith(
                "fixture-result.json",
                StringComparison.Ordinal))
            {
                Order.Add("result");
            }
            else
            {
                Order.Add("receipt");
                Receipt = value;
            }
        }

        internal int Call(
            ref NativeTeardownObservation observation)
        {
            ++CallCount;
            Order.Add("deactivate");
            observation.GetManagerResult = GetManagerResult;
            observation.ManagerPresent = ManagerPresent ? 1 : 0;
            observation.ManagerWasNull = ManagerWasNull ? 1 : 0;
            observation.DeactivateCalled =
                DeactivateCalled && ManagerPresent ? 1 : 0;
            observation.DeactivateResult = DeactivateResult;
            return observation.DeactivateCalled != 0 ?
                DeactivateResult : GetManagerResult;
        }
    }

    internal static bool IsLowerSha256(string value)
    {
        if (value == null || value.Length != 64)
        {
            return false;
        }
        for (int index = 0; index < value.Length; ++index)
        {
            char character = value[index];
            if (!((character >= '0' && character <= '9') ||
                (character >= 'a' && character <= 'f')))
            {
                return false;
            }
        }
        return true;
    }

    internal static bool IsOwnedGuestAccount(string userName)
    {
        if (String.Equals(
            userName,
            "WDAGUtilityAccount",
            StringComparison.Ordinal))
        {
            return true;
        }

        const string prefix = "LKDWF_";
        if (String.IsNullOrEmpty(userName) ||
            userName.Length != prefix.Length + 8 ||
            !userName.StartsWith(prefix, StringComparison.Ordinal))
        {
            return false;
        }
        for (int index = prefix.Length; index < userName.Length; ++index)
        {
            char character = userName[index];
            if (!((character >= '0' && character <= '9') ||
                (character >= 'a' && character <= 'f')))
            {
                return false;
            }
        }
        return true;
    }

    private sealed class ProfileSelectionContractState
    {
        private const ushort LeftWin = 0x005b;
        private const ushort Space = 0x0020;

        internal readonly List<ProfileSnapshot> Profiles =
            new List<ProfileSnapshot>();
        internal readonly List<int> PrimarySendCounts =
            new List<int>();
        internal readonly List<ushort> CleanupVirtualKeys =
            new List<ushort>();

        internal string Mode = "real";
        internal string UserName = "WDAGUtilityAccount";
        internal ushort HeldModifier;
        internal int PrimarySendCalls;
        internal int CleanupSendCalls;
        internal bool InputShapeValid = true;

        private int profileIndex;
        private int primarySendIndex;

        internal ProfileSnapshot ObserveProfile()
        {
            if (Profiles.Count == 0)
            {
                throw new InvalidOperationException(
                    "Profile selection contract has no observation");
            }
            int index = profileIndex < Profiles.Count ?
                profileIndex++ : Profiles.Count - 1;
            return Profiles[index];
        }

        internal bool IsHeld(ushort virtualKey)
        {
            return HeldModifier != 0 &&
                HeldModifier == virtualKey;
        }

        internal ProfileSelectionSendResult Send(NativeInput[] inputs)
        {
            if (inputs.Length == 4)
            {
                ++PrimarySendCalls;
                InputShapeValid &=
                    inputs[0].Type == 1 &&
                    inputs[0].Keyboard.VirtualKey == LeftWin &&
                    inputs[0].Keyboard.Flags == 0 &&
                    inputs[1].Type == 1 &&
                    inputs[1].Keyboard.VirtualKey == Space &&
                    inputs[1].Keyboard.Flags == 0 &&
                    inputs[2].Type == 1 &&
                    inputs[2].Keyboard.VirtualKey == Space &&
                    inputs[2].Keyboard.Flags == 0x0002 &&
                    inputs[3].Type == 1 &&
                    inputs[3].Keyboard.VirtualKey == LeftWin &&
                    inputs[3].Keyboard.Flags == 0x0002;
                uint sent = 4;
                if (primarySendIndex < PrimarySendCounts.Count)
                {
                    sent = (uint)PrimarySendCounts[primarySendIndex++];
                }
                return new ProfileSelectionSendResult(
                    sent,
                    sent == 4 ? 0 : 87);
            }

            ++CleanupSendCalls;
            InputShapeValid &=
                inputs.Length == 1 &&
                inputs[0].Type == 1 &&
                (inputs[0].Keyboard.VirtualKey == LeftWin ||
                    inputs[0].Keyboard.VirtualKey == Space) &&
                inputs[0].Keyboard.Flags == 0x0002;
            if (inputs.Length == 1)
            {
                CleanupVirtualKeys.Add(inputs[0].Keyboard.VirtualKey);
            }
            return new ProfileSelectionSendResult(1, 0);
        }

        internal static ProfileSnapshot ExpectedProfile()
        {
            return Profile(true);
        }

        internal static ProfileSnapshot WrongProfile()
        {
            return Profile(false);
        }

        private static ProfileSnapshot Profile(bool expected)
        {
            NativeProfileObservation observation =
                new NativeProfileObservation();
            observation.CreateResult = 0;
            observation.QueryResult = 0;
            observation.ReadResult = 0;
            observation.HasValue = 1;
            observation.ProfileType = 1;
            observation.Language = expected ?
                InputHostOptions.ExpectedLanguage : (ushort)0x0409;
            observation.ServiceClsid = NativeGuid.FromString(
                InputHostOptions.ExpectedServiceClsid);
            observation.ProfileGuid = NativeGuid.FromString(
                InputHostOptions.ExpectedProfileGuid);
            return ProfileSnapshot.FromNative(observation);
        }
    }
}

internal interface IInputHostSurface
{
    HostRuntimeProof CaptureHostProof();
    void RecordRuntimeEvidence(Dictionary<string, object> result);
    void OnHostShown(Dictionary<string, object> result);
    void ActivateHost();
    void FocusEditor();
    IntPtr FocusAwayTarget();
    IntPtr AwayTargetHandle { get; }
    FocusSnapshot CaptureFocus();
    InputHostClickTarget CaptureClickTarget();
    bool TryGetEditorText(out string text);
    void StartTicks();
    void StopTicks();
    void CloseOwnedHost();
}

internal sealed class InputHostClickTarget
{
    internal readonly bool HostVisible;
    internal readonly bool EditorVisible;
    internal readonly bool WindowMinimized;
    internal readonly int EditorWidth;
    internal readonly int EditorHeight;
    internal readonly Point ScreenCenter;
    internal readonly IntPtr EditorHandle;
    internal readonly IntPtr ExpectedPointHandle;
    internal readonly string EditorHandleKind;
    internal readonly bool HasIndependentEditorHandle;

    internal InputHostClickTarget(
        bool hostVisible,
        bool editorVisible,
        bool windowMinimized,
        int editorWidth,
        int editorHeight,
        Point screenCenter,
        IntPtr editorHandle,
        IntPtr expectedPointHandle,
        string editorHandleKind,
        bool hasIndependentEditorHandle)
    {
        HostVisible = hostVisible;
        EditorVisible = editorVisible;
        WindowMinimized = windowMinimized;
        EditorWidth = editorWidth;
        EditorHeight = editorHeight;
        ScreenCenter = screenCenter;
        EditorHandle = editorHandle;
        ExpectedPointHandle = expectedPointHandle;
        EditorHandleKind = editorHandleKind;
        HasIndependentEditorHandle = hasIndependentEditorHandle;
    }
}

internal sealed class InputHostSession
{
    private enum Phase
    {
        Readiness,
        FocusAway,
        FocusBack,
        Sending,
        Waiting,
        Complete
    }

    internal sealed class NativeMessageObservationWindow : NativeWindow
    {
        private const int ObservationLimit = 128;
        private readonly string role;
        private readonly List<object> observations;
        private readonly Dictionary<string, object> evidence;

        internal NativeMessageObservationWindow(
            string observationRole,
            List<object> observationList,
            Dictionary<string, object> observationEvidence)
        {
            role = observationRole;
            observations = observationList;
            evidence = observationEvidence;
        }

        protected override void WndProc(ref Message message)
        {
            try
            {
                Observe(message.Msg);
            }
            catch (Exception exception)
            {
                RecordNativeMessageObserverError(evidence, exception);
            }
            finally
            {
                base.WndProc(ref message);
            }
        }

        private void Observe(int message)
        {
            if (!IsAllowed(message))
            {
                return;
            }
            if (observations.Count >= ObservationLimit)
            {
                evidence["native_message_observations_dropped"] =
                    (int)evidence["native_message_observations_dropped"] + 1;
                return;
            }

            Dictionary<string, object> observation =
                new Dictionary<string, object>(StringComparer.Ordinal);
            observation["role"] = role;
            observation["message"] = message;
            observation["qpc_ns"] =
                MonotonicNs(Stopwatch.GetTimestamp());
            observations.Add(observation);
        }

        private static bool IsAllowed(int message)
        {
            switch (message)
            {
                case 0x0006:
                case 0x0007:
                case 0x0008:
                case 0x001c:
                case 0x0050:
                case 0x0051:
                case 0x0100:
                case 0x0101:
                case 0x0102:
                case 0x010d:
                case 0x010e:
                case 0x0281:
                case 0x0282:
                case 0x0201:
                case 0x0202:
                    return true;
                default:
                    return false;
            }
        }
    }

    private readonly InputHostOptions options;
    private readonly Dictionary<string, object> result;
    private readonly IInputHostSurface surface;
    private readonly Stopwatch stopwatch;
    private readonly List<KeyStroke> sequence;
    private readonly List<object> sendEvents;
    private readonly Dictionary<string, string> dllHashCache;
    private readonly ForegroundObservationOnce foregroundObservation;
    private readonly NormalProfileSelection profileSelection;
    private Phase phase;
    private int sequenceIndex;
    private bool activationCalled;
    private int activationHresult;
    private bool focusAwayObserved;
    private bool focusClickAttempted;
    private bool allSendFocusValid = true;
    private bool initialReadinessComplete;
    private bool finished;
    private long sendStartedMonotonicNs;
    private long sendFinishedMonotonicNs;
    private ProfileSnapshot lastProfile;
    private long focusedViewStableSinceMs = -1;
    private int focusedViewSamples;
    private bool observingFocusedView;
    private ulong focusedViewDocumentIdentity;
    private ulong focusedViewContextIdentity;

    internal InputHostSession(
        InputHostOptions inputOptions,
        Dictionary<string, object> inputResult,
        IInputHostSurface inputSurface)
    {
        options = inputOptions;
        result = inputResult;
        surface = inputSurface;
        stopwatch = Stopwatch.StartNew();
        sequence = KeyStroke.ForSequence(options.Sequence);
        sendEvents = new List<object>();
        dllHashCache =
            new Dictionary<string, string>(StringComparer.OrdinalIgnoreCase);
        foregroundObservation =
            new ForegroundObservationOnce(NativeMethods.LkhObserveForeground);
        profileSelection = new NormalProfileSelection(
            options.Mode,
            options.ProfileEntry,
            Environment.UserName,
            ObserveProfile,
            NormalProfileSelection.IsNativeModifierHeld,
            NormalProfileSelection.SendNative);
        result["profile_selection"] = profileSelection.Evidence;
        if (options.WpfFocusedViewReady)
        {
            result["focused_view_readiness"] =
                new Dictionary<string, object>(StringComparer.Ordinal)
                {
                    { "required_stable_ms", 250 },
                    { "sample_count", 0 },
                    { "matching_sample_count", 0 },
                    { "identity_change_count", 0 },
                    { "current_stable_ms", 0L },
                    { "ready", false },
                    { "first_match_elapsed_ms", null },
                    { "ready_elapsed_ms", null },
                    { "last_sample", null }
                };
        }
        phase = Phase.Readiness;
    }

    internal int ExitCode
    {
        get
        {
            return result["outcome"].ToString() == "PASS" ? 0 : 1;
        }
    }

    internal void HostShown()
    {
        HostRuntimeProof hostProof = surface.CaptureHostProof();
        RecordHostProof(hostProof);
        result["ui_thread_id"] = NativeMethods.GetCurrentThreadId();
        surface.RecordRuntimeEvidence(result);
        surface.OnHostShown(result);

        Dictionary<string, object> profile =
            (Dictionary<string, object>)result["profile"];
        profile["entry"] = options.ProfileEntry;
        profile["activate_flags"] = options.ProfileEntry ==
            "activate_profile_flags_0" ? (object)0 : null;
        Dictionary<string, object> request =
            new Dictionary<string, object>(StringComparer.Ordinal);
        request["called"] = false;
        request["status"] = "not_called";
        request["hresult"] = null;
        request["manager_before"] = ManagerNotCalled();
        request["manager_after"] = ManagerNotCalled();
        request["active_before_request"] = null;
        request["started_qpc_ns"] = null;
        request["finished_qpc_ns"] = null;
        request["first_key_started_qpc_ns"] = null;
        request["activation_return_to_first_key_ns"] = null;
        profile["request"] = request;
        Dictionary<string, object> focus =
            (Dictionary<string, object>)result["focus"];
        focus["away_focus_observed"] = false;
        focus["away_target_hwnd"] =
            HexHandle(surface.AwayTargetHandle);
        focus["focus_click_attempted"] = false;

        if (!options.ProfileEntry.Equals(
            "default_or_hotkey",
            StringComparison.Ordinal) &&
            !options.ProfileEntry.Equals(
            "activate_profile_flags_0",
            StringComparison.Ordinal))
        {
            FinishFailure("invalid_profile_entry");
            return;
        }
        if (options.HostKind ==
                InputHostOptions.WinFormsTextBoxHostKind &&
            !HostProofAcceptance.Evaluate(options.HostKind, hostProof))
        {
            FinishFailure("ordinary_textbox_contract_failed");
            return;
        }

        surface.ActivateHost();
        surface.FocusEditor();
        hostProof = surface.CaptureHostProof();
        RecordHostProof(hostProof);
        if (!HostProofAcceptance.EvaluateStartup(
            options.HostKind,
            hostProof,
            options.KeyIntervalMs))
        {
            FinishFailure("host_proof_rejected");
            return;
        }
        surface.StartTicks();
    }

    private void RecordHostProof(HostRuntimeProof proof)
    {
        result["actual_host_kind"] =
            proof == null ? "" : proof.ActualHostKind;
        result["host_proof"] =
            proof == null ? new Dictionary<string, object>() :
                proof.ToJson();
    }

    internal static void RecordNativeMessageObserverError(
        Dictionary<string, object> evidence,
        Exception exception)
    {
        try
        {
            object recordedError;
            if (!evidence.TryGetValue(
                    "native_message_observer_error_type",
                    out recordedError) ||
                recordedError == null)
            {
                evidence["native_message_observer_error_type"] =
                    exception.GetType().FullName;
            }
        }
        catch (Exception)
        {
        }
    }

    internal void HostClosing()
    {
        if (!finished)
        {
            FinishFailure("window_closed_before_completion");
        }
    }

    internal void Tick()
    {
        if (finished)
        {
            return;
        }
        if (stopwatch.ElapsedMilliseconds >= options.TimeoutMs)
        {
            result["timed_out"] = true;
            FinishFailure(options.WpfFocusedViewReady &&
                phase == Phase.Readiness && focusedViewSamples > 0 ?
                "tsf_focused_view_unready_timeout" :
                "timeout_phase_" + phase.ToString().ToLowerInvariant());
            return;
        }

        try
        {
            if (phase == Phase.Readiness)
            {
                TickReadiness();
            }
            else if (phase == Phase.FocusAway)
            {
                IntPtr awayHwnd = surface.FocusAwayTarget();
                FocusSnapshot awayFocus = CaptureFocus();
                Dictionary<string, object> focus =
                    (Dictionary<string, object>)result["focus"];
                bool observed =
                    awayHwnd == surface.AwayTargetHandle &&
                    !awayFocus.EditorFocused;
                focus["away_focus_hwnd"] = HexHandle(awayHwnd);
                focus["away_editor_focused"] = awayFocus.EditorFocused;
                focus["away_focus_observed"] = observed;
                if (!observed)
                {
                    return;
                }
                focusAwayObserved = true;
                phase = Phase.FocusBack;
            }
            else if (phase == Phase.FocusBack)
            {
                surface.ActivateHost();
                surface.FocusEditor();
                TickReadiness();
            }
            else if (phase == Phase.Sending)
            {
                TickSend();
            }
            else if (phase == Phase.Waiting)
            {
                TickWaitForText();
            }
        }
        catch (Exception exception)
        {
            result["exception_type"] = exception.GetType().FullName;
            result["exception_message"] = exception.Message;
            FinishFailure("fixture_exception");
        }
    }

    private void TickReadiness()
    {
        if (!observingFocusedView)
        {
            surface.ActivateHost();
            surface.FocusEditor();
        }

        if (options.ProfileEntry == "activate_profile_flags_0" &&
            !activationCalled)
        {
            Dictionary<string, object> profile =
                (Dictionary<string, object>)result["profile"];
            Dictionary<string, object> request =
                (Dictionary<string, object>)profile["request"];
            request["manager_before"] = ObserveManager();
            request["active_before_request"] = ObserveProfile().ToJson();
            NativeGuid serviceClsid =
                NativeGuid.FromString(InputHostOptions.ExpectedServiceClsid);
            NativeGuid profileGuid =
                NativeGuid.FromString(InputHostOptions.ExpectedProfileGuid);
            request["started_qpc_ns"] =
                MonotonicNs(Stopwatch.GetTimestamp());
            int activation;
            try
            {
                activation = NativeMethods.LkhActivateProfile(
                    ref serviceClsid,
                    InputHostOptions.ExpectedLanguage,
                    ref profileGuid,
                    0);
            }
            finally
            {
                request["finished_qpc_ns"] =
                    MonotonicNs(Stopwatch.GetTimestamp());
            }
            request["called"] = true;
            request["status"] = "called";
            request["hresult"] = activation;
            request["hresult_hex"] = HResultHex(activation);
            request["manager_after"] = ObserveManager();
            activationHresult = activation;
            activationCalled = true;
            if (activation != 0)
            {
                FinishFailure("activate_profile_not_s_ok");
                return;
            }
        }

        long readinessObservationStartedQpcNs =
            MonotonicNs(Stopwatch.GetTimestamp());
        FocusSnapshot focus = CaptureFocus();
        ProfileSnapshot profileSnapshot = ObserveProfile();
        ProfileSelectionDecision selectionDecision = null;
        if (options.ProfileEntry == "default_or_hotkey")
        {
            selectionDecision = profileSelection.Advance(
                focus,
                profileSnapshot,
                stopwatch.ElapsedMilliseconds,
                options.TimeoutMs);
            profileSnapshot = selectionDecision.Profile;
        }
        lastProfile = profileSnapshot;
        ((Dictionary<string, object>)result["focus"])["readiness"] =
            focus.ToJson();
        ((Dictionary<string, object>)result["profile"])["active_at_readiness"] =
            profileSnapshot.ToJson();
        result["manager"] = ObserveManager();
        long readinessObservationFinishedQpcNs =
            MonotonicNs(Stopwatch.GetTimestamp());
        result["readiness_observation_started_qpc_ns"] =
            readinessObservationStartedQpcNs;
        result["readiness_observation_finished_qpc_ns"] =
            readinessObservationFinishedQpcNs;

        if (focus.EditorFocused &&
            !focus.ForegroundOwnsEditor &&
            !focusClickAttempted)
        {
            focusClickAttempted = true;
            SendFocusClick(focus);
            return;
        }

        if (selectionDecision != null && selectionDecision.Terminal)
        {
            FinishFailure(selectionDecision.ErrorReason);
            return;
        }

        bool ready =
            focus.EditorFocused &&
            focus.ForegroundOwnsEditor &&
            profileSnapshot.MatchesExpected &&
            (selectionDecision == null ||
                selectionDecision.CorpusAllowed);
        if (!ready)
        {
            focusedViewStableSinceMs = -1;
            observingFocusedView = false;
            focusedViewDocumentIdentity = 0;
            focusedViewContextIdentity = 0;
            return;
        }
        if (options.WpfFocusedViewReady)
        {
            observingFocusedView = true;
            if (!WaitForWpfFocusedView(focus)) { return; }
        }

        if (!initialReadinessComplete)
        {
            initialReadinessComplete = true;
            result["readiness_monotonic_ns"] =
                MonotonicNs(stopwatch.ElapsedTicks);
            Dictionary<string, object> routing =
                (Dictionary<string, object>)result["routing"];
            routing["foreground_at_readiness"] =
                foregroundObservation.ObserveOnce();
            if (options.FocusScenario == "focus_away_back")
            {
                phase = Phase.FocusAway;
                return;
            }
        }
        phase = Phase.Sending;
    }

    // WPF readiness gate: sample the current UI thread TSF focus
    // without reading any document text or changing product behavior.
    private bool WaitForWpfFocusedView(FocusSnapshot focus)
    {
        if (IntPtr.Size != 8 ||
            Marshal.SizeOf(typeof(NativeFocusedViewObservation)) != 64 ||
            Marshal.OffsetOf(typeof(NativeFocusedViewObservation),
                "WindowHandle").ToInt32() != 40 ||
            Marshal.OffsetOf(typeof(NativeFocusedViewObservation),
                "DocumentIdentity").ToInt32() != 48 ||
            Marshal.OffsetOf(typeof(NativeFocusedViewObservation),
                "ContextIdentity").ToInt32() != 56)
        {
            FinishFailure("focused_view_probe_requires_x64_abi");
            return false;
        }
        NativeFocusedViewObservation native =
            new NativeFocusedViewObservation();
        int call = NativeMethods.LkhObserveFocusedViewWindow(ref native);
        long now = stopwatch.ElapsedMilliseconds;
        string window = HexHandle(native.WindowHandle);
        bool matches = call == 0 &&
            native.GetManagerResult == 0 &&
            native.ManagerPresent != 0 &&
            native.GetFocusResult == 0 &&
            native.FocusDocumentPresent != 0 &&
            native.GetTopResult == 0 &&
            native.TopContextPresent != 0 &&
            native.GetActiveViewResult == 0 &&
            native.ActiveViewPresent != 0 &&
            native.GetWindowResult == 0 &&
            native.WindowHandle != IntPtr.Zero &&
            native.DocumentIdentity != 0 &&
            native.ContextIdentity != 0 &&
            String.Equals(window, focus.EditorTopLevelHwnd,
                StringComparison.OrdinalIgnoreCase);
        Dictionary<string, object> evidence =
            (Dictionary<string, object>)result["focused_view_readiness"];
        ++focusedViewSamples;
        evidence["sample_count"] = focusedViewSamples;
        evidence["last_sample"] = new Dictionary<string, object>
        {
            { "elapsed_ms", now },
            { "native_hresult", call },
            { "manager_hresult", native.GetManagerResult },
            { "manager_present", native.ManagerPresent != 0 },
            { "focus_hresult", native.GetFocusResult },
            { "document_present", native.FocusDocumentPresent != 0 },
            { "top_hresult", native.GetTopResult },
            { "context_present", native.TopContextPresent != 0 },
            { "active_view_hresult", native.GetActiveViewResult },
            { "view_present", native.ActiveViewPresent != 0 },
            { "window_hresult", native.GetWindowResult },
            { "window", window },
            { "document_identity", "0x" +
                native.DocumentIdentity.ToString("x") },
            { "context_identity", "0x" +
                native.ContextIdentity.ToString("x") },
            { "expected_window", focus.EditorTopLevelHwnd },
            { "matches", matches }
        };
        if (!matches)
        {
            focusedViewStableSinceMs = -1;
            focusedViewDocumentIdentity = 0;
            focusedViewContextIdentity = 0;
            evidence["current_stable_ms"] = 0L;
            return false;
        }
        evidence["matching_sample_count"] =
            Convert.ToInt32(evidence["matching_sample_count"]) + 1;
        if (focusedViewStableSinceMs < 0 ||
            focusedViewDocumentIdentity != native.DocumentIdentity ||
            focusedViewContextIdentity != native.ContextIdentity)
        {
            if (focusedViewStableSinceMs >= 0)
            {
                evidence["identity_change_count"] =
                    Convert.ToInt32(evidence["identity_change_count"]) + 1;
            }
            focusedViewStableSinceMs = now;
            focusedViewDocumentIdentity = native.DocumentIdentity;
            focusedViewContextIdentity = native.ContextIdentity;
            if (evidence["first_match_elapsed_ms"] == null)
            {
                evidence["first_match_elapsed_ms"] = now;
            }
        }
        long stable = now - focusedViewStableSinceMs;
        evidence["current_stable_ms"] = stable;
        if (stable < 250) { return false; }
        evidence["ready"] = true;
        evidence["ready_elapsed_ms"] = now;
        return true;
    }

    private void SendFocusClick(FocusSnapshot before)
    {
        InputHostClickTarget target = surface.CaptureClickTarget();
        Dictionary<string, object> attempt =
            new Dictionary<string, object>(StringComparer.Ordinal);
        attempt["attempted"] = true;
        attempt["form_visible"] = target.HostVisible;
        attempt["editor_visible"] = target.EditorVisible;
        attempt["window_minimized"] = target.WindowMinimized;
        attempt["editor_width"] = target.EditorWidth;
        attempt["editor_height"] = target.EditorHeight;
        attempt["editor_hwnd"] = HexHandle(target.EditorHandle);
        attempt["editor_hwnd_kind"] = target.EditorHandleKind;
        attempt["editor_hwnd_independent"] =
            target.HasIndependentEditorHandle;
        attempt["process_id"] = Process.GetCurrentProcess().Id;
        attempt["send_input_called"] = false;
        attempt["sent_count"] = 0u;
        attempt["expected_sent_count"] = 3;
        attempt["win32_error"] = 0;
        attempt["before"] = before.ToJson();

        Rectangle screen = SystemInformation.VirtualScreen;
        if (!target.HostVisible)
        {
            RejectFocusClick(attempt, "form_not_visible");
            return;
        }
        if (!target.EditorVisible)
        {
            RejectFocusClick(attempt, "editor_not_visible");
            return;
        }
        if (target.WindowMinimized)
        {
            RejectFocusClick(attempt, "window_minimized");
            return;
        }
        if (target.EditorWidth <= 0 || target.EditorHeight <= 0)
        {
            RejectFocusClick(attempt, "editor_size_invalid");
            return;
        }

        Point center = target.ScreenCenter;
        attempt["screen_x"] = center.X;
        attempt["screen_y"] = center.Y;
        attempt["virtual_screen_left"] = screen.Left;
        attempt["virtual_screen_top"] = screen.Top;
        attempt["virtual_screen_right"] = screen.Right;
        attempt["virtual_screen_bottom"] = screen.Bottom;
        bool pointInVirtualScreen = screen.Contains(center);
        attempt["point_in_virtual_screen"] = pointInVirtualScreen;
        if (!pointInVirtualScreen)
        {
            RejectFocusClick(attempt, "point_outside_virtual_screen");
            return;
        }

        IntPtr pointHwnd = NativeMethods.WindowFromPoint(
            new NativePoint(center.X, center.Y));
        uint pointPid = 0;
        if (pointHwnd != IntPtr.Zero)
        {
            NativeMethods.GetWindowThreadProcessId(
                pointHwnd,
                out pointPid);
        }
        attempt["window_at_point_hwnd"] = HexHandle(pointHwnd);
        attempt["window_at_point_pid"] = pointPid;
        FocusClickTargetSafety safety = FocusClickTargetSafety.Assess(
            target.HostVisible,
            target.EditorVisible,
            target.WindowMinimized,
            target.EditorWidth,
            target.EditorHeight,
            pointInVirtualScreen,
            target.ExpectedPointHandle,
            pointHwnd,
            (uint)Process.GetCurrentProcess().Id,
            pointPid);
        attempt["point_owned_by_editor"] =
            target.HasIndependentEditorHandle &&
            safety.PointOwnedByEditor;
        attempt["point_owned_by_surface_target"] =
            safety.PointOwnedByEditor;
        attempt["point_target_kind"] = target.EditorHandleKind;
        attempt["point_owned_by_process"] = safety.PointOwnedByProcess;
        if (!safety.CanSend)
        {
            RejectFocusClick(attempt, safety.Reason);
            return;
        }

        int normalizedX = (int)(
            (long)(center.X - screen.Left) * 65535 /
            Math.Max(1, screen.Width - 1));
        int normalizedY = (int)(
            (long)(center.Y - screen.Top) * 65535 /
            Math.Max(1, screen.Height - 1));
        attempt["normalized_x"] = normalizedX;
        attempt["normalized_y"] = normalizedY;

        NativeInput[] inputs = new NativeInput[3];
        uint absolute = 0x8000u | 0x4000u;
        for (int index = 0; index < inputs.Length; ++index)
        {
            inputs[index].Type = 0;
            inputs[index].Mouse.DeltaX = normalizedX;
            inputs[index].Mouse.DeltaY = normalizedY;
            inputs[index].Mouse.ExtraInfo = UIntPtr.Zero;
        }
        inputs[0].Mouse.Flags = absolute | 0x0001u;
        inputs[1].Mouse.Flags = absolute | 0x0002u;
        inputs[2].Mouse.Flags = absolute | 0x0004u;

        long started = MonotonicNs(Stopwatch.GetTimestamp());
        attempt["send_input_called"] = true;
        uint sent = NativeMethods.SendInput(
            (uint)inputs.Length,
            inputs,
            Marshal.SizeOf(typeof(NativeInput)));
        long finished = MonotonicNs(Stopwatch.GetTimestamp());
        int error = sent == (uint)inputs.Length ?
            0 : Marshal.GetLastWin32Error();

        attempt["reason"] = sent == (uint)inputs.Length ?
            "send_input_complete" : "send_input_partial";
        attempt["sent_count"] = sent;
        attempt["win32_error"] = error;
        attempt["started_monotonic_ns"] = started;
        attempt["finished_monotonic_ns"] = finished;
        attempt["after"] = CaptureFocus().ToJson();
        SaveFocusClickAttempt(attempt);
    }

    private void RejectFocusClick(
        Dictionary<string, object> attempt,
        string reason)
    {
        attempt["reason"] = reason;
        attempt["after"] = CaptureFocus().ToJson();
        SaveFocusClickAttempt(attempt);
    }

    private void SaveFocusClickAttempt(
        Dictionary<string, object> attempt)
    {
        Dictionary<string, object> focus =
            (Dictionary<string, object>)result["focus"];
        focus["focus_click_attempted"] = true;
        focus["focus_click_attempt"] = attempt;
    }

    private void TickSend()
    {
        if (sequenceIndex >= sequence.Count)
        {
            sendFinishedMonotonicNs =
                MonotonicNs(Stopwatch.GetTimestamp());
            Dictionary<string, object> send =
                (Dictionary<string, object>)result["send"];
            send["finished_monotonic_ns"] = sendFinishedMonotonicNs;
            send["duration_monotonic_ns"] =
                sendFinishedMonotonicNs - sendStartedMonotonicNs;
            send["events"] = sendEvents;
            phase = Phase.Waiting;
            return;
        }

        ProfileSnapshot corpusProfile = null;
        if (options.ProfileEntry == "default_or_hotkey")
        {
            corpusProfile = ObserveProfile();
            lastProfile = corpusProfile;
            ((Dictionary<string, object>)result["profile"])[
                "active_before_corpus_send"] = corpusProfile.ToJson();
        }
        ProfileSnapshot preFirstCorpusProfile = null;
        long preFirstCorpusObservationStartedQpcNs = 0;
        if (options.ProfileEntry == "activate_profile_flags_0" &&
            sequenceIndex == 0)
        {
            preFirstCorpusObservationStartedQpcNs =
                MonotonicNs(Stopwatch.GetTimestamp());
            preFirstCorpusProfile = ObserveProfile();
        }
        FocusSnapshot focus = CaptureFocus();
        if (options.ProfileEntry == "activate_profile_flags_0" &&
            sequenceIndex == 0)
        {
            int preFirstCorpusModifiers =
                (int)System.Windows.Forms.Control.ModifierKeys;
            bool preFirstCorpusCapsLockOn =
                System.Windows.Forms.Control.IsKeyLocked(
                    System.Windows.Forms.Keys.CapsLock);
            long preFirstCorpusObservationFinishedQpcNs =
                MonotonicNs(Stopwatch.GetTimestamp());
            Dictionary<string, object> observation =
                new Dictionary<string, object>();
            observation["started_qpc_ns"] =
                preFirstCorpusObservationStartedQpcNs;
            observation["finished_qpc_ns"] =
                preFirstCorpusObservationFinishedQpcNs;
            observation["profile"] = preFirstCorpusProfile.ToJson();
            observation["focus"] = focus.ToJson();
            observation["keyboard_modifiers"] = preFirstCorpusModifiers;
            observation["caps_lock_on"] = preFirstCorpusCapsLockOn;
            result["pre_first_corpus_observation"] = observation;
        }
        if (!focus.EditorFocused || !focus.ForegroundOwnsEditor)
        {
            allSendFocusValid = false;
            ((Dictionary<string, object>)result["focus"])["lost_before_send"] =
                focus.ToJson();
            FinishFailure("focus_lost_before_send");
            return;
        }
        if (corpusProfile != null && !corpusProfile.MatchesExpected)
        {
            FinishFailure("active_profile_mismatch_before_corpus_send");
            return;
        }

        if (sequenceIndex == 0)
        {
            result["pre_first_key_tsf_focused_view"] =
                ObserveFirstKeyTsfFocusedView(focus);
            sendStartedMonotonicNs =
                MonotonicNs(Stopwatch.GetTimestamp());
            ((Dictionary<string, object>)result["send"])[
                "started_monotonic_ns"] = sendStartedMonotonicNs;
            result["true_os_input"] = "ATTEMPTED";
        }
        bool firstKey = sequenceIndex == 0;
        KeyStroke key = sequence[sequenceIndex++];
        SendKey(key, firstKey);
    }

    private static Dictionary<string, object> ObserveFirstKeyTsfFocusedView(
        FocusSnapshot focus)
    {
        if (IntPtr.Size != 8 ||
            Marshal.SizeOf(typeof(NativeFocusedViewObservation)) != 64)
        {
            throw new InvalidOperationException(
                "First-key TSF focus probe requires the x64 ABI.");
        }
        NativeFocusedViewObservation native =
            new NativeFocusedViewObservation();
        long started = MonotonicNs(Stopwatch.GetTimestamp());
        int call = NativeMethods.LkhObserveFocusedViewWindow(ref native);
        long finished = MonotonicNs(Stopwatch.GetTimestamp());
        string window = HexHandle(native.WindowHandle);
        return new Dictionary<string, object>(StringComparer.Ordinal)
        {
            { "started_qpc_ns", started },
            { "finished_qpc_ns", finished },
            { "native_hresult", call },
            { "manager_hresult", native.GetManagerResult },
            { "manager_present", native.ManagerPresent != 0 },
            { "focus_hresult", native.GetFocusResult },
            { "document_present", native.FocusDocumentPresent != 0 },
            { "top_hresult", native.GetTopResult },
            { "context_present", native.TopContextPresent != 0 },
            { "active_view_hresult", native.GetActiveViewResult },
            { "view_present", native.ActiveViewPresent != 0 },
            { "window_hresult", native.GetWindowResult },
            { "window", window },
            { "document_identity", "0x" + native.DocumentIdentity.ToString("x") },
            { "context_identity", "0x" + native.ContextIdentity.ToString("x") },
            { "expected_focus_window", focus.FocusedHwnd },
            { "expected_window", focus.EditorTopLevelHwnd },
            { "matches_editor", call == 0 &&
                native.GetManagerResult == 0 && native.ManagerPresent != 0 &&
                native.GetFocusResult == 0 && native.FocusDocumentPresent != 0 &&
                native.GetTopResult == 0 && native.TopContextPresent != 0 &&
                native.GetActiveViewResult == 0 && native.ActiveViewPresent != 0 &&
                native.GetWindowResult == 0 &&
                (String.Equals(window, focus.FocusedHwnd,
                    StringComparison.OrdinalIgnoreCase) ||
                 String.Equals(window, focus.EditorTopLevelHwnd,
                    StringComparison.OrdinalIgnoreCase)) }
        };
    }

    private void TickWaitForText()
    {
        string actualText;
        long readStartedMonotonicNs =
            MonotonicNs(Stopwatch.GetTimestamp());
        bool readSucceeded = surface.TryGetEditorText(out actualText);
        long readFinishedMonotonicNs =
            MonotonicNs(Stopwatch.GetTimestamp());
        if (!readSucceeded)
        {
            actualText = "";
        }
        if (readSucceeded &&
            actualText == options.ExpectedSequenceText &&
            !result.ContainsKey("text_readback"))
        {
            result["text_readback"] =
                new Dictionary<string, object>(StringComparer.Ordinal)
                {
                    { "started_monotonic_ns", readStartedMonotonicNs },
                    { "finished_monotonic_ns", readFinishedMonotonicNs },
                    { "matches_expected", true }
                };
        }
        result["actual_text"] = actualText;
        result["manager_after_input"] = ObserveManager();
        lastProfile = ObserveProfile();
        ((Dictionary<string, object>)result["profile"])["active_after_input"] =
            lastProfile.ToJson();
        LoadedDll loaded = ObserveLoadedDll();
        RecordLoadedDll(loaded);
        if (actualText == options.ExpectedSequenceText &&
            loaded.IsUnique)
        {
            FinishSuccessOrIdentityFailure();
        }
    }

    private void SendKey(KeyStroke key, bool firstKey)
    {
        uint scanCode = NativeMethods.MapVirtualKey(
            (uint)key.VirtualKey,
            0);
        Dictionary<string, object> row =
            new Dictionary<string, object>(StringComparer.Ordinal);
        row["key"] = key.Name;
        row["virtual_key"] = key.VirtualKey;
        row["scan_code"] = scanCode;
        Dictionary<string, object> down = SendKeyEvent(
            key.VirtualKey,
            scanCode,
            false);
        row["down"] = down;
        row["up"] = SendKeyEvent(
            key.VirtualKey,
            scanCode,
            true);
        sendEvents.Add(row);
        if (firstKey)
        {
            RecordActivationToFirstKeyTiming(down);
        }
    }

    private void RecordActivationToFirstKeyTiming(
        Dictionary<string, object> firstKeyDown)
    {
        if (options.ProfileEntry != "activate_profile_flags_0")
        {
            return;
        }

        Dictionary<string, object> profile =
            (Dictionary<string, object>)result["profile"];
        Dictionary<string, object> request =
            (Dictionary<string, object>)profile["request"];
        object finishedValue = request["finished_qpc_ns"];
        if (!activationCalled || finishedValue == null)
        {
            throw new InvalidOperationException(
                "ActivateProfile completion time is missing.");
        }
        long activationFinishedQpcNs = Convert.ToInt64(finishedValue);
        long firstKeyStartedQpcNs =
            Convert.ToInt64(firstKeyDown["started_monotonic_ns"]);
        if (firstKeyStartedQpcNs < activationFinishedQpcNs)
        {
            throw new InvalidOperationException(
                "First key preceded ActivateProfile completion.");
        }
        request["first_key_started_qpc_ns"] = firstKeyStartedQpcNs;
        request["activation_return_to_first_key_ns"] =
            firstKeyStartedQpcNs - activationFinishedQpcNs;
    }

    private Dictionary<string, object> SendKeyEvent(
        ushort virtualKey,
        uint scanCode,
        bool keyUp)
    {
        NativeInput input = new NativeInput();
        input.Type = 1;
        input.Keyboard.VirtualKey = virtualKey;
        input.Keyboard.ScanCode = (ushort)scanCode;
        input.Keyboard.Flags =
            0x0008u | (keyUp ? 0x0002u : 0u);
        input.Keyboard.ExtraInfo = UIntPtr.Zero;
        long started = MonotonicNs(Stopwatch.GetTimestamp());
        uint sent = NativeMethods.SendInput(
            1,
            new NativeInput[] { input },
            Marshal.SizeOf(typeof(NativeInput)));
        long finished = MonotonicNs(Stopwatch.GetTimestamp());
        int error = sent == 0 ? Marshal.GetLastWin32Error() : 0;
        result["actual_send_count"] =
            Convert.ToUInt32(result["actual_send_count"]) + sent;

        Dictionary<string, object> send =
            new Dictionary<string, object>(StringComparer.Ordinal);
        send["key_up"] = keyUp;
        send["flags"] = input.Keyboard.Flags;
        send["sent_count"] = sent;
        send["win32_error"] = error;
        send["started_monotonic_ns"] = started;
        send["finished_monotonic_ns"] = finished;
        return send;
    }

    private FocusSnapshot CaptureFocus()
    {
        return surface.CaptureFocus();
    }

    private Dictionary<string, object> ObserveManager()
    {
        NativeManagerObservation observation =
            new NativeManagerObservation();
        NativeMethods.LkhObserveExistingThreadManager(ref observation);
        return ManagerSnapshot.FromNative(observation);
    }

    private ProfileSnapshot ObserveProfile()
    {
        NativeProfileObservation observation =
            new NativeProfileObservation();
        NativeMethods.LkhReadActiveProfile(ref observation);
        return ProfileSnapshot.FromNative(observation);
    }

    private static Dictionary<string, object> ManagerNotCalled()
    {
        Dictionary<string, object> result =
            new Dictionary<string, object>(StringComparer.Ordinal);
        result["status"] = "not_called";
        result["tf_get_thread_mgr_hresult"] = null;
        result["manager_present"] = null;
        return result;
    }

    private LoadedDll ObserveLoadedDll()
    {
        List<object> modules = new List<object>();
        List<string> paths = new List<string>();
        List<string> errors = new List<string>();
        try
        {
            Process process = Process.GetCurrentProcess();
            process.Refresh();
            foreach (ProcessModule module in process.Modules)
            {
                if (!String.Equals(
                    module.ModuleName,
                    "BoshiamyTsf.dll",
                    StringComparison.OrdinalIgnoreCase))
                {
                    continue;
                }
                string path = Path.GetFullPath(module.FileName);
                Dictionary<string, object> row =
                    new Dictionary<string, object>(StringComparer.Ordinal);
                row["path"] = path;
                try
                {
                    string hash;
                    if (!dllHashCache.TryGetValue(path, out hash))
                    {
                        hash = Sha256(path);
                        dllHashCache[path] = hash;
                    }
                    row["sha256"] = hash;
                    paths.Add(path + "\n" + hash);
                }
                catch (Exception exception)
                {
                    row["sha256"] = "";
                    row["error"] = exception.Message;
                    errors.Add(exception.Message);
                }
                modules.Add(row);
            }
        }
        catch (Exception exception)
        {
            errors.Add(exception.Message);
        }
        return new LoadedDll(modules, paths, errors);
    }

    private void RecordLoadedDll(LoadedDll loaded)
    {
        result["loaded_modules"] = loaded.Modules;
        result["loaded_dll_count"] = loaded.Paths.Count;
        result["loaded_dll_errors"] = loaded.Errors;
        if (loaded.Paths.Count == 1)
        {
            string[] parts = loaded.Paths[0].Split(new char[] { '\n' }, 2);
            result["actual_dll_path"] = parts[0];
            result["actual_dll_sha256"] =
                parts.Length == 2 ? parts[1] : "";
        }
        else
        {
            result["actual_dll_path"] = "";
            result["actual_dll_sha256"] = "";
        }
    }

    private void FinishSuccessOrIdentityFailure()
    {
        FocusSnapshot finalFocus = CaptureFocus();
        ((Dictionary<string, object>)result["focus"])["after_input"] =
            finalFocus.ToJson();
        ProfileSnapshot finalProfile = ObserveProfile();
        ((Dictionary<string, object>)result["profile"])["final"] =
            finalProfile.ToJson();
        RecordProfileIdentity(finalProfile);

        ContractIdentity identity = new ContractIdentity();
        identity.RequestedHostKind = options.HostKind;
        identity.HostProof = surface.CaptureHostProof();
        RecordHostProof(identity.HostProof);
        identity.ExpectedText = options.ExpectedSequenceText;
        identity.ExpectedTimerIntervalMs = options.KeyIntervalMs;
        if (!surface.TryGetEditorText(out identity.ActualText))
        {
            identity.ActualText = "";
        }
        identity.ExpectedDllPath =
            result["actual_dll_path"] == null ? "" : "required";
        identity.ActualDllPath = Convert.ToString(result["actual_dll_path"]);
        identity.ExpectedDllSha256 = options.ExpectedDllSha256;
        identity.ActualDllSha256 =
            Convert.ToString(result["actual_dll_sha256"]);
        identity.ExpectedServiceClsid =
            InputHostOptions.ExpectedServiceClsid;
        identity.ActualServiceClsid = finalProfile.ServiceClsid;
        identity.ExpectedProfileGuid =
            InputHostOptions.ExpectedProfileGuid;
        identity.ActualProfileGuid = finalProfile.ProfileGuid;
        identity.ExpectedLanguage = InputHostOptions.ExpectedLanguage;
        identity.ActualLanguage = finalProfile.Language;
        identity.EditorFocused = allSendFocusValid &&
            finalFocus.EditorFocused;
        identity.ForegroundIsEditor = allSendFocusValid &&
            finalFocus.ForegroundOwnsEditor;
        identity.ExpectedSendCount = options.ExpectedSendCount;
        identity.ActualSendCount =
            Convert.ToUInt32(result["actual_send_count"]);
        identity.TimedOut = false;
        identity.ErrorReason = null;
        identity.RequiresProfileActivationSOk =
            options.ProfileEntry == "activate_profile_flags_0";
        identity.ProfileActivationHresult = activationHresult;
        identity.RequiresFocusAway =
            options.FocusScenario == "focus_away_back";
        identity.FocusAwayObserved = focusAwayObserved;

        if (Acceptance.Evaluate(identity))
        {
            result["true_os_input"] = "COVERED";
            result["outcome"] = "PASS";
            result["error_reason"] = null;
            result["utc_finished"] = DateTime.UtcNow.ToString("o");
            Finish(0);
        }
        else
        {
            FinishFailure(IdentityFailure(identity));
        }
    }

    private static string IdentityFailure(ContractIdentity identity)
    {
        if (!HostProofAcceptance.Evaluate(
            identity.RequestedHostKind,
            identity.HostProof,
            identity.ExpectedTimerIntervalMs))
        {
            return "host_proof_rejected";
        }
        if (identity.ActualText != identity.ExpectedText)
        {
            return "text_mismatch";
        }
        if (String.IsNullOrEmpty(identity.ActualDllPath) ||
            String.IsNullOrEmpty(identity.ActualDllSha256))
        {
            return "loaded_dll_missing";
        }
        if (identity.ActualDllSha256 != identity.ExpectedDllSha256)
        {
            return "loaded_dll_hash_mismatch";
        }
        if (identity.ActualServiceClsid != identity.ExpectedServiceClsid ||
            identity.ActualProfileGuid != identity.ExpectedProfileGuid ||
            identity.ActualLanguage != identity.ExpectedLanguage)
        {
            return "active_profile_mismatch";
        }
        if (!identity.EditorFocused || !identity.ForegroundIsEditor)
        {
            return "focus_mismatch";
        }
        if (identity.ActualSendCount != identity.ExpectedSendCount)
        {
            return "send_count_mismatch";
        }
        return "oracle_rejected";
    }

    private void RecordProfileIdentity(ProfileSnapshot profile)
    {
        result["actual_service_clsid"] = profile.ServiceClsid;
        result["actual_profile_guid"] = profile.ProfileGuid;
        result["actual_language"] = profile.Language;
    }

    private void FinishFailure(string reason)
    {
        if (finished)
        {
            return;
        }
        string actualText;
        if (surface.TryGetEditorText(out actualText))
        {
            result["actual_text"] = actualText;
        }
        if (lastProfile != null)
        {
            RecordProfileIdentity(lastProfile);
        }
        result["actual_send_count"] =
            Convert.ToUInt32(result["actual_send_count"]);
        ((Dictionary<string, object>)result["send"])["events"] = sendEvents;
        result["outcome"] = "FAIL";
        result["error_reason"] = reason;
        result["utc_finished"] = DateTime.UtcNow.ToString("o");
        Finish(1);
    }

    private void Finish(int exitCode)
    {
        if (finished)
        {
            return;
        }
        finished = true;
        surface.StopTicks();
        result["exit_code"] = exitCode;
        try
        {
            PostResultTeardown.WriteThenTeardown(
                options.Mode,
                options.ResultPath,
                result,
                exitCode,
                ResultJson.Write,
                NativeMethods.LkhDeactivateExistingThreadManager);
        }
        finally
        {
            surface.CloseOwnedHost();
        }
    }

    private static string Sha256(string path)
    {
        using (FileStream input = new FileStream(
            path,
            FileMode.Open,
            FileAccess.Read,
            FileShare.ReadWrite | FileShare.Delete))
        using (SHA256 hash = SHA256.Create())
        {
            byte[] bytes = hash.ComputeHash(input);
            StringBuilder text = new StringBuilder(bytes.Length * 2);
            for (int index = 0; index < bytes.Length; ++index)
            {
                text.Append(bytes[index].ToString("x2"));
            }
            return text.ToString();
        }
    }

    internal static long MonotonicNs(long timestamp)
    {
        long seconds = timestamp / Stopwatch.Frequency;
        long remainder = timestamp % Stopwatch.Frequency;
        return seconds * 1000000000L +
            remainder * 1000000000L / Stopwatch.Frequency;
    }

    internal static string HexHandle(IntPtr handle)
    {
        return "0x" + handle.ToString("x");
    }

    internal static string HResultHex(int value)
    {
        return "0x" + unchecked((uint)value).ToString("x8");
    }
}

internal sealed class InputHostForm : Form, IInputHostSurface
{
    private readonly Dictionary<string, object> result;
    private readonly TextBox editor;
    private readonly Button awayTarget;
    private readonly System.Windows.Forms.Timer timer;
    private readonly InputHostSession session;
    private InputHostSession.NativeMessageObservationWindow
        editorNativeMessageObserver;
    private InputHostSession.NativeMessageObservationWindow
        formNativeMessageObserver;
    private readonly System.Windows.Forms.ImeMode
        editorImeModeConfiguration;
    private readonly System.Windows.Forms.ImeMode
        parentImeModeConfiguration;
    private bool closing;

    internal InputHostForm(
        InputHostOptions inputOptions,
        Dictionary<string, object> inputResult)
    {
        result = inputResult;
        session = new InputHostSession(inputOptions, result, this);
        Text = "LiuKai WinForms TextBox input fixture";
        Width = 760;
        Height = 180;
        StartPosition = FormStartPosition.CenterScreen;
        parentImeModeConfiguration =
            System.Windows.Forms.ImeMode.Inherit;
        ImeMode = parentImeModeConfiguration;

        editor = new TextBox();
        editor.Name = "ordinary_text_box";
        editor.Left = 20;
        editor.Top = 20;
        editor.Width = 700;
        editorImeModeConfiguration =
            System.Windows.Forms.ImeMode.Inherit;
        editor.ImeMode = editorImeModeConfiguration;
        Controls.Add(editor);

        awayTarget = new Button();
        awayTarget.Name = "focus_away_target";
        awayTarget.Text = "Focus away target";
        awayTarget.Left = 20;
        awayTarget.Top = 65;
        Controls.Add(awayTarget);

        timer = new System.Windows.Forms.Timer();
        timer.Interval = inputOptions.KeyIntervalMs;
        timer.Tick += delegate(object sender, EventArgs arguments)
        {
            session.Tick();
        };
        Shown += delegate(object sender, EventArgs arguments)
        {
            session.HostShown();
        };
        FormClosing += delegate(
            object sender,
            FormClosingEventArgs arguments)
        {
            closing = true;
            session.HostClosing();
        };
        FormClosed += delegate(
            object sender,
            FormClosedEventArgs arguments)
        {
            ReleaseNativeMessageObservers();
        };
    }

    internal int ExitCode
    {
        get { return session.ExitCode; }
    }

    internal int Run()
    {
        try
        {
            System.Windows.Forms.Application.Run(this);
            return session.ExitCode;
        }
        finally
        {
            Dispose();
        }
    }

    internal System.Windows.Forms.ImeMode EditorImeModeConfiguration
    {
        get { return editorImeModeConfiguration; }
    }

    internal System.Windows.Forms.ImeMode ParentImeModeConfiguration
    {
        get { return parentImeModeConfiguration; }
    }

    public HostRuntimeProof CaptureHostProof()
    {
        return HostRuntimeProof.WinFormsTextBox(
            editor.GetType().FullName,
            editor.GetType() == typeof(TextBox),
            editorImeModeConfiguration,
            parentImeModeConfiguration);
    }

    public void RecordRuntimeEvidence(
        Dictionary<string, object> evidence)
    {
        evidence["control_type"] = editor.GetType().FullName;
        evidence["control_type_exact"] =
            editor.GetType() == typeof(TextBox);
        evidence["editor_ime_mode"] = editor.ImeMode.ToString();
        evidence["parent_ime_mode"] = ImeMode.ToString();
        evidence["editor_ime_mode_configured"] =
            editorImeModeConfiguration.ToString();
        evidence["parent_ime_mode_configured"] =
            parentImeModeConfiguration.ToString();
        evidence["window_hwnd"] = InputHostSession.HexHandle(Handle);
        evidence["editor_hwnd"] =
            InputHostSession.HexHandle(editor.Handle);
        evidence["editor_hwnd_kind"] = "independent_win32_edit";
        evidence["editor_hwnd_independent"] = true;
        evidence["top_level_type"] = GetType().FullName;
    }

    public void OnHostShown(Dictionary<string, object> evidence)
    {
        AttachNativeMessageObservers(evidence);
    }

    public void ActivateHost()
    {
        Activate();
    }

    public void FocusEditor()
    {
        editor.Focus();
    }

    public IntPtr FocusAwayTarget()
    {
        awayTarget.Focus();
        return NativeMethods.GetFocus();
    }

    public IntPtr AwayTargetHandle
    {
        get { return awayTarget.Handle; }
    }

    public FocusSnapshot CaptureFocus()
    {
        IntPtr foreground = NativeMethods.GetForegroundWindow();
        IntPtr focused = NativeMethods.GetFocus();
        IntPtr topLevel = NativeMethods.GetAncestor(editor.Handle, 2);
        return new FocusSnapshot(
            InputHostSession.HexHandle(foreground),
            InputHostSession.HexHandle(focused),
            InputHostSession.HexHandle(topLevel),
            focused == editor.Handle,
            foreground == topLevel);
    }

    public InputHostClickTarget CaptureClickTarget()
    {
        Point center = Point.Empty;
        if (Visible &&
            editor.Visible &&
            WindowState != FormWindowState.Minimized &&
            editor.Width > 0 &&
            editor.Height > 0)
        {
            center = editor.PointToScreen(new Point(
                editor.Width / 2,
                editor.Height / 2));
        }
        return new InputHostClickTarget(
            Visible,
            editor.Visible,
            WindowState == FormWindowState.Minimized,
            editor.Width,
            editor.Height,
            center,
            editor.Handle,
            editor.Handle,
            "independent_win32_edit",
            true);
    }

    public bool TryGetEditorText(out string text)
    {
        text = "";
        if (editor.IsDisposed || !editor.IsHandleCreated)
        {
            return false;
        }
        text = editor.Text;
        return true;
    }

    public void StartTicks()
    {
        timer.Start();
    }

    public void StopTicks()
    {
        timer.Stop();
    }

    public void CloseOwnedHost()
    {
        if (!closing)
        {
            Close();
        }
    }

    private void AttachNativeMessageObservers(
        Dictionary<string, object> evidence)
    {
        try
        {
            List<object> observations = new List<object>(128);
            evidence["native_message_observations"] = observations;
            evidence["native_message_observations_dropped"] = 0;
            evidence["native_message_observer_initialized"] = false;
            evidence["native_message_observer_error_type"] = null;
            editorNativeMessageObserver =
                new InputHostSession.NativeMessageObservationWindow(
                    "editor",
                    observations,
                    evidence);
            editorNativeMessageObserver.AssignHandle(editor.Handle);
            formNativeMessageObserver =
                new InputHostSession.NativeMessageObservationWindow(
                    "form",
                    observations,
                    evidence);
            formNativeMessageObserver.AssignHandle(Handle);
            evidence["native_message_observer_initialized"] = true;
        }
        catch (Exception exception)
        {
            InputHostSession.RecordNativeMessageObserverError(
                evidence,
                exception);
            ReleaseNativeMessageObservers();
        }
    }

    private void ReleaseNativeMessageObservers()
    {
        InputHostSession.NativeMessageObservationWindow editorObserver =
            editorNativeMessageObserver;
        editorNativeMessageObserver = null;
        try
        {
            if (editorObserver != null &&
                editorObserver.Handle != IntPtr.Zero)
            {
                editorObserver.ReleaseHandle();
            }
        }
        catch (Exception exception)
        {
            InputHostSession.RecordNativeMessageObserverError(
                result,
                exception);
        }

        InputHostSession.NativeMessageObservationWindow formObserver =
            formNativeMessageObserver;
        formNativeMessageObserver = null;
        try
        {
            if (formObserver != null &&
                formObserver.Handle != IntPtr.Zero)
            {
                formObserver.ReleaseHandle();
            }
        }
        catch (Exception exception)
        {
            InputHostSession.RecordNativeMessageObserverError(
                result,
                exception);
        }
    }

    protected override void Dispose(bool disposing)
    {
        if (disposing)
        {
            timer.Stop();
            timer.Dispose();
            ReleaseNativeMessageObservers();
        }
        base.Dispose(disposing);
    }
}

internal sealed class NativeRichEditControl : Control
{
    private const uint WsExClientEdge = 0x00000200u;
    private const uint WsChild = 0x40000000u;
    private const uint WsVisible = 0x10000000u;
    private const uint WsTabStop = 0x00010000u;
    private const uint WsVScroll = 0x00200000u;
    private const uint EsMultiline = 0x0004u;
    private const uint EsAutoVScroll = 0x0040u;
    private const uint EsWantReturn = 0x1000u;
    internal const uint SesUseCtf = 0x00010000u;
    private const uint EmSetEditStyle = 0x00000400u + 204u;
    private const uint EmGetEditStyle = 0x00000400u + 205u;
    private readonly IntPtr msftEditModule;
    private IntPtr editorHandle;
    private bool editorCreationAttempted;
    private bool editStyleWriteObserved;

    internal NativeRichEditControl(IntPtr inputMsftEditModule)
    {
        if (inputMsftEditModule == IntPtr.Zero)
        {
            throw new ArgumentException(
                "The loaded msftedit.dll module is required",
                "inputMsftEditModule");
        }
        msftEditModule = inputMsftEditModule;
    }

    internal IntPtr EditorHandle
    {
        get { return editorHandle; }
    }

    internal bool EditorVisible
    {
        get
        {
            return editorHandle != IntPtr.Zero &&
                NativeMethods.IsWindow(editorHandle) &&
                NativeMethods.IsWindowVisible(editorHandle);
        }
    }

    protected override void OnHandleCreated(EventArgs arguments)
    {
        base.OnHandleCreated(arguments);
        CreateNativeEditor();
    }

    protected override void OnResize(EventArgs arguments)
    {
        base.OnResize(arguments);
        if (editorHandle != IntPtr.Zero &&
            !ResizeNativeEditor())
        {
            DestroyNativeEditor();
        }
    }

    protected override void OnHandleDestroyed(EventArgs arguments)
    {
        DestroyNativeEditor();
        editorCreationAttempted = false;
        base.OnHandleDestroyed(arguments);
    }

    protected override void Dispose(bool disposing)
    {
        if (disposing)
        {
            DestroyNativeEditor();
        }
        base.Dispose(disposing);
    }

    internal void FocusEditor()
    {
        if (editorHandle != IntPtr.Zero &&
            NativeMethods.IsWindow(editorHandle))
        {
            NativeMethods.SetFocus(editorHandle);
        }
    }

    internal bool TryGetEditorText(out string text)
    {
        text = "";
        if (editorHandle == IntPtr.Zero ||
            !NativeMethods.IsWindow(editorHandle))
        {
            return false;
        }

        int length = NativeMethods.GetWindowTextLength(editorHandle);
        if (length == 0)
        {
            return true;
        }
        StringBuilder buffer = new StringBuilder(length + 1);
        int copied = NativeMethods.GetWindowText(
            editorHandle,
            buffer,
            buffer.Capacity);
        if (copied <= 0)
        {
            return false;
        }
        text = buffer.ToString();
        return true;
    }

    internal HostRuntimeProof CaptureHostProof(
        IntPtr msftEditModule,
        string expectedSystemModulePath)
    {
        HostRuntimeProof proof = new HostRuntimeProof();
        proof.ActualHostKind =
            InputHostOptions.RichEdit50WHostKind;
        IntPtr nativeEditor = editorHandle;
        proof.RichEditNativeHwndPresent =
            IsHandleCreated &&
            nativeEditor != IntPtr.Zero &&
            NativeMethods.IsWindow(nativeEditor);
        string modulePath = NativeMethods.GetModuleFileName(msftEditModule);
        proof.RichEditSystemModuleLoaded =
            msftEditModule != IntPtr.Zero &&
            !String.IsNullOrEmpty(modulePath) &&
            String.Equals(
                Path.GetFullPath(modulePath),
                Path.GetFullPath(expectedSystemModulePath),
                StringComparison.OrdinalIgnoreCase);
        proof.RichEditSystemModulePath = modulePath;

        StringBuilder className = new StringBuilder(256);
        proof.NativeClassReadbackPresent =
            proof.RichEditNativeHwndPresent &&
            NativeMethods.GetClassName(
                nativeEditor,
                className,
                className.Capacity) != 0;
        proof.NativeClassName =
            proof.NativeClassReadbackPresent ? className.ToString() : "";

        if (proof.RichEditNativeHwndPresent &&
            !editStyleWriteObserved)
        {
            NativeMethods.SendMessage(
                nativeEditor,
                EmSetEditStyle,
                new IntPtr(unchecked((int)SesUseCtf)),
                new IntPtr(unchecked((int)SesUseCtf)));
            editStyleWriteObserved = true;
        }
        proof.EditStyleWriteObserved = editStyleWriteObserved;
        proof.EditStyleWriteUsesOnlySesUseCtf =
            editStyleWriteObserved;

        if (proof.RichEditNativeHwndPresent)
        {
            IntPtr style = NativeMethods.SendMessage(
                nativeEditor,
                EmGetEditStyle,
                IntPtr.Zero,
                IntPtr.Zero);
            proof.EditStyleReadbackPresent = true;
            proof.EditStyleReadback =
                unchecked((uint)style.ToInt64());
            proof.EditStyleReadbackHasSesUseCtf =
                (proof.EditStyleReadback & SesUseCtf) != 0;
        }
        return proof;
    }

    private void CreateNativeEditor()
    {
        if (editorCreationAttempted ||
            editorHandle != IntPtr.Zero)
        {
            return;
        }
        editorCreationAttempted = true;
        editorHandle = NativeMethods.CreateWindowEx(
            WsExClientEdge,
            "RICHEDIT50W",
            "",
            WsChild |
                WsVisible |
                WsTabStop |
                WsVScroll |
                EsMultiline |
                EsAutoVScroll |
                EsWantReturn,
            0,
            0,
            ClientSize.Width,
            ClientSize.Height,
            Handle,
            IntPtr.Zero,
            msftEditModule,
            IntPtr.Zero);
        if (editorHandle == IntPtr.Zero)
        {
            return;
        }
        if (!ResizeNativeEditor())
        {
            DestroyNativeEditor();
        }
    }

    private bool ResizeNativeEditor()
    {
        if (editorHandle == IntPtr.Zero ||
            !NativeMethods.IsWindow(editorHandle))
        {
            return false;
        }
        return NativeMethods.MoveWindow(
            editorHandle,
            0,
            0,
            ClientSize.Width,
            ClientSize.Height,
            true);
    }

    private void DestroyNativeEditor()
    {
        IntPtr handle = editorHandle;
        if (handle == IntPtr.Zero)
        {
            return;
        }
        if (NativeMethods.IsWindow(handle) &&
            !NativeMethods.DestroyWindow(handle))
        {
            throw new System.ComponentModel.Win32Exception(
                Marshal.GetLastWin32Error(),
                "Unable to destroy the owned RichEdit child.");
        }
        editorHandle = IntPtr.Zero;
    }
}

internal sealed class InputHostRichEditForm : Form, IInputHostSurface
{
    private readonly Dictionary<string, object> result;
    private readonly NativeRichEditControl editor;
    private readonly System.Windows.Forms.Timer timer;
    private readonly InputHostSession session;
    private readonly IntPtr msftEditModule;
    private readonly string msftEditPath;
    private bool closing;
    private bool moduleReleased;

    internal InputHostRichEditForm(
        InputHostOptions inputOptions,
        Dictionary<string, object> inputResult)
    {
        result = inputResult;
        msftEditPath = Path.Combine(
            Environment.SystemDirectory,
            "msftedit.dll");
        msftEditModule = NativeMethods.LoadLibrary(msftEditPath);
        if (msftEditModule == IntPtr.Zero)
        {
            throw new System.ComponentModel.Win32Exception(
                Marshal.GetLastWin32Error(),
                "Unable to load the system msftedit.dll.");
        }

        session = new InputHostSession(inputOptions, result, this);
        Text = "LiuKai native RichEdit 5.0 input fixture";
        Width = 760;
        Height = 180;
        StartPosition = FormStartPosition.CenterScreen;

        editor = new NativeRichEditControl(msftEditModule);
        editor.Name = "native_richedit50w";
        editor.Left = 20;
        editor.Top = 20;
        editor.Width = 700;
        editor.Height = 45;
        Controls.Add(editor);

        timer = new System.Windows.Forms.Timer();
        timer.Interval = inputOptions.KeyIntervalMs;
        timer.Tick += delegate(object sender, EventArgs arguments)
        {
            session.Tick();
        };
        Shown += delegate(object sender, EventArgs arguments)
        {
            session.HostShown();
        };
        FormClosing += delegate(
            object sender,
            FormClosingEventArgs arguments)
        {
            closing = true;
            session.HostClosing();
        };
    }

    internal int ExitCode
    {
        get { return session.ExitCode; }
    }

    internal int Run()
    {
        try
        {
            System.Windows.Forms.Application.Run(this);
            return session.ExitCode;
        }
        finally
        {
            Dispose();
        }
    }

    public HostRuntimeProof CaptureHostProof()
    {
        return editor.CaptureHostProof(msftEditModule, msftEditPath);
    }

    public void RecordRuntimeEvidence(
        Dictionary<string, object> evidence)
    {
        evidence["control_type"] = editor.GetType().FullName;
        evidence["managed_wrapper_type_exact"] =
            editor.GetType() == typeof(NativeRichEditControl);
        evidence["control_type_exact"] = false;
        evidence["window_hwnd"] = InputHostSession.HexHandle(Handle);
        evidence["editor_hwnd"] =
            InputHostSession.HexHandle(editor.EditorHandle);
        evidence["editor_hwnd_kind"] = "native_richedit50w";
        evidence["editor_hwnd_independent"] = true;
        evidence["top_level_type"] = GetType().FullName;
    }

    public void OnHostShown(Dictionary<string, object> evidence)
    {
    }

    public void ActivateHost()
    {
        Activate();
    }

    public void FocusEditor()
    {
        editor.FocusEditor();
    }

    public IntPtr FocusAwayTarget()
    {
        throw new InvalidOperationException(
            "RichEdit host does not support focus-away scenarios.");
    }

    public IntPtr AwayTargetHandle
    {
        get { return IntPtr.Zero; }
    }

    public FocusSnapshot CaptureFocus()
    {
        IntPtr foreground = NativeMethods.GetForegroundWindow();
        IntPtr focused = NativeMethods.GetFocus();
        IntPtr nativeEditor = editor.EditorHandle;
        IntPtr topLevel =
            nativeEditor == IntPtr.Zero ?
                IntPtr.Zero :
                NativeMethods.GetAncestor(nativeEditor, 2);
        return new FocusSnapshot(
            InputHostSession.HexHandle(foreground),
            InputHostSession.HexHandle(focused),
            InputHostSession.HexHandle(topLevel),
            nativeEditor != IntPtr.Zero &&
                focused == nativeEditor,
            topLevel != IntPtr.Zero &&
                foreground == topLevel);
    }

    public InputHostClickTarget CaptureClickTarget()
    {
        Point center = Point.Empty;
        if (Visible &&
            editor.EditorVisible &&
            WindowState != FormWindowState.Minimized &&
            editor.Width > 0 &&
            editor.Height > 0)
        {
            center = editor.PointToScreen(new Point(
                editor.Width / 2,
                editor.Height / 2));
        }
        return new InputHostClickTarget(
            Visible,
            editor.EditorVisible,
            WindowState == FormWindowState.Minimized,
            editor.Width,
            editor.Height,
            center,
            editor.EditorHandle,
            editor.EditorHandle,
            "native_richedit50w",
            true);
    }

    public bool TryGetEditorText(out string text)
    {
        text = "";
        return editor.TryGetEditorText(out text);
    }

    public void StartTicks()
    {
        timer.Start();
    }

    public void StopTicks()
    {
        timer.Stop();
    }

    public void CloseOwnedHost()
    {
        if (!closing)
        {
            Close();
        }
    }

    private void ReleaseMsftEdit()
    {
        if (!moduleReleased && msftEditModule != IntPtr.Zero)
        {
            moduleReleased = true;
            NativeMethods.FreeLibrary(msftEditModule);
        }
    }

    protected override void Dispose(bool disposing)
    {
        if (disposing)
        {
            timer.Stop();
            timer.Dispose();
        }
        base.Dispose(disposing);
        if (disposing)
        {
            ReleaseMsftEdit();
        }
    }
}

internal sealed class InputHostWpfSurface : IInputHostSurface
{
    private readonly Dictionary<string, object> result;
    private readonly System.Windows.Application application;
    private readonly System.Windows.Window window;
    private readonly System.Windows.Controls.TextBox editor;
    private readonly System.Windows.Threading.DispatcherTimer timer;
    private readonly InputHostSession session;
    private bool applicationRunObserved;
    private bool closing;

    internal InputHostWpfSurface(
        InputHostOptions inputOptions,
        Dictionary<string, object> inputResult)
    {
        result = inputResult;
        application = new System.Windows.Application();
        application.ShutdownMode =
            System.Windows.ShutdownMode.OnLastWindowClose;

        window = new System.Windows.Window();
        window.Title = "LiuKai WPF TextBox input fixture";
        window.Width = 760;
        window.Height = 180;
        window.WindowStartupLocation =
            System.Windows.WindowStartupLocation.CenterScreen;

        System.Windows.Controls.Grid grid =
            new System.Windows.Controls.Grid();
        editor = new System.Windows.Controls.TextBox();
        editor.Name = "wpf_text_box";
        editor.Width = 700;
        editor.Height = 45;
        editor.HorizontalAlignment =
            System.Windows.HorizontalAlignment.Center;
        editor.VerticalAlignment =
            System.Windows.VerticalAlignment.Center;
        grid.Children.Add(editor);
        window.Content = grid;

        timer =
            new System.Windows.Threading.DispatcherTimer(
                System.Windows.Threading.DispatcherPriority.Normal,
                window.Dispatcher);
        timer.Interval = TimeSpan.FromMilliseconds(inputOptions.KeyIntervalMs);
        timer.Tick += delegate(object sender, EventArgs arguments)
        {
            session.Tick();
        };

        session = new InputHostSession(inputOptions, result, this);
        window.Loaded += delegate(
            object sender,
            System.Windows.RoutedEventArgs arguments)
        {
            applicationRunObserved = true;
            session.HostShown();
        };
        window.Closing += delegate(
            object sender,
            System.ComponentModel.CancelEventArgs arguments)
        {
            closing = true;
            session.HostClosing();
        };
        window.Closed += delegate(object sender, EventArgs arguments)
        {
            timer.Stop();
        };
    }

    internal int Run()
    {
        try
        {
            application.Run(window);
            return session.ExitCode;
        }
        finally
        {
            timer.Stop();
        }
    }

    public HostRuntimeProof CaptureHostProof()
    {
        System.Windows.Interop.HwndSource source = GetHwndSource();
        IntPtr handle = source == null ? IntPtr.Zero : source.Handle;
        HostRuntimeProof proof = new HostRuntimeProof();
        proof.ActualHostKind =
            InputHostOptions.WpfTextBoxHostKind;
        proof.WpfApplicationRunObserved = applicationRunObserved;
        proof.WpfApplicationExact =
            application.GetType() == typeof(System.Windows.Application) &&
            object.ReferenceEquals(
                System.Windows.Application.Current,
                application);
        proof.WpfWindowExact =
            window.GetType() == typeof(System.Windows.Window);
        proof.WpfTextBoxExact =
            editor.GetType() ==
                typeof(System.Windows.Controls.TextBox);
        proof.WpfDispatcherTimerOnWindowDispatcher =
            object.ReferenceEquals(timer.Dispatcher, window.Dispatcher);
        proof.WpfDispatcherTimerIntervalMs =
            (int)timer.Interval.TotalMilliseconds;
        proof.WpfInteropWrapperPresent =
            VisualTreeContainsInterop(window);
        proof.WpfHwndSourcePresent =
            source != null && handle != IntPtr.Zero;
        proof.WpfHwndSourceHandle =
            InputHostSession.HexHandle(handle);
        proof.WpfEditorIsKeyboardFocusedElement =
            object.ReferenceEquals(
                System.Windows.Input.Keyboard.FocusedElement,
                editor);
        proof.WpfEditorIsKeyboardFocused = editor.IsKeyboardFocused;
        proof.WpfNativeForegroundOwnsWindow =
            handle != IntPtr.Zero &&
            NativeMethods.GetForegroundWindow() == handle;
        return proof;
    }

    public void RecordRuntimeEvidence(
        Dictionary<string, object> evidence)
    {
        System.Windows.Interop.HwndSource source = GetHwndSource();
        IntPtr handle = source == null ? IntPtr.Zero : source.Handle;
        string hwnd = InputHostSession.HexHandle(handle);
        evidence["control_type"] = editor.GetType().FullName;
        evidence["control_type_exact"] =
            editor.GetType() ==
                typeof(System.Windows.Controls.TextBox);
        evidence["window_hwnd"] = hwnd;
        evidence["editor_hwnd"] = hwnd;
        evidence["editor_hwnd_kind"] =
            "hwndsource_containing_window";
        evidence["editor_hwnd_independent"] = false;
        evidence["editor_containing_hwnd"] = hwnd;
        evidence["top_level_type"] = window.GetType().FullName;
    }

    public void OnHostShown(Dictionary<string, object> evidence)
    {
    }

    public void ActivateHost()
    {
        window.Activate();
    }

    public void FocusEditor()
    {
        editor.Focus();
    }

    public IntPtr FocusAwayTarget()
    {
        throw new InvalidOperationException(
            "WPF host does not support focus-away scenarios.");
    }

    public IntPtr AwayTargetHandle
    {
        get { return IntPtr.Zero; }
    }

    public FocusSnapshot CaptureFocus()
    {
        System.Windows.Interop.HwndSource source = GetHwndSource();
        IntPtr topLevel = source == null ? IntPtr.Zero : source.Handle;
        IntPtr foreground = NativeMethods.GetForegroundWindow();
        IntPtr focused = NativeMethods.GetFocus();
        bool editorFocused =
            object.ReferenceEquals(
                System.Windows.Input.Keyboard.FocusedElement,
                editor) &&
            editor.IsKeyboardFocused;
        return new FocusSnapshot(
            InputHostSession.HexHandle(foreground),
            InputHostSession.HexHandle(focused),
            InputHostSession.HexHandle(topLevel),
            editorFocused,
            foreground == topLevel);
    }

    public InputHostClickTarget CaptureClickTarget()
    {
        System.Windows.Interop.HwndSource source = GetHwndSource();
        IntPtr handle = source == null ? IntPtr.Zero : source.Handle;
        Point center = Point.Empty;
        if (window.Visibility == System.Windows.Visibility.Visible &&
            editor.IsVisible &&
            window.WindowState != System.Windows.WindowState.Minimized &&
            editor.ActualWidth > 0 &&
            editor.ActualHeight > 0)
        {
            System.Windows.Point point =
                editor.PointToScreen(new System.Windows.Point(
                    editor.ActualWidth / 2,
                    editor.ActualHeight / 2));
            center = new Point(
                Convert.ToInt32(point.X),
                Convert.ToInt32(point.Y));
        }
        return new InputHostClickTarget(
            window.Visibility == System.Windows.Visibility.Visible,
            editor.IsVisible,
            window.WindowState == System.Windows.WindowState.Minimized,
            Convert.ToInt32(editor.ActualWidth),
            Convert.ToInt32(editor.ActualHeight),
            center,
            handle,
            handle,
            "hwndsource_containing_window",
            false);
    }

    public bool TryGetEditorText(out string text)
    {
        text = "";
        if (window.Dispatcher.HasShutdownStarted)
        {
            return false;
        }
        text = editor.Text;
        return true;
    }

    public void StartTicks()
    {
        timer.Start();
    }

    public void StopTicks()
    {
        timer.Stop();
    }

    public void CloseOwnedHost()
    {
        if (!closing)
        {
            window.Close();
        }
    }

    private System.Windows.Interop.HwndSource GetHwndSource()
    {
        return System.Windows.PresentationSource.FromVisual(window)
            as System.Windows.Interop.HwndSource;
    }

    private static bool VisualTreeContainsInterop(
        System.Windows.DependencyObject root)
    {
        if (root == null)
        {
            return false;
        }
        Type type = root.GetType();
        if (typeof(System.Windows.Interop.HwndHost).IsAssignableFrom(type) ||
            type.FullName ==
                "System.Windows.Forms.Integration.WindowsFormsHost" ||
            type.FullName ==
                "System.Windows.Forms.Integration.ElementHost")
        {
            return true;
        }
        int childCount =
            System.Windows.Media.VisualTreeHelper.GetChildrenCount(root);
        for (int index = 0; index < childCount; ++index)
        {
            System.Windows.DependencyObject child =
                System.Windows.Media.VisualTreeHelper.GetChild(
                    root,
                    index);
            if (VisualTreeContainsInterop(child))
            {
                return true;
            }
        }
        return false;
    }
}

internal sealed class ContractIdentity
{
    internal string RequestedHostKind;
    internal HostRuntimeProof HostProof;
    internal string ExpectedText;
    internal string ActualText;
    internal int ExpectedTimerIntervalMs = 25;
    internal string ExpectedDllPath;
    internal string ActualDllPath;
    internal string ExpectedDllSha256;
    internal string ActualDllSha256;
    internal string ExpectedServiceClsid;
    internal string ActualServiceClsid;
    internal string ExpectedProfileGuid;
    internal string ActualProfileGuid;
    internal ushort ExpectedLanguage;
    internal ushort ActualLanguage;
    internal bool EditorFocused;
    internal bool ForegroundIsEditor;
    internal uint ExpectedSendCount;
    internal uint ActualSendCount;
    internal bool TimedOut;
    internal string ErrorReason;
    internal bool RequiresProfileActivationSOk;
    internal int ProfileActivationHresult;
    internal bool RequiresFocusAway;
    internal bool FocusAwayObserved;

    internal static ContractIdentity Valid()
    {
        ContractIdentity identity = new ContractIdentity();
        string hash = new string('a', 64);
        identity.RequestedHostKind =
            InputHostOptions.WinFormsTextBoxHostKind;
        identity.HostProof =
            HostRuntimeProof.SyntheticValidWinFormsTextBox();
        identity.ExpectedText = InputHostOptions.ExpectedText;
        identity.ActualText = InputHostOptions.ExpectedText;
        identity.ExpectedDllPath = "required";
        identity.ActualDllPath = "C:\\guest\\BoshiamyTsf.dll";
        identity.ExpectedDllSha256 = hash;
        identity.ActualDllSha256 = hash;
        identity.ExpectedServiceClsid =
            InputHostOptions.ExpectedServiceClsid;
        identity.ActualServiceClsid =
            InputHostOptions.ExpectedServiceClsid;
        identity.ExpectedProfileGuid =
            InputHostOptions.ExpectedProfileGuid;
        identity.ActualProfileGuid =
            InputHostOptions.ExpectedProfileGuid;
        identity.ExpectedLanguage = InputHostOptions.ExpectedLanguage;
        identity.ActualLanguage = InputHostOptions.ExpectedLanguage;
        identity.EditorFocused = true;
        identity.ForegroundIsEditor = true;
        identity.ExpectedTimerIntervalMs = 25;
        identity.ExpectedSendCount = 18;
        identity.ActualSendCount = 18;
        identity.TimedOut = false;
        identity.ErrorReason = null;
        identity.RequiresProfileActivationSOk = false;
        identity.ProfileActivationHresult = 0;
        identity.RequiresFocusAway = false;
        identity.FocusAwayObserved = false;
        return identity;
    }

    internal ContractIdentity Clone()
    {
        ContractIdentity clone = (ContractIdentity)MemberwiseClone();
        clone.HostProof = HostProof == null ? null : HostProof.Clone();
        return clone;
    }
}

internal sealed class HostRuntimeProof
{
    internal string ActualHostKind = "";
    internal string WinFormsControlType = "";
    internal bool WinFormsControlTypeExact;
    internal System.Windows.Forms.ImeMode WinFormsEditorImeMode =
        System.Windows.Forms.ImeMode.NoControl;
    internal System.Windows.Forms.ImeMode WinFormsParentImeMode =
        System.Windows.Forms.ImeMode.NoControl;
    internal bool RichEditNativeHwndPresent;
    internal bool RichEditSystemModuleLoaded;
    internal string RichEditSystemModulePath = "";
    internal bool NativeClassReadbackPresent;
    internal string NativeClassName = "";
    internal bool EditStyleWriteObserved;
    internal bool EditStyleWriteUsesOnlySesUseCtf;
    internal bool EditStyleReadbackPresent;
    internal uint EditStyleReadback;
    internal bool EditStyleReadbackHasSesUseCtf;
    internal bool WpfApplicationRunObserved;
    internal bool WpfApplicationExact;
    internal bool WpfWindowExact;
    internal bool WpfTextBoxExact;
    internal bool WpfDispatcherTimerOnWindowDispatcher;
    internal int WpfDispatcherTimerIntervalMs;
    internal bool WpfInteropWrapperPresent;
    internal bool WpfHwndSourcePresent;
    internal string WpfHwndSourceHandle = "";
    internal bool WpfEditorIsKeyboardFocusedElement;
    internal bool WpfEditorIsKeyboardFocused;
    internal bool WpfNativeForegroundOwnsWindow;

    internal static HostRuntimeProof SyntheticValidWinFormsTextBox()
    {
        return WinFormsTextBox(
            typeof(TextBox).FullName,
            true,
            System.Windows.Forms.ImeMode.Inherit,
            System.Windows.Forms.ImeMode.Inherit);
    }

    internal static HostRuntimeProof WinFormsTextBox(
        string controlType,
        bool controlTypeExact,
        System.Windows.Forms.ImeMode editorImeMode,
        System.Windows.Forms.ImeMode parentImeMode)
    {
        HostRuntimeProof proof = new HostRuntimeProof();
        proof.ActualHostKind =
            InputHostOptions.WinFormsTextBoxHostKind;
        proof.WinFormsControlType = controlType;
        proof.WinFormsControlTypeExact = controlTypeExact;
        proof.WinFormsEditorImeMode = editorImeMode;
        proof.WinFormsParentImeMode = parentImeMode;
        return proof;
    }

    internal static HostRuntimeProof SyntheticValidRichEdit50W()
    {
        HostRuntimeProof proof = new HostRuntimeProof();
        proof.ActualHostKind =
            InputHostOptions.RichEdit50WHostKind;
        proof.RichEditNativeHwndPresent = true;
        proof.RichEditSystemModuleLoaded = true;
        proof.RichEditSystemModulePath =
            "C:\\Windows\\System32\\msftedit.dll";
        proof.NativeClassReadbackPresent = true;
        proof.NativeClassName = "RICHEDIT50W";
        proof.EditStyleWriteObserved = true;
        proof.EditStyleWriteUsesOnlySesUseCtf = true;
        proof.EditStyleReadbackPresent = true;
        proof.EditStyleReadback = 1;
        proof.EditStyleReadbackHasSesUseCtf = true;
        return proof;
    }

    internal static HostRuntimeProof SyntheticValidWpfTextBox()
    {
        HostRuntimeProof proof = new HostRuntimeProof();
        proof.ActualHostKind =
            InputHostOptions.WpfTextBoxHostKind;
        proof.WpfApplicationRunObserved = true;
        proof.WpfApplicationExact = true;
        proof.WpfWindowExact = true;
        proof.WpfTextBoxExact = true;
        proof.WpfDispatcherTimerOnWindowDispatcher = true;
        proof.WpfDispatcherTimerIntervalMs = 25;
        proof.WpfInteropWrapperPresent = false;
        proof.WpfHwndSourcePresent = true;
        proof.WpfHwndSourceHandle = "0x1";
        proof.WpfEditorIsKeyboardFocusedElement = true;
        proof.WpfEditorIsKeyboardFocused = true;
        proof.WpfNativeForegroundOwnsWindow = true;
        return proof;
    }

    internal HostRuntimeProof Clone()
    {
        return (HostRuntimeProof)MemberwiseClone();
    }

    internal Dictionary<string, object> ToJson()
    {
        Dictionary<string, object> value =
            new Dictionary<string, object>(StringComparer.Ordinal);
        value["actual_host_kind"] = ActualHostKind;
        value["winforms_control_type"] = WinFormsControlType;
        value["winforms_control_type_exact"] = WinFormsControlTypeExact;
        value["winforms_editor_ime_mode"] =
            WinFormsEditorImeMode.ToString();
        value["winforms_parent_ime_mode"] =
            WinFormsParentImeMode.ToString();
        value["richedit_native_hwnd_present"] =
            RichEditNativeHwndPresent;
        value["richedit_system_module_loaded"] =
            RichEditSystemModuleLoaded;
        value["richedit_system_module_path"] =
            RichEditSystemModulePath;
        value["native_class_readback_present"] =
            NativeClassReadbackPresent;
        value["native_class_name"] = NativeClassName;
        value["edit_style_write_observed"] = EditStyleWriteObserved;
        value["edit_style_write_uses_only_ses_usectf"] =
            EditStyleWriteUsesOnlySesUseCtf;
        value["edit_style_readback_present"] =
            EditStyleReadbackPresent;
        value["edit_style_readback"] = EditStyleReadback;
        value["edit_style_readback_has_ses_usectf"] =
            EditStyleReadbackHasSesUseCtf;
        value["wpf_application_run_observed"] =
            WpfApplicationRunObserved;
        value["wpf_application_exact"] = WpfApplicationExact;
        value["wpf_window_exact"] = WpfWindowExact;
        value["wpf_textbox_exact"] = WpfTextBoxExact;
        value["wpf_dispatcher_timer_on_window_dispatcher"] =
            WpfDispatcherTimerOnWindowDispatcher;
        value["wpf_dispatcher_timer_interval_ms"] =
            WpfDispatcherTimerIntervalMs;
        value["wpf_interop_wrapper_present"] =
            WpfInteropWrapperPresent;
        value["wpf_hwnd_source_present"] = WpfHwndSourcePresent;
        value["wpf_hwnd_source_handle"] = WpfHwndSourceHandle;
        value["wpf_editor_is_keyboard_focused_element"] =
            WpfEditorIsKeyboardFocusedElement;
        value["wpf_editor_is_keyboard_focused"] =
            WpfEditorIsKeyboardFocused;
        value["wpf_native_foreground_owns_window"] =
            WpfNativeForegroundOwnsWindow;
        return value;
    }
}

internal static class HostProofAcceptance
{
    internal static bool EvaluateStartup(
        string requestedHostKind,
        HostRuntimeProof proof,
        int expectedIntervalMs = 25)
    {
        if (requestedHostKind !=
                InputHostOptions.WpfTextBoxHostKind)
        {
            return Evaluate(requestedHostKind, proof, expectedIntervalMs);
        }
        return EvaluateWpfCore(proof, expectedIntervalMs) &&
            proof != null &&
            proof.ActualHostKind == requestedHostKind;
    }

    internal static bool Evaluate(
        string requestedHostKind,
        HostRuntimeProof proof,
        int expectedIntervalMs = 25)
    {
        if (proof == null ||
            !InputHostOptions.IsSupportedHostKind(requestedHostKind) ||
            proof.ActualHostKind != requestedHostKind)
        {
            return false;
        }

        if (requestedHostKind ==
            InputHostOptions.WinFormsTextBoxHostKind)
        {
            return proof.WinFormsControlTypeExact &&
                proof.WinFormsControlType ==
                    typeof(TextBox).FullName &&
                proof.WinFormsEditorImeMode ==
                    System.Windows.Forms.ImeMode.Inherit &&
                proof.WinFormsParentImeMode ==
                    System.Windows.Forms.ImeMode.Inherit;
        }

        if (requestedHostKind ==
            InputHostOptions.RichEdit50WHostKind)
        {
            return proof.RichEditNativeHwndPresent &&
                proof.RichEditSystemModuleLoaded &&
                IsSystemMsftEditPath(
                    proof.RichEditSystemModulePath) &&
                proof.NativeClassReadbackPresent &&
                String.Equals(
                    proof.NativeClassName,
                    "RICHEDIT50W",
                    StringComparison.OrdinalIgnoreCase) &&
                proof.EditStyleWriteObserved &&
                proof.EditStyleWriteUsesOnlySesUseCtf &&
                proof.EditStyleReadbackPresent &&
                proof.EditStyleReadback != 0 &&
                proof.EditStyleReadbackHasSesUseCtf;
        }

        return requestedHostKind ==
                InputHostOptions.WpfTextBoxHostKind &&
            EvaluateWpfCore(proof, expectedIntervalMs) &&
            proof.WpfEditorIsKeyboardFocusedElement &&
            proof.WpfEditorIsKeyboardFocused &&
            proof.WpfNativeForegroundOwnsWindow;
    }

    private static bool EvaluateWpfCore(
        HostRuntimeProof proof, int expectedIntervalMs)
    {
        return proof != null &&
            proof.WpfApplicationRunObserved &&
            proof.WpfApplicationExact &&
            proof.WpfWindowExact &&
            proof.WpfTextBoxExact &&
            proof.WpfDispatcherTimerOnWindowDispatcher &&
            proof.WpfDispatcherTimerIntervalMs == expectedIntervalMs &&
            !proof.WpfInteropWrapperPresent &&
            proof.WpfHwndSourcePresent &&
            !String.IsNullOrEmpty(proof.WpfHwndSourceHandle) &&
            proof.WpfHwndSourceHandle != "0x0";
    }

    private static bool IsSystemMsftEditPath(string path)
    {
        if (String.IsNullOrEmpty(path) || !Path.IsPathRooted(path))
        {
            return false;
        }
        string fullPath = Path.GetFullPath(path);
        return String.Equals(
                Path.GetFileName(fullPath),
                "msftedit.dll",
                StringComparison.OrdinalIgnoreCase) &&
            String.Equals(
                Path.GetFileName(Path.GetDirectoryName(fullPath)),
                "System32",
                StringComparison.OrdinalIgnoreCase);
    }
}

internal static class Acceptance
{
    internal static bool Evaluate(ContractIdentity identity)
    {
        if (identity == null ||
            !HostProofAcceptance.Evaluate(
                identity.RequestedHostKind,
                identity.HostProof,
                identity.ExpectedTimerIntervalMs) ||
            identity.TimedOut ||
            !String.IsNullOrEmpty(identity.ErrorReason) ||
            String.IsNullOrEmpty(identity.ExpectedDllPath) ||
            String.IsNullOrEmpty(identity.ActualDllPath) ||
            !InputHostFixture.IsLowerSha256(identity.ExpectedDllSha256) ||
            (identity.RequiresProfileActivationSOk &&
                identity.ProfileActivationHresult != 0) ||
            (identity.RequiresFocusAway &&
                !identity.FocusAwayObserved))
        {
            return false;
        }
        return NativeMethods.LkhAcceptRun(
            identity.ExpectedText,
            identity.ActualText,
            identity.ExpectedDllSha256,
            identity.ActualDllSha256,
            identity.ExpectedServiceClsid,
            identity.ActualServiceClsid,
            identity.ExpectedProfileGuid,
            identity.ActualProfileGuid,
            identity.ExpectedLanguage,
            identity.ActualLanguage,
            identity.EditorFocused ? 1 : 0,
            identity.ForegroundIsEditor ? 1 : 0,
            identity.ExpectedSendCount,
            identity.ActualSendCount) != 0;
    }
}

internal delegate ProfileSnapshot ProfileSelectionProfileReader();

internal delegate bool ProfileSelectionModifierReader(ushort virtualKey);

internal delegate ProfileSelectionSendResult ProfileSelectionSendInput(
    NativeInput[] inputs);

internal sealed class ProfileSelectionSendResult
{
    internal readonly uint SentCount;
    internal readonly int Win32Error;

    internal ProfileSelectionSendResult(
        uint sentCount,
        int win32Error)
    {
        SentCount = sentCount;
        Win32Error = win32Error;
    }
}

internal sealed class ProfileSelectionDecision
{
    internal readonly bool CorpusAllowed;
    internal readonly bool Terminal;
    internal readonly string ErrorReason;
    internal readonly ProfileSnapshot Profile;

    internal ProfileSelectionDecision(
        bool corpusAllowed,
        bool terminal,
        string errorReason,
        ProfileSnapshot profile)
    {
        CorpusAllowed = corpusAllowed;
        Terminal = terminal;
        ErrorReason = errorReason;
        Profile = profile;
    }
}

internal sealed class NormalProfileSelection
{
    internal const int MaximumRounds = 8;
    internal const long MinimumIntervalMs = 250;

    private const ushort LeftWin = 0x005b;
    private const ushort Space = 0x0020;
    private const ushort Shift = 0x0010;
    private const ushort Control = 0x0011;
    private const ushort Alt = 0x0012;
    private const ushort RightWin = 0x005c;
    private const uint KeyUp = 0x0002;

    private readonly string mode;
    private readonly string profileEntry;
    private readonly string userName;
    private readonly ProfileSelectionProfileReader observeProfile;
    private readonly ProfileSelectionModifierReader isHeld;
    private readonly ProfileSelectionSendInput send;
    private readonly Dictionary<string, object> evidence;
    private readonly List<object> rounds;
    private bool started;
    private bool startingMatched;
    private int roundsAttempted;
    private uint actualSendCount;
    private uint actualCleanupSendCount;
    private long lastAttemptElapsedMs = Int64.MinValue;

    internal NormalProfileSelection(
        string inputMode,
        string inputProfileEntry,
        string inputUserName,
        ProfileSelectionProfileReader profileReader,
        ProfileSelectionModifierReader modifierReader,
        ProfileSelectionSendInput inputSender)
    {
        if (profileReader == null)
        {
            throw new ArgumentNullException("profileReader");
        }
        if (modifierReader == null)
        {
            throw new ArgumentNullException("modifierReader");
        }
        if (inputSender == null)
        {
            throw new ArgumentNullException("inputSender");
        }

        mode = inputMode;
        profileEntry = inputProfileEntry;
        userName = inputUserName;
        observeProfile = profileReader;
        isHeld = modifierReader;
        send = inputSender;
        rounds = new List<object>();
        evidence =
            new Dictionary<string, object>(StringComparer.Ordinal);
        evidence["method"] = "normal_windows_win_space";
        evidence["profile_entry"] = profileEntry;
        evidence["applicable"] =
            profileEntry == "default_or_hotkey";
        evidence["status"] =
            profileEntry == "default_or_hotkey" ?
                "not_started" : "not_applicable";
        evidence["round_limit"] = MaximumRounds;
        evidence["minimum_interval_ms"] = MinimumIntervalMs;
        evidence["expected_events_per_round"] = 4;
        evidence["rounds_attempted"] = 0;
        evidence["actual_send_count"] = 0u;
        evidence["actual_cleanup_send_count"] = 0u;
        evidence["actual_total_send_count"] = 0u;
        evidence["started_on_expected_profile"] = null;
        evidence["selected_by_hotkey"] = false;
        evidence["transition_observed"] = false;
        evidence["corpus_allowed"] =
            profileEntry == "default_or_hotkey" ? (object)false : null;
        evidence["starting_profile"] = null;
        evidence["current_profile"] = null;
        evidence["blocked_modifier_virtual_key"] = null;
        evidence["failure_reason"] = null;
        evidence["rounds"] = rounds;
    }

    internal Dictionary<string, object> Evidence
    {
        get { return evidence; }
    }

    internal ProfileSelectionDecision Advance(
        FocusSnapshot focus,
        ProfileSnapshot currentProfile,
        long elapsedMs,
        long timeoutMs)
    {
        if (focus == null)
        {
            throw new ArgumentNullException("focus");
        }
        if (currentProfile == null)
        {
            throw new ArgumentNullException("currentProfile");
        }

        RecordProfile(currentProfile);
        if (!String.Equals(mode, "real", StringComparison.Ordinal))
        {
            return Fail(
                "profile_selection_real_mode_required",
                currentProfile);
        }
        if (!String.Equals(
            profileEntry,
            "default_or_hotkey",
            StringComparison.Ordinal))
        {
            return Fail(
                "profile_selection_entry_inapplicable",
                currentProfile);
        }
        if (!InputHostFixture.IsOwnedGuestAccount(userName))
        {
            return Fail(
                "profile_selection_guest_environment_required",
                currentProfile);
        }
        if (!focus.EditorFocused || !focus.ForegroundOwnsEditor)
        {
            evidence["status"] = "waiting_for_owned_focus";
            return Waiting(currentProfile);
        }
        if (currentProfile.MatchesExpected)
        {
            return MarkReady(currentProfile);
        }
        if (elapsedMs >= timeoutMs)
        {
            return Fail(
                "profile_selection_readiness_timeout",
                currentProfile);
        }
        if (roundsAttempted >= MaximumRounds)
        {
            if (elapsedMs - lastAttemptElapsedMs >= MinimumIntervalMs)
            {
                return Fail(
                    "profile_selection_exhausted",
                    currentProfile);
            }
            evidence["status"] = "waiting_for_final_observation";
            return Waiting(currentProfile);
        }
        if (!currentProfile.HasValue)
        {
            evidence["status"] = "waiting_for_profile_observation";
            return Waiting(currentProfile);
        }

        ushort blockedModifier = FindHeldModifier();
        if (blockedModifier != 0)
        {
            evidence["blocked_modifier_virtual_key"] =
                blockedModifier;
            evidence["status"] = "waiting_for_modifier_release";
            return Waiting(currentProfile);
        }
        evidence["blocked_modifier_virtual_key"] = null;

        if (lastAttemptElapsedMs != Int64.MinValue &&
            elapsedMs - lastAttemptElapsedMs < MinimumIntervalMs)
        {
            evidence["status"] = "waiting_for_round_interval";
            return Waiting(currentProfile);
        }

        Dictionary<string, object> round =
            new Dictionary<string, object>(StringComparer.Ordinal);
        round["round"] = roundsAttempted + 1;
        round["elapsed_ms"] = elapsedMs;
        round["before"] = currentProfile.ToJson();
        round["expected_event_count"] = 4;
        round["send_input_called"] = true;
        round["actual_send_count"] = 0u;
        round["win32_error"] = 0;
        List<object> cleanupEvents = new List<object>();
        round["cleanup_events"] = cleanupEvents;
        rounds.Add(round);

        ++roundsAttempted;
        evidence["rounds_attempted"] = roundsAttempted;
        lastAttemptElapsedMs = elapsedMs;
        ProfileSelectionSendResult sent = send(BuildWinSpace());
        actualSendCount += sent.SentCount;
        UpdateSendCounts();
        round["actual_send_count"] = sent.SentCount;
        round["win32_error"] = sent.Win32Error;

        if (sent.SentCount != 4)
        {
            round["status"] = "partial_send";
            ReleaseOnlyPressedKeys(
                sent.SentCount,
                cleanupEvents);
            ProfileSnapshot afterPartial = observeProfile();
            if (afterPartial == null)
            {
                throw new InvalidOperationException(
                    "Profile observer returned no snapshot after partial send");
            }
            RecordProfile(afterPartial);
            round["after"] = afterPartial.ToJson();
            return Fail(
                "profile_selection_partial_send",
                afterPartial);
        }

        ProfileSnapshot after = observeProfile();
        if (after == null)
        {
            throw new InvalidOperationException(
                "Profile observer returned no snapshot after selection send");
        }
        RecordProfile(after);
        round["after"] = after.ToJson();
        if (after.MatchesExpected)
        {
            round["status"] = "sent_target_observed";
            return MarkReady(after);
        }

        round["status"] = "sent_target_not_observed";
        if (roundsAttempted >= MaximumRounds)
        {
            evidence["status"] = "waiting_for_final_observation";
            return Waiting(after);
        }
        evidence["status"] = "waiting_for_observed_target";
        evidence["selected_by_hotkey"] = false;
        return Waiting(after);
    }

    internal static bool IsNativeModifierHeld(ushort virtualKey)
    {
        return (NativeMethods.GetAsyncKeyState(virtualKey) & 0x8000) != 0;
    }

    internal static ProfileSelectionSendResult SendNative(
        NativeInput[] inputs)
    {
        uint sent = NativeMethods.SendInput(
            (uint)inputs.Length,
            inputs,
            Marshal.SizeOf(typeof(NativeInput)));
        int error = sent == (uint)inputs.Length ?
            0 : Marshal.GetLastWin32Error();
        return new ProfileSelectionSendResult(sent, error);
    }

    private ProfileSelectionDecision Waiting(
        ProfileSnapshot profile)
    {
        evidence["current_profile"] = profile.ToJson();
        evidence["corpus_allowed"] = false;
        return new ProfileSelectionDecision(
            false,
            false,
            null,
            profile);
    }

    private ProfileSelectionDecision MarkReady(
        ProfileSnapshot profile)
    {
        if (roundsAttempted > 0)
        {
            evidence["status"] = "selected_after_hotkey";
        }
        else if (startingMatched)
        {
            evidence["status"] = "already_selected";
        }
        else
        {
            evidence["status"] = "target_observed_without_hotkey";
        }
        evidence["selected_by_hotkey"] =
            roundsAttempted > 0 && !startingMatched;
        evidence["transition_observed"] =
            roundsAttempted > 0 && !startingMatched;
        evidence["corpus_allowed"] = true;
        evidence["failure_reason"] = null;
        return new ProfileSelectionDecision(
            true,
            false,
            null,
            profile);
    }

    private ProfileSelectionDecision Fail(
        string reason,
        ProfileSnapshot profile)
    {
        evidence["status"] = "failed";
        evidence["failure_reason"] = reason;
        evidence["selected_by_hotkey"] = false;
        evidence["corpus_allowed"] = false;
        return new ProfileSelectionDecision(
            false,
            true,
            reason,
            profile);
    }

    private void RecordProfile(ProfileSnapshot profile)
    {
        Dictionary<string, object> value = profile.ToJson();
        if (!started)
        {
            started = true;
            startingMatched = profile.MatchesExpected;
            evidence["starting_profile"] = value;
            evidence["started_on_expected_profile"] = startingMatched;
        }
        evidence["current_profile"] = value;
    }

    private ushort FindHeldModifier()
    {
        ushort[] virtualKeys = new ushort[] {
            LeftWin,
            RightWin,
            Control,
            Alt,
            Shift
        };
        for (int index = 0; index < virtualKeys.Length; ++index)
        {
            if (isHeld(virtualKeys[index]))
            {
                return virtualKeys[index];
            }
        }
        return 0;
    }

    private void ReleaseOnlyPressedKeys(
        uint sentCount,
        List<object> cleanupEvents)
    {
        if (sentCount == 2)
        {
            ReleasePressedKey(Space, cleanupEvents);
        }
        if (sentCount > 0 && sentCount < 4)
        {
            ReleasePressedKey(LeftWin, cleanupEvents);
        }
    }

    private void ReleasePressedKey(
        ushort virtualKey,
        List<object> cleanupEvents)
    {
        ProfileSelectionSendResult sent = send(
            new NativeInput[] { Keyboard(virtualKey, true) });
        actualCleanupSendCount += sent.SentCount;
        UpdateSendCounts();
        Dictionary<string, object> cleanup =
            new Dictionary<string, object>(StringComparer.Ordinal);
        cleanup["virtual_key"] = virtualKey;
        cleanup["actual_send_count"] = sent.SentCount;
        cleanup["win32_error"] = sent.Win32Error;
        cleanup["status"] =
            sent.SentCount == 1 ? "released" : "release_failed";
        cleanupEvents.Add(cleanup);
    }

    private void UpdateSendCounts()
    {
        evidence["actual_send_count"] = actualSendCount;
        evidence["actual_cleanup_send_count"] =
            actualCleanupSendCount;
        evidence["actual_total_send_count"] =
            actualSendCount + actualCleanupSendCount;
    }

    private static NativeInput[] BuildWinSpace()
    {
        NativeInput[] inputs = new NativeInput[4];
        inputs[0] = Keyboard(LeftWin, false);
        inputs[1] = Keyboard(Space, false);
        inputs[2] = Keyboard(Space, true);
        inputs[3] = Keyboard(LeftWin, true);
        return inputs;
    }

    private static NativeInput Keyboard(
        ushort virtualKey,
        bool keyUp)
    {
        NativeInput input = new NativeInput();
        input.Type = 1;
        input.Keyboard.VirtualKey = virtualKey;
        input.Keyboard.ScanCode =
            (ushort)NativeMethods.MapVirtualKey(
                virtualKey,
                0);
        input.Keyboard.Flags = keyUp ? KeyUp : 0;
        input.Keyboard.ExtraInfo = UIntPtr.Zero;
        return input;
    }
}

internal sealed class FocusClickTargetSafety
{
    internal readonly bool CanSend;
    internal readonly string Reason;
    internal readonly bool PointOwnedByEditor;
    internal readonly bool PointOwnedByProcess;

    private FocusClickTargetSafety(
        bool canSend,
        string reason,
        bool pointOwnedByEditor,
        bool pointOwnedByProcess)
    {
        CanSend = canSend;
        Reason = reason;
        PointOwnedByEditor = pointOwnedByEditor;
        PointOwnedByProcess = pointOwnedByProcess;
    }

    internal static FocusClickTargetSafety Assess(
        bool formVisible,
        bool editorVisible,
        bool minimized,
        int editorWidth,
        int editorHeight,
        bool pointInVirtualScreen,
        IntPtr editorHwnd,
        IntPtr windowAtPointHwnd,
        uint processId,
        uint windowAtPointPid)
    {
        bool pointOwnedByEditor =
            editorHwnd != IntPtr.Zero &&
            windowAtPointHwnd == editorHwnd;
        bool pointOwnedByProcess =
            windowAtPointPid != 0 &&
            windowAtPointPid == processId;
        if (!formVisible)
        {
            return new FocusClickTargetSafety(
                false, "form_not_visible",
                pointOwnedByEditor, pointOwnedByProcess);
        }
        if (!editorVisible)
        {
            return new FocusClickTargetSafety(
                false, "editor_not_visible",
                pointOwnedByEditor, pointOwnedByProcess);
        }
        if (minimized)
        {
            return new FocusClickTargetSafety(
                false, "window_minimized",
                pointOwnedByEditor, pointOwnedByProcess);
        }
        if (editorWidth <= 0 || editorHeight <= 0)
        {
            return new FocusClickTargetSafety(
                false, "editor_size_invalid",
                pointOwnedByEditor, pointOwnedByProcess);
        }
        if (!pointInVirtualScreen)
        {
            return new FocusClickTargetSafety(
                false, "point_outside_virtual_screen",
                pointOwnedByEditor, pointOwnedByProcess);
        }
        if (!pointOwnedByEditor)
        {
            return new FocusClickTargetSafety(
                false, "point_not_editor",
                false, pointOwnedByProcess);
        }
        if (!pointOwnedByProcess)
        {
            return new FocusClickTargetSafety(
                false, "point_process_mismatch",
                true, false);
        }
        return new FocusClickTargetSafety(
            true, "send_input_ready", true, true);
    }
}

internal sealed class KeyStroke
{
    internal readonly ushort VirtualKey;
    internal readonly string Name;

    private KeyStroke(ushort virtualKey, string name)
    {
        VirtualKey = virtualKey;
        Name = name;
    }

    internal static List<KeyStroke> Basic()
    {
        List<KeyStroke> keys = new List<KeyStroke>();
        keys.Add(new KeyStroke((ushort)Keys.C, "C"));
        keys.Add(new KeyStroke((ushort)Keys.I, "I"));
        keys.Add(new KeyStroke((ushort)Keys.Space, "Space"));
        keys.Add(new KeyStroke((ushort)Keys.A, "A"));
        keys.Add(new KeyStroke((ushort)Keys.Space, "Space"));
        keys.Add(new KeyStroke((ushort)Keys.O, "O"));
        keys.Add(new KeyStroke((ushort)Keys.E, "E"));
        keys.Add(new KeyStroke((ushort)Keys.K, "K"));
        keys.Add(new KeyStroke((ushort)Keys.Space, "Space"));
        return keys;
    }

    internal static List<KeyStroke> ForSequence(string name)
    {
        if (name == "basic") { return Basic(); }
        List<KeyStroke> keys = new List<KeyStroke>();
        if (name == "long_english")
        {
            for (ushort key = (ushort)Keys.A; key <= (ushort)Keys.K; ++key)
            {
                keys.Add(new KeyStroke(key, ((char)key).ToString()));
            }
            keys.Add(new KeyStroke((ushort)Keys.Enter, "Enter"));
        }
        else if (name == "homophone")
        {
            keys.Add(new KeyStroke((ushort)Keys.Oem7, "Apostrophe"));
            keys.Add(new KeyStroke((ushort)Keys.M, "M"));
            keys.Add(new KeyStroke((ushort)Keys.N, "N"));
            keys.Add(new KeyStroke((ushort)Keys.F, "F"));
            keys.Add(new KeyStroke((ushort)Keys.O, "O"));
            keys.Add(new KeyStroke((ushort)Keys.Space, "Space"));
            keys.Add(new KeyStroke((ushort)Keys.D0, "D0"));
        }
        else if (name == "phonetic")
        {
            keys.Add(new KeyStroke((ushort)Keys.Oem7, "Apostrophe"));
            keys.Add(new KeyStroke((ushort)Keys.Oem1, "Semicolon"));
            keys.Add(new KeyStroke((ushort)Keys.V, "V"));
            keys.Add(new KeyStroke((ushort)Keys.U, "U"));
            keys.Add(new KeyStroke((ushort)Keys.D8, "D8"));
            keys.Add(new KeyStroke((ushort)Keys.Space, "Space"));
            keys.Add(new KeyStroke((ushort)Keys.D0, "D0"));
        }
        else if (name == "shift_english")
        {
            keys.Add(new KeyStroke((ushort)Keys.ShiftKey, "Shift"));
            keys.Add(new KeyStroke((ushort)Keys.A, "A"));
            keys.Add(new KeyStroke((ushort)Keys.B, "B"));
            keys.Add(new KeyStroke((ushort)Keys.C, "C"));
        }
        else
        {
            throw new ArgumentException("Unknown sequence: " + name);
        }
        return keys;
    }
}

internal sealed class FocusSnapshot
{
    internal readonly string ForegroundHwnd;
    internal readonly string FocusedHwnd;
    internal readonly string EditorTopLevelHwnd;
    internal readonly bool EditorFocused;
    internal readonly bool ForegroundOwnsEditor;

    internal FocusSnapshot(
        string foregroundHwnd,
        string focusedHwnd,
        string editorTopLevelHwnd,
        bool editorFocused,
        bool foregroundOwnsEditor)
    {
        ForegroundHwnd = foregroundHwnd;
        FocusedHwnd = focusedHwnd;
        EditorTopLevelHwnd = editorTopLevelHwnd;
        EditorFocused = editorFocused;
        ForegroundOwnsEditor = foregroundOwnsEditor;
    }

    internal Dictionary<string, object> ToJson()
    {
        Dictionary<string, object> value =
            new Dictionary<string, object>(StringComparer.Ordinal);
        value["foreground_hwnd"] = ForegroundHwnd;
        value["focus_hwnd"] = FocusedHwnd;
        value["editor_top_level_hwnd"] = EditorTopLevelHwnd;
        value["editor_focused"] = EditorFocused;
        value["foreground_owns_editor_host"] = ForegroundOwnsEditor;
        return value;
    }
}

internal sealed class ProfileSnapshot
{
    internal readonly int CreateResult;
    internal readonly int QueryResult;
    internal readonly int ReadResult;
    internal readonly bool HasValue;
    internal readonly uint ProfileType;
    internal readonly ushort Language;
    internal readonly string ServiceClsid;
    internal readonly string ProfileGuid;
    internal readonly bool MatchesExpected;

    private ProfileSnapshot(
        NativeProfileObservation observation,
        string serviceClsid,
        string profileGuid)
    {
        CreateResult = observation.CreateResult;
        QueryResult = observation.QueryResult;
        ReadResult = observation.ReadResult;
        HasValue = observation.HasValue != 0;
        ProfileType = observation.ProfileType;
        Language = observation.Language;
        ServiceClsid = serviceClsid;
        ProfileGuid = profileGuid;
        MatchesExpected =
            HasValue &&
            Language == InputHostOptions.ExpectedLanguage &&
            ServiceClsid == InputHostOptions.ExpectedServiceClsid &&
            ProfileGuid == InputHostOptions.ExpectedProfileGuid;
    }

    internal static ProfileSnapshot FromNative(
        NativeProfileObservation observation)
    {
        string service = observation.ServiceClsid.HasValue() ?
            observation.ServiceClsid.ToGuid().ToString("B").ToLowerInvariant() :
            "";
        string profile = observation.ProfileGuid.HasValue() ?
            observation.ProfileGuid.ToGuid().ToString("B").ToLowerInvariant() :
            "";
        return new ProfileSnapshot(observation, service, profile);
    }

    internal Dictionary<string, object> ToJson()
    {
        Dictionary<string, object> value =
            new Dictionary<string, object>(StringComparer.Ordinal);
        value["create_hresult"] = CreateResult;
        value["query_hresult"] = QueryResult;
        value["read_hresult"] = ReadResult;
        value["has_value"] = HasValue;
        value["profile_type"] = ProfileType;
        value["language"] = Language;
        value["service_clsid"] = ServiceClsid;
        value["profile_guid"] = ProfileGuid;
        value["matches_expected"] = MatchesExpected;
        return value;
    }
}

internal sealed class ManagerSnapshot
{
    internal readonly int GetResult;
    internal readonly bool Present;
    internal readonly bool WasNull;
    internal readonly int QueryResult;
    internal readonly int ReadResult;
    internal readonly bool FlagsKnown;
    internal readonly uint Flags;

    private ManagerSnapshot(NativeManagerObservation observation)
    {
        GetResult = observation.GetManagerResult;
        Present = observation.ManagerPresent != 0;
        WasNull = observation.ManagerWasNull != 0;
        QueryResult = observation.ActiveFlagsQueryResult;
        ReadResult = observation.ActiveFlagsReadResult;
        FlagsKnown = observation.ActiveFlagsKnown != 0;
        Flags = observation.ActiveFlags;
    }

    internal static Dictionary<string, object> FromNative(
        NativeManagerObservation observation)
    {
        ManagerSnapshot snapshot = new ManagerSnapshot(observation);
        Dictionary<string, object> value =
            new Dictionary<string, object>(StringComparer.Ordinal);
        value["status"] = "observed";
        value["tf_get_thread_mgr_hresult"] = snapshot.GetResult;
        value["manager_present"] = snapshot.Present;
        value["manager_was_null"] = snapshot.WasNull;
        value["active_flags_query_hresult"] = snapshot.QueryResult;
        value["active_flags_read_hresult"] = snapshot.ReadResult;
        value["active_flags_known"] = snapshot.FlagsKnown;
        value["active_flags"] = snapshot.FlagsKnown ?
            (object)snapshot.Flags : null;
        return value;
    }
}

internal sealed class LoadedDll
{
    internal readonly List<object> Modules;
    internal readonly List<string> Paths;
    internal readonly List<string> Errors;

    internal LoadedDll(
        List<object> modules,
        List<string> paths,
        List<string> errors)
    {
        Modules = modules;
        Paths = paths;
        Errors = errors;
    }

    internal bool IsUnique
    {
        get { return Paths.Count == 1 && Errors.Count == 0; }
    }
}

internal static class ResultJson
{
    internal static void WriteFailure(
        string path,
        Dictionary<string, object> failure)
    {
        string fullPath = Path.GetFullPath(path);
        if (!File.Exists(fullPath))
        {
            Write(fullPath, failure);
            return;
        }

        string directory = Path.GetDirectoryName(fullPath);
        string failurePath = Path.Combine(
            directory,
            "post-result-error.json");
        Dictionary<string, object> sidecar =
            new Dictionary<string, object>(
                failure,
                StringComparer.Ordinal);
        sidecar["post_result_phase"] = true;
        Write(failurePath, sidecar);
    }

    internal static void Write(
        string path,
        Dictionary<string, object> value)
    {
        string fullPath = Path.GetFullPath(path);
        string directory = Path.GetDirectoryName(fullPath);
        if (!String.IsNullOrEmpty(directory))
        {
            Directory.CreateDirectory(directory);
        }
        JavaScriptSerializer serializer = new JavaScriptSerializer();
        string json = serializer.Serialize(value);
        File.WriteAllText(
            fullPath,
            json,
            new UTF8Encoding(false));
    }
}

internal delegate void InputHostJsonWriter(
    string path,
    Dictionary<string, object> value);

internal delegate int InputHostTeardownCall(
    ref NativeTeardownObservation observation);

internal static class PostResultTeardown
{
    internal static int WriteThenTeardown(
        string mode,
        string resultPath,
        Dictionary<string, object> result,
        int originalExitCode,
        InputHostJsonWriter writer,
        InputHostTeardownCall teardown)
    {
        writer(resultPath, result);
        if (!String.Equals(
            mode,
            "real",
            StringComparison.Ordinal))
        {
            return originalExitCode;
        }

        Dictionary<string, object> receipt =
            new Dictionary<string, object>(StringComparer.Ordinal);
        receipt["schema"] = "liukai-input-host-teardown-v1";
        receipt["pid"] = Process.GetCurrentProcess().Id;
        receipt["ui_thread_id"] = NativeMethods.GetCurrentThreadId();
        receipt["original_exit_code"] = originalExitCode;
        receipt["helper_called"] = true;
        receipt["tf_get_thread_mgr_hresult"] = unchecked((int)0x8000ffffu);
        receipt["manager_present"] = 0;
        receipt["manager_was_null"] = 0;
        receipt["deactivate_called"] = 0;
        receipt["deactivate_hresult"] = unchecked((int)0x8000ffffu);
        receipt["native_hresult"] = unchecked((int)0x8000ffffu);
        receipt["error_reason"] = null;
        receipt["exception_type"] = null;
        receipt["exception_message"] = null;
        receipt["utc_finished"] = DateTime.UtcNow.ToString("o");

        object requestedHostKind;
        bool frameworkOwned =
            result != null &&
            result.TryGetValue(
                "requested_host_kind",
                out requestedHostKind) &&
            requestedHostKind is string &&
            String.Equals(
                (string)requestedHostKind,
                InputHostOptions.WpfTextBoxHostKind,
                StringComparison.Ordinal);
        if (frameworkOwned)
        {
            receipt["helper_called"] = false;
            receipt["deactivate_called"] = 0;
            receipt["skip_reason"] = "wpf_framework_owned";
            receipt["policy"] = "framework_owned";
            receipt["utc_finished"] =
                DateTime.UtcNow.ToString("o");
            WriteTeardownReceipt(resultPath, receipt, writer);
            return originalExitCode;
        }

        NativeTeardownObservation observation =
            new NativeTeardownObservation();
        observation.GetManagerResult = unchecked((int)0x8000ffffu);
        observation.DeactivateResult = unchecked((int)0x8000ffffu);
        try
        {
            int nativeResult = teardown(ref observation);
            receipt["tf_get_thread_mgr_hresult"] =
                observation.GetManagerResult;
            receipt["manager_present"] = observation.ManagerPresent;
            receipt["manager_was_null"] = observation.ManagerWasNull;
            receipt["deactivate_called"] = observation.DeactivateCalled;
            receipt["deactivate_hresult"] = observation.DeactivateResult;
            receipt["native_hresult"] = nativeResult;
            if (observation.GetManagerResult != 0)
            {
                receipt["error_reason"] = "tf_get_thread_mgr_failed";
            }
            else if (observation.ManagerPresent == 0)
            {
                receipt["error_reason"] = "manager_absent";
            }
            else if (observation.DeactivateCalled == 0)
            {
                receipt["error_reason"] = "deactivate_not_called";
            }
            else if (observation.DeactivateResult != 0)
            {
                receipt["error_reason"] = "deactivate_failed";
            }
        }
        catch (Exception exception)
        {
            receipt["helper_called"] = true;
            receipt["error_reason"] = "helper_exception";
            receipt["exception_type"] = exception.GetType().FullName;
            receipt["exception_message"] = exception.Message;
        }
        receipt["utc_finished"] = DateTime.UtcNow.ToString("o");

        WriteTeardownReceipt(resultPath, receipt, writer);
        return originalExitCode;
    }

    private static void WriteTeardownReceipt(
        string resultPath,
        Dictionary<string, object> receipt,
        InputHostJsonWriter writer)
    {
        string directory = Path.GetDirectoryName(Path.GetFullPath(resultPath));
        string receiptPath = Path.Combine(directory, "teardown-result.json");
        try
        {
            writer(receiptPath, receipt);
        }
        catch (Exception)
        {
        }
    }
}

[StructLayout(LayoutKind.Sequential)]
internal struct NativeGuid
{
    internal uint Data1;
    internal ushort Data2;
    internal ushort Data3;
    internal byte Data4_0;
    internal byte Data4_1;
    internal byte Data4_2;
    internal byte Data4_3;
    internal byte Data4_4;
    internal byte Data4_5;
    internal byte Data4_6;
    internal byte Data4_7;

    internal static NativeGuid FromString(string text)
    {
        return FromGuid(new Guid(text));
    }

    internal static NativeGuid FromGuid(Guid value)
    {
        byte[] bytes = value.ToByteArray();
        NativeGuid result = new NativeGuid();
        result.Data1 = BitConverter.ToUInt32(bytes, 0);
        result.Data2 = BitConverter.ToUInt16(bytes, 4);
        result.Data3 = BitConverter.ToUInt16(bytes, 6);
        result.Data4_0 = bytes[8];
        result.Data4_1 = bytes[9];
        result.Data4_2 = bytes[10];
        result.Data4_3 = bytes[11];
        result.Data4_4 = bytes[12];
        result.Data4_5 = bytes[13];
        result.Data4_6 = bytes[14];
        result.Data4_7 = bytes[15];
        return result;
    }

    internal Guid ToGuid()
    {
        return new Guid(
            Data1,
            Data2,
            Data3,
            Data4_0,
            Data4_1,
            Data4_2,
            Data4_3,
            Data4_4,
            Data4_5,
            Data4_6,
            Data4_7);
    }

    internal bool HasValue()
    {
        return Data1 != 0 ||
            Data2 != 0 ||
            Data3 != 0 ||
            Data4_0 != 0 ||
            Data4_1 != 0 ||
            Data4_2 != 0 ||
            Data4_3 != 0 ||
            Data4_4 != 0 ||
            Data4_5 != 0 ||
            Data4_6 != 0 ||
            Data4_7 != 0;
    }
}

[StructLayout(LayoutKind.Sequential)]
internal struct NativePoint
{
    internal int X;
    internal int Y;

    internal NativePoint(int x, int y)
    {
        X = x;
        Y = y;
    }
}

[StructLayout(LayoutKind.Sequential)]
internal struct NativeFocusedViewObservation
{
    internal int GetManagerResult;
    internal int ManagerPresent;
    internal int GetFocusResult;
    internal int FocusDocumentPresent;
    internal int GetTopResult;
    internal int TopContextPresent;
    internal int GetActiveViewResult;
    internal int ActiveViewPresent;
    internal int GetWindowResult;
    internal IntPtr WindowHandle;
    internal ulong DocumentIdentity;
    internal ulong ContextIdentity;
}

[StructLayout(LayoutKind.Sequential)]
internal struct NativeManagerObservation
{
    internal int GetManagerResult;
    internal int ManagerPresent;
    internal int ManagerWasNull;
    internal int ActiveFlagsQueryResult;
    internal int ActiveFlagsReadResult;
    internal int ActiveFlagsKnown;
    internal uint ActiveFlags;
}

[StructLayout(LayoutKind.Sequential)]
internal struct NativeForegroundObservation
{
    internal int GetManagerResult;
    internal int ManagerPresent;
    internal int ManagerWasNull;
    internal int QueryResult;
    internal int ReadResult;
    internal int HasValue;
    internal int ProductModulePresent;
    internal NativeGuid Clsid;
}

internal delegate int ForegroundNativeReader(
    ref NativeForegroundObservation observation);

internal sealed class ForegroundObservationOnce
{
    private const int UnexpectedHresult =
        unchecked((int)0x8000ffffu);

    private readonly object syncRoot = new object();
    private readonly ForegroundNativeReader reader;
    private Dictionary<string, object> captured;

    internal ForegroundObservationOnce(ForegroundNativeReader nativeReader)
    {
        if (nativeReader == null)
        {
            throw new ArgumentNullException("nativeReader");
        }
        reader = nativeReader;
    }

    internal Dictionary<string, object> ObserveOnce()
    {
        lock (syncRoot)
        {
            if (captured == null)
            {
                captured = Capture();
            }
            return captured;
        }
    }

    private Dictionary<string, object> Capture()
    {
        NativeForegroundObservation native =
            new NativeForegroundObservation();
        native.GetManagerResult = UnexpectedHresult;
        native.QueryResult = UnexpectedHresult;
        native.ReadResult = UnexpectedHresult;
        int callResult = UnexpectedHresult;
        bool caughtNativeFailure = false;
        string nativeFailureType = null;
        string nativeFailureMessage = null;

        try
        {
            callResult = reader(ref native);
        }
        catch (Exception error)
        {
            if (!IsNativeInvocationFailure(error))
            {
                throw;
            }
            caughtNativeFailure = true;
            nativeFailureType = error.GetType().FullName;
            nativeFailureMessage = error.Message;
        }

        bool hasValue =
            native.ReadResult == 0 &&
            native.HasValue != 0;
        Dictionary<string, object> result =
            new Dictionary<string, object>(StringComparer.Ordinal);
        result["call_result"] = callResult;
        result["call_result_hex"] = HResultHex(callResult);
        result["get_manager_result"] = native.GetManagerResult;
        result["get_manager_result_hex"] =
            HResultHex(native.GetManagerResult);
        result["manager_present"] = native.ManagerPresent != 0;
        result["manager_was_null"] = native.ManagerWasNull != 0;
        result["query_result"] = native.QueryResult;
        result["query_result_hex"] = HResultHex(native.QueryResult);
        result["read_result"] = native.ReadResult;
        result["read_result_hex"] = HResultHex(native.ReadResult);
        result["has_value"] = hasValue;
        result["clsid"] = hasValue
            ? native.Clsid.ToGuid().ToString("D")
            : String.Empty;
        result["product_module_present"] =
            native.ProductModulePresent != 0;
        result["caught_native_failure"] = caughtNativeFailure;
        result["failure_recorded"] =
            caughtNativeFailure || callResult < 0;
        result["native_failure_type"] = nativeFailureType;
        result["native_failure_message"] = nativeFailureMessage;
        return result;
    }

    private static bool IsNativeInvocationFailure(Exception error)
    {
        return error is DllNotFoundException ||
            error is EntryPointNotFoundException ||
            error is BadImageFormatException ||
            error is InvalidOperationException ||
            error is System.Runtime.InteropServices.SEHException ||
            error is System.Runtime.InteropServices.MarshalDirectiveException ||
            error is System.Runtime.InteropServices.ExternalException;
    }

    private static string HResultHex(int result)
    {
        return "0x" + result.ToString("X8");
    }
}

[StructLayout(LayoutKind.Sequential)]
internal struct NativeProfileObservation
{
    internal int CreateResult;
    internal int QueryResult;
    internal int ReadResult;
    internal int HasValue;
    internal uint ProfileType;
    internal ushort Language;
    internal ushort Reserved;
    internal NativeGuid ServiceClsid;
    internal NativeGuid ProfileGuid;
}

[StructLayout(LayoutKind.Sequential)]
internal struct NativeTeardownObservation
{
    internal int GetManagerResult;
    internal int ManagerPresent;
    internal int ManagerWasNull;
    internal int DeactivateCalled;
    internal int DeactivateResult;
}

[StructLayout(LayoutKind.Explicit, Size = 24)]
internal struct NativeKeyboardInput
{
    [FieldOffset(0)]
    internal ushort VirtualKey;
    [FieldOffset(2)]
    internal ushort ScanCode;
    [FieldOffset(4)]
    internal uint Flags;
    [FieldOffset(8)]
    internal uint Time;
    [FieldOffset(16)]
    internal UIntPtr ExtraInfo;
}

[StructLayout(LayoutKind.Explicit, Size = 32)]
internal struct NativeMouseInput
{
    [FieldOffset(0)]
    internal int DeltaX;
    [FieldOffset(4)]
    internal int DeltaY;
    [FieldOffset(8)]
    internal uint MouseData;
    [FieldOffset(12)]
    internal uint Flags;
    [FieldOffset(16)]
    internal uint Time;
    [FieldOffset(24)]
    internal UIntPtr ExtraInfo;
}

[StructLayout(LayoutKind.Explicit, Size = 40)]
internal struct NativeInput
{
    [FieldOffset(0)]
    internal uint Type;
    [FieldOffset(8)]
    internal NativeKeyboardInput Keyboard;
    [FieldOffset(8)]
    internal NativeMouseInput Mouse;
}

internal static class NativeMethods
{
    [DllImport(
        "input_host_identity.dll",
        CallingConvention = CallingConvention.StdCall,
        ExactSpelling = true)]
    internal static extern int LkhObserveForeground(
        ref NativeForegroundObservation observation);

    [DllImport(
        "input_host_identity.dll",
        CallingConvention = CallingConvention.StdCall,
        ExactSpelling = true)]
    internal static extern int LkhObserveExistingThreadManager(
        ref NativeManagerObservation observation);

    [DllImport(
        "input_host_identity.dll",
        CallingConvention = CallingConvention.StdCall,
        ExactSpelling = true)]
    internal static extern int LkhObserveFocusedViewWindow(
        ref NativeFocusedViewObservation observation);

    [DllImport(
        "input_host_identity.dll",
        CallingConvention = CallingConvention.StdCall,
        ExactSpelling = true)]
    internal static extern int LkhDeactivateExistingThreadManager(
        ref NativeTeardownObservation observation);

    [DllImport(
        "input_host_identity.dll",
        CallingConvention = CallingConvention.StdCall,
        ExactSpelling = true)]
    internal static extern int LkhReadActiveProfile(
        ref NativeProfileObservation observation);

    [DllImport(
        "input_host_identity.dll",
        CallingConvention = CallingConvention.StdCall,
        ExactSpelling = true)]
    internal static extern int LkhActivateProfile(
        ref NativeGuid serviceClsid,
        ushort language,
        ref NativeGuid profileGuid,
        uint flags);

    [DllImport(
        "input_host_identity.dll",
        CallingConvention = CallingConvention.StdCall,
        ExactSpelling = true,
        CharSet = CharSet.Unicode)]
    internal static extern int LkhAcceptRun(
        string expectedText,
        string actualText,
        string expectedDllSha256,
        string actualDllSha256,
        string expectedServiceClsid,
        string actualServiceClsid,
        string expectedProfileGuid,
        string actualProfileGuid,
        ushort expectedLanguage,
        ushort actualLanguage,
        int editorFocused,
        int foregroundIsEditor,
        uint expectedSendCount,
        uint actualSendCount);

    [DllImport("user32.dll", SetLastError = true)]
    internal static extern uint SendInput(
        uint inputCount,
        [In] NativeInput[] inputs,
        int inputSize);

    [DllImport("user32.dll", CharSet = CharSet.Unicode)]
    internal static extern uint MapVirtualKey(uint code, uint mapType);

    [DllImport(
        "user32.dll",
        CharSet = CharSet.Unicode,
        EntryPoint = "GetClassNameW")]
    internal static extern int GetClassName(
        IntPtr window,
        StringBuilder name,
        int capacity);

    [DllImport(
        "user32.dll",
        CharSet = CharSet.Unicode,
        EntryPoint = "CreateWindowExW",
        SetLastError = true)]
    internal static extern IntPtr CreateWindowEx(
        uint extendedStyle,
        string className,
        string windowName,
        uint style,
        int x,
        int y,
        int width,
        int height,
        IntPtr parent,
        IntPtr menu,
        IntPtr instance,
        IntPtr parameter);

    [DllImport("user32.dll", SetLastError = true)]
    internal static extern bool MoveWindow(
        IntPtr window,
        int x,
        int y,
        int width,
        int height,
        bool repaint);

    [DllImport("user32.dll", SetLastError = true)]
    internal static extern bool DestroyWindow(IntPtr window);

    [DllImport("user32.dll")]
    internal static extern bool IsWindow(IntPtr window);

    [DllImport("user32.dll")]
    internal static extern bool IsWindowVisible(IntPtr window);

    [DllImport("user32.dll", SetLastError = true)]
    internal static extern IntPtr SetFocus(IntPtr window);

    [DllImport(
        "user32.dll",
        CharSet = CharSet.Unicode,
        EntryPoint = "GetWindowTextLengthW",
        SetLastError = true)]
    internal static extern int GetWindowTextLength(IntPtr window);

    [DllImport(
        "user32.dll",
        CharSet = CharSet.Unicode,
        EntryPoint = "GetWindowTextW",
        SetLastError = true)]
    internal static extern int GetWindowText(
        IntPtr window,
        StringBuilder text,
        int capacity);

    [DllImport(
        "user32.dll",
        CharSet = CharSet.Unicode,
        EntryPoint = "SendMessageW",
        SetLastError = true)]
    internal static extern IntPtr SendMessage(
        IntPtr window,
        uint message,
        IntPtr firstParameter,
        IntPtr secondParameter);

    [DllImport("user32.dll")]
    internal static extern short GetAsyncKeyState(int virtualKey);

    [DllImport("user32.dll")]
    internal static extern IntPtr GetForegroundWindow();

    [DllImport("user32.dll")]
    internal static extern IntPtr GetFocus();

    [DllImport("user32.dll")]
    internal static extern IntPtr GetAncestor(IntPtr window, uint flags);

    [DllImport("user32.dll")]
    internal static extern IntPtr WindowFromPoint(NativePoint point);

    [DllImport("user32.dll")]
    internal static extern uint GetWindowThreadProcessId(
        IntPtr window,
        out uint processId);

    [DllImport("kernel32.dll")]
    internal static extern uint GetCurrentThreadId();

    [DllImport(
        "kernel32.dll",
        CharSet = CharSet.Unicode,
        EntryPoint = "LoadLibraryW",
        SetLastError = true)]
    internal static extern IntPtr LoadLibrary(string path);

    [DllImport("kernel32.dll", SetLastError = true)]
    internal static extern bool FreeLibrary(IntPtr module);

    [DllImport(
        "kernel32.dll",
        CharSet = CharSet.Unicode,
        EntryPoint = "GetModuleFileNameW",
        SetLastError = true)]
    private static extern uint GetModuleFileNameNative(
        IntPtr module,
        StringBuilder path,
        uint capacity);

    internal static string GetModuleFileName(IntPtr module)
    {
        if (module == IntPtr.Zero)
        {
            return "";
        }
        StringBuilder path = new StringBuilder(260);
        uint length = GetModuleFileNameNative(
            module,
            path,
            (uint)path.Capacity);
        return length == 0 ? "" : path.ToString();
    }
}
