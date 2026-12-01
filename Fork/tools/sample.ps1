# A small sampling profiler for one of the browser's processes. It needs no administrator rights and nothing installed.
#
#   .\Fork\tools\sample.ps1 -Name ladybird-render                 # the busiest thread of the busiest such process
#   .\Fork\tools\sample.ps1 -Name ladybird-gpu -Seconds 10 -Threads 2
#   .\Fork\tools\sample.ps1 -Id 12345 -Top 60 > profile.txt
#
# Many times a second it stops the chosen thread for a moment, notes which functions it is in, and lets it go on.
# At the end it prints where the samples fell:
#
#   self       the function itself was running
#   inclusive  the function, or something it called, was running
#
# Function names come from the .pdb files next to the browser's executables, which the "Release" preset builds.
# Code that the JavaScript engine generates while a page runs has no name and no stack to walk; such samples are
# listed by the address range they fell in, and what called them is unknown.
#
# Ladybird's own --profile-process only works on macOS and Linux, hence this.

param(
    [string] $Name = '',
    [int] $Id = 0,
    [int] $Seconds = 8,
    [int] $Threads = 1,
    [int] $Top = 40,
    [int] $IntervalMs = 1
)

$ErrorActionPreference = 'Stop'
if ([IntPtr]::Size -ne 8) { throw 'Run this from a 64-bit PowerShell.' }

Add-Type -TypeDefinition @'
using System;
using System.Collections.Generic;
using System.Diagnostics;
using System.Runtime.InteropServices;
using System.Text;
using System.Threading;

public static class LadybirdSampler {
    [DllImport("kernel32.dll", SetLastError = true)] static extern IntPtr OpenProcess(uint access, bool inherit, int pid);
    [DllImport("kernel32.dll", SetLastError = true)] static extern IntPtr OpenThread(uint access, bool inherit, int tid);
    [DllImport("kernel32.dll")] static extern uint SuspendThread(IntPtr thread);
    [DllImport("kernel32.dll")] static extern uint ResumeThread(IntPtr thread);
    [DllImport("kernel32.dll")] static extern bool GetThreadContext(IntPtr thread, IntPtr context);
    [DllImport("kernel32.dll")] static extern bool CloseHandle(IntPtr handle);
    [DllImport("kernel32.dll", CharSet = CharSet.Unicode)] static extern IntPtr LoadLibraryW(string name);
    [DllImport("kernel32.dll", CharSet = CharSet.Ansi)] static extern IntPtr GetProcAddress(IntPtr module, string name);
    [DllImport("winmm.dll")] static extern uint timeBeginPeriod(uint period);
    [DllImport("winmm.dll")] static extern uint timeEndPeriod(uint period);

    [DllImport("dbghelp.dll")] static extern uint SymSetOptions(uint options);
    [DllImport("dbghelp.dll", CharSet = CharSet.Unicode, SetLastError = true)] static extern bool SymInitializeW(IntPtr process, string searchPath, bool invadeProcess);
    [DllImport("dbghelp.dll")] static extern bool SymCleanup(IntPtr process);
    [DllImport("dbghelp.dll", SetLastError = true)] static extern bool SymFromAddrW(IntPtr process, ulong address, out ulong displacement, IntPtr symbol);
    [DllImport("dbghelp.dll")] static extern bool StackWalk64(uint machine, IntPtr process, IntPtr thread, IntPtr frame, IntPtr context,
        IntPtr readMemory, IntPtr functionTableAccess, IntPtr getModuleBase, IntPtr translateAddress);

    const int ContextSize = 0x4D0;
    const int ContextFlagsOffset = 0x30;
    const int RspOffset = 0x98;
    const int RbpOffset = 0xA0;
    const int RipOffset = 0xF8;
    const uint ContextControlAndInteger = 0x100003;
    const int MaxFrames = 64;

    public class Module { public string Name; public ulong Base; public ulong End; }

    public class Result {
        public int ThreadId;
        public double CpuShare;
        public int Samples;
        public int Failed;
        public List<KeyValuePair<string, int>> Self = new List<KeyValuePair<string, int>>();
        public List<KeyValuePair<string, int>> Inclusive = new List<KeyValuePair<string, int>>();
        public List<KeyValuePair<string, int>> SelfByModule = new List<KeyValuePair<string, int>>();
    }

    static IntPtr AllocateAligned(int size, out IntPtr raw) {
        raw = Marshal.AllocHGlobal(size + 16);
        long address = raw.ToInt64();
        return new IntPtr((address + 15) & ~15L);
    }

    static void Zero(IntPtr memory, int size) {
        for (int i = 0; i < size; i += 8)
            Marshal.WriteInt64(memory, i, 0);
    }

    // The threads that used the most processor time over a short while.
    public static List<KeyValuePair<int, double>> BusiestThreads(int pid, int count, int milliseconds) {
        Dictionary<int, TimeSpan> before = new Dictionary<int, TimeSpan>();
        using (Process process = Process.GetProcessById(pid)) {
            foreach (ProcessThread thread in process.Threads) {
                try { before[thread.Id] = thread.TotalProcessorTime; } catch (Exception) { }
            }
        }
        Thread.Sleep(milliseconds);
        List<KeyValuePair<int, double>> shares = new List<KeyValuePair<int, double>>();
        using (Process process = Process.GetProcessById(pid)) {
            foreach (ProcessThread thread in process.Threads) {
                try {
                    TimeSpan earlier;
                    if (before.TryGetValue(thread.Id, out earlier))
                        shares.Add(new KeyValuePair<int, double>(thread.Id, (thread.TotalProcessorTime - earlier).TotalMilliseconds / milliseconds));
                } catch (Exception) { }
            }
        }
        shares.Sort(delegate(KeyValuePair<int, double> a, KeyValuePair<int, double> b) { return b.Value.CompareTo(a.Value); });
        if (shares.Count > count)
            shares.RemoveRange(count, shares.Count - count);
        return shares;
    }

    public static List<Result> Sample(int pid, int[] threadIds, double[] cpuShares, int seconds, int intervalMilliseconds) {
        List<Module> modules = new List<Module>();
        using (Process process = Process.GetProcessById(pid)) {
            foreach (ProcessModule module in process.Modules)
                modules.Add(new Module { Name = module.ModuleName, Base = (ulong)module.BaseAddress.ToInt64(), End = (ulong)module.BaseAddress.ToInt64() + (ulong)module.ModuleMemorySize });
        }

        // PROCESS_QUERY_INFORMATION | PROCESS_VM_READ
        IntPtr processHandle = OpenProcess(0x0410, false, pid);
        if (processHandle == IntPtr.Zero)
            throw new InvalidOperationException("Cannot open the process (error " + Marshal.GetLastWin32Error() + ").");

        // SYMOPT_UNDNAME | SYMOPT_DEFERRED_LOADS | SYMOPT_FAIL_CRITICAL_ERRORS | SYMOPT_NO_PROMPTS
        SymSetOptions(0x00000002 | 0x00000004 | 0x00000200 | 0x00080000);
        if (!SymInitializeW(processHandle, null, true))
            throw new InvalidOperationException("Cannot read the process's symbols (error " + Marshal.GetLastWin32Error() + ").");

        IntPtr dbghelp = LoadLibraryW("dbghelp.dll");
        IntPtr functionTableAccess = GetProcAddress(dbghelp, "SymFunctionTableAccess64");
        IntPtr getModuleBase = GetProcAddress(dbghelp, "SymGetModuleBase64");

        IntPtr rawContext, rawFrame;
        IntPtr context = AllocateAligned(ContextSize, out rawContext);
        IntPtr frame = AllocateAligned(512, out rawFrame);

        int threadCount = threadIds.Length;
        IntPtr[] threadHandles = new IntPtr[threadCount];
        List<ulong[]>[] stacks = new List<ulong[]>[threadCount];
        int[] failed = new int[threadCount];
        for (int i = 0; i < threadCount; ++i) {
            // THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT | THREAD_QUERY_INFORMATION
            threadHandles[i] = OpenThread(0x0002 | 0x0008 | 0x0040, false, threadIds[i]);
            if (threadHandles[i] == IntPtr.Zero)
                throw new InvalidOperationException("Cannot open thread " + threadIds[i] + " (error " + Marshal.GetLastWin32Error() + ").");
            stacks[i] = new List<ulong[]>();
        }

        ulong[] scratch = new ulong[MaxFrames];
        timeBeginPeriod(1);
        try {
            Stopwatch clock = Stopwatch.StartNew();
            while (clock.Elapsed.TotalSeconds < seconds) {
                for (int i = 0; i < threadCount; ++i) {
                    if (SuspendThread(threadHandles[i]) == 0xFFFFFFFF) { ++failed[i]; continue; }
                    try {
                        Zero(context, ContextSize);
                        Marshal.WriteInt32(context, ContextFlagsOffset, unchecked((int)ContextControlAndInteger));
                        if (!GetThreadContext(threadHandles[i], context)) { ++failed[i]; continue; }

                        Zero(frame, 512);
                        Marshal.WriteInt64(frame, 0, Marshal.ReadInt64(context, RipOffset));
                        Marshal.WriteInt32(frame, 12, 3);
                        Marshal.WriteInt64(frame, 32, Marshal.ReadInt64(context, RbpOffset));
                        Marshal.WriteInt32(frame, 44, 3);
                        Marshal.WriteInt64(frame, 48, Marshal.ReadInt64(context, RspOffset));
                        Marshal.WriteInt32(frame, 60, 3);

                        int depth = 0;
                        while (depth < MaxFrames && StackWalk64(0x8664, processHandle, threadHandles[i], frame, context, IntPtr.Zero, functionTableAccess, getModuleBase, IntPtr.Zero)) {
                            ulong pc = (ulong)Marshal.ReadInt64(frame, 0);
                            if (pc == 0)
                                break;
                            scratch[depth++] = pc;
                        }
                        if (depth == 0) { ++failed[i]; continue; }
                        ulong[] stack = new ulong[depth];
                        Array.Copy(scratch, stack, depth);
                        stacks[i].Add(stack);
                    } finally {
                        ResumeThread(threadHandles[i]);
                    }
                }
                Thread.Sleep(intervalMilliseconds);
            }
        } finally {
            timeEndPeriod(1);
        }

        // Names, looked up once per address.
        Dictionary<ulong, string> names = new Dictionary<ulong, string>();
        IntPtr symbol = Marshal.AllocHGlobal(88 + 2 * 2048);
        Func<ulong, string> nameOf = delegate(ulong address) {
            string name;
            if (names.TryGetValue(address, out name))
                return name;
            string moduleName = null;
            foreach (Module module in modules) {
                if (address >= module.Base && address < module.End) { moduleName = module.Name; break; }
            }
            Zero(symbol, 88);
            Marshal.WriteInt32(symbol, 0, 88);
            Marshal.WriteInt32(symbol, 80, 2048);
            ulong displacement;
            if (moduleName != null && SymFromAddrW(processHandle, address, out displacement, symbol)) {
                int length = Marshal.ReadInt32(symbol, 76);
                name = moduleName + "!" + Marshal.PtrToStringUni(new IntPtr(symbol.ToInt64() + 84), length);
            } else if (moduleName != null) {
                name = moduleName + "!(no symbol)";
            } else {
                // Code generated while the page runs: grouped by megabyte, since there is no name to group it by.
                name = "(generated code near 0x" + (address & ~0xFFFFFUL).ToString("x") + ")";
            }
            names[address] = name;
            return name;
        };

        List<Result> results = new List<Result>();
        for (int i = 0; i < threadCount; ++i) {
            Dictionary<string, int> self = new Dictionary<string, int>();
            Dictionary<string, int> inclusive = new Dictionary<string, int>();
            Dictionary<string, int> selfByModule = new Dictionary<string, int>();
            HashSet<string> seen = new HashSet<string>();
            foreach (ulong[] stack in stacks[i]) {
                seen.Clear();
                for (int depth = 0; depth < stack.Length; ++depth) {
                    // A return address belongs to the call before it.
                    string name = nameOf(depth == 0 ? stack[depth] : stack[depth] - 1);
                    if (depth == 0) {
                        int count;
                        self.TryGetValue(name, out count);
                        self[name] = count + 1;
                        int bang = name.IndexOf('!');
                        string moduleName = bang > 0 ? name.Substring(0, bang) : "(generated code)";
                        selfByModule.TryGetValue(moduleName, out count);
                        selfByModule[moduleName] = count + 1;
                    }
                    if (seen.Add(name)) {
                        int count;
                        inclusive.TryGetValue(name, out count);
                        inclusive[name] = count + 1;
                    }
                }
            }
            Result result = new Result { ThreadId = threadIds[i], CpuShare = cpuShares[i], Samples = stacks[i].Count, Failed = failed[i] };
            result.Self.AddRange(self);
            result.Inclusive.AddRange(inclusive);
            result.SelfByModule.AddRange(selfByModule);
            Comparison<KeyValuePair<string, int>> mostFirst = delegate(KeyValuePair<string, int> a, KeyValuePair<string, int> b) { return b.Value.CompareTo(a.Value); };
            result.Self.Sort(mostFirst);
            result.Inclusive.Sort(mostFirst);
            result.SelfByModule.Sort(mostFirst);
            results.Add(result);
        }

        Marshal.FreeHGlobal(symbol);
        Marshal.FreeHGlobal(rawContext);
        Marshal.FreeHGlobal(rawFrame);
        foreach (IntPtr handle in threadHandles)
            CloseHandle(handle);
        SymCleanup(processHandle);
        CloseHandle(processHandle);
        return results;
    }
}
'@

if ($Id -eq 0) {
    if (-not $Name) { throw 'Give -Name (such as ladybird-render) or -Id.' }
    # Of the processes with that name, the one working hardest right now.
    $candidates = @(Get-Process -Name $Name -ErrorAction SilentlyContinue)
    if ($candidates.Count -eq 0) { throw "No process named $Name is running." }
    $before = @{}
    foreach ($candidate in $candidates) { $before[$candidate.Id] = $candidate.TotalProcessorTime }
    Start-Sleep -Milliseconds 500
    $busiest = $null
    $most = [TimeSpan]::FromTicks(-1)
    foreach ($candidate in @(Get-Process -Name $Name -ErrorAction SilentlyContinue)) {
        if (-not $before.ContainsKey($candidate.Id)) { continue }
        $used = $candidate.TotalProcessorTime - $before[$candidate.Id]
        if ($used -gt $most) { $most = $used; $busiest = $candidate }
    }
    $Id = $busiest.Id
}
$process = Get-Process -Id $Id
Write-Output "Process $($process.ProcessName) ($Id)"

$busy = [LadybirdSampler]::BusiestThreads($Id, $Threads, 500)
if ($busy.Count -eq 0) { throw 'The process has no threads to sample.' }
$threadIds = [int[]] @($busy | ForEach-Object { $_.Key })
$shares = [double[]] @($busy | ForEach-Object { $_.Value })

foreach ($result in [LadybirdSampler]::Sample($Id, $threadIds, $shares, $Seconds, $IntervalMs)) {
    Write-Output ''
    Write-Output ("Thread {0}: on a processor {1:P0} of the time just before sampling; {2} samples, {3} failed" -f $result.ThreadId, $result.CpuShare, $result.Samples, $result.Failed)
    if ($result.Samples -eq 0) { continue }

    Write-Output ''
    Write-Output 'Self, by module:'
    foreach ($entry in ($result.SelfByModule | Select-Object -First 12)) {
        Write-Output ("  {0,6:P1}  {1}" -f ($entry.Value / $result.Samples), $entry.Key)
    }
    Write-Output ''
    Write-Output "Self, top ${Top}:"
    foreach ($entry in ($result.Self | Select-Object -First $Top)) {
        Write-Output ("  {0,6:P1}  {1}" -f ($entry.Value / $result.Samples), $entry.Key)
    }
    Write-Output ''
    Write-Output "Inclusive, top ${Top}:"
    foreach ($entry in ($result.Inclusive | Select-Object -First $Top)) {
        Write-Output ("  {0,6:P1}  {1}" -f ($entry.Value / $result.Samples), $entry.Key)
    }
}
