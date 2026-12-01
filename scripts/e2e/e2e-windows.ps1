param([switch]$Visual)
$ErrorActionPreference = 'Stop'
Add-Type -AssemblyName UIAutomationClient
Add-Type -AssemblyName UIAutomationTypes
$repo = Split-Path -Parent (Split-Path -Parent $PSScriptRoot)
$output = Join-Path $repo '.rivet\acceptance\windows'
$data = Join-Path $output 'data'
New-Item -ItemType Directory -Force -Path $output,$data | Out-Null
& racket (Join-Path $repo 'scripts\acceptance\profile.rkt') seed $data
if ($LASTEXITCODE -ne 0) { throw 'SQLite acceptance profile initialization failed' }
$exe = Get-ChildItem -LiteralPath (Join-Path $repo 'dist') -Filter RivetHost.exe -File -Recurse | Select-Object -First 1
if (-not $exe) { throw 'packaged MoveBit executable was not found' }
function Wait-Until([string]$Description,[scriptblock]$Probe,[int]$TimeoutSeconds=90) { $deadline=[DateTime]::UtcNow.AddSeconds($TimeoutSeconds); while([DateTime]::UtcNow -lt $deadline){$v=& $Probe;if($null -ne $v -and $v -ne $false){return $v};Start-Sleep -Milliseconds 100};throw "timed out waiting for $Description" }
function Contains-Text($Root,[string]$Fragment) { $nodes=$Root.FindAll([System.Windows.Automation.TreeScope]::Descendants,[System.Windows.Automation.Condition]::TrueCondition); for($i=0;$i -lt $nodes.Count;$i++){if($nodes[$i].Current.Name -like "*$Fragment*"){return $true}};return $false }
function Save-Snapshot($Root,[string]$Path) { $nodes=$Root.FindAll([System.Windows.Automation.TreeScope]::Descendants,[System.Windows.Automation.Condition]::TrueCondition); $snapshot=for($i=0;$i -lt [Math]::Min($nodes.Count,800);$i++){$n=$nodes[$i];[ordered]@{name=$n.Current.Name;controlType=$n.Current.ControlType.ProgrammaticName;automationId=$n.Current.AutomationId}}; ConvertTo-Json -InputObject @($snapshot) -Depth 4 | Set-Content -LiteralPath $Path -Encoding utf8 }
$process=$null;$oldData=$env:MOVEBIT_DATA_DIR;$oldBootstrap=$env:MOVEBIT_BOOTSTRAP_DIR;$oldAcceptance=$env:MOVEBIT_ACCEPTANCE;$oldVisual=$env:MOVEBIT_VISUAL_ACCEPTANCE
try { $env:MOVEBIT_DATA_DIR=$data;$env:MOVEBIT_BOOTSTRAP_DIR=$data;$env:MOVEBIT_ACCEPTANCE='1';$env:MOVEBIT_VISUAL_ACCEPTANCE=if($Visual){'1'}else{'0'};$process=Start-Process -FilePath $exe.FullName -PassThru -WorkingDirectory $repo
  $desktop=[System.Windows.Automation.AutomationElement]::RootElement
  $condition=[System.Windows.Automation.PropertyCondition]::new([System.Windows.Automation.AutomationElement]::ProcessIdProperty,$process.Id)
  try {
    $window=Wait-Until 'MoveBit main window' {
      $process.Refresh()
      if($process.HasExited){throw "MoveBit exited during startup (exit code $($process.ExitCode))"}
      $nodes=$desktop.FindAll([System.Windows.Automation.TreeScope]::Children,$condition)
      foreach($node in $nodes){if(Contains-Text $node 'Active today'){return $node}}
    }
  } catch {
    $nodes=$desktop.FindAll([System.Windows.Automation.TreeScope]::Children,$condition)
    $windows=for($i=0;$i -lt $nodes.Count;$i++){
      $node=$nodes[$i]
      Save-Snapshot $node (Join-Path $output "startup-window-$i.json")
      [ordered]@{name=$node.Current.Name;class=$node.Current.ClassName;handle=$node.Current.NativeWindowHandle}
    }
    $process.Refresh()
    $exitCode=if($process.HasExited){$process.ExitCode}else{$null}
    [ordered]@{processId=$process.Id;exited=$process.HasExited;exitCode=$exitCode;windows=@($windows)} | ConvertTo-Json -Depth 4 | Set-Content -LiteralPath (Join-Path $output 'startup-failure.json') -Encoding utf8
    foreach($name in @('movebit-crash.dmp','RivetHost-mubi.log')){
      $source=Join-Path $env:TEMP $name
      if(Test-Path -LiteralPath $source){Copy-Item -LiteralPath $source -Destination $output -Force}
    }
    throw
  }
  # The v1 app owns several windows (the pointer-through Mubi card, the main
  # window, transient cue cards); probe EVERY process window for the backend
  # state instead of assuming the first one is the main one.
  # Acceptance mode creates exactly ONE window (the companion is gated off
  # headless), so the R1-era probe on the first window is the proven form.
  try { [void](Wait-Until 'backend activity state' { Contains-Text $window 'Active today' }) } catch { Save-Snapshot $window (Join-Path $output 'accessibility-failure.json');throw }
  # 2026-11-15 contract: the four segment tabs expose their localized
  # titles in the same tree (the seed profile pins language=en).
  foreach ($segment in @('Today','History','Settings','About')) {
    [void](Wait-Until "segment $segment" { Contains-Text $window $segment })
  }
  Save-Snapshot $window (Join-Path $output 'accessibility.json');[ordered]@{platform='windows';actions=@('launch:isolated-config');assertions=@('packaged WinUI window activated','four segment tabs exposed','RVT1 backend activity state reached native accessibility tree')} | ConvertTo-Json -Depth 4 | Set-Content -LiteralPath (Join-Path $output 'interaction-trace.json') -Encoding utf8
  if ($Visual) {
    Add-Type -AssemblyName System.Drawing
    Add-Type -AssemblyName System.Windows.Forms
    Add-Type -TypeDefinition @'
using System;
using System.Runtime.InteropServices;
public static class MovebitVisualProbe {
  [DllImport("user32.dll", CharSet=CharSet.Unicode)] public static extern IntPtr FindWindow(string cls, string name);
  [DllImport("user32.dll")] public static extern bool IsWindowVisible(IntPtr hwnd);
  [DllImport("user32.dll")] public static extern uint GetWindowThreadProcessId(IntPtr hwnd, out uint pid);
}
'@
    [void](Wait-Until 'visible native Mubi window' {
      $h=[MovebitVisualProbe]::FindWindow('MoveBitMubi','Mubi')
      [uint32]$ownerPid=0
      if($h -ne [IntPtr]::Zero){[void][MovebitVisualProbe]::GetWindowThreadProcessId($h,[ref]$ownerPid)}
      ($ownerPid -eq $process.Id -and [MovebitVisualProbe]::IsWindowVisible($h))
    })
    $bounds=[System.Windows.Forms.SystemInformation]::VirtualScreen
    $bitmap=[System.Drawing.Bitmap]::new($bounds.Width,$bounds.Height)
    $graphics=[System.Drawing.Graphics]::FromImage($bitmap)
    try {
      $graphics.CopyFromScreen($bounds.Location,[System.Drawing.Point]::Empty,$bounds.Size)
      $bitmap.Save((Join-Path $output 'companion-desktop.png'),[System.Drawing.Imaging.ImageFormat]::Png)
    } finally {$graphics.Dispose();$bitmap.Dispose()}
  }
  $pattern=$window.GetCurrentPattern([System.Windows.Automation.WindowPattern]::Pattern);([System.Windows.Automation.WindowPattern]$pattern).Close();[void](Wait-Until 'process exit' {$process.Refresh();$process.HasExited} 30)
} finally { $env:MOVEBIT_DATA_DIR=$oldData;$env:MOVEBIT_BOOTSTRAP_DIR=$oldBootstrap;$env:MOVEBIT_ACCEPTANCE=$oldAcceptance;$env:MOVEBIT_VISUAL_ACCEPTANCE=$oldVisual;if($process -and -not $process.HasExited){Stop-Process -Id $process.Id -Force -ErrorAction SilentlyContinue};if($process){$process.Dispose()} }
