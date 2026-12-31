// 免安裝版的實打測試：用系統層的按鍵輸入到真的輸入框，核對文字、候選位置、密碼欄與結束後的狀態。
// 會攔截整個桌面的鍵盤，只能在拋棄式環境執行（Windows Sandbox 或 GitHub 代管的執行機），由 portable-guest.ps1 把關。
// 用法：portable_input_tests <免安裝版資料夾> <輸出資料夾>
using System;
using System.Collections.Generic;
using System.Diagnostics;
using System.Drawing;
using System.IO;
using System.Linq;
using System.Runtime.InteropServices;
using System.Text;
using System.Threading;
using System.Windows.Automation;
using System.Windows.Forms;

[assembly: System.Runtime.Versioning.TargetFramework(".NETFramework,Version=v4.8")]

internal static class Native
{
    [StructLayout(LayoutKind.Sequential)] internal struct Rect { public int Left, Top, Right, Bottom; }
    [StructLayout(LayoutKind.Sequential)] private struct Key { public ushort Code, Scan; public uint Flags, Time; public IntPtr Extra; }
    // 滑鼠資料是聯集裡最大的成員，大小要一致 SendInput 才接受。
    [StructLayout(LayoutKind.Explicit, Size = 32)] private struct Union { [FieldOffset(0)] public Key Key; }
    [StructLayout(LayoutKind.Sequential)] private struct Input { public uint Type; public Union Data; }

    [DllImport("user32.dll", SetLastError = true)] private static extern uint SendInput(uint count, Input[] input, int size);
    [DllImport("user32.dll")] private static extern uint MapVirtualKey(uint code, uint type);
    [DllImport("user32.dll", CharSet = CharSet.Unicode)] internal static extern IntPtr FindWindow(string type, string title);
    [DllImport("user32.dll")] internal static extern bool IsWindowVisible(IntPtr window);
    [DllImport("user32.dll")] internal static extern bool GetWindowRect(IntPtr window, out Rect rect);
    [DllImport("user32.dll")] internal static extern bool SetForegroundWindow(IntPtr window);
    [DllImport("user32.dll")] internal static extern IntPtr GetForegroundWindow();
    [DllImport("user32.dll", CharSet = CharSet.Unicode)] private static extern int GetWindowText(IntPtr window, StringBuilder text, int size);
    [DllImport("user32.dll")] internal static extern bool PostMessage(IntPtr window, uint message, IntPtr w, IntPtr l);
    [DllImport("user32.dll")] internal static extern bool SetProcessDPIAware();
    [DllImport("user32.dll")] private static extern void mouse_event(uint flags, int x, int y, uint data, IntPtr extra);

    internal static string Title(IntPtr window)
    {
        var text = new StringBuilder(4096);
        GetWindowText(window, text, text.Capacity);
        return text.ToString();
    }

    /// <summary>大寫字母是按住 Shift；& 單按 Shift、# Enter、~ Backspace、% Esc、^ Caps Lock、@ Ctrl+A、_ Shift+空白。</summary>
    internal static List<ushort[]> Keys(string script)
    {
        var keys = new List<ushort[]>();
        foreach (char c in script)
        {
            if (c == '&') keys.Add(new ushort[] { 0xA0 });
            else if (c == '#') keys.Add(new ushort[] { 0x0D });
            else if (c == '~') keys.Add(new ushort[] { 0x08 });
            else if (c == '%') keys.Add(new ushort[] { 0x1B });
            else if (c == '^') keys.Add(new ushort[] { 0x14 });
            else if (c == '@') keys.Add(new ushort[] { 0xA2, 0x41 });
            else if (c == '_') keys.Add(new ushort[] { 0xA0, 0x20 });
            else if (c == '\'') keys.Add(new ushort[] { 0xDE });
            else if (c >= 'A' && c <= 'Z') keys.Add(new ushort[] { 0xA0, c });
            else keys.Add(new ushort[] { char.ToUpperInvariant(c) });
        }
        return keys;
    }

    /// <summary>一次送出所有按鍵；回傳系統處理這批輸入花的時間（微秒），包含鍵盤攔截。</summary>
    internal static double Send(IEnumerable<ushort[]> keys)
    {
        var input = new List<Input>();
        foreach (var chord in keys)
        {
            foreach (var key in chord) input.Add(Make(key, 0));
            foreach (var key in chord.Reverse()) input.Add(Make(key, 2));
        }
        var watch = Stopwatch.StartNew();
        if (SendInput((uint)input.Count, input.ToArray(), Marshal.SizeOf(typeof(Input))) != input.Count)
            throw new InvalidOperationException("SendInput was blocked.");
        return watch.Elapsed.TotalMilliseconds * 1000;
    }
    internal static void Click(int x, int y)
    {
        Cursor.Position = new Point(x, y);
        Thread.Sleep(100);
        mouse_event(2, 0, 0, 0, IntPtr.Zero);
        mouse_event(4, 0, 0, 0, IntPtr.Zero);
    }
    private static Input Make(ushort key, uint flags)
    {
        var data = new Union { Key = new Key { Code = key, Scan = (ushort)MapVirtualKey(key, 0), Flags = flags } };
        return new Input { Type = 1, Data = data };
    }
}

/// <summary>一個真的輸入框；Caret 是文字游標的螢幕位置，不知道時為空。</summary>
internal sealed class Field
{
    internal string Name;
    internal Action Focus;
    internal Func<string> Read;
    internal Action Clear;
    internal Func<Point?> Caret = delegate { return null; };
}

internal static class Program
{
    private const string CandidateClass = "BoshiamyCandidateWindow";
    private static readonly List<string> passed = new List<string>(), failed = new List<string>();
    private static readonly Dictionary<string, double> metrics = new Dictionary<string, double>();
    private static readonly List<Action> cleanup = new List<Action>();
    private static string portable, output;

    [STAThread]
    private static int Main(string[] args)
    {
        if (args.Length == 2 && args[0] == "--console") return ReadConsole(args[1]);
        Native.SetProcessDPIAware();
        portable = args[0];
        output = args[1];
        Process program = null;
        try
        {
            var before = Traces();
            var forms = WinForms();
            var wpf = Wpf();
            var plain = forms[0];
            var rich = forms[1];
            Run("未啟動時按鍵原樣輸入", delegate { Type(plain, "a "); Expect(plain, "a "); });
            metrics["idle_us_per_key"] = Latency(plain);

            var original = Files();
            program = Process.Start(new ProcessStartInfo(Path.Combine(portable, "LiuKaiPortable.exe")) { UseShellExecute = false });
            Run("第一次啟動", delegate
            {
                Until(delegate { return File.Exists(Path.Combine(portable, "settings.conf")) && Tray() != IntPtr.Zero; }, "沒有啟動");
                Thread.Sleep(1500);
                Shot("start");
                Type(plain, "a ");
                Expect(plain, "a "); // 預設是英文模式，與安裝版相同。
            });
            Type(plain, "&");
            foreach (var field in new[] { forms[0], forms[1], wpf[0] }) Common(field);
            Run("連續快打與放行的按鍵維持順序", delegate
            {
                Type(plain, string.Concat(Enumerable.Repeat("a #oek #", 20)), 0);
                Expect(plain, string.Concat(Enumerable.Repeat("對\r\n嘸\r\n", 20)));
            });
            Run("Ctrl 組合鍵放行", delegate { Type(rich, "a oek @~"); Expect(rich, ""); });
            Run("全形英文與 Caps Lock", delegate
            {
                Type(plain, "_&a^a^&_a ");
                Expect(plain, "ａＡ對");
            });
            Run("組字中換輸入框", delegate
            {
                Type(plain, "oe");
                Until(delegate { return Candidate().HasValue; }, "沒有候選視窗");
                rich.Focus();
                Until(delegate { return !Candidate().HasValue; }, "候選視窗沒有收起來");
                Press("a ", 25);
                Expect(rich, "對");
                Expect(plain, "");
            });
            foreach (var pair in new[] { new[] { plain, forms[2] }, new[] { wpf[0], wpf[1] } })
                Run("密碼欄不攔截：" + pair[1].Name, delegate
                {
                    // 先停在同一個視窗的文字框；WPF 只會用 UIA 說出視窗裡的焦點換了。
                    Type(pair[0], "a ");
                    Type(pair[1], "a oek ");
                    Expect(pair[1], "a oek ");
                });
            Run("主控台視窗", Console);
            Run("Edge", Edge);
            Run("Edge 開頁就停在密碼欄", EdgePassword);
            metrics["hooked_us_per_key"] = Latency(plain);
            Run("改設定後立刻生效", delegate
            {
                var path = Path.Combine(portable, "settings.conf");
                File.WriteAllText(path, File.ReadAllText(path).Replace("shift_toggle=1", "shift_toggle=0"));
                rich.Focus();
                Thread.Sleep(300);
                Type(plain, "&a ");
                Expect(plain, "對");
            });
            Run("設定視窗", Settings);
            Run("從選單結束後恢復正常", delegate
            {
                // 等同在圖示上按右鍵，再點最後一項「結束」。
                Cursor.Position = new Point(500, 300);
                Native.PostMessage(Tray(), 0x8002, IntPtr.Zero, (IntPtr)0x205);
                Until(delegate { return Native.FindWindow("#32768", null) != IntPtr.Zero; }, "選單沒有出現");
                Thread.Sleep(300);
                Shot("menu");
                Native.Rect menu;
                Native.GetWindowRect(Native.FindWindow("#32768", null), out menu);
                Native.Click(menu.Left + 60, menu.Bottom - 14);
                if (!program.WaitForExit(5000)) throw new Exception("沒有結束");
                if (program.ExitCode != 0) throw new Exception("結束碼 " + program.ExitCode);
                Type(plain, "a ");
                Expect(plain, "a ");
            });
            Run("只在自己的資料夾留下設定檔", delegate
            {
                var added = Files().Except(original).ToArray();
                if (added.Length != 1 || added[0] != "settings.conf") throw new Exception("多出檔案：" + string.Join(",", added));
                var traces = Traces().Except(before).ToArray();
                if (traces.Length != 0) throw new Exception("留下：" + string.Join(",", traces));
            });
        }
        catch (Exception error) { failed.Add("中斷：" + error); }
        finally
        {
            foreach (var action in cleanup) try { action(); } catch (Exception) { }
            if (program != null && !program.HasExited) program.Kill();
        }
        Func<IEnumerable<string>, string> list = delegate(IEnumerable<string> items)
        {
            return "[" + string.Join(",", items.Select(delegate(string s) { return "\"" + s.Replace("\\", "/").Replace("\"", "'").Replace("\r", "\\r").Replace("\n", "\\n") + "\""; })) + "]";
        };
        File.WriteAllText(Path.Combine(output, "result.json"), "{\"passed\":" + list(passed) + ",\"failed\":" + list(failed) +
            string.Concat(metrics.Select(delegate(KeyValuePair<string, double> m) { return ",\"" + m.Key + "\":" + m.Value.ToString("F1"); })) + "}\n");
        return failed.Count == 0 ? 0 : 1;
    }

    // ---- 測試項目 ----

    /// <summary>每種輸入框都要過的基本項目：出字、中英切換、候選視窗貼著游標。</summary>
    private static void Common(Field field)
    {
        Run("出字與切換：" + field.Name, delegate
        {
            Type(field, "a oek &abc&a ");
            Expect(field, "對嘸abc對");
        });
        Run("候選位置：" + field.Name, delegate
        {
            Type(field, "a a oe");
            Near(field);
            Shot("candidate-" + field.Name);
            Press("%", 25);
            Until(delegate { return !Candidate().HasValue; }, "候選視窗沒有收起來");
            Expect(field, "對對");
        });
    }

    private static void Near(Field field)
    {
        Until(delegate { return Candidate().HasValue; }, "沒有候選視窗");
        Thread.Sleep(200); // 送出的字處理完後會再對一次位置。
        var box = Candidate().Value;
        var caret = field.Caret().Value;
        var below = box.Top - caret.Y;
        if (Math.Abs(box.Left - caret.X) > 40 || below < 0 || below > 60)
            throw new Exception("候選在 " + box + "，游標在 " + caret);
    }

    private static double Latency(Field field)
    {
        var samples = new List<double>();
        Type(field, "");
        for (var i = 0; i < 60; ++i)
            foreach (var key in Native.Keys("a "))
            {
                samples.Add(Native.Send(new[] { key }));
                Thread.Sleep(5);
            }
        samples.Sort();
        return samples[samples.Count / 2];
    }

    private static void Console()
    {
        var file = Path.Combine(output, "console.txt");
        var self = System.Reflection.Assembly.GetExecutingAssembly().Location;
        // 先開關一個主控台：系統會殘留它的游標，不可以拿來放候選視窗。
        var earlier = Process.Start(new ProcessStartInfo("conhost.exe", "\"" + self + "\" --console \"" + file + ".closed\"") { UseShellExecute = false });
        Foreground(delegate(string title) { return title == "LiuKaiConsole"; });
        Press("a ", 25);
        Thread.Sleep(300);
        earlier.Kill();
        earlier.WaitForExit();
        var process = Process.Start(new ProcessStartInfo("conhost.exe", "\"" + self + "\" --console \"" + file + "\"") { UseShellExecute = false });
        cleanup.Add(delegate { if (!process.HasExited) process.Kill(); });
        var window = Foreground(delegate(string title) { return title == "LiuKaiConsole"; });
        Press("a oek oe", 25);
        Anchored(window, "console");
        Press("%#", 25);
        Until(delegate { return File.Exists(file); }, "主控台沒有收到");
        Equal("對嘸\n", File.ReadAllText(file));
    }
    private static int ReadConsole(string file)
    {
        System.Console.InputEncoding = Encoding.Unicode;
        System.Console.Title = "LiuKaiConsole";
        var line = System.Console.ReadLine();
        File.WriteAllText(file + ".part", line + "\n");
        File.Move(file + ".part", file); // 測試端看到檔案時內容一定完整。
        return 0;
    }

    private static IntPtr OpenEdge(string name, string body)
    {
        var edge = new[] { Environment.SpecialFolder.ProgramFilesX86, Environment.SpecialFolder.ProgramFiles }
            .Select(delegate(Environment.SpecialFolder f) { return Path.Combine(Environment.GetFolderPath(f), @"Microsoft\Edge\Application\msedge.exe"); })
            .FirstOrDefault(File.Exists);
        if (edge == null) throw new Exception("找不到 Edge");
        var page = Path.Combine(output, name + ".html");
        File.WriteAllText(page, "<!doctype html><meta charset=utf-8><title>" + name + ":</title><body style='margin:120px'>" + body +
            "<script>document.addEventListener('input',e=>document.title='" + name + ":'+e.target.value+'|')</script>", Encoding.UTF8);
        var profile = Path.Combine(Path.GetTempPath(), "edge-" + Guid.NewGuid().ToString("N"));
        var process = Process.Start(new ProcessStartInfo(edge, "--no-first-run --no-default-browser-check --disable-sync --user-data-dir=\"" + profile +
            "\" --window-position=60,60 --window-size=900,600 --app=\"" + new Uri(page).AbsoluteUri + "\"") { UseShellExecute = false });
        cleanup.Add(delegate { if (!process.HasExited) process.Kill(); });
        return Foreground(delegate(string title) { return title.StartsWith(name + ":"); });
    }
    private static void Edge()
    {
        var window = OpenEdge("LK", "<textarea rows=4 cols=40 autofocus></textarea><p><input type=password>");
        Thread.Sleep(1500);
        Press("a oek oe", 25);
        Titled(window, "LK:對嘸|");
        Anchored(window, "edge");
        Press("%", 25);
        Native.Send(new[] { new ushort[] { 0x09 } }); // Tab 到密碼欄。
        Thread.Sleep(100); // 人切過去就馬上打字；是不是密碼欄要問 Edge，答案不能太慢。
        Press("a oek ", 25);
        Titled(window, "LK:a oek |");
        Native.PostMessage(window, 0x10, IntPtr.Zero, IntPtr.Zero);
    }
    /// <summary>全新的 Edge 還沒開啟輔助功能，第一次詢問最慢。</summary>
    private static void EdgePassword()
    {
        var window = OpenEdge("PW", "<input type=password autofocus>");
        // 慢的電腦在視窗出現後要半秒以上，Edge 才說得出焦點在密碼欄。
        Until(delegate { try { return AutomationElement.FocusedElement.Current.IsPassword; } catch (ElementNotAvailableException) { return false; } },
            "Edge 沒有回報密碼欄");
        Thread.Sleep(100);
        Press("a oek ", 100);
        Titled(window, "PW:a oek |");
        Native.PostMessage(window, 0x10, IntPtr.Zero, IntPtr.Zero);
    }

    private static void Titled(IntPtr window, string expected)
    {
        var watch = Stopwatch.StartNew();
        while (Native.Title(window) != expected && watch.ElapsedMilliseconds < 5000) Thread.Sleep(20);
        Equal(expected, Native.Title(window));
    }

    /// <summary>不知道確切游標位置的程式：候選要落在它的視窗上，而不是退到螢幕角落。</summary>
    private static void Anchored(IntPtr window, string name)
    {
        Until(delegate { return Candidate().HasValue; }, "沒有候選視窗");
        Thread.Sleep(300);
        Shot("candidate-" + name);
        Native.Rect host;
        Native.GetWindowRect(window, out host);
        var box = Candidate().Value;
        if (box.Left < host.Left || box.Left > host.Right || box.Top < host.Top || box.Top > host.Bottom)
            throw new Exception("候選在 " + box + "，視窗在 " + host.Left + "," + host.Top + "," + host.Right + "," + host.Bottom);
    }

    private static void Settings()
    {
        var process = Process.Start(new ProcessStartInfo(Path.Combine(portable, "LiuKaiSettings.exe"), "--portable") { UseShellExecute = false });
        cleanup.Add(delegate { if (!process.HasExited) process.Kill(); });
        process.WaitForInputIdle(5000);
        Until(delegate { process.Refresh(); return process.MainWindowHandle != IntPtr.Zero; }, "沒有設定視窗");
        Thread.Sleep(700);
        Shot("settings");
        process.CloseMainWindow();
        if (!process.WaitForExit(5000)) throw new Exception("設定視窗沒有關閉");
    }

    // ---- 輸入框 ----

    private static Field[] WinForms()
    {
        var ready = new ManualResetEvent(false);
        Form form = null;
        TextBox text = null, password = null;
        RichTextBox rich = null;
        var thread = new Thread(delegate()
        {
            form = new Form { Text = "WinForms", StartPosition = FormStartPosition.Manual, Bounds = new Rectangle(80, 80, 520, 420) };
            text = new TextBox { Multiline = true, AcceptsReturn = true, Bounds = new Rectangle(20, 20, 460, 120), HideSelection = false };
            rich = new RichTextBox { Bounds = new Rectangle(20, 160, 460, 120) };
            password = new TextBox { UseSystemPasswordChar = true, Bounds = new Rectangle(20, 300, 460, 30) };
            form.Controls.AddRange(new Control[] { text, rich, password });
            form.Shown += delegate { ready.Set(); };
            Application.Run(form);
        });
        thread.SetApartmentState(ApartmentState.STA);
        thread.IsBackground = true;
        thread.Start();
        ready.WaitOne();
        Func<string, TextBoxBase, Field> field = delegate(string name, TextBoxBase box)
        {
            return new Field
            {
                Name = name,
                Focus = delegate { form.Invoke(new Action(delegate { form.Activate(); box.Focus(); })); Activate(form); },
                Clear = delegate { form.Invoke(new Action(box.Clear)); },
                Read = delegate { return (string)form.Invoke(new Func<string>(delegate { return box.Text; })); },
                Caret = delegate { return (Point)form.Invoke(new Func<Point>(delegate { return CaretOf(box); })); }
            };
        };
        return new[] { field("winforms_textbox", text), field("richedit", rich), field("winforms_password", password) };
    }
    private static Point CaretOf(TextBoxBase box)
    {
        // 游標在最後一個字之後；量最後一個字的位置再加上字寬。
        var last = box.GetPositionFromCharIndex(Math.Max(0, box.TextLength - 1));
        var size = TextRenderer.MeasureText("對", box.Font, Size.Empty, TextFormatFlags.NoPadding);
        return box.PointToScreen(new Point(last.X + (box.TextLength > 0 ? size.Width : 0), last.Y + size.Height));
    }
    private static void Activate(Form form)
    {
        var window = (IntPtr)form.Invoke(new Func<IntPtr>(delegate { return form.Handle; }));
        Activate(window);
    }
    private static void Activate(IntPtr window)
    {
        Until(delegate
        {
            if (Native.GetForegroundWindow() == window) return true;
            Native.SetForegroundWindow(window);
            return false;
        }, "無法切到測試視窗");
    }

    private static Field[] Wpf()
    {
        var ready = new ManualResetEvent(false);
        System.Windows.Window window = null;
        System.Windows.Controls.TextBox text = null;
        System.Windows.Controls.PasswordBox password = null;
        var handle = IntPtr.Zero;
        var thread = new Thread(delegate()
        {
            text = new System.Windows.Controls.TextBox { AcceptsReturn = true, Height = 120, FontSize = 16 };
            password = new System.Windows.Controls.PasswordBox { Height = 30 };
            var panel = new System.Windows.Controls.StackPanel();
            panel.Children.Add(text);
            panel.Children.Add(password);
            window = new System.Windows.Window { Title = "WPF", Content = panel, Left = 640, Top = 80, Width = 360, Height = 300 };
            window.ContentRendered += delegate
            {
                handle = new System.Windows.Interop.WindowInteropHelper(window).Handle;
                ready.Set();
            };
            window.Show();
            System.Windows.Threading.Dispatcher.Run();
        });
        thread.SetApartmentState(ApartmentState.STA);
        thread.IsBackground = true;
        thread.Start();
        ready.WaitOne();
        Func<Func<string>, string> read = delegate(Func<string> get) { return (string)window.Dispatcher.Invoke(get); };
        Func<string, System.Windows.UIElement, Action, Func<string>, Func<Point?>, Field> field =
            delegate(string name, System.Windows.UIElement box, Action clear, Func<string> get, Func<Point?> caret)
        {
            return new Field
            {
                Name = name,
                Focus = delegate { Activate(handle); window.Dispatcher.Invoke(new Action(delegate { box.Focus(); })); },
                Clear = delegate { window.Dispatcher.Invoke(clear); },
                Read = delegate { return read(get); },
                Caret = delegate { return (Point?)window.Dispatcher.Invoke(caret); }
            };
        };
        return new[]
        {
            field("wpf_textbox", text, text.Clear, delegate { return text.Text; }, delegate
            {
                var at = text.PointToScreen(text.GetRectFromCharacterIndex(text.CaretIndex).BottomLeft);
                return new Point((int)at.X, (int)at.Y);
            }),
            field("wpf_password", password, password.Clear, delegate { return password.Password; }, delegate { return null; })
        };
    }

    // ---- 工具 ----

    private static void Run(string name, Action test)
    {
        try
        {
            test();
            passed.Add(name);
        }
        catch (Exception error)
        {
            failed.Add(name + "：" + error.Message);
            try { Shot("failed-" + failed.Count); } catch (Exception) { }
            Press("%%", 25); // 不讓殘留的組字影響下一項。
        }
    }
    /// <summary>切到輸入框、清空後輸入；interval 為 0 時一次送出全部按鍵。</summary>
    private static void Type(Field field, string script, int interval = 25)
    {
        field.Focus();
        Thread.Sleep(250); // 等焦點通知與密碼欄檢查完成。
        field.Clear();
        Press(script, interval);
    }
    private static void Press(string script, int interval)
    {
        var keys = Native.Keys(script);
        if (interval == 0) Native.Send(keys);
        else
            foreach (var key in keys)
            {
                Native.Send(new[] { key });
                Thread.Sleep(interval);
            }
    }
    private static void Expect(Field field, string expected)
    {
        var watch = Stopwatch.StartNew();
        while (field.Read().Replace("\r\n", "\n") != expected.Replace("\r\n", "\n") && watch.ElapsedMilliseconds < 3000) Thread.Sleep(20);
        Equal(expected.Replace("\r\n", "\n"), field.Read().Replace("\r\n", "\n"));
    }
    private static void Equal(string expected, string actual)
    {
        if (expected != actual) throw new Exception("應為 [" + expected + "]，實際 [" + actual + "]");
    }
    private static void Until(Func<bool> ready, string message)
    {
        var watch = Stopwatch.StartNew();
        while (!ready())
        {
            if (watch.ElapsedMilliseconds > 8000) throw new Exception(message);
            Thread.Sleep(20);
        }
    }
    private static IntPtr Foreground(Func<string, bool> title)
    {
        var window = IntPtr.Zero;
        var watch = Stopwatch.StartNew();
        while (watch.ElapsedMilliseconds < 25000)
        {
            window = Native.GetForegroundWindow();
            if (title(Native.Title(window))) return window;
            foreach (var process in Process.GetProcesses())
                if (process.MainWindowHandle != IntPtr.Zero && title(Native.Title(process.MainWindowHandle)))
                    Native.SetForegroundWindow(process.MainWindowHandle);
            Thread.Sleep(100);
        }
        throw new Exception("視窗沒有到前景");
    }
    private static IntPtr Tray() { return Native.FindWindow("LiuKaiPortable", null); }
    private static Rectangle? Candidate()
    {
        var window = Native.FindWindow(CandidateClass, null);
        Native.Rect r;
        if (window == IntPtr.Zero || !Native.IsWindowVisible(window) || !Native.GetWindowRect(window, out r)) return null;
        return Rectangle.FromLTRB(r.Left, r.Top, r.Right, r.Bottom);
    }
    private static void Shot(string name)
    {
        var area = Screen.PrimaryScreen.Bounds;
        using (var image = new Bitmap(area.Width, area.Height))
        {
            using (var graphics = Graphics.FromImage(image)) graphics.CopyFromScreen(area.Location, Point.Empty, area.Size);
            image.Save(Path.Combine(output, name + ".png"));
        }
    }
    private static string[] Files()
    {
        return Directory.GetFiles(portable, "*", SearchOption.AllDirectories).Select(delegate(string f) { return f.Substring(portable.Length + 1); }).ToArray();
    }
    /// <summary>使用者資料夾與登錄中，名稱和本產品有關的項目。</summary>
    private static string[] Traces()
    {
        var found = new List<string>();
        foreach (var folder in new[] { Environment.SpecialFolder.LocalApplicationData, Environment.SpecialFolder.ApplicationData, Environment.SpecialFolder.CommonApplicationData })
            found.AddRange(Directory.GetFileSystemEntries(Environment.GetFolderPath(folder)).Where(Ours));
        foreach (var root in new[] { Microsoft.Win32.Registry.CurrentUser, Microsoft.Win32.Registry.LocalMachine })
            foreach (var path in new[] { "Software", @"Software\Classes\CLSID", @"Software\Microsoft\CTF\TIP", @"Software\Microsoft\Windows\CurrentVersion\Run" })
                using (var key = root.OpenSubKey(path))
                    if (key != null)
                        found.AddRange(key.GetSubKeyNames().Concat(key.GetValueNames()).Where(Ours).Select(delegate(string n) { return root.Name + "/" + path + "/" + n; }));
        return found.ToArray();
    }
    private static bool Ours(string name)
    {
        return new[] { "liukai", "liu-kai", "boshiamy", "wugai", "5d7c4291" }.Any(delegate(string word) { return name.IndexOf(word, StringComparison.OrdinalIgnoreCase) >= 0; });
    }
}
