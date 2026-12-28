param(
    [Parameter(Mandatory = $true)][string]$BinDir
)

$ErrorActionPreference = 'Stop'

function Assert-True([bool]$Condition, [string]$What, [string]$Detail = '') {
    if ($Condition) {
        Write-Host "  PASS  $What"
    } else {
        Write-Host "  FAIL  $What"
        if ($Detail) { Write-Host "        $Detail" }
        throw "Test failed: $What"
    }
}

function Invoke-Engine([int]$TargetPid, [string]$ScriptFile, [int]$TimeoutSeconds = 25) {
    $text = & $script:RunExe --pid $TargetPid --file $ScriptFile --timeout $TimeoutSeconds 2>&1 | Out-String
    return @{ Code = $LASTEXITCODE; Text = ($text.Trim() -replace "`r`n", "`n") }
}

function Invoke-EngineScript([int]$TargetPid, [string]$Source, [int]$TimeoutSeconds = 25) {
    $text = & $script:RunExe --pid $TargetPid --script $Source --timeout $TimeoutSeconds 2>&1 | Out-String
    return @{ Code = $LASTEXITCODE; Text = ($text.Trim() -replace "`r`n", "`n") }
}

function New-ScriptFile([string]$Name, [string]$Source) {
    $path = Join-Path $script:TempDir $Name
    [IO.File]::WriteAllText($path, $Source, [Text.UTF8Encoding]::new($false))
    return $path
}

$script:TempDir = Join-Path $env:TEMP ("vx_exec_test_" + [Guid]::NewGuid().ToString('N'))
New-Item -ItemType Directory -Path $script:TempDir | Out-Null

$script:TargetExe = Join-Path $BinDir 'VxTestTarget.exe'
$script:InjectorExe = Join-Path $BinDir 'VxInjector.exe'
$script:RunExe = Join-Path $BinDir 'VxRun.exe'
$script:Dll = Join-Path $BinDir 'VxDll.dll'

foreach ($p in @($script:TargetExe, $script:InjectorExe, $script:RunExe, $script:Dll)) {
    if (-not (Test-Path $p)) { throw "Missing build output: $p" }
}

$target = $null
try {
    Write-Host "test: manual map into signature-mitigated target"
    $target = Start-Process -FilePath $script:TargetExe -ArgumentList '120' -PassThru -WindowStyle Hidden
    Start-Sleep -Milliseconds 700
    Assert-True (-not $target.HasExited) "VxTestTarget is running (PID $($target.Id))"

    $injectText = & $script:InjectorExe --pid $target.Id --dll $script:Dll --wait 2 2>&1 | Out-String
    $injectCode = $LASTEXITCODE
    $injectText = $injectText.Trim() -replace "`r`n", "`n"
    Write-Host $injectText
    Assert-True ($injectCode -eq 0) "VxInjector manual-mapped VxDll.dll" $injectText
    Assert-True ($injectText -match 'INJECT_OK') "DLL worker sent a heartbeat" $injectText

    Write-Host "test: basic executor output through the DLL worker"
    $basic = @'
print("hello")
warn("careful", 42)
local name, ver = identifyexecutor()
print("id", name, ver)
getgenv().shared_x = 5
print("shared", getgenv().shared_x)
local fn, err = loadstring("return 40 + 2")
print("load", type(fn), fn and fn(), err)
print("typeof", typeof(fn), type(game), typeof(Instance), typeof(Instance.new))
'@
    $basicFile = New-ScriptFile 'basic.luau' $basic
    $r = Invoke-Engine $target.Id $basicFile
    Write-Host $r.Text
    Assert-True ($r.Code -eq 0) "basic script returns OK" $r.Text
    Assert-True ($r.Text -match '(?m)^hello$') "print reaches the console" $r.Text
    Assert-True ($r.Text -match '(?m)^\[WARN\] careful 42$') "warn reaches the console" $r.Text
    Assert-True ($r.Text -match '(?m)^id Vortex 0\.12\.0$') "identifyexecutor returns Vortex and version" $r.Text
    Assert-True ($r.Text -match '(?m)^shared 5$') "getgenv table is writable" $r.Text
    Assert-True ($r.Text -match '(?m)^load function 42 nil$') "loadstring compiles and returns a function" $r.Text
    Assert-True ($r.Text -match '(?m)^typeof function table function table$') "game and Instance exist" $r.Text

    $persist = Invoke-EngineScript $target.Id 'print("again", getgenv().shared_x)'
    Assert-True ($persist.Code -eq 0 -and $persist.Text -match '(?m)^again 5$') "getgenv persists across runs" $persist.Text

    Write-Host "test: game services and Instance.new through the DLL worker"
    $gameScript = @'
local Players = game:GetService("Players")
print("service", Players.Name, Players.ClassName, Players == game:GetService("Players"))
local players = Players:GetPlayers()
print("players", #players, players[1] and players[1].Name, Players.LocalPlayer and Players.LocalPlayer.Name)
print("local", Players.LocalPlayer and Players.LocalPlayer.UserId)
local ws = game.Workspace
local part = Instance.new("Part")
part.Name = "VxPart"
part.Parent = ws
print("part", part.Name, part.ClassName, part.Parent.Name, part:IsA("BasePart"), part:IsA("Instance"))
print("find", ws:FindFirstChild("VxPart") == part, game:FindFirstChild("VxPart", true) == part)
print("full", part:GetFullName())
local folder = Instance.new("Folder", ws)
local child = Instance.new("Part")
child.Name = "Child"
child.Parent = folder
local copy = folder:Clone()
print("tree", #ws:GetChildren(), #ws:GetDescendants(), copy:GetChildren()[1].Name, copy:GetChildren()[1] ~= child)
child.Parent = nil
part:Destroy()
print("detach", #folder:GetChildren(), ws:FindFirstChild("VxPart") == nil)
print("tostring", tostring(part), tostring(Players))
'@
    $gameFile = New-ScriptFile 'game.luau' $gameScript
    $g = Invoke-Engine $target.Id $gameFile
    Write-Host $g.Text
    Assert-True ($g.Code -eq 0) "game script returns OK" $g.Text
    Assert-True ($g.Text -match '(?m)^service Players Players true$') "game:GetService('Players') returns the cached service" $g.Text
    Assert-True ($g.Text -match '(?m)^players 1 LocalPlayer LocalPlayer$') "Players:GetPlayers and LocalPlayer work" $g.Text
    Assert-True ($g.Text -match '(?m)^local 1$') "mock player has a UserId" $g.Text
    Assert-True ($g.Text -match '(?m)^part VxPart Part Workspace true true$') "Instance.new creates a Part in Workspace" $g.Text
    Assert-True ($g.Text -match '(?m)^find true true$') "FindFirstChild finds the new part" $g.Text
    Assert-True ($g.Text -match '(?m)^full Workspace\.VxPart$') "GetFullName is correct" $g.Text
    Assert-True ($g.Text -match '(?m)^tree 2 3 Child true$') "children, descendants and Clone work" $g.Text
    Assert-True ($g.Text -match '(?m)^detach 0 true$') "Parent=nil and Destroy detach" $g.Text
    Assert-True ($g.Text -match '(?m)^tostring VxPart Players$') "tostring returns the instance name" $g.Text

    Write-Host "test: runtime and syntax errors do not kill Vortex or the worker"
    $err = Invoke-EngineScript $target.Id 'print("before"); error("boom"); print("after")'
    Write-Host $err.Text
    Assert-True ($err.Code -eq 2) "error() returns the ERROR status" $err.Text
    Assert-True ($err.Text -match '(?m)^before$') "print before the error is kept" $err.Text
    Assert-True ($err.Text -match 'boom' -and $err.Text -match '\[error\]') "error text is reported" $err.Text
    Assert-True ($err.Text -notmatch '(?m)^after$') "code after the error does not run" $err.Text
    Assert-True (-not $target.HasExited) "target process is still alive after a Luau error"

    $syntax = Invoke-EngineScript $target.Id 'this is not luau !!!'
    Assert-True ($syntax.Code -eq 2 -and $syntax.Text -match '\[error\]') "syntax error returns ERROR with text" $syntax.Text

    $badload = Invoke-EngineScript $target.Id 'local f, e = loadstring("return )"); print("badload", f, type(e))'
    Assert-True ($badload.Code -eq 0 -and $badload.Text -match '(?m)^badload nil string$') "bad loadstring is caught inside the script" $badload.Text

    $nonstring = Invoke-EngineScript $target.Id 'error({})'
    Assert-True ($nonstring.Code -eq 2 -and $nonstring.Text -match '\[error\]') "non-string error objects are handled" $nonstring.Text

    $after = Invoke-EngineScript $target.Id 'print("alive")'
    Assert-True ($after.Code -eq 0 -and $after.Text -match '(?m)^alive$') "worker runs normally after errors" $after.Text
    Assert-True (-not $target.HasExited) "target process is still alive after several errors"

    Write-Host "test: repeated runs keep working"
    $loopOk = $true
    for ($i = 0; $i -lt 16; $i++) {
        if ($i % 2 -eq 0) {
            $rr = Invoke-EngineScript $target.Id "print('run $i')"
            if ($rr.Code -ne 0 -or $rr.Text -notmatch "run $i") { $loopOk = $false; Write-Host "        bad run $i : $($rr.Code) $($rr.Text)" }
        } else {
            $rr = Invoke-EngineScript $target.Id "error('expected $i')"
            if ($rr.Code -ne 2 -or $rr.Text -notmatch "expected $i") { $loopOk = $false; Write-Host "        bad run $i : $($rr.Code) $($rr.Text)" }
        }
    }
    Assert-True $loopOk "16 alternating good and bad runs all pass"
    $final = Invoke-EngineScript $target.Id 'print("final", getgenv().shared_x)'
    Assert-True ($final.Code -eq 0 -and $final.Text -match '(?m)^final 5$') "worker is stable after 16 runs" $final.Text

    Write-Host "test: runaway loop is interrupted and worker recovers"
    $timeout = Invoke-EngineScript $target.Id 'while true do end' 20
    Write-Host $timeout.Text
    Assert-True ($timeout.Code -eq 2) "infinite loop ends with ERROR" $timeout.Text
    Assert-True ($timeout.Text -match 'timed out') "timeout message is reported" $timeout.Text
    $recover = Invoke-EngineScript $target.Id 'print("recovered")'
    Assert-True ($recover.Code -eq 0 -and $recover.Text -match '(?m)^recovered$') "worker recovers after a timeout" $recover.Text
    Assert-True (-not $target.HasExited) "target process is still alive after a timeout"

    Write-Host "test: second injection is safe"
    $again = & $script:InjectorExe --pid $target.Id --dll $script:Dll 2>&1 | Out-String
    Assert-True ($LASTEXITCODE -eq 0 -and $again -match 'ALREADY_ATTACHED') "double Attach does not map a second worker" $again
    $after2 = Invoke-EngineScript $target.Id 'print("after second attach")'
    Assert-True ($after2.Code -eq 0 -and $after2.Text -match 'after second attach') "worker still works after a second attach" $after2.Text

    $statusPath = Join-Path $env:TEMP ("vortex_exec\" + $target.Id + "\status.txt")
    Assert-True (Test-Path $statusPath) "status.txt exists for the target PID"
    Write-Host (Get-Content $statusPath -Raw)
} finally {
    if ($target -and -not $target.HasExited) {
        Stop-Process -Id $target.Id -Force -ErrorAction SilentlyContinue
        try { $target.WaitForExit(3000) | Out-Null } catch {}
    }
    Remove-Item -Recurse -Force $script:TempDir -ErrorAction SilentlyContinue
    $ipcDir = Join-Path $env:TEMP ("vortex_exec\" + $(if ($target) { $target.Id } else { '0' }))
    if ($target) { Remove-Item -Recurse -Force $ipcDir -ErrorAction SilentlyContinue }
}

Write-Host "ALL WINDOWS IPC TESTS PASSED"
