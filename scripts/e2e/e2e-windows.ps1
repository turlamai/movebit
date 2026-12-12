param([switch]$Visual, [switch]$InteractiveSmoke)
$ErrorActionPreference = 'Stop'
if ($InteractiveSmoke -and -not $Visual) { throw '-InteractiveSmoke requires -Visual on an isolated interactive test desktop' }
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
  [DllImport("user32.dll", SetLastError=true)] public static extern bool PostMessage(IntPtr hwnd, uint msg, UIntPtr wParam, IntPtr lParam);
  [DllImport("user32.dll")] public static extern bool ShowWindowAsync(IntPtr hwnd, int command);
  [DllImport("user32.dll")] public static extern uint GetWindowThreadProcessId(IntPtr hwnd, out uint pid);
  [StructLayout(LayoutKind.Sequential)] public struct RECT { public int Left, Top, Right, Bottom; }
  [StructLayout(LayoutKind.Sequential)] public struct POINT { public int X, Y; }
  [DllImport("user32.dll")] public static extern bool GetWindowRect(IntPtr hwnd, out RECT rect);
  [DllImport("user32.dll")] public static extern bool GetCursorPos(out POINT point);
  [DllImport("user32.dll")] public static extern bool SetCursorPos(int x, int y);
  [DllImport("user32.dll")] public static extern IntPtr WindowFromPoint(POINT point);
  [DllImport("user32.dll")] public static extern void mouse_event(uint flags, uint dx, uint dy, uint data, UIntPtr extraInfo);
}
'@
    $mubi=Wait-Until 'visible native Mubi window' {
      $h=[MovebitVisualProbe]::FindWindow('MoveBitMubi','Mubi')
      [uint32]$ownerPid=0
      if($h -ne [IntPtr]::Zero){[void][MovebitVisualProbe]::GetWindowThreadProcessId($h,[ref]$ownerPid)}
      if ($ownerPid -eq $process.Id -and [MovebitVisualProbe]::IsWindowVisible($h)) { return $h }
    }
    function Save-Desktop([string]$Name) {
      $bounds=[System.Windows.Forms.SystemInformation]::VirtualScreen
      $bitmap=[System.Drawing.Bitmap]::new($bounds.Width,$bounds.Height)
      $graphics=[System.Drawing.Graphics]::FromImage($bitmap)
      try {
        $graphics.CopyFromScreen($bounds.Location,[System.Drawing.Point]::Empty,$bounds.Size)
        $bitmap.Save((Join-Path $output $Name),[System.Drawing.Imaging.ImageFormat]::Png)
      } finally {$graphics.Dispose();$bitmap.Dispose()}
    }
    Save-Desktop 'companion-desktop.png'
    if ($InteractiveSmoke) {
      # The isolated seeded profile starts with an idle pet. Click its opaque
      # body through real desktop input, not by posting a synthetic WM message.
      # This checks the idle pat path, not reminder completion or drag.
      function Read-PetFrame {
        [uint32]$owner=0
        [void][MovebitVisualProbe]::GetWindowThreadProcessId($mubi,[ref]$owner)
        $rect=[MovebitVisualProbe+RECT]::new()
        if ($owner -ne $process.Id -or -not [MovebitVisualProbe]::IsWindowVisible($mubi) -or
            -not [MovebitVisualProbe]::GetWindowRect($mubi,[ref]$rect)) { throw 'Native pet window lost' }
        $rect
      }
      function Assert-PetOnScreen($Rect) {
        $work=[System.Windows.Forms.Screen]::FromHandle($mubi).WorkingArea
        if ($Rect.Left -lt $work.Left -or $Rect.Top -lt $work.Top -or
            $Rect.Right -gt $work.Right -or $Rect.Bottom -gt $work.Bottom) {
          throw "Pet frame outside monitor work area: $($Rect.Left),$($Rect.Top),$($Rect.Right),$($Rect.Bottom)"
        }
      }
      $before=Read-PetFrame
      Assert-PetOnScreen $before
      $width=$before.Right-$before.Left
      $height=$before.Bottom-$before.Top
      if ($width -le 0 -or $height -le 0) { throw 'Invalid idle pet frame' }
      $saved=[MovebitVisualProbe+POINT]::new()
      if (-not [MovebitVisualProbe]::GetCursorPos([ref]$saved)) { throw 'Cannot read desktop cursor' }
      $point=[MovebitVisualProbe+POINT]::new()
      $point.X=[int]($before.Left+$width/2)
      $point.Y=[int]($before.Top+$height*0.43)
      try {
        if (-not [MovebitVisualProbe]::SetCursorPos($point.X,$point.Y)) { throw 'Cannot position desktop cursor' }
        # Proximity polling makes opaque pet pixels hittable. Never click
        # another window if the desktop is locked, obscured or noninteractive.
        [void](Wait-Until 'pet owns cursor hit' {
          [MovebitVisualProbe]::WindowFromPoint($point) -eq $mubi
        } 5)
        if ([MovebitVisualProbe]::WindowFromPoint($point) -ne $mubi) { throw 'Pet no longer owns cursor hit' }
        [MovebitVisualProbe]::mouse_event(2,0,0,0,[UIntPtr]::Zero)
        try { Start-Sleep -Milliseconds 70 }
        finally { [MovebitVisualProbe]::mouse_event(4,0,0,0,[UIntPtr]::Zero) }
        # Idle reaction captions widen the layered surface. Observe the
        # actual resized native HWND, not a requested animation state.
        $reaction=Wait-Until 'pat reaction caption frame' {
          $r=Read-PetFrame
          if (($r.Right-$r.Left) -gt $width -and ($r.Bottom-$r.Top) -gt $height) { return $r }
        } 3
        Assert-PetOnScreen $reaction
        Save-Desktop 'companion-pat.png'
        $restored=Wait-Until 'idle frame restored after pat' {
          $r=Read-PetFrame
          if (($r.Right-$r.Left) -eq $width -and ($r.Bottom-$r.Top) -eq $height) { return $r }
        } 10
        Assert-PetOnScreen $restored
        Save-Desktop 'companion-pat-restored.png'
        [ordered]@{platform='windows';scenario='idle-pat';actions=@('launch:isolated-config','desktop:pet-click');assertions=@('native opaque hit target','reaction frame expanded within monitor work area','idle frame restored within monitor work area');before=$before;reaction=$reaction;restored=$restored} | ConvertTo-Json -Depth 4 | Set-Content -LiteralPath (Join-Path $output 'interactive-smoke.json') -Encoding utf8
      } finally { [void][MovebitVisualProbe]::SetCursorPos($saved.X,$saved.Y) }

      # Exercise Rivet's real tray WM_COMMAND dispatch (Exit=12 in TrayIcon.h),
      # followed by real WinUI automation. This is not a physical tray click.
      $hostHwnd=[IntPtr]$window.Current.NativeWindowHandle
      [uint32]$hostPid=0
      [void][MovebitVisualProbe]::GetWindowThreadProcessId($hostHwnd,[ref]$hostPid)
      if($hostPid -ne $process.Id){throw 'Quit smoke: wrong host HWND'}
      function Request-Quit {
        if(-not [MovebitVisualProbe]::PostMessage($hostHwnd,0x111,[UIntPtr]12,[IntPtr]::Zero)){throw 'Could not dispatch tray Exit command'}
        [void](Wait-Until 'WinUI quit warning' { Contains-Text $window 'You will no longer receive reminders after quitting.' } 20)
      }
      function Find-QuitButton([string]$Name) {
        $nameCondition=[System.Windows.Automation.PropertyCondition]::new([System.Windows.Automation.AutomationElement]::NameProperty,$Name)
        $buttonCondition=[System.Windows.Automation.PropertyCondition]::new([System.Windows.Automation.AutomationElement]::ControlTypeProperty,[System.Windows.Automation.ControlType]::Button)
        $both=[System.Windows.Automation.AndCondition]::new($nameCondition,$buttonCondition)
        $window.FindFirst([System.Windows.Automation.TreeScope]::Descendants,$both)
      }
      function Invoke-QuitButton([string]$Name) {
        $button=Wait-Until "WinUI dialog button $Name" { Find-QuitButton $Name } 10
        if($button.Current.IsOffscreen -or -not $button.Current.IsEnabled){throw "Dialog button $Name not actionable"}
        $pattern=$button.GetCurrentPattern([System.Windows.Automation.InvokePattern]::Pattern)
        ([System.Windows.Automation.InvokePattern]$pattern).Invoke()
      }
      Request-Quit
      Save-Desktop 'quit-confirmation-visible.png'
      Save-Snapshot $window (Join-Path $output 'quit-confirmation-accessibility.json')
      # A second request while the dialog is open must not stack a modal.
      if(-not [MovebitVisualProbe]::PostMessage($hostHwnd,0x111,[UIntPtr]12,[IntPtr]::Zero)){throw 'Could not dispatch repeated Exit'}
      Invoke-QuitButton 'Cancel'
      [void](Wait-Until 'visible dialog dismissed' { -not (Contains-Text $window 'You will no longer receive reminders after quitting.') } 10)
      $process.Refresh()
      if($process.HasExited -or -not [MovebitVisualProbe]::IsWindowVisible($hostHwnd)){throw 'Cancel changed visible host lifecycle'}
      # Set up the hidden host directly; the acceptance-mode WM_CLOSE hook
      # deliberately terminates, so it cannot stand in for normal HideToTray.
      [void][MovebitVisualProbe]::ShowWindowAsync($hostHwnd,0)
      [void](Wait-Until 'hidden host setup' { -not [MovebitVisualProbe]::IsWindowVisible($hostHwnd) } 10)
      Request-Quit
      Save-Desktop 'quit-confirmation-hidden-host.png'
      Invoke-QuitButton 'Cancel'
      [void](Wait-Until 'cancel restored hidden host' { -not [MovebitVisualProbe]::IsWindowVisible($hostHwnd) } 10)
      $process.Refresh()
      if($process.HasExited){throw 'Hidden host cancel terminated MoveBit'}
      Request-Quit
      Invoke-QuitButton 'Quit MoveBit'
      [void](Wait-Until 'confirmed quit exits process' {$process.Refresh();$process.HasExited} 30)
      if($process.ExitCode -ne 0){throw "Confirmed quit returned $($process.ExitCode)"}
      [ordered]@{platform='windows';scenario='quit-confirmation';actions=@('tray-command:exit','repeat:exit','uia:cancel','setup:hidden-host','tray-command:exit','uia:cancel','tray-command:exit','uia:quit');assertions=@('native warning and explicit buttons','cancel retains visible process','cancel restores hidden host','confirmed quit exits successfully')} | ConvertTo-Json -Depth 4 | Set-Content -LiteralPath (Join-Path $output 'quit-confirmation-smoke.json') -Encoding utf8
    }
  }
  if(-not $process.HasExited){$pattern=$window.GetCurrentPattern([System.Windows.Automation.WindowPattern]::Pattern);([System.Windows.Automation.WindowPattern]$pattern).Close();[void](Wait-Until 'process exit' {$process.Refresh();$process.HasExited} 30)}
} finally { $env:MOVEBIT_DATA_DIR=$oldData;$env:MOVEBIT_BOOTSTRAP_DIR=$oldBootstrap;$env:MOVEBIT_ACCEPTANCE=$oldAcceptance;$env:MOVEBIT_VISUAL_ACCEPTANCE=$oldVisual;if($process -and -not $process.HasExited){Stop-Process -Id $process.Id -Force -ErrorAction SilentlyContinue};if($process){$process.Dispose()} }
