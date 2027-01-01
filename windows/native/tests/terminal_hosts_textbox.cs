using System;
using System.IO;
using System.Runtime.InteropServices;
using System.Text;
using System.Windows.Forms;

// 延遲對照用的最小宿主：一個宣告為一般欄位的單行文字框。
// 輸入欄位種類宣告為 IS_ALPHANUMERIC_HALFWIDTH，tsf/doctor_scope.hpp 判為一般欄位（Text），
// Doctor 才會記錄每鍵資料；IS_DEFAULT 會移除宣告，不能使用。
// 用法：terminal_hosts_textbox.exe <全文輸出路徑>；輸出路徑旁出現 ".request" 檔時寫出全文並結束。
internal static class TerminalHostsTextBox
{
    const int InputScopeAlphanumericHalfWidth = 40;

    [DllImport("msctf.dll")]
    static extern int SetInputScope(IntPtr window, int scope);

    [STAThread]
    static int Main(string[] args)
    {
        if (args.Length != 1) { return 2; }
        string result = args[0];
        string request = result + ".request";
        Application.EnableVisualStyles();
        var box = new TextBox { Dock = DockStyle.Fill, Font = new System.Drawing.Font("Microsoft JhengHei", 14) };
        var form = new Form { Text = "LiuKai terminal hosts textbox", Width = 900, Height = 120 };
        form.Controls.Add(box);
        int code = 0;
        form.Shown += delegate {
            form.Activate();
            box.Focus();
            if (SetInputScope(box.Handle, InputScopeAlphanumericHalfWidth) < 0) { code = 3; form.Close(); }
        };
        var poll = new Timer { Interval = 200 };
        poll.Tick += delegate {
            if (!File.Exists(request)) { return; }
            File.WriteAllText(result, box.Text, new UTF8Encoding(false));
            form.Close();
        };
        poll.Start();
        Application.Run(form);
        return code;
    }
}
