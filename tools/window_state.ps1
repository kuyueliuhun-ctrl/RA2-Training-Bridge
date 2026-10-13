<#
.SYNOPSIS
  查进程窗口状态（是否可见 / 标题）：隐藏的窗口 PrintWindow 仍能抓到，所以必须直接查可见性。
.USAGE
  pwsh tools/window_state.ps1 -TargetPid 1234
#>
param([Parameter(Mandatory)][int]$TargetPid)
Add-Type -TypeDefinition @"
using System;
using System.Runtime.InteropServices;
using System.Text;
public class WndState {
  public delegate bool EnumProc(IntPtr h, IntPtr lp);
  [DllImport("user32.dll")] public static extern bool EnumWindows(EnumProc cb, IntPtr lp);
  [DllImport("user32.dll")] public static extern uint GetWindowThreadProcessId(IntPtr h, out uint pid);
  [DllImport("user32.dll")] public static extern bool IsWindowVisible(IntPtr h);
  [DllImport("user32.dll")] public static extern int GetWindowTextW(IntPtr h, StringBuilder s, int n);
  public static string Find(uint want) {
    StringBuilder sb = new StringBuilder();
    EnumWindows((h, lp) => {
      uint pid; GetWindowThreadProcessId(h, out pid);
      if (pid == want) {
        StringBuilder t = new StringBuilder(128); GetWindowTextW(h, t, 127);
        sb.AppendFormat("hwnd=0x{0:X} visible={1} title='{2}'; ", (long)h, IsWindowVisible(h), t.ToString());
      }
      return true;
    }, IntPtr.Zero);
    return sb.Length == 0 ? "(no window)" : sb.ToString();
  }
}
"@
[WndState]::Find([uint32]$TargetPid)
