<# .SYNOPSIS 列出某进程的所有顶层窗口与子控件文字（含隐藏） #>
param([Parameter(Mandatory)][int]$TargetPid)
Add-Type -TypeDefinition @"
using System;
using System.Text;
using System.Collections.Generic;
using System.Runtime.InteropServices;
public class WndDump {
  public delegate bool EnumProc(IntPtr h, IntPtr lp);
  [DllImport("user32.dll")] public static extern bool EnumWindows(EnumProc cb, IntPtr lp);
  [DllImport("user32.dll")] public static extern bool EnumChildWindows(IntPtr parent, EnumProc cb, IntPtr lp);
  [DllImport("user32.dll")] public static extern uint GetWindowThreadProcessId(IntPtr h, out uint pid);
  [DllImport("user32.dll")] public static extern int GetWindowTextW(IntPtr h, StringBuilder s, int n);
  [DllImport("user32.dll", CharSet=CharSet.Unicode)] public static extern int GetClassNameW(IntPtr h, StringBuilder s, int n);
  public static List<string> Lines = new List<string>();
  static string Text(IntPtr h) { StringBuilder s = new StringBuilder(512); GetWindowTextW(h, s, 511); return s.ToString(); }
  static string Cls(IntPtr h) { StringBuilder s = new StringBuilder(256); GetClassNameW(h, s, 255); return s.ToString(); }
  public static string Dump(uint want) {
    Lines.Clear();
    EnumWindows((h, lp) => {
      uint pid; GetWindowThreadProcessId(h, out pid);
      if (pid == want) {
        Lines.Add(String.Format("TOP  hwnd=0x{0:X} cls={1} text=[{2}]", (long)h, Cls(h), Text(h)));
        EnumChildWindows(h, (c, lp2) => { Lines.Add(String.Format("  child cls={0} text=[{1}]", Cls(c), Text(c))); return true; }, IntPtr.Zero);
      }
      return true;
    }, IntPtr.Zero);
    return Lines.Count == 0 ? "(none)" : String.Join(Environment.NewLine, Lines);
  }
}
"@
[WndDump]::Dump([uint32]$TargetPid)
