# Makes the "full tree" published form: ONE commit on top of a real clone of upstream f4_decomp, holding the upstream
# source with this project's changes applied. Nothing is pushed, no remote is added, and this repository is not touched:
# the result is a local branch in the clone, for a person to look at and publish themselves.
#
#   powershell -File devtools\make_patchset.ps1 -Out <set> -Verify
#   git clone https://github.com/momusdigital/f4_decomp <clone>          (anonymous; nothing of ours is sent)
#   powershell -File devtools\make_fulltree.ps1 -PatchSet <set> -Clone <clone> -Tree <new folder>
#
# It reads the upstream commit from <set>\MANIFEST.txt, adds a worktree of the clone at that commit in -Tree (branch
# -Branch), runs <set>\apply_patchset.ps1 on it, commits everything as one commit, and then checks the commit against
# <set>\EXPECTED_TREE.txt: every published file must be there with the same blob id as in this repository, and nothing
# else. File modes are not compared (upstream marks two shell scripts executable; a Windows checkout keeps that).
# A clone made with --filter=blob:none fetches the files of that one commit from upstream at this point.
#
# What is not in the tree, by design: f4_decomp_exe (the reader clones it), the working log, any game file, any
# executable, any SDK file. See devtools\publish_list.txt and LICENSE-f4rhi.md.
param(
    [Parameter(Mandatory = $true)][string]$PatchSet,
    [string]$Clone = 'C:\F4Build\release_scratch\upstream',
    [Parameter(Mandatory = $true)][string]$Tree,
    [string]$Branch = 'f4rhi',
    [string]$Message = 'Direct3D 12 renderer with ray tracing (f4rhi) on the f4_decomp source',
    [string]$Git = ''
)
$ErrorActionPreference = 'Stop'
if (-not $Git) { $c = Get-Command git -ErrorAction SilentlyContinue; $Git = if ($c) { $c.Source } else { 'C:\Program Files\Git\cmd\git.exe' } }
$PatchSet = (Resolve-Path $PatchSet).Path; $Clone = (Resolve-Path $Clone).Path; $Tree = [IO.Path]::GetFullPath($Tree)
if (Test-Path $Tree) { throw "$Tree exists: name a new folder (nothing is deleted by this script)" }
$line = Get-Content (Join-Path $PatchSet 'MANIFEST.txt') | Where-Object { $_ -match '^applies to: .* at commit ([0-9a-f]{40})$' } | Select-Object -First 1
if (-not $line) { throw 'MANIFEST.txt names no upstream commit' }
$commit = $Matches[1]
function Invoke-G([string]$dir) { $r = & $Git -C $dir -c core.autocrlf=false @args; if ($LASTEXITCODE) { throw "git $($args -join ' ') -> exit code $LASTEXITCODE" }; $r }

Invoke-G $Clone worktree add -q -b $Branch $Tree $commit | Out-Null
& powershell -NoProfile -ExecutionPolicy Bypass -File (Join-Path $PatchSet 'apply_patchset.ps1') -Tree $Tree -Git $Git
if ($LASTEXITCODE) { throw 'apply_patchset.ps1 failed' }
Invoke-G $Tree add -A | Out-Null
$body = "Made from the f4rhi change set (MANIFEST.txt of the set names the source commit).`nUpstream: $commit. Licence of the added work: LICENSE-f4rhi.md."
Invoke-G $Tree -c user.name='f4rhi contributors' -c user.email='f4rhi@localhost' commit -q -m $Message -m $body | Out-Null
$new = (Invoke-G $Tree rev-parse HEAD).Trim()
$parents = @((Invoke-G $Tree rev-list --parents -n 1 HEAD).Trim() -split ' ')
if ($parents.Count -ne 2 -or $parents[1] -ne $commit) { throw 'the result is not one commit on the upstream commit' }

$got = New-Object Collections.Hashtable ([StringComparer]::Ordinal); foreach ($l in (Invoke-G $Tree ls-tree -r HEAD)) { $m = $l -split "`t"; $got[$m[1]] = ($m[0] -split ' ')[2] }
$want = New-Object Collections.Hashtable ([StringComparer]::Ordinal); foreach ($l in (Get-Content (Join-Path $PatchSet 'EXPECTED_TREE.txt'))) { if ($l) { $m = $l -split "`t"; $want[$m[1]] = $m[0] } }
$bad = @(); foreach ($p in $want.Keys) { if ($got[$p] -ne $want[$p]) { $bad += "differs or missing: $p" } }; foreach ($p in $got.Keys) { if (-not $want.ContainsKey($p)) { $bad += "not expected: $p" } }
$status = @(Invoke-G $Tree status --porcelain)
"full tree: $Tree, branch $Branch of the clone, commit $new on $commit; $($got.Count) files"
if ($status.Count) { "  not committed (ignored by .gitignore or left behind): $($status.Count) paths"; $status | Select-Object -First 10 }
if (-not $bad.Count) { "verify: PASS: every one of the $($want.Count) published files is in the commit with the blob id this repository has, and nothing else is" }
else { "verify: FAIL: $($bad.Count) paths"; $bad | Select-Object -First 30; exit 1 }
