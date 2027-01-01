using System;
using System.Diagnostics;
using System.Runtime.InteropServices;
using System.Text;

// 真實宿主量測用的原生輔助：啟用輸入法設定檔、以 SendInput 依固定間隔送鍵、操作設定視窗。
// 只在 GitHub 代管的拋棄式執行機載入，見 run-terminal-hosts.ps1。

[ComImport, Guid("71C6E74C-0F28-11D8-A82A-00065B84435C"), InterfaceType(ComInterfaceType.InterfaceIsIUnknown)]
interface IProfileMgr
{
    [PreserveSig] int ActivateProfile(uint type, ushort lang, ref Guid clsid, ref Guid profile, IntPtr hkl, uint flags);
}

[ComImport, Guid("33C53A50-F456-4884-B049-85FD643ECFED")]
class InputProcessorProfiles { }

public static class TerminalKeys
{
    [StructLayout(LayoutKind.Sequential)] struct Key { public ushort Code, Scan; public uint Flags, Time; public IntPtr Extra; }
    [StructLayout(LayoutKind.Explicit, Size = 32)] struct Union { [FieldOffset(0)] public Key Key; }
    [StructLayout(LayoutKind.Sequential)] struct Input { public uint Type; public Union Data; }
    [DllImport("user32.dll")] static extern uint SendInput(uint count, Input[] inputs, int size);
    [DllImport("user32.dll")] static extern uint MapVirtualKey(uint code, uint type);
    [DllImport("user32.dll")] static extern IntPtr GetForegroundWindow();
    [DllImport("user32.dll")] static extern uint GetWindowThreadProcessId(IntPtr window, out uint pid);

    const uint KeyUp = 2;
    static readonly int InputSize = Marshal.SizeOf(typeof(Input));

    static Input Make(ushort code, uint flags)
    {
        return new Input { Type = 1, Data = new Union { Key = new Key { Code = code, Scan = (ushort)MapVirtualKey(code, 0), Flags = flags } } };
    }

    public static uint ForegroundPid()
    {
        uint pid;
        GetWindowThreadProcessId(GetForegroundWindow(), out pid);
        return pid;
    }

    // 整個工作階段啟用：TF_IPPMF_FORSESSION | ENABLEPROFILE | DONTCARECURRENTINPUTLANGUAGE。需要 STA 執行緒。
    public static int Activate(string clsid, string profile)
    {
        int result = -1;
        var thread = new System.Threading.Thread(delegate() {
            Guid c = new Guid(clsid), p = new Guid(profile);
            result = ((IProfileMgr)new InputProcessorProfiles()).ActivateProfile(1, 0x404, ref c, ref p, IntPtr.Zero, 0x20000000 | 1 | 4);
        });
        thread.SetApartmentState(System.Threading.ApartmentState.STA);
        thread.Start();
        thread.Join();
        return result;
    }

    // 每個按鍵的「按下」起點相隔 intervalMs；傳回實際起點間距的最大偏差（毫秒），供確認計時可信。
    public static double Type(ushort[] keys, int intervalMs)
    {
        var clock = Stopwatch.StartNew();
        double next = 0, worst = 0;
        foreach (ushort key in keys)
        {
            while (clock.Elapsed.TotalMilliseconds < next) { System.Threading.Thread.Sleep(0); }
            worst = Math.Max(worst, clock.Elapsed.TotalMilliseconds - next);
            if (SendInput(1, new[] { Make(key, 0) }, InputSize) != 1) { throw new InvalidOperationException("SendInput key down failed"); }
            System.Threading.Thread.Sleep(8);
            if (SendInput(1, new[] { Make(key, KeyUp) }, InputSize) != 1) { throw new InvalidOperationException("SendInput key up failed"); }
            next += intervalMs;
        }
        return worst;
    }

    public static void Chord(ushort modifier, ushort key)
    {
        SendInput(2, new[] { Make(modifier, 0), Make(key, 0) }, InputSize);
        SendInput(2, new[] { Make(key, KeyUp), Make(modifier, KeyUp) }, InputSize);
        System.Threading.Thread.Sleep(300);
    }
}

// Doctor 收集程式只接受 LiuKaiSettings.exe 連線，所以和使用者一樣操作設定視窗。
public static class SettingsWindow
{
    delegate bool Visit(IntPtr window, IntPtr state);
    [DllImport("user32.dll")] static extern bool EnumWindows(Visit visit, IntPtr state);
    [DllImport("user32.dll")] static extern bool EnumChildWindows(IntPtr window, Visit visit, IntPtr state);
    [DllImport("user32.dll")] static extern int GetDlgCtrlID(IntPtr window);
    [DllImport("user32.dll")] static extern bool IsWindowVisible(IntPtr window);
    [DllImport("user32.dll")] static extern uint GetWindowThreadProcessId(IntPtr window, out uint pid);
    [DllImport("user32.dll", CharSet = CharSet.Unicode)] static extern int GetClassName(IntPtr window, StringBuilder text, int count);
    [DllImport("user32.dll", CharSet = CharSet.Unicode)] static extern IntPtr SendMessage(IntPtr window, uint message, IntPtr a, StringBuilder b);
    [DllImport("user32.dll", CharSet = CharSet.Unicode)] static extern IntPtr SendMessage(IntPtr window, uint message, IntPtr a, string b);
    [DllImport("user32.dll")] public static extern bool PostMessage(IntPtr window, uint message, IntPtr a, IntPtr b);

    const uint WM_SETTEXT = 12, WM_GETTEXT = 13, WM_CLOSE = 0x10, BM_CLICK = 0xF5;

    static string ClassOf(IntPtr window)
    {
        var text = new StringBuilder(128);
        GetClassName(window, text, 128);
        return text.ToString();
    }

    public static IntPtr Child(IntPtr top, int id, string className)
    {
        IntPtr found = IntPtr.Zero;
        EnumChildWindows(top, delegate(IntPtr window, IntPtr state) {
            if (GetDlgCtrlID(window) == id && (String.IsNullOrEmpty(className) || ClassOf(window) == className)) { found = window; return false; }
            return true;
        }, IntPtr.Zero);
        return found;
    }

    // 指定程序的第一個可見頂層視窗；dialog 為真時找對話框（#32770），否則找非對話框。
    public static IntPtr Top(uint pid, bool dialog)
    {
        IntPtr found = IntPtr.Zero;
        EnumWindows(delegate(IntPtr window, IntPtr state) {
            uint owner;
            GetWindowThreadProcessId(window, out owner);
            if (owner == pid && IsWindowVisible(window) && (ClassOf(window) == "#32770") == dialog) { found = window; return false; }
            return true;
        }, IntPtr.Zero);
        return found;
    }

    public static string Text(IntPtr window)
    {
        var text = new StringBuilder(4096);
        SendMessage(window, WM_GETTEXT, (IntPtr)4096, text);
        return text.ToString().Replace("\r\n", " / ").Replace("\n", " / ");
    }

    public static void SetText(IntPtr window, string text) { SendMessage(window, WM_SETTEXT, IntPtr.Zero, text); }
    public static void Click(IntPtr window) { PostMessage(window, BM_CLICK, IntPtr.Zero, IntPtr.Zero); }
    public static void Close(IntPtr window) { PostMessage(window, WM_CLOSE, IntPtr.Zero, IntPtr.Zero); }
}
