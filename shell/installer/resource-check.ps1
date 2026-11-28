<#
.SYNOPSIS  Resource check of the engine DLL with the real model (CI): load time, memory, address space,
           key latency, and (64-bit) the learning files. Runs in 64-bit pwsh and in 32-bit Windows
           PowerShell 5.1 (C# 5 below for that reason).
.PARAMETER Dll       zhuin_ffi.dll of the matching bitness
.PARAMETER Model     folder containing model.bin
.PARAMETER Work      scratch folder (learning-file test)
.PARAMETER Fragment  32-bit only: first reserve address space the way a long-running program has,
                     leaving the largest free block at -FreeMB megabytes, then load the model.
#>
param(
  [Parameter(Mandatory)] [string] $Dll,
  [Parameter(Mandatory)] [string] $Model,
  [Parameter(Mandatory)] [string] $Work,
  [switch] $Fragment,
  [int] $FreeMB = 0,
  [switch] $Rerank,
  [switch] $Toneless
)
$ErrorActionPreference = 'Stop'
$bits = [IntPtr]::Size * 8
New-Item -ItemType Directory -Force $Work | Out-Null

Add-Type -TypeDefinition @"
using System;
using System.Diagnostics;
using System.Runtime.InteropServices;
using System.Text;
public static class Z {
  const string D = @"$Dll";
  [DllImport(D, CallingConvention = CallingConvention.Cdecl)] public static extern IntPtr zhuin_open(byte[] dir, byte[] user);
  [DllImport(D, CallingConvention = CallingConvention.Cdecl)] public static extern void zhuin_close(IntPtr e);
  [DllImport(D, CallingConvention = CallingConvention.Cdecl)] public static extern IntPtr zhuin_session_new(IntPtr e);
  [DllImport(D, CallingConvention = CallingConvention.Cdecl)] public static extern void zhuin_session_free(IntPtr s);
  [DllImport(D, CallingConvention = CallingConvention.Cdecl)] public static extern int zhuin_session_key(IntPtr s, uint key, int shift);
  [DllImport(D, CallingConvention = CallingConvention.Cdecl)] public static extern int zhuin_session_set_option(IntPtr s, byte[] name, int on);
  [DllImport(D, CallingConvention = CallingConvention.Cdecl)] public static extern IntPtr zhuin_session_preedit(IntPtr s);
  [DllImport(D, CallingConvention = CallingConvention.Cdecl)] public static extern IntPtr zhuin_session_commit(IntPtr s);
  [DllImport(D, CallingConvention = CallingConvention.Cdecl)] public static extern IntPtr zhuin_session_xray_json(IntPtr s);
  [DllImport(D, CallingConvention = CallingConvention.Cdecl)] public static extern void zhuin_session_reset(IntPtr s);

  [StructLayout(LayoutKind.Sequential)]
  public struct MBI { public IntPtr BaseAddress; public IntPtr AllocationBase; public uint AllocationProtect;
                      public IntPtr RegionSize; public uint State; public uint Protect; public uint Type; }
  [DllImport("kernel32.dll")] static extern UIntPtr VirtualQuery(IntPtr a, out MBI m, UIntPtr len);
  [DllImport("kernel32.dll")] static extern IntPtr VirtualAlloc(IntPtr a, UIntPtr size, uint type, uint prot);
  [DllImport("kernel32.dll")] static extern bool VirtualFree(IntPtr a, UIntPtr size, uint type);

  public static byte[] U(string s) { return Encoding.UTF8.GetBytes(s + "\0"); }
  public static string S(IntPtr p) {
    if (p == IntPtr.Zero) return "";
    int n = 0; while (Marshal.ReadByte(p, n) != 0) n++;
    byte[] b = new byte[n]; Marshal.Copy(p, b, 0, n); return Encoding.UTF8.GetString(b);
  }
  // Largest free block of address space (bytes).
  public static long LargestFree() {
    long addr = 0, best = 0; MBI m;
    while (VirtualQuery(new IntPtr(addr), out m, new UIntPtr((uint)Marshal.SizeOf(typeof(MBI)))) != UIntPtr.Zero) {
      long size = m.RegionSize.ToInt64();
      if (m.State == 0x10000 && size > best) best = size;  // MEM_FREE
      long next = m.BaseAddress.ToInt64() + size;
      if (next <= addr) break;
      addr = next;
      if (IntPtr.Size == 4 && addr >= 0xFFFF0000L) break;
    }
    return best;
  }
  // Reserve address space in 16 MB pieces, then release some so that the largest free block is
  // about `freeMb` MB, scattered like the heaps and DLLs of a program that has run for a while.
  public static long Fragment(long freeMb) {
    var held = new System.Collections.Generic.List<IntPtr>();
    UIntPtr piece = new UIntPtr(16u << 20);
    while (true) { IntPtr p = VirtualAlloc(IntPtr.Zero, piece, 0x2000, 0x01); if (p == IntPtr.Zero) break; held.Add(p); }
    held.Sort(delegate(IntPtr a, IntPtr b) { return a.ToInt64().CompareTo(b.ToInt64()); });
    // Free runs of (freeMb / 16) neighbouring pieces, every third run: free space exists, but
    // no block is larger than freeMb.
    int run = (int)Math.Max(1, freeMb / 16), i = 0, k = 0;
    while (i + run <= held.Count) {
      if (k % 3 == 0) { for (int j = i; j < i + run; j++) VirtualFree(held[j], UIntPtr.Zero, 0x8000); }
      i += run + 1; k++;
    }
    return LargestFree();
  }
  public static long Ticks() { return Stopwatch.GetTimestamp(); }
  public static double Ms(long t0) { return (Stopwatch.GetTimestamp() - t0) * 1000.0 / Stopwatch.Frequency; }
}
"@

function Mem() {
  $p = Get-Process -Id $PID
  $p.Refresh()
  [pscustomobject]@{ Private = $p.PrivateMemorySize64; WS = $p.WorkingSet64; Virtual = $p.VirtualMemorySize64 }
}
function MB($b) { [math]::Round($b / 1MB, 1) }
$modelBytes = (Get-Item (Join-Path $Model 'model.bin')).Length
Write-Host "== $bits-bit process, model.bin $(MB $modelBytes) MB"

if ($Fragment) {
  $free = [Z]::Fragment($FreeMB)
  Write-Host "INFO  address space fragmented: largest free block $(MB $free) MB"
}
$freeBefore = [Z]::LargestFree()
$m0 = Mem
$user = Join-Path $Work "user$bits.tsv"
Remove-Item $user, (Join-Path $Work 'picks.tsv'), (Join-Path $Work 'last_choice.tsv') -ErrorAction SilentlyContinue
$t = [Z]::Ticks()
$e = [Z]::zhuin_open([Z]::U($Model), [Z]::U($user))
$openMs = [Z]::Ms($t)
if ($e -eq [IntPtr]::Zero) {
  Write-Host "RESULT  bits=$bits open=FAILED largest_free_before_MB=$(MB $freeBefore) model_MB=$(MB $modelBytes)"
  exit 2
}
$m1 = Mem
$s = [Z]::zhuin_session_new($e)
if ($Rerank) {
  [void][Z]::zhuin_session_set_option($s, [Z]::U('rerank'), 1)
  for ($w = 0; $w -lt 50; $w++) {
    if ([Z]::S([Z]::zhuin_session_xray_json($s)) -match '"neural_loaded":true') { break }
    Start-Sleep -Milliseconds 10
  }
  $m1 = Mem
}
if ($Toneless) {
  [void][Z]::zhuin_session_set_option($s, [Z]::U('toneless'), 1)
}
# A sentence of about 24 syllables typed key by key (Dachen keys).
# 23 syllables typed key by key, generated from the readings of the expected sentence
# (wo3 ma1 ma5 jin1 tian1 ... huo3 che1 piao4); toneless: the same keys without tones and spaces.
$keys = if ($Toneless) { 'jia8a8rupwu0vu8julfmw91otk50a9xu;5;2lelvm/2kcjitkqul' } else { 'ji3a8 a87rup wu0 vu84j3ul4fm4w961o3tk 504a93xu;35; 2l4el vm/62k7cji3tk qul4' }
$expected = [regex]::Unescape('\u6211\u5abd\u5abd\u4eca\u5929\u4e0b\u5348\u8981\u53bb\u53f0\u5317\u8eca\u7ad9\u8cb7\u5169\u5f35\u5230\u9ad8\u96c4\u7684\u706b\u8eca\u7968')
$lat = New-Object System.Collections.Generic.List[double]
foreach ($c in $keys.ToCharArray()) {
  $t = [Z]::Ticks()
  [void][Z]::zhuin_session_key($s, [uint32][char]$c, 0)
  [void][Z]::zhuin_session_preedit($s)
  $lat.Add([Z]::Ms($t))
}
$pre = [Z]::S([Z]::zhuin_session_preedit($s))
$m2 = Mem
$sorted = $lat.ToArray(); [array]::Sort($sorted)
$p50 = $sorted[[int]($sorted.Length * 0.5)]; $p95 = $sorted[[int]($sorted.Length * 0.95)]; $max = $sorted[-1]
Write-Host "preedit: $pre"
if ($pre -eq $expected) { Write-Host "INFO  preedit matches the expected sentence" } else { Write-Host "WARN  preedit differs from the expected sentence" }
Write-Host ("RESULT  bits={0} open_ms={1:N0} heap_after_open_MB={2} heap_after_typing_MB={3} working_set_MB={4} virtual_added_MB={5} largest_free_before_MB={6} key_ms_p50={7:N2} p95={8:N2} max={9:N2}" -f `
  $bits, $openMs, (MB ($m1.Private - $m0.Private)), (MB ($m2.Private - $m0.Private)), (MB $m2.WS), (MB ($m1.Virtual - $m0.Virtual)), (MB $freeBefore), $p50, $p95, $max)
[Z]::zhuin_session_free($s)
[Z]::zhuin_close($e)

if ($bits -eq 64) {
  Write-Host '== learning files: 400,000 lines in the old format (one line per learned word sequence)'
  # Written as \u escapes: Windows PowerShell 5.1 reads this file as ANSI.
  $words = [regex]::Unescape('\u6211,\u4f60,\u4ed6,\u6211\u5011,\u4eca\u5929,\u660e\u5929,\u53f0\u5317,\u554f\u984c,\u9019\u500b,\u6642\u9593,\u5de5\u4f5c,\u5b78\u6821,\u8001\u5e2b,\u670b\u53cb,\u96fb\u8166,\u624b\u6a5f,\u559c\u6b61,\u89ba\u5f97,\u53ef\u4ee5,\u9700\u8981,\u77e5\u9053,\u61c9\u8a72,\u958b\u59cb,\u5df2\u7d93,\u9084\u662f,\u56e0\u70ba,\u6240\u4ee5,\u4f46\u662f,\u5982\u679c,\u4e00\u8d77').Split(',')
  $rnd = New-Object System.Random 7
  $sb = New-Object System.Text.StringBuilder
  for ($i = 0; $i -lt 400000; $i++) {
    [void]$sb.Append($words[$rnd.Next($words.Count)]).Append("`t").Append($words[$rnd.Next($words.Count)]).Append("`t").Append($words[$rnd.Next($words.Count)]).Append("`n")
  }
  [System.IO.File]::WriteAllText($user, $sb.ToString(), (New-Object System.Text.UTF8Encoding $false))
  $before = (Get-Item $user).Length
  $m0 = Mem
  $t = [Z]::Ticks(); $e = [Z]::zhuin_open([Z]::U($Model), [Z]::U($user)); $first = [Z]::Ms($t)
  $heap = MB ((Mem).Private - $m0.Private)
  [Z]::zhuin_close($e)
  $after = (Get-Item $user).Length
  $t = [Z]::Ticks(); $e = [Z]::zhuin_open([Z]::U($Model), [Z]::U($user)); $second = [Z]::Ms($t)
  [Z]::zhuin_close($e)
  Write-Host ("RESULT  learning: file {0} MB -> {1} MB after the first open (compacted); open {2:N0} ms (compacting) then {3:N0} ms; heap with it {4} MB" -f `
    (MB $before), (MB $after), $first, $second, $heap)
  Get-Content $user -TotalCount 3 | ForEach-Object { Write-Host "      $_" }
}
