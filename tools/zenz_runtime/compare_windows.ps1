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
function Query-Worker($version, $kind, $text, $draft, $margin, $jobs) {
    $proc = $workers[$version]
    if ($proc.HasExited) { throw "Worker $version exited" }
    $pipe = [IO.Pipes.NamedPipeClientStream]::new('.', "mozlumi_bench${version}_$($proc.Id)", 'InOut')
    $script:gen++
    $budget = if ($jobs) { 1500 } else { 2000 }
    $data = $utf.GetBytes($text)
    $extra = $utf.GetBytes([string]$draft)
    $timer = [Diagnostics.Stopwatch]::StartNew()
    $status = 1
    $value = ''
    $debug = ''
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
        $null = $reader.ReadUInt32()
        $n = $reader.ReadUInt32()
        $m = $reader.ReadUInt32()
        if ($n -gt 65536 -or $m -gt 8192) { throw 'Bad length' }
        $value = $utf.GetString($reader.ReadBytes($n))
        $debug = $utf.GetString($reader.ReadBytes($m))
        if ($utf.GetByteCount($value) -ne $n -or $utf.GetByteCount($debug) -ne $m) { throw 'Short read' }
    } catch {
        if ($gen -lt 10) { Write-Host "Pipe exception $version" $_.Exception.GetType().Name }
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
    if ($status -eq 1 -and $ms -ge ($budget-5)) { $status = 2 }
    if (!$status -and !$value) { $status = 1 }
    $spec = $debug -match 'spec'
    [pscustomobject]@{ms=[math]::Round($ms,3); status=$status; text=$value; scores=$scores; spec=$spec}
}
function Save-Stats($subset,$v,$phase) {
    $samples = @($subset | ForEach-Object { $_.$phase })
    $times = @($samples | ForEach-Object { $_.ms } | Sort-Object)
    $stats = $times | Measure-Object -Average -Maximum
    $timeouts = @($samples | Where-Object status -eq 2).Count
    $errors = @($samples | Where-Object status -eq 1).Count
    $spec = @($samples | Where-Object spec -eq $true).Count
    $p95 = $times[[math]::Ceiling(.95*$times.Count)-1]
    $summary.Add(('{0} {1} mean={2:F2} p95={3:F2} max={4:F2} ms timeout={5} error={6} spec={7}' -f
                  $v,$phase,$stats.Average,$p95,$stats.Maximum,$timeouts,$errors,$spec))
}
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
    foreach ($v in 123,124) {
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
    }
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
        $order = if ($i%2) { 124,123 } else { 123,124 }
        foreach ($v in $order) {
            $gk = 1; $sk = 1
            if ($v -eq 124) { $gk = 3; $sk = 4 }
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
            $rows.Add([pscustomobject]@{id=$item.index; v=$v; draft=(Digest $draft); hit=$hit; winner=$winner
                generate=$g; rank=$r; typo=$t; pair=[math]::Round($pair.Elapsed.TotalMilliseconds,3)})
        }
        if (($i+1)%20 -eq 0) { Write-Host ($i+1) '/ 200' }
    }
    foreach ($v in 123,124) {
        $subset = @($rows | Where-Object v -eq $v)
        foreach ($phase in 'generate','rank','typo') { Save-Stats $subset $v $phase }
        $fast = @($subset | Where-Object { !$_.generate.status -and $_.generate.ms -le 300 }).Count
        $both = @($subset | Where-Object { !$_.generate.status -and !$_.rank.status -and $_.pair -le 300 }).Count
        $mem = 0; $peak = 0
        foreach ($p in $workers[$v],$children[$v]) {
            $p.Refresh()
            $mem += $p.WorkingSet64
            $peak += $p.PeakWorkingSet64
        }
        $summary.Add("$v gen300=$fast/200 pair300=$both/200 RSS=$mem sumPeakRSS=$peak")
    }
    $summary | Set-Content result.txt -Encoding UTF8
    $summary | Write-Output
    $rows | ConvertTo-Json -Depth 6 | Set-Content metrics.json -Encoding UTF8
    if (!($rows | Where-Object { $_.generate.spec -and $_.rank.spec -and $_.typo.spec })) { throw 'No complete spec response' }
} finally {
    foreach ($p in $workers.Values) {
        if (!$p.HasExited) { $p.Kill(); $p.WaitForExit() }
    }
    foreach ($p in $children.Values) {
        if (!$p.WaitForExit(3000)) { $p.Kill(); $p.WaitForExit() }
    }
    $sha.Dispose()
    Pop-Location
}
