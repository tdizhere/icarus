param(
    [string]$RepoRoot = ''
)

Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'

# Resolve repo root (defaults to script directory)
if ([string]::IsNullOrWhiteSpace($RepoRoot)) {
    if (-not [string]::IsNullOrWhiteSpace($PSScriptRoot)) {
        $RepoRoot = Split-Path -Parent $PSScriptRoot
    } else {
        $RepoRoot = (Get-Location).Path
    }
}
$RepoRoot = (Resolve-Path -LiteralPath $RepoRoot).Path
$RootPrefix = $RepoRoot.TrimEnd('\', '/') + '\'

$Failures = New-Object System.Collections.Generic.List[string]

function Add-Failure {
    param([string]$Message)
    $Failures.Add($Message)
}

function Get-RelPath {
    param([string]$FullPath)
    return $FullPath.Substring($RootPrefix.Length).Replace('\', '/')
}

function Strip-CCommentsAndStrings {
    param([string]$Text)
    $pattern = '(?s)/\*.*?\*/|//[^\r\n]*|"(?:\\.|[^"\\\r\n])*"|''(?:\\.|[^''\\\r\n])*'''
    $evaluator = [System.Text.RegularExpressions.MatchEvaluator]{
        param($m)
        return [regex]::Replace($m.Value, '[^\r\n]', ' ')
    }
    return [regex]::Replace($Text, $pattern, $evaluator)
}

function Invoke-NativeWithTimeout {
    param(
        [string]$FilePath,
        [string[]]$Arguments,
        [string]$WorkingDirectory,
        [int]$TimeoutMs = 30000
    )
    $psi = New-Object System.Diagnostics.ProcessStartInfo
    $psi.FileName = $FilePath
    $escapedArgs = foreach ($a in $Arguments) {
        if ($a -match '[\s"]') {
            '"' + ($a -replace '"', '\"') + '"'
        } else {
            $a
        }
    }
    $psi.Arguments = ($escapedArgs -join ' ')
    $psi.WorkingDirectory = $WorkingDirectory
    $psi.UseShellExecute = $false
    $psi.CreateNoWindow = $true
    $psi.RedirectStandardOutput = $true
    $psi.RedirectStandardError = $true

    $proc = New-Object System.Diagnostics.Process
    $proc.StartInfo = $psi
    [void]$proc.Start()
    $null = $proc.Handle

    $stdoutTask = $proc.StandardOutput.ReadToEndAsync()
    $stderrTask = $proc.StandardError.ReadToEndAsync()

    $exited = $proc.WaitForExit($TimeoutMs)
    if (-not $exited) {
        try { $proc.Kill() } catch { }
        return [pscustomobject]@{
            TimedOut = $true
            ExitCode = -1
            StdOut   = ''
            StdErr   = "Timed out after ${TimeoutMs}ms"
        }
    }
    $proc.WaitForExit()
    $stdoutText = $stdoutTask.GetAwaiter().GetResult()
    $stderrText = $stderrTask.GetAwaiter().GetResult()
    return [pscustomobject]@{
        TimedOut = $false
        ExitCode = [int]$proc.ExitCode
        StdOut   = $stdoutText
        StdErr   = $stderrText
    }
}

Write-Output '=== Icarus Budget & Rule Gate ==='
Write-Output ("Repo: {0}" -f $RepoRoot)

# Collect all non-.git files once
$AllFiles = New-Object System.Collections.Generic.List[object]
$RawFiles = Get-ChildItem -LiteralPath $RepoRoot -Recurse -File -Force -ErrorAction Stop
foreach ($f in $RawFiles) {
    $rel = Get-RelPath -FullPath $f.FullName
    if ($rel -imatch '^\.git(/|$)') { continue }
    $AllFiles.Add([pscustomobject]@{
        File = $f
        Rel  = $rel
        Ext  = $f.Extension.ToLowerInvariant()
        Name = $f.Name
    })
}

# ---------------------------------------------------------------------------
# Gate 1: Total repo disk (excl .git) <= 1 GB; logs <= 5 MB; memory/*.md <= 5 MB
# ---------------------------------------------------------------------------
$MaxDiskBytes = 1073741824L
$MaxSubBytes  = 5242880L
[int64]$TotalBytes = 0
[int64]$LogBytes   = 0
[int64]$MemBytes   = 0

foreach ($item in $AllFiles) {
    [int64]$len = $item.File.Length
    $TotalBytes += $len
    if ($item.Ext -eq '.log') { $LogBytes += $len }
    if ($item.Rel -imatch '^memory/[^/]+\.md$') { $MemBytes += $len }
}

$TotalKB = $TotalBytes / 1024.0
$TotalMB = $TotalBytes / 1048576.0
$LogKB   = $LogBytes / 1024.0
$MemKB   = $MemBytes / 1024.0
$g1Bad   = ($TotalBytes -gt $MaxDiskBytes) -or ($LogBytes -gt $MaxSubBytes) -or ($MemBytes -gt $MaxSubBytes)

if ($g1Bad) {
    $msg = ("Gate 1 (Disk <= 1 GB): {0} bytes ({1:F2} KB / {2:F4} MB) across {3} files | logs: {4:F2} KB (max 5120 KB) | memory: {5:F2} KB (max 5120 KB)" -f $TotalBytes, $TotalKB, $TotalMB, $AllFiles.Count, $LogKB, $MemKB)
    Write-Output ("[FAIL] {0}" -f $msg)
    Add-Failure $msg
} else {
    Write-Output ("[PASS] Gate 1 (Disk <= 1 GB): {0} bytes ({1:F2} KB / {2:F4} MB) across {3} files | logs: {4:F2} KB | memory: {5:F2} KB" -f $TotalBytes, $TotalKB, $TotalMB, $AllFiles.Count, $LogKB, $MemKB)
}

# ---------------------------------------------------------------------------
# Gate 2: AGENTS.md line count <= 30 lines
# ---------------------------------------------------------------------------
$AgentsPath = Join-Path $RepoRoot 'AGENTS.md'
if (-not (Test-Path -LiteralPath $AgentsPath -PathType Leaf)) {
    $msg = 'Gate 2 (AGENTS.md <= 30 lines): AGENTS.md missing'
    Write-Output ("[FAIL] {0}" -f $msg)
    Add-Failure $msg
} else {
    $AgentsLines = [System.IO.File]::ReadAllLines($AgentsPath).Length
    if ($AgentsLines -gt 30) {
        $msg = ("Gate 2 (AGENTS.md <= 30 lines): {0} lines (limit: 30)" -f $AgentsLines)
        Write-Output ("[FAIL] {0}" -f $msg)
        Add-Failure $msg
    } else {
        Write-Output ("[PASS] Gate 2 (AGENTS.md <= 30 lines): {0} lines" -f $AgentsLines)
    }
}

# ---------------------------------------------------------------------------
# Gate 3: Zero heap calls in C core files (*.c/*.h, excluding test_*.c)
# ---------------------------------------------------------------------------
$HeapRegex = '\b(?:malloc|calloc|realloc|free|strdup|wcsdup|_strdup|_wcsdup)\b'
$CoreCFiles = @($AllFiles | Where-Object {
    ($_.Ext -eq '.c' -or $_.Ext -eq '.h') -and ($_.Name -inotmatch '^test_.*\.c$')
})
$HeapHits = New-Object System.Collections.Generic.List[string]

foreach ($item in $CoreCFiles) {
    $raw = [System.IO.File]::ReadAllText($item.File.FullName)
    $stripped = Strip-CCommentsAndStrings -Text $raw
    $origLines = $raw -split "`r`n|`n|`r"
    $codeLines = $stripped -split "`r`n|`n|`r"
    for ($i = 0; $i -lt $codeLines.Length; $i++) {
        if ($codeLines[$i] -cmatch $HeapRegex) {
            $snippet = if ($i -lt $origLines.Length) { $origLines[$i].Trim() } else { $codeLines[$i].Trim() }
            $HeapHits.Add(("{0}:{1}: {2}" -f $item.Rel, ($i + 1), $snippet))
        }
    }
}

if ($HeapHits.Count -gt 0) {
    $msg = ("Gate 3 (Zero heap in C core): {0} violation(s) across {1} files" -f $HeapHits.Count, $CoreCFiles.Count)
    Write-Output ("[FAIL] {0}" -f $msg)
    foreach ($h in $HeapHits) { Write-Output ("       -> {0}" -f $h) }
    Add-Failure $msg
} else {
    Write-Output ("[PASS] Gate 3 (Zero heap in C core): 0 violations across {0} files" -f $CoreCFiles.Count)
}

# ---------------------------------------------------------------------------
# Gate 4: Zero DB references in *.c/*.h/*.rs and zero DB artifact files
# ---------------------------------------------------------------------------
$DbRefRegex  = '(?i)(sqlite|faiss|chromadb|lancedb|duckdb)'
$DbFileRegex = '(?i)\.(?:db|sqlite|sqlite3|duckdb|faiss)$'
$CodeFiles = @($AllFiles | Where-Object { $_.Ext -eq '.c' -or $_.Ext -eq '.h' -or $_.Ext -eq '.rs' })
$DbHits = New-Object System.Collections.Generic.List[string]

foreach ($item in $AllFiles) {
    if ($item.Name -match $DbFileRegex) {
        $DbHits.Add(("{0}: forbidden database file" -f $item.Rel))
    }
}
foreach ($item in $CodeFiles) {
    $lines = [System.IO.File]::ReadAllLines($item.File.FullName)
    for ($i = 0; $i -lt $lines.Length; $i++) {
        if ($lines[$i] -match $DbRefRegex) {
            $DbHits.Add(("{0}:{1}: {2}" -f $item.Rel, ($i + 1), $lines[$i].Trim()))
        }
    }
}

if ($DbHits.Count -gt 0) {
    $msg = ("Gate 4 (Zero DB refs/files): {0} violation(s) across {1} code files" -f $DbHits.Count, $CodeFiles.Count)
    Write-Output ("[FAIL] {0}" -f $msg)
    foreach ($h in $DbHits) { Write-Output ("       -> {0}" -f $h) }
    Add-Failure $msg
} else {
    Write-Output ("[PASS] Gate 4 (Zero DB refs/files): 0 violations across {0} code files" -f $CodeFiles.Count)
}

# ---------------------------------------------------------------------------
# Gate 5: Zero paid-tool deps & zero stray .md sprawl
# Allowlist: AGENTS.md, SPEC.md, TICKETS.md, memory/*.md
# ---------------------------------------------------------------------------
$MdAllowRegex      = '(?i)^(?:README\.md|AGENTS\.md|SPEC\.md|TICKETS\.md|memory/[^/]+\.md)$'
$ManifestNameRegex = '(?i)^(?:Cargo\.toml|package\.json|package-lock\.json|requirements.*\.txt|pyproject\.toml|Pipfile|go\.mod)$'
$CodeDepExts       = @('.c', '.h', '.rs', '.py', '.js', '.ts', '.ps1', '.sh')
$PaidManifestRegex = '(?i)(?:^|[\s"''/@\[,:=-])(?:openai|anthropic|elevenlabs|deepgram|pinecone|cohere|replicate|azure-ai-openai|azure_openai|langchain-openai|langchain-anthropic)(?:$|[\s"''\]\[,:;=<>~^/])'
$PaidImportRegex   = '(?i)^\s*(?:#include|import|from|use|require\s*\(|extern\s+crate)\b.*(?:openai|anthropic|elevenlabs|deepgram|pinecone|cohere|replicate)'
$PaidModelRegex    = '(?i)\b(?:gpt-4[o0-9a-z.-]*|gpt-5[0-9a-z.-]*|o1-(?:preview|mini|pro)|o3-mini|claude-(?:3|4|sonnet|opus|haiku)[0-9a-z.-]*|gemini-(?:pro|ultra)|eleven_multilingual|whisper-1)\b'

$MdFiles = @($AllFiles | Where-Object { $_.Ext -eq '.md' })
$G5Hits  = New-Object System.Collections.Generic.List[string]
$DepCheckedCount = 0

foreach ($item in $MdFiles) {
    if ($item.Rel -notmatch $MdAllowRegex) {
        $G5Hits.Add(("{0}: stray markdown file outside allowlist" -f $item.Rel))
    }
}

foreach ($item in $AllFiles) {
    if ($item.Rel -ieq 'ci/check_budget.ps1') { continue }
    $isManifest = ($item.Name -match $ManifestNameRegex)
    $isBuild    = ($item.Name -ieq 'Makefile') -or ($item.Name -ieq 'CMakeLists.txt')
    $isCodeDep  = ($CodeDepExts -contains $item.Ext) -or $isBuild

    if (-not ($isManifest -or $isCodeDep)) { continue }
    $DepCheckedCount++
    $lines = [System.IO.File]::ReadAllLines($item.File.FullName)
    for ($i = 0; $i -lt $lines.Length; $i++) {
        $line = $lines[$i]
        $matched = $false
        if ($isManifest -and ($line -match $PaidManifestRegex)) { $matched = $true }
        if ((-not $matched) -and $isCodeDep -and ($line -match $PaidImportRegex)) { $matched = $true }
        if ((-not $matched) -and ($line -match $PaidModelRegex)) { $matched = $true }
        if ($matched) {
            $G5Hits.Add(("{0}:{1}: paid-tool ref: {2}" -f $item.Rel, ($i + 1), $line.Trim()))
        }
    }
}

if ($G5Hits.Count -gt 0) {
    $msg = ("Gate 5 (Zero paid deps & .md allowlist): {0} violation(s) ({1} .md, {2} manifests/code)" -f $G5Hits.Count, $MdFiles.Count, $DepCheckedCount)
    Write-Output ("[FAIL] {0}" -f $msg)
    foreach ($h in $G5Hits) { Write-Output ("       -> {0}" -f $h) }
    Add-Failure $msg
} else {
    Write-Output ("[PASS] Gate 5 (Zero paid deps & .md allowlist): 0 violations ({0} .md checked, {1} manifests/code checked)" -f $MdFiles.Count, $DepCheckedCount)
}

# ---------------------------------------------------------------------------
# Gate 6: Compile and run native suites and the unified self-test
# ---------------------------------------------------------------------------
$GccPath = 'C:\msys64\ucrt64\bin\gcc.exe'
if (-not (Test-Path -LiteralPath $GccPath -PathType Leaf)) {
    $gccCmd = Get-Command gcc -ErrorAction SilentlyContinue
    if ($gccCmd) {
        $GccPath = $gccCmd.Source
    } else {
        $GccPath = ''
    }
}

if ([string]::IsNullOrWhiteSpace($GccPath)) {
    $msg = 'Gate 6 (Compile & test): MSYS2 gcc not found'
    Write-Output ("[FAIL] {0}" -f $msg)
    Add-Failure $msg
} else {
    $GccDir = Split-Path -Path $GccPath -Parent
    $PrevPath = $env:PATH
    if ($PrevPath -notlike "*$GccDir*") {
        $env:PATH = "$GccDir;$PrevPath"
    }
    try {
        $HasSafetyCore = Test-Path -LiteralPath (Join-Path $RepoRoot 'kernel\safety_gate.c') -PathType Leaf
        $TestSuites = New-Object System.Collections.Generic.List[object]

        # Domain-driven suites
        $TestSuites.Add([pscustomobject]@{
            Name     = 'safety_gate'
            ModuleC  = 'kernel\safety_gate.c'
            TestC    = 'tests\safety\test_safety.c'
            ExeName  = 'tests\safety\test_safety.exe'
            Libs     = @('-lpsapi', '-lshell32')
            Required = $true
        })
        $TestSuites.Add([pscustomobject]@{
            Name     = 'launcher'
            ModuleC  = 'kernel\launcher.c'
            TestC    = 'tests\launcher\test_launcher.c'
            ExeName  = 'tests\launcher\test_launcher.exe'
            Libs     = @('-lpsapi', '-lshell32')
            Required = $false
        })
        $TestSuites.Add([pscustomobject]@{
            Name = 'risk_policy'; ModuleC = 'kernel\risk_policy.c'
            TestC = 'tests\safety\test_risk_policy.c'; ExeName = 'tests\safety\test_risk_policy.exe'
            Libs = @('-lpsapi', '-lshell32'); Required = $true
        })
        $TestSuites.Add([pscustomobject]@{
            Name = 'local_launch'; ModuleC = 'app\local_launch.c'
            TestC = 'tests\app\test_local_launch.c'; ExeName = 'tests\app\test_local_launch.exe'
            Libs = @('-lpsapi', '-lshell32', '-lole32', '-loleaut32', '-luuid'); Required = $true
        })
        $TestSuites.Add([pscustomobject]@{
            Name     = 'perception'
            ModuleC  = 'perception\perception.c'
            TestC    = 'tests\perception\test_perception.c'
            ExeName  = 'tests\perception\test_perception.exe'
            Libs     = @('-lgdi32', '-lpsapi', '-lshell32')
            Required = $false
        })
        $TestSuites.Add([pscustomobject]@{
            Name     = 'hooks_audio'
            ModuleC  = 'hooks_audio\hooks_audio.c'
            TestC    = 'tests\hooks_audio\test_hooks_audio.c'
            ExeName  = 'tests\hooks_audio\test_hooks_audio.exe'
            Libs     = @('-lwinmm', '-luser32', '-lpsapi', '-lshell32', '-lole32', '-luuid')
            Required = $false
        })
        $TestSuites.Add([pscustomobject]@{
            Name     = 'allowlist'
            ModuleC  = 'kernel\allowlist.c'
            TestC    = 'tests\allowlist\test_allowlist.c'
            ExeName  = 'tests\allowlist\test_allowlist.exe'
            Libs     = @('-lpsapi', '-lshell32')
            Required = $false
        })
        $TestSuites.Add([pscustomobject]@{
            Name     = 'hud'
            ModuleC  = 'hud\hud.c'
            TestC    = 'tests\hud\test_hud.c'
            ExeName  = 'tests\hud\test_hud.exe'
            Libs     = @('-lgdi32', '-luser32', '-lpsapi', '-lshell32')
            Required = $false
        })
        $TestSuites.Add([pscustomobject]@{
            Name     = 'actuator'
            ModuleC  = 'actuator\actuator.c'
            TestC    = 'tests\actuator\test_actuator.c'
            ExeName  = 'tests\actuator\test_actuator.exe'
            Libs     = @('-luser32', '-lpsapi', '-lshell32')
            Required = $false
        })
        $TestSuites.Add([pscustomobject]@{
            Name = 'memory'; ModuleC = 'memory\memory.c'
            TestC = 'tests\memory\test_memory.c'; ExeName = 'tests\memory\test_memory.exe'
            Libs = @('-lpsapi', '-lshell32'); Required = $true
        })
        $TestSuites.Add([pscustomobject]@{
            Name = 'brain'; ModuleC = 'brain\brain.c'
            TestC = 'tests\brain\test_brain.c'; ExeName = 'tests\brain\test_brain.exe'
            Libs = @('-lpsapi', '-lshell32'); Required = $true
        })
        $TestSuites.Add([pscustomobject]@{
            Name = 'world'; ModuleC = 'brain\world.c'
            TestC = 'tests\brain\test_world.c'; ExeName = 'tests\brain\test_world.exe'
            Libs = @('-lpsapi', '-lshell32'); Required = $true
        })
        $TestSuites.Add([pscustomobject]@{
            Name = 'demo'; ModuleC = 'demo\demo.c'
            TestC = 'tests\demo\test_demo.c'; ExeName = 'tests\demo\test_demo.exe'
            Libs = @('-luser32', '-lpsapi', '-lshell32'); Required = $true
        })
        $TestSuites.Add([pscustomobject]@{
            Name = 'png'; ModuleC = 'perception\png.c'
            TestC = 'tests\perception\test_png.c'; ExeName = 'tests\perception\test_png.exe'
            Libs = @('-lwindowscodecs', '-lole32', '-luuid', '-lpsapi', '-lshell32'); Required = $true
        })
        $TestSuites.Add([pscustomobject]@{
            Name = 'vision'; ModuleC = 'net\vision.c'
            TestC = 'tests\net\test_vision.c'; ExeName = 'tests\net\test_vision.exe'
            Libs = @('-lwinhttp', '-lpsapi', '-lshell32'); Required = $true
        })
        $TestSuites.Add([pscustomobject]@{
            Name = 'quota'; ModuleC = 'net\quota.c'
            TestC = 'tests\net\test_quota.c'; ExeName = 'tests\net\test_quota.exe'
            Libs = @('-lpsapi', '-lshell32'); Required = $true
        })

        foreach ($suite in $TestSuites) {
            $modPath  = Join-Path $RepoRoot $suite.ModuleC
            $testPath = Join-Path $RepoRoot $suite.TestC
            $exePath  = Join-Path $RepoRoot $suite.ExeName

            if (-not (Test-Path -LiteralPath $testPath -PathType Leaf)) {
                $msg = ("Gate 6 [{0}]: missing {1}" -f $suite.Name, $suite.TestC)
                Write-Output ("[FAIL] {0}" -f $msg)
                Add-Failure $msg
                continue
            }
            if (-not (Test-Path -LiteralPath $modPath -PathType Leaf)) {
                $msg = ("Gate 6 [{0}]: missing paired module {1}" -f $suite.Name, $suite.ModuleC)
                Write-Output ("[FAIL] {0}" -f $msg)
                Add-Failure $msg
                continue
            }

            $sources = New-Object System.Collections.Generic.List[string]
            $sources.Add($suite.ModuleC)
            if ($HasSafetyCore -and ($suite.Name -ine 'safety_gate')) {
                $sources.Add('kernel\safety_gate.c')
            }
            if ($suite.Name -ieq 'actuator' -or $suite.Name -ieq 'local_launch') {
                $sources.Add('kernel\launcher.c')
            }
            if ($suite.Name -ieq 'local_launch') { $sources.Add('app\ui_control.c') }
            if ($suite.Name -ieq 'demo') {
                $sources.Add('actuator\actuator.c')
                $sources.Add('kernel\launcher.c')
            }
            $sources.Add($suite.TestC)

            $gccArgs = New-Object System.Collections.Generic.List[string]
            $gccArgs.AddRange([string[]]@('-Wall', '-Wextra', '-Werror', '-std=c11', '-O2', '-s', '-Ikernel', '-Iperception', '-Ihooks_audio', '-Ihud', '-Iactuator', '-Imemory', '-Ibrain', '-Idemo', '-Inet', '-Iapp'))
            $gccArgs.AddRange($sources)
            $gccArgs.Add('-o')
            $gccArgs.Add($suite.ExeName)
            $gccArgs.AddRange([string[]]$suite.Libs)

            $compileRes = Invoke-NativeWithTimeout -FilePath $GccPath -Arguments $gccArgs.ToArray() -WorkingDirectory $RepoRoot -TimeoutMs 60000
            if ($compileRes.TimedOut -or $compileRes.ExitCode -ne 0) {
                $msg = ("Gate 6 [{0}]: compile failed (exit={1})" -f $suite.Name, $compileRes.ExitCode)
                Write-Output ("[FAIL] {0}" -f $msg)
                if (-not [string]::IsNullOrWhiteSpace($compileRes.StdErr)) {
                    Write-Output ("       {0}" -f ($compileRes.StdErr.Trim() -replace "`r?`n", "`n       "))
                }
                Add-Failure $msg
                continue
            }

            $runRes = Invoke-NativeWithTimeout -FilePath $exePath -Arguments @() -WorkingDirectory $RepoRoot -TimeoutMs 30000
            $outText = if ($null -ne $runRes.StdOut) { $runRes.StdOut } else { '' }
            $passCount = [regex]::Matches($outText, '(?m)^\s*\[PASS\]').Count
            $failCount = [regex]::Matches($outText, '(?m)^\s*\[FAIL\]').Count
            $exeBytes  = (Get-Item -LiteralPath $exePath).Length
            $exeKB     = $exeBytes / 1024.0

            if ($runRes.TimedOut -or $runRes.ExitCode -ne 0 -or $failCount -gt 0 -or $passCount -le 0) {
                $msg = ("Gate 6 [{0}]: compile=0, run={1}, PASS={2}, FAIL={3}, exe={4} B ({5:F2} KB)" -f $suite.Name, $runRes.ExitCode, $passCount, $failCount, $exeBytes, $exeKB)
                Write-Output ("[FAIL] {0}" -f $msg)
                if ($runRes.TimedOut) { Write-Output '       -> test binary timed out' }
                $failLines = [regex]::Matches($outText, '(?m)^\s*\[FAIL\][^\r\n]*')
                foreach ($fl in $failLines) { Write-Output ("       -> {0}" -f $fl.Value.Trim()) }
                if (-not [string]::IsNullOrWhiteSpace($runRes.StdErr)) {
                    Write-Output ("       stderr: {0}" -f $runRes.StdErr.Trim())
                }
                Add-Failure $msg
            } else {
                Write-Output ("[PASS] Gate 6 [{0}]: compile=0, run=0, PASS={1}, FAIL={2}, exe={3} B ({4:F2} KB)" -f $suite.Name, $passCount, $failCount, $exeBytes, $exeKB)
                $noteLines = [regex]::Matches($outText, '(?m)^\s*NOTE:[^\r\n]*(?:RAM|bytes|MB|KB|job|Job)[^\r\n]*')
                foreach ($nl in $noteLines) {
                    Write-Output ("       {0}" -f $nl.Value.Trim())
                }
            }
        }

        # Build the application from source on every run. Headless CI exercises
        # the tile pipeline with synthetic pixels and reports the capture skip.
        $abiCheck = Invoke-NativeWithTimeout -FilePath $GccPath -Arguments @('-Wall', '-Wextra', '-Werror', '-std=c11', '-Inet', '-fsyntax-only', 'tests\net\test_net_abi.c') -WorkingDirectory $RepoRoot -TimeoutMs 30000
        if ($abiCheck.TimedOut -or $abiCheck.ExitCode -ne 0) {
            Write-Output ("[FAIL] C ABI layout compilation: {0}" -f $abiCheck.StdErr)
            Add-Failure 'C ABI layout compilation failed'
        } else {
            Write-Output '[PASS] C ABI layout compilation (Rust link not tested)'
        }
        # The voice fixture requires an interactive desktop, so CI builds it only.
        $voiceFixtureArgs = @('-Wall', '-Wextra', '-Werror', '-std=c11', '-O2', '-s',
            '-Ikernel', '-Iperception', '-Ihooks_audio', '-Ihud', '-Iactuator', '-Ibrain', '-Inet', '-Iapp',
            'tests\app\test_voice_session.c', 'app\voice.c', 'app\session.c',
            'app\local_launch.c', 'app\ui_control.c', 'kernel\risk_policy.c',
            'kernel\safety_gate.c', 'kernel\launcher.c', 'perception\perception.c',
            'hooks_audio\hooks_audio.c', 'hud\hud.c', 'actuator\actuator.c', 'net\credential.c',
            '-o', 'tests\app\test_voice_session.exe', '-lgdi32', '-luser32', '-lwinmm',
            '-lpsapi', '-lshell32', '-lole32', '-loleaut32', '-luuid', '-ladvapi32')
        $voiceFixture = Invoke-NativeWithTimeout -FilePath $GccPath -Arguments $voiceFixtureArgs -WorkingDirectory $RepoRoot -TimeoutMs 60000
        if ($voiceFixture.TimedOut -or $voiceFixture.ExitCode -ne 0) {
            Write-Output ("[FAIL] Interactive voice fixture build: {0}" -f $voiceFixture.StdErr)
            Add-Failure 'Interactive voice fixture build failed'
        } else {
            Write-Output '[PASS] Interactive voice fixture build (desktop execution skipped)'
        }
        $appExe = Join-Path $RepoRoot 'icarus.exe'
        $appArgs = @('-Wall', '-Wextra', '-Werror', '-std=c11', '-O2', '-s',
            '-Ikernel', '-Iperception', '-Ihooks_audio', '-Ihud', '-Iactuator', '-Imemory', '-Ibrain', '-Inet',
            'app\main.c', 'app\panel.c', 'kernel\safety_gate.c', 'kernel\launcher.c',
            'app\local_launch.c', 'app\ui_control.c', 'kernel\risk_policy.c',
            'kernel\allowlist.c', 'perception\perception.c',
            'hooks_audio\hooks_audio.c', 'hud\hud.c', 'actuator\actuator.c',
            'memory\memory.c', 'brain\brain.c', 'app\session.c', 'app\session_backend.c',
            'perception\png.c', 'net\vision.c', 'net\quota.c', 'net\credential.c', 'app\voice.c',
            '-o', 'icarus.exe', '-lgdi32', '-luser32', '-lwinmm', '-lpsapi', '-lshell32', '-lole32', '-loleaut32', '-luuid', '-lwinhttp', '-lwindowscodecs', '-ladvapi32')
        $appBuild = Invoke-NativeWithTimeout -FilePath $GccPath -Arguments $appArgs -WorkingDirectory $RepoRoot -TimeoutMs 60000
        if ($appBuild.TimedOut -or $appBuild.ExitCode -ne 0) {
            Write-Output ("[FAIL] Gate 7 application build: {0}" -f $appBuild.StdErr)
            Add-Failure 'Application build failed'
        } else {
            $appTest = Invoke-NativeWithTimeout -FilePath $appExe -Arguments @('--self-test-headless') -WorkingDirectory $RepoRoot -TimeoutMs 30000
            if ($appTest.TimedOut -or $appTest.ExitCode -ne 0 -or $appTest.StdOut -notmatch 'SELF-TEST SUMMARY: \d+/\d+ stages passed \(PASS\)') {
                Write-Output ("[FAIL] Gate 7 application self-test: {0} {1}" -f $appTest.StdOut, $appTest.StdErr)
                Add-Failure 'Application self-test failed'
            } else {
                Write-Output ("[PASS] Gate 7 application: {0}" -f (($appTest.StdOut -split "`n" | Where-Object { $_ -match 'SELF-TEST SUMMARY:' }) -join ' '))
            }
        }
    } finally {
        $env:PATH = $PrevPath
    }
}

if ($Failures.Count -gt 0) {
    Write-Output ("=== GATE RESULT: FAIL ({0} failure(s)) ===" -f $Failures.Count)
    exit 1
}

Write-Output '=== GATE RESULT: PASS (0 failures) ==='
exit 0
