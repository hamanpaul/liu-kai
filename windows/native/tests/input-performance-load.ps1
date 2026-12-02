function Initialize-InputPerformanceLoad {
    if ('LiuKaiGuestCpuLoad' -as [type]) { return }
    Add-Type -TypeDefinition @'
using System;
using System.Threading;
public static class LiuKaiGuestCpuLoad {
    static volatile bool running;
    static Thread[] workers;
    public static void Start() {
        running = true;
        workers = new Thread[1];
        for (int i = 0; i < 1; ++i) {
            workers[i] = new Thread(() => { while (running) { Thread.SpinWait(100000); Thread.Sleep(0); } });
            workers[i].IsBackground = true;
            workers[i].Priority = ThreadPriority.BelowNormal;
            workers[i].Start();
        }
    }
    public static void Stop() {
        running = false;
        foreach (Thread thread in workers) { if (!thread.Join(5000)) throw new Exception("Load thread did not stop"); }
    }
}
'@
}
