# PowerShell 5.1+, no install. Use separate, process-specific pipes and a fresh profile.
$ErrorActionPreference = 'Stop'
$utf = [Text.UTF8Encoding]::new($false)
$sha = [Security.Cryptography.SHA256]::Create()
$workers = @{}
$children = @{}
$rows = [Collections.Generic.List[object]]::new()
$summary = [Collections.Generic.List[string]]::new()
$gen = 0
function Digest([string]$text) {
    [BitConverter]::ToString($sha.ComputeHash($utf.GetBytes($text))).Replace('-','')
}
function Query-Worker($version, $kind, $text, $draft, $margin, $jobs, $scoreBudget = 1500) {
    $proc = $workers[$version]
    if ($proc.HasExited) { throw "Worker $version exited" }
    $pipe = [IO.Pipes.NamedPipeClientStream]::new('.', "mozlumi_bench${version}_$($proc.Id)", 'InOut')
    $script:gen++
    $budget = if ($jobs) { $scoreBudget } else { 2000 }
    $data = $utf.GetBytes($text)
    $extra = $utf.GetBytes([string]$draft)
    $timer = [Diagnostics.Stopwatch]::StartNew()
    $status = 1
    $value = ''
    $debug = ''
    $workerMs = -1
    try {
        $pipe.Connect(2500)
        $writer = [IO.BinaryWriter]::new($pipe)
        $reader = [IO.BinaryReader]::new($pipe)
        $writer.Write([uint32]0x315A4E5A)
        $writer.Write([uint16]1)
        $writer.Write([uint16]$kind)
        $writer.Write([uint32]$gen)
        $writer.Write([uint32]$budget)
        $writer.Write([uint32]256)
        $writer.Write([uint32]$data.Length)
        if ($kind -eq 3) { $writer.Write([uint32]$extra.Length) }
        if ($kind -eq 4) { $writer.Write([uint32]$margin) }
        $writer.Write($data)
        if ($kind -eq 3) { $writer.Write($extra) }
        $writer.Flush()
        if ($reader.ReadUInt32() -ne 0x315A4E5A -or $reader.ReadUInt16() -ne 1 -or
            $reader.ReadUInt16() -ne 2 -or $reader.ReadUInt32() -ne $gen) { throw 'Bad header' }
        $status = $reader.ReadUInt32()
        $workerMs = $reader.ReadUInt32()
        $n = $reader.ReadUInt32()
        $m = $reader.ReadUInt32()
        if ($n -gt 65536 -or $m -gt 8192) { throw 'Bad length' }
        $value = $utf.GetString($reader.ReadBytes($n))
        $debug = $utf.GetString($reader.ReadBytes($m))
        if ($utf.GetByteCount($value) -ne $n -or $utf.GetByteCount($debug) -ne $m) { throw 'Short read' }
    } catch {
        if ($gen -lt 10) { Write-Host "Pipe exception $version" $_.Exception.GetType().Name }
        $debug = "pipe_" + $_.Exception.GetType().Name
        $status = 1
    } finally {
        $timer.Stop()
        $pipe.Dispose()
    }
    $ms = $timer.Elapsed.TotalMilliseconds
    $scores = @()
    if ($status -eq 0 -and $jobs) {
        foreach ($line in $value.Split([char]10)) {
            $cols = $line.Split([char]9)
            if ($cols.Count -ne 4 -or $cols[0] -ne '1') { $status = 1; break }
            $scores += [math]::Round(([double]$cols[1] + [double]$cols[2]),4)
        }
        if ($scores.Count -ne $jobs) { $status = 1 }
    }
    if ($debug -notmatch '^[A-Za-z0-9_=;,.-]*$') { $debug = 'unknown' }
    if ($status -eq 1 -and ($ms -ge ($budget-5) -or $debug -match '12002|timeout' -or
        ($jobs -and $workerMs -ge ($budget-150) -and
        ([regex]::Matches($debug,'grammar_budget=').Count -lt $jobs)))) { $status = 2 }
    if (!$status -and !$value) { $status = 1 }
    # Only the response tag records success. A trace with spec_budget
    # can also describe an unsuccessful attempt followed by fallback.
    $tag = ($debug -split ';',2)[0]
    $spec = !$status -and $tag -match '^(spec_generate|typo_batch_\d+_of_\d+_spec(_recheck)?)$'
    $late = $ms -gt $budget
    [pscustomobject]@{ms=[math]::Round($ms,3); status=$status; text=$value; scores=$scores; spec=$spec; late=$late; trace=$debug; workerMs=$workerMs}
}
function Save-Stats($subset,$label,$phase) {
    if (!$subset.Count) { $summary.Add("$label $phase n=0"); return }
    $samples = @($subset | ForEach-Object { $_.$phase })
    $times = @($samples | ForEach-Object { $_.ms } | Sort-Object)
    $stats = $times | Measure-Object -Average -Maximum
    $timeouts = @($samples | Where-Object status -eq 2).Count
    $errors = @($samples | Where-Object status -eq 1).Count
    $fast = @($samples | Where-Object { !$_.status -and $_.ms -le 300 }).Count
    $late = @($samples | Where-Object { $_.late -and !$_.status }).Count
    $spec = @($samples | Where-Object spec -eq $true).Count
    $p95 = $times[[math]::Ceiling(.95*$times.Count)-1]
    $summary.Add(('{0} {1} n={2} mean={3:F2} p95={4:F2} max={5:F2} ms timeout={6} error={7} <=300ms={8:F2}% late_success={9} spec_success={10}' -f
                  $label,$phase,$times.Count,$stats.Average,$p95,$stats.Maximum,$timeouts,$errors,(100*$fast/$times.Count),$late,$spec))
}
function Stop-Worker($v) {
    $worker = $workers[$v]
    if (!$worker) { return }
    try {
        if (!$worker.HasExited) { $worker.Kill() }
        if (!$worker.WaitForExit(10000)) { throw "Worker still running" }
    } finally {
        $childProcess = $children[$v]
        if ($childProcess -and !$childProcess.WaitForExit(3000)) {
            $childProcess.Kill()
            if (!$childProcess.WaitForExit(10000)) { throw "Server still running" }
        }
        $children.Remove($v)
        $workers.Remove($v)
    }
}
$current = if (Test-Path "$PSScriptRoot\tools\125\scorer.exe") { 125 } else { 124 }
$originalThreads = $env:MOZC_ZENZ_THREADS
$originalParent = $env:MOZLUMI_BENCH_PARENT
$env:MOZLUMI_BENCH_PARENT = "$PID"
Push-Location $PSScriptRoot
try {
    if ((Get-FileHash cases.json).Hash -ne 'E9EB668FD6AA14B1E26436F429B5550108AF0A1DFD443B8CEA0BCB3AB3028FCA') { throw 'Invalid evaluation file' }
    $items = Get-Content -Raw -Encoding UTF8 cases.json | ConvertFrom-Json
    if ($items.Count -ne 200) { throw 'Expected 200 cases' }
    $profileDir = 'profile-' + [guid]::NewGuid().ToString('N')
    New-Item -ItemType Directory $profileDir | Out-Null
    $queries = foreach ($item in $items) {
        $kana = foreach ($ch in $item.input.ToCharArray()) {
            if ([int]$ch -ge 0x30a1 -and [int]$ch -le 0x30f6) { [char]([int]$ch-96) } else { $ch }
        }
        'start ' + ($kana -join '')
    }
    $start = [Diagnostics.ProcessStartInfo]::new()
    $start.FileName = "$PSScriptRoot\tools\converter_main.exe"
    $start.WorkingDirectory = $PSScriptRoot
    $start.UseShellExecute = $false
    $start.RedirectStandardInput = $true
    $start.RedirectStandardOutput = $true
    $start.StandardOutputEncoding = $utf
    $start.Arguments = "--user_profile_dir=$profileDir --engine_data_path=tools/mozc.data --id_def=tools/id.def --max_candidates_to_show=1"
    $converter = [Diagnostics.Process]::Start($start)
    try {
        $outputTask = $converter.StandardOutput.ReadToEndAsync()
        $stream = $converter.StandardInput.BaseStream
        # StreamWriter can already have flushed a BOM before BaseStream
        # is exposed. Isolate the preamble on a throwaway line. One known
        # conversion on either side also detects dropped or shifted results.
        $sentinel = 'start てすと'
        $commands = @('', $sentinel) + $queries + @($sentinel)
        $bytes = $utf.GetBytes(($commands -join [char]10) + [char]10)
        $stream.Write($bytes,0,$bytes.Length)
        $stream.Close()
        if (!$converter.WaitForExit(120000) -or $converter.ExitCode) { throw 'Conversion failed' }
        $lines = $outputTask.Result -split '\r?\n'
    } finally {
        if (!$converter.HasExited) { $converter.Kill(); $converter.WaitForExit() }
    }
    $drafts = [Collections.Generic.List[string]]::new()
    foreach ($line in $lines) {
        if ($line -match '^---------- Segment 0/') { $drafts.Add('') }
        if ($line -match '^  0/\d+ (.+)$') { $drafts[$drafts.Count-1] += $Matches[1] }
    }
    if ($drafts.Count -ne 202 -or $drafts[0] -cne $drafts[201]) {
        throw "Invalid framed count $($drafts.Count) for $($queries.Count) queries"
    }
    $drafts.RemoveAt(201)
    $drafts.RemoveAt(0)
    if ($drafts.Count -ne 200 -or $drafts.Contains('')) { throw "Invalid draft count $($drafts.Count)" }
    Write-Host "Verified 200 ordinary drafts and both boundary checks"
    $ctx = [string][char]0xee02
    $read = [string][char]0xee00
    $out = [string][char]0xee01
    $sep = [string][char]0xee0e
    $batch = [string][char]0xee0f + 'ZTB1'
    $typo = $batch + $ctx + $read
    foreach ($s in 'デンシャア','デンシャ','デンシヤ','デンジャ','テンシャ') { $typo += $sep + $s + $out }
    $cpu = @(Get-CimInstance Win32_Processor)
    $physical = ($cpu | Measure-Object NumberOfCores -Sum).Sum
    $logical = [int]($cpu | Measure-Object NumberOfLogicalProcessors -Sum).Sum
    if ($logical -lt 1) { throw "Unknown CPU topology" }
    $summary.Add('timeout=failed requests; late_success=completed after request budget (single phases only); pair=generate+rank')
    $summary.Add("CPU=$($cpu.Name -join ', ') physical=$physical logical=$logical")
    $counts = @(@([math]::Min(4,$logical), [math]::Min(2,$logical)) | Select-Object -Unique)
    $total = 800 * $counts.Count
    $clock = [Diagnostics.Stopwatch]::StartNew()
    Write-Host "Estimated time: $([math]::Ceiling($total/60)) minutes at 1 second per case. ETA will update."
    foreach ($threads in $counts) {
        $round = 0
        foreach ($v in 123,$current,$current,123) {
            $round++
            # Exercise both the real default and the override. Check the
            # effective argument on the child for every single pass.
            $mode = 'explicit'
            if ($v -eq 125 -and $round -eq 2 -and $threads -eq [math]::Min(4,$logical)) {
                $env:MOZC_ZENZ_THREADS = $null
                $mode = 'default'
            } else {
                $env:MOZC_ZENZ_THREADS = "$threads"
            }
            try {
                $workers[$v] = Start-Process ".\tools\$v\scorer.exe" -WorkingDirectory "$PSScriptRoot\tools\$v" -PassThru -WindowStyle Hidden
                for ($attempt=0; $attempt -lt 12; $attempt++) {
                    $warm = Query-Worker $v 1 ($ctx+$read+'テスト'+$out) '' 0 0
                    if (!$warm.status) { break }
                    Start-Sleep -Milliseconds 250
                }
                if ($warm.status) { throw "Warmup failed $v" }
                $child = @(Get-CimInstance Win32_Process -Filter "ParentProcessId = $($workers[$v].Id) AND Name = 'llama-server.exe'")
                if ($child.Count -ne 1) { throw "Missing child $v" }
                $children[$v] = Get-Process -Id $child[0].ProcessId
                if ($child[0].CommandLine -notmatch '(?:^|\s)-t\s+(\d+)(?:\s|$)') { throw "Cannot verify -t" }
                $actual = [int]$Matches[1]
                if ($actual -ne $threads) { throw "Unexpected thread count $actual" }
                $summary.Add("pass=$round v=$v actual_threads=$actual mode=$mode")
                $trial = if ($round -le 2) { 1 } else { 2 }
                $probes = @()
                for ($i=0; $i -lt 200; $i++) {
                    $item = $items[$i]
                    $left = [string]$item.context_text
                    $left = $left.Substring([math]::Max(0,$left.Length-30)).Split([char]10)[-1].TrimStart()
                    $prefix = $ctx + $left + $read
                    $reading = $item.input + $out
                    $draft = $drafts[$i]
                    $alternative = [string]$item.expected_output[0]
                    if ($alternative -ceq $draft) { $alternative = $queries[$i].Substring(6) }
                    if ($alternative -ceq $draft) { $alternative = $item.input }
                    $rank = $batch + $prefix + $sep + $reading + $draft + $sep + $reading + $alternative
                    $margin = if ($item.input.Length -le 3) { 10000 } else { 5000 }
                    if ([int]$item.index -in 1236,1405) {
                        $probes += [pscustomobject]@{id=$item.index; payload=$rank; margin=$margin}
                    }
                    $gk = 1; $sk = 1
                    if ($v -eq $current) { $gk = 3; $sk = 4 }
                    $pair = [Diagnostics.Stopwatch]::StartNew()
                    $g = Query-Worker $v $gk ($prefix+$reading) $draft 0 0
                    $r = Query-Worker $v $sk $rank '' $margin 2
                    $pair.Stop()
                    $t = Query-Worker $v $sk $typo '' 0 5
                    $winner = if ($r.status) { -1 } else { [int]([math]::Round(($r.scores[1]-$r.scores[0])*10000) -ge $margin) }
                    $hit = $item.expected_output -ccontains $g.text
                    $g.text = Digest $g.text
                    $r.text = Digest $r.text
                    $t.text = Digest $t.text
                    $length = $item.input.Length
                    $bucket = if ($length -le 15) { '1-15' } elseif ($length -le 25) { '16-25' } elseif ($length -le 40) { '26-40' } else { '41+' }
                    $pairStatus = if ($g.status -eq 2 -or $r.status -eq 2) { 2 } elseif ($g.status -or $r.status) { 1 } else { 0 }
                    $rows.Add([pscustomobject]@{
                        id=$item.index; v=$v; threads=$actual; trial=$trial; length=$length; bucket=$bucket
                        draft=(Digest $draft); hit=$hit; winner=$winner; generate=$g; rank=$r; typo=$t
                        pair=[pscustomobject]@{ms=[math]::Round($pair.Elapsed.TotalMilliseconds,3); status=$pairStatus; late=$false; spec=($g.spec -and $r.spec)}
                    })
                    if (($i+1)%10 -eq 0) {
                        $eta = [math]::Ceiling(($total-$rows.Count)*$clock.Elapsed.TotalSeconds/$rows.Count)
                        Write-Host "$($rows.Count)/$total v=$v threads=$actual ETA $eta s"
                    }
                }
                # Diagnostic replays do not contribute to timed samples.
                # Sweep shorter deadlines separately from the production budget.
                if ($env:GITHUB_ACTIONS -eq 'true') {
                    foreach ($probe in $probes) {
                        foreach ($limit in 1500,1300,1100,900,1500) {
                            $check = Query-Worker $v $sk $probe.payload '' $probe.margin 2 $limit
                            $summary.Add("probe id=$($probe.id) v=$v t=$actual budget=$limit workerMs=$($check.workerMs) scores=$($check.scores.Count) trace=$($check.trace)")
                        }
                    }
                }
                $summary.Add("v=$v threads=$actual scorerRSS=$($workers[$v].WorkingSet64) serverRSS=$($children[$v].WorkingSet64)")
            } finally {
                Stop-Worker $v
            }
            $rows | ConvertTo-Json -Depth 6 | Set-Content metrics.json -Encoding UTF8
        }
        foreach ($v in 123,$current) {
            $all = @($rows | Where-Object { $_.v -eq $v -and $_.threads -eq $threads })
            if ($all.Count -ne 400) { throw 'Missing cases' }
            foreach ($group in 'all','1-15','16-25','26-40','41+') {
                $subset = @($all | Where-Object { $group -eq 'all' -or $_.bucket -eq $group })
                foreach ($phase in 'generate','rank','typo','pair') {
                    Save-Stats $subset "$v t=$threads $group" $phase
                }
            }
            if ($v -eq $current -and !($all | Where-Object { $_.generate.spec -and $_.rank.spec -and $_.typo.spec })) { throw 'No complete spec response' }
        }
    }
    $summary | Set-Content result.txt -Encoding UTF8
    $summary | Write-Output
} finally {
    $env:MOZC_ZENZ_THREADS = $originalThreads
    $env:MOZLUMI_BENCH_PARENT = $originalParent
    foreach ($v in 123,$current) { Stop-Worker $v }
    $sha.Dispose()
    Pop-Location
}
