<# .SYNOPSIS 用 ANSI 接口读窗口文字并按 GBK 解码（应对 GBK 对话框） #>
param([Parameter(Mandatory)][int]$TargetPid, [string]$Out)
Add-Type -TypeDefinition @"
using System;
using System.Text;
using System.Collections.Generic;
using System.Runtime.InteropServices;
public class WndDumpA {
  public delegate bool EnumProc(IntPtr h, IntPtr lp);
  [DllImport("user32.dll")] public static extern bool EnumWindows(EnumProc cb, IntPtr lp);
  [DllImport("user32.dll")] public static extern bool EnumChildWindows(IntPtr parent, EnumProc cb, IntPtr lp);
  [DllImport("user32.dll")] public static extern uint GetWindowThreadProcessId(IntPtr h, out uint pid);
  [DllImport("user32.dll", CharSet=CharSet.Ansi)] public static extern int GetWindowTextA(IntPtr h, byte[] s, int n);
  [DllImport("user32.dll", CharSet=CharSet.Ansi)] public static extern int GetClassNameA(IntPtr h, byte[] s, int n);
  public static List<string> L = new List<string>();
  static string TextA(IntPtr h) { byte[] b = new byte[1024]; int n = GetWindowTextA(h, b, 1023); return Encoding.GetEncoding(936).GetString(b, 0, n); }
  static string ClsA(IntPtr h) { byte[] b = new byte[256]; int n = GetClassNameA(h, b, 255); return Encoding.GetEncoding(936).GetString(b, 0, n); }
  public static string Dump(uint want) {
    L.Clear();
    EnumWindows((h, lp) => {
      uint pid; GetWindowThreadProcessId(h, out pid);
      if (pid == want) {
        L.Add(String.Format("TOP cls={0} text=[{1}]", ClsA(h), TextA(h)));
        EnumChildWindows(h, (c, lp2) => { L.Add(String.Format("  child cls={0} text=[{1}]", ClsA(c), TextA(c))); return true; }, IntPtr.Zero);
      }
      return true;
    }, IntPtr.Zero);
    return String.Join(Environment.NewLine, L.ToArray());
  }
}
"@
$txt = [WndDumpA]::Dump([uint32]$TargetPid)
if ($Out) { [IO.File]::WriteAllText($Out, $txt, [Text.Encoding]::UTF8) } else { $txt }
