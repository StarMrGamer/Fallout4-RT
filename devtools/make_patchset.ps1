# Makes the "changes only" form of this repository: everything this project added to the f4_decomp source, without the
# f4_decomp source itself. This repository is the one source of truth; the output is generated and never edited.
# devtools\make_fulltree.ps1 turns the output into the other published form (one commit on a clone of upstream).
#
#   powershell -File devtools\make_patchset.ps1 -Out <new folder outside the repository> [-Head HEAD] [-Verify]
#
# What it writes into -Out (which must be empty or absent, and outside the repository):
#   files\                 every published file that upstream does not have, as it is at -Head, plus our .gitignore
#                          and README.md (which is docs\release\README.md; apply_patchset.ps1 first renames upstream's
#                          README.md to README_f4_decomp.md)
#   upstream_edits.patch   one `git diff --binary` of the upstream files this project edited (src\, build\units\)
#   deleted.txt            upstream files that are gone at -Head (none today)
#   MANIFEST.txt           the upstream commit, the commits of this repository, every path and what happens to it
#   EXPECTED_TREE.txt      "blob id <tab> path" of every file of the published full tree: what applying the set to
#                          upstream must give (make_fulltree.ps1 checks its result against it)
#   apply_patchset.ps1     applies the set to a checkout of upstream
#   APPLYING.md            directions (docs\release\APPLYING.md)
#
# What is left out is listed in devtools\publish_list.txt (the f4_decomp_exe copy, the working log, documents not read
# for publication). Nothing is deleted from this repository.
#
# -Base is the commit of THIS repository that holds the upstream source as the project received it: the tag `baseline`.
# -Upstream is the id of the f4_decomp commit with the same src, include, build, tools and third_party trees
# (00cee10b, found by comparing tree ids with a clone of upstream on 2026-12-25); it is only written into the outputs.
#
# -Verify (git only; nothing is compiled and no working tree is touched): rebuilds the published tree in a scratch
# index from -Base without the unpublished files, the patch and files\, and compares it file by file with
# EXPECTED_TREE.txt, which is computed separately, straight from -Head. It writes a few objects into the object store.
param(
    [string]$Out = 'C:\F4Build\release_scratch\patchset',
    [string]$Base = 'baseline',
    [string]$Head = 'HEAD',
    [string]$Upstream = '00cee10bb6d00c76f442f3a86f49d6588ce77835',
    [string]$UpstreamUrl = 'https://github.com/momusdigital/f4_decomp',
    [string]$Git = '',
    [switch]$Verify
)
$ErrorActionPreference = 'Stop'
if (-not $Git) { $c = Get-Command git -ErrorAction SilentlyContinue; $Git = if ($c) { $c.Source } else { 'C:\Program Files\Git\cmd\git.exe' } }
$repo = (& $Git -C (Split-Path -Parent $PSScriptRoot) rev-parse --show-toplevel).Trim()
if (-not $repo) { throw 'not inside a git repository' }
function Invoke-G { $r = & $Git -C $repo -c core.autocrlf=false @args; if ($LASTEXITCODE) { throw "git $($args -join ' ') -> exit code $LASTEXITCODE" }; $r }
# git reading a list from a file on its standard input (PowerShell 5.1's own pipe would add carriage returns and a byte-order mark)
function Invoke-GitStdin([string]$file, [string[]]$gitArgs) {
    $line = '"' + $Git + '" -C "' + $repo + '" -c core.autocrlf=false ' + ($gitArgs -join ' ') + ' < "' + $file + '"'
    $r = cmd /c $line; if ($LASTEXITCODE) { throw "git $($gitArgs -join ' ') -> exit code $LASTEXITCODE" }; $r
}
function Write-Lf([string]$file, [string[]]$lines) { [IO.File]::WriteAllText($file, $(if ($lines.Count) { ($lines -join "`n") + "`n" } else { '' }), (New-Object Text.UTF8Encoding($false))) }

$Out = [IO.Path]::GetFullPath($Out)
if ($Out.StartsWith($repo.Replace('/', '\'), [StringComparison]::OrdinalIgnoreCase)) { throw '-Out must be outside the repository' }
if ((Test-Path $Out) -and (Get-ChildItem $Out -Force | Select-Object -First 1)) { throw "$Out is not empty: name a new folder (nothing is deleted by this script)" }
$files = Join-Path $Out 'files'; New-Item -ItemType Directory -Force $Out, $files | Out-Null

$baseId = (Invoke-G rev-parse "$Base^{commit}").Trim(); $headId = (Invoke-G rev-parse "$Head^{commit}").Trim()

# the publish list, as it is at -Head
$rules = @(); foreach ($l in (Invoke-G show "${headId}:devtools/publish_list.txt")) { $l = $l.Trim(); if ($l -and -not $l.StartsWith('#')) { $rules += $l } }
function Test-Rule([string]$rule, [string]$path) { if ($rule.EndsWith('/')) { return $path.StartsWith($rule, [StringComparison]::Ordinal) }; return $path -clike $rule }
function Test-Published([string]$path) {
    foreach ($r in $rules) { if ($r.StartsWith('!') -and (Test-Rule $r.Substring(1) $path)) { return $true } }
    foreach ($r in $rules) { if (-not $r.StartsWith('!') -and (Test-Rule $r $path)) { return $false } }
    return $true
}
$readmeOurs = 'docs/release/README.md'; $applying = 'docs/release/APPLYING.md'; $readmeUp = 'README_f4_decomp.md'

# every file at -Head and at -Base: mode, blob, path
function Get-Tree([string]$id) { $t = New-Object Collections.Hashtable ([StringComparer]::Ordinal); foreach ($l in (Invoke-G ls-tree -r $id)) { $m = $l -split "`t"; $a = $m[0] -split ' '; $t[$m[1]] = @($a[0], $a[2]) }; $t }
$headTree = Get-Tree $headId; $baseTree = Get-Tree $baseId
if (-not $headTree.ContainsKey($readmeOurs) -or -not $headTree.ContainsKey($applying)) { throw "$readmeOurs and $applying must exist at $Head" }

# the published tree, straight from -Head: path -> blob
$expected = New-Object Collections.Hashtable ([StringComparer]::Ordinal)
foreach ($p in $headTree.Keys) { if (Test-Published $p) { $expected[$p] = $headTree[$p][1] } }
if (-not $baseTree.ContainsKey('README.md') -or $headTree['README.md'][1] -ne $baseTree['README.md'][1]) { throw 'README.md at the root must be upstream''s, unchanged (ours lives in docs\release\README.md)' }
$expected[$readmeUp] = $baseTree['README.md'][1]; $expected['README.md'] = $headTree[$readmeOurs][1]

# what a file of the published tree is: upstream's untouched, upstream's edited, or ours
$oursWhole = @('.gitignore')   # in the base, but the base's copy is not upstream's (ours adds rules): shipped whole
$added = @(); $edited = @(); $deleted = @()
foreach ($p in ($expected.Keys | Sort-Object)) {
    if ($p -eq 'README.md' -or $p -eq $readmeUp) { continue }
    if (-not $baseTree.ContainsKey($p) -or $oursWhole -contains $p) { $added += $p } elseif ($baseTree[$p][1] -ne $expected[$p]) { $edited += $p }
}
foreach ($p in ($baseTree.Keys | Sort-Object)) { if ((Test-Published $p) -and -not $headTree.ContainsKey($p)) { $deleted += $p } }

# files\: straight out of the object store through a scratch index (no working tree involved, no line-ending conversion)
$index = Join-Path $Out '.scratch_index'; $list = Join-Path $Out '.scratch_list'
$env:GIT_INDEX_FILE = $index
try {
    Invoke-G read-tree $headId | Out-Null
    Write-Lf $list ($added + @($readmeOurs, $applying))
    Invoke-GitStdin $list @('checkout-index', '--stdin', ('--prefix="' + $files.Replace('\', '/') + '/"')) | Out-Null
} finally { $env:GIT_INDEX_FILE = $null; Remove-Item $index, $list -Force -ErrorAction SilentlyContinue }
Move-Item (Join-Path $files 'docs\release\README.md') (Join-Path $files 'README.md')
Move-Item (Join-Path $files 'docs\release\APPLYING.md') (Join-Path $Out 'APPLYING.md')
if (-not (Get-ChildItem (Join-Path $files 'docs\release') -Force)) { Remove-Item (Join-Path $files 'docs\release') }

$patch = Join-Path $Out 'upstream_edits.patch'
if ($edited.Count) { $a = @('diff', '--binary', '--no-renames', '--full-index', "--output=$patch", $baseId, $headId, '--') + $edited; Invoke-G @a | Out-Null } else { Write-Lf $patch @() }
Write-Lf (Join-Path $Out 'deleted.txt') $deleted
Write-Lf (Join-Path $Out 'EXPECTED_TREE.txt') ($expected.Keys | Sort-Object | ForEach-Object { "$($expected[$_])`t$_" })

$man = @('f4rhi change set (generated by devtools\make_patchset.ps1; do not edit)',
         "applies to: $UpstreamUrl at commit $Upstream",
         "made from: commit $headId of the project's repository (its copy of upstream: $baseId)", '',
         "files\ ($($added.Count + 1) files, copied over the checkout; README.md is ours, upstream's becomes $readmeUp):")
$man += (@('README.md') + $added | ForEach-Object { "  $_" })
$man += @('', "upstream_edits.patch ($($edited.Count) upstream files edited):"); $man += ($edited | ForEach-Object { "  $_" })
$man += @('', "deleted ($($deleted.Count)):"); $man += ($deleted | ForEach-Object { "  $_" })
Write-Lf (Join-Path $Out 'MANIFEST.txt') $man

Write-Lf (Join-Path $Out 'apply_patchset.ps1') @(
    '# Applies this change set to a checkout of the f4_decomp source at the commit MANIFEST.txt names (see APPLYING.md).',
    '#   powershell -File apply_patchset.ps1 -Tree <the checkout>',
    'param([Parameter(Mandatory = $true)][string]$Tree, [string]$Git = '''')',
    '$ErrorActionPreference = ''Stop''; $here = $PSScriptRoot; $Tree = (Resolve-Path $Tree).Path',
    'if (-not $Git) { $c = Get-Command git -ErrorAction SilentlyContinue; $Git = if ($c) { $c.Source } else { ''C:\Program Files\Git\cmd\git.exe'' } }',
    'if (-not (Test-Path (Join-Path $Tree ''build\units''))) { throw "$Tree does not look like the f4_decomp source (no build\units)" }',
    'if (Test-Path (Join-Path $Tree ''rhi'')) { throw "$Tree already has rhi\: the change set is applied to a clean checkout" }',
    '& $Git -C $Tree -c core.autocrlf=false apply --check --whitespace=nowarn (Join-Path $here ''upstream_edits.patch''); if ($LASTEXITCODE) { throw ''the patch does not apply: this is not the commit the change set was made for (MANIFEST.txt names it)'' }',
    '& $Git -C $Tree -c core.autocrlf=false apply --whitespace=nowarn (Join-Path $here ''upstream_edits.patch''); if ($LASTEXITCODE) { throw ''git apply failed'' }',
    ('Move-Item (Join-Path $Tree ''README.md'') (Join-Path $Tree ''' + $readmeUp + ''')'),
    'Copy-Item (Join-Path $here ''files\*'') $Tree -Recurse -Force',
    'foreach ($d in (Get-Content (Join-Path $here ''deleted.txt'') | Where-Object { $_ })) { Remove-Item (Join-Path $Tree $d) -Force -ErrorAction SilentlyContinue }',
    '''applied. Next: README.md of the tree ("What you need", "Build").''')

$bytes = (Get-ChildItem $files -Recurse -File -Force | Measure-Object Length -Sum).Sum
"change set in $Out (for $UpstreamUrl at $($Upstream.Substring(0, 8)))"
"  files\: $($added.Count + 1) files, $([Math]::Round($bytes / 1MB, 1)) MB; upstream_edits.patch: $($edited.Count) files, $([Math]::Round((Get-Item $patch).Length / 1KB)) KB; deleted: $($deleted.Count); published tree: $($expected.Count) files"
"  left out by devtools\publish_list.txt: $(@($headTree.Keys | Where-Object { -not (Test-Published $_) }).Count) files"

if ($Verify) {
    $index = Join-Path $Out '.verify_index'; $list = Join-Path $Out '.verify_list'; $env:GIT_INDEX_FILE = $index
    try {
        Invoke-G read-tree $baseId | Out-Null
        # the base as upstream has it: without what is ours in it or not published, and with nothing of files\ yet
        $drop = @($baseTree.Keys | Where-Object { -not (Test-Published $_) -or $oursWhole -contains $_ }) + $deleted
        Write-Lf $list $drop; Invoke-GitStdin $list @('update-index', '--force-remove', '--stdin') | Out-Null
        if ($edited.Count) { Invoke-G apply --cached --whitespace=nowarn $patch | Out-Null }
        $info = @("100644 $($baseTree['README.md'][1])`t$readmeUp")   # the rename apply_patchset.ps1 makes
        $copy = @(Get-ChildItem $files -Recurse -File -Force | ForEach-Object { $_.FullName.Substring($files.Length + 1).Replace('\', '/') })
        Write-Lf $list ($copy | ForEach-Object { ($files + '\' + $_).Replace('\', '/') })
        $ids = @(Invoke-GitStdin $list @('hash-object', '-w', '--no-filters', '--stdin-paths'))
        if ($ids.Count -ne $copy.Count) { throw "hashed $($ids.Count) of $($copy.Count) files" }
        for ($i = 0; $i -lt $copy.Count; ++$i) { $info += "100644 $($ids[$i].Trim())`t$($copy[$i])" }
        Write-Lf $list $info; Invoke-GitStdin $list @('update-index', '--add', '--index-info') | Out-Null
        $got = New-Object Collections.Hashtable ([StringComparer]::Ordinal); foreach ($l in (Invoke-G ls-files -s)) { $m = $l -split "`t"; $got[$m[1]] = ($m[0] -split ' ')[1] }
    } finally { $env:GIT_INDEX_FILE = $null; Remove-Item $index, $list -Force -ErrorAction SilentlyContinue }
    $bad = @(); foreach ($p in $expected.Keys) { if ($got[$p] -ne $expected[$p]) { $bad += "differs or missing: $p" } }; foreach ($p in $got.Keys) { if (-not $expected.ContainsKey($p)) { $bad += "not expected: $p" } }
    if (-not $bad.Count) { "verify: PASS: the base as upstream has it + the patch + files\ = the published tree of $Head, $($expected.Count) files, every blob equal" }
    else { "verify: FAIL: $($bad.Count) paths"; $bad | Select-Object -First 20; exit 1 }
}
