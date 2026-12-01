# Fetches OpenCASCADE Technology at the pinned release commit into ./occt.
# The checkout is shallow (tag only) and the commit is verified against the pin.
$ErrorActionPreference = 'Stop'

$RepoUrl = 'https://github.com/Open-Cascade-SAS/OCCT.git'
$Tag = 'V8_0_2'
$Commit = '83f9abe9477af36e4ca218e1468068aed052779f'
$Dest = Join-Path $PSScriptRoot '..\occt'

if (Test-Path (Join-Path $Dest 'src')) {
    $existing = (& git -C $Dest rev-parse HEAD 2>$null)
    if ($LASTEXITCODE -eq 0 -and $existing -eq $Commit) {
        Write-Host "OCCT already present at pinned commit $Commit"
        exit 0
    }
    Write-Host "OCCT present at $existing but pin is $Commit; re-fetching"
    Remove-Item $Dest -Recurse -Force
}

Write-Host "Cloning OCCT $Tag ($Commit) ..."
& git clone --depth 1 --branch $Tag $RepoUrl $Dest
if ($LASTEXITCODE -ne 0) { throw "git clone failed" }

$actual = (& git -C $Dest rev-parse HEAD).Trim()
if ($actual -ne $Commit) {
    throw "OCCT commit mismatch: expected $Commit, got $actual (tag $Tag moved?)"
}
Write-Host "OCCT ready at $actual"
