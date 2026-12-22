<#
.SYNOPSIS  Signs the update information of a published release; installed copies then offer it.
.DESCRIPTION
  Run it after the release is on GitHub with its MSI, and again whenever the MSI of a release is
  replaced. Until then nobody is offered the version. Sign the file you have
  installed and tested; it must be the same as the published one, so a file replaced on GitHub
  since then is refused.
.PARAMETER Msi        the MSI you tested (Zhuin-<version>.msi)
.PARAMETER Note       what is new, one short line each; shown in the settings
.PARAMETER Out        where to write zhuin-update.txt and zhuin-update.sig (default: next to the MSI)
.PARAMETER Key        sign with this key instead of the oldest one (after a key was lost or leaked:
                      copies that do not know this key can then only be updated by hand)
.PARAMETER LocalOnly  only write the two files: no comparison with GitHub, no upload
.EXAMPLE   ./tools/update/sign-update.ps1 -Msi Zhuin-0.23.0.msi -Note 'First change', 'Second change'
#>
param(
  [Parameter(Mandatory)] [string] $Msi,
  [string[]] $Note = @(),
  [string] $Out,
  [string] $KeysFile,
  [string] $Repo = 'iansu0826-collab/Zhuin',
  [int] $Key,
  [switch] $LocalOnly
)
$ErrorActionPreference = 'Stop'
# (Not a default above: Windows PowerShell with -File has no $PSScriptRoot there.)
if (-not $KeysFile) { $KeysFile = Join-Path $PSScriptRoot '..\..\shell\src\update_keys.h' }
$Msi = (Resolve-Path $Msi).Path
if (-not $Out) { $Out = Split-Path $Msi }
New-Item -ItemType Directory -Force $Out | Out-Null
$Out = (Resolve-Path $Out).Path

# ---- the version: the programs' own, as installed copies compare it
$installer = New-Object -ComObject WindowsInstaller.Installer
$db = $installer.OpenDatabase($Msi, 0)
function Rows([string] $sql) {
  $view = $db.OpenView($sql)
  [void]$view.Execute()
  while ($r = $view.Fetch()) { $r.StringData(1) }
  [void]$view.Close()
}
$product = @(Rows "SELECT ``Value`` FROM ``Property`` WHERE ``Property`` = 'ProductVersion'")[0]
$versions = @(foreach ($f in 'TipX64Dll', 'TipX86Dll', 'UpdateExeFile') { Rows "SELECT ``Version`` FROM ``File`` WHERE ``File`` = '$f'" })
[void][Runtime.InteropServices.Marshal]::FinalReleaseComObject($db)
[void][Runtime.InteropServices.Marshal]::FinalReleaseComObject($installer)
if ($versions.Count -ne 3 -or @($versions | Select-Object -Unique).Count -ne 1) { throw "The programs in the MSI differ in version: $versions" }
$version = $versions[0]
if ($version -notmatch '^\d+\.\d+\.\d+\.\d+$' -or -not $version.StartsWith("$product.")) { throw "The MSI is $product, but its programs are $version" }
$name = "Zhuin-$product.msi"

# ---- the information
$Note = @($Note | ForEach-Object { $_ -split '\r?\n' } | ForEach-Object { $_.Trim() } | Where-Object { $_ })
if ($Note.Count -gt 8 -or @($Note | Where-Object { $_.Length -gt 120 }).Count) { throw 'At most 8 notes of 120 characters.' }
$hash = (Get-FileHash $Msi -Algorithm SHA256).Hash.ToLowerInvariant()
$size = (Get-Item $Msi).Length

# ---- the key: the oldest one in the source that this computer has. Installed copies only know the
# keys they were built with, so a newer key would leave the older copies without the update.
$known = @([regex]::Matches([IO.File]::ReadAllText((Resolve-Path $KeysFile).Path), '\{([1-9][0-9]*), "([0-9a-f]{128})"\}'))
if (-not $known.Count) { throw 'No key in update_keys.h: run tools/update/new-key.ps1 first.' }
$cert = $id = $null
foreach ($k in $known) {
  if ($cert -or ($Key -and $Key -ne [int]$k.Groups[1].Value)) { continue }
  foreach ($c in Get-ChildItem Cert:\CurrentUser\My | Where-Object { $_.Subject -eq "CN=Zhuin update key $($k.Groups[1].Value)" -and $_.HasPrivateKey }) {
    $q = [Security.Cryptography.X509Certificates.ECDsaCertificateExtensions]::GetECDsaPublicKey($c).ExportParameters($false).Q
    if ((-join (($q.X + $q.Y) | ForEach-Object { $_.ToString('x2') })) -eq $k.Groups[2].Value) { $cert = $c; $id = $k.Groups[1].Value }
  }
}
if (-not $cert) { throw 'This computer has none of the keys asked for. Restore the backup first (see new-key.ps1).' }

$info = (@('zhuin-update 1', "version=$version", "file=$name", "size=$size", "sha256=$hash", "key=$id") + @($Note | ForEach-Object { "note=$_" })) -join "`n"
$bytes = (New-Object Text.UTF8Encoding $false).GetBytes("$info`n")
$sha = [Security.Cryptography.SHA256]::Create().ComputeHash($bytes)
$signature = [Security.Cryptography.X509Certificates.ECDsaCertificateExtensions]::GetECDsaPrivateKey($cert).SignHash($sha)
if ($signature.Length -ne 64 -or -not [Security.Cryptography.X509Certificates.ECDsaCertificateExtensions]::GetECDsaPublicKey($cert).VerifyHash($sha, $signature)) {
  throw 'The signature could not be verified.'
}
$files = "$Out\zhuin-update.txt", "$Out\zhuin-update.sig"
[IO.File]::WriteAllBytes($files[0], $bytes)
[IO.File]::WriteAllBytes($files[1], $signature)
Write-Host $info
Write-Host "Signed with key $id`: $($files -join ', ')"
if ($LocalOnly) { return }

# ---- the published file must be this one
$tag = "v$product"
$release = gh release view $tag -R $Repo --json isDraft,isPrerelease,assets | ConvertFrom-Json
if ($LASTEXITCODE -ne 0) { throw "No release $tag in $Repo" }
if ($release.isDraft -or $release.isPrerelease) { throw "Release $tag is a draft or pre-release." }
$temp = Join-Path ([IO.Path]::GetTempPath()) "zhuin-sign-$([Guid]::NewGuid())"
New-Item -ItemType Directory $temp | Out-Null
try {
  gh release download $tag -R $Repo -p $name -D $temp
  if ($LASTEXITCODE -ne 0) { throw "Release $tag has no $name" }
  if ((Get-FileHash "$temp\$name" -Algorithm SHA256).Hash -ne $hash) { throw "The published $name is not the file given with -Msi. Not uploaded." }
} finally { Remove-Item $temp -Recurse -Force -ErrorAction SilentlyContinue }
Write-Host "The published $name is identical."
if ((Read-Host "Offer $version to every installed copy that checks for updates? Type $version to upload") -cne $version) { Write-Host 'Not uploaded.'; return }
gh release upload $tag $files -R $Repo --clobber
if ($LASTEXITCODE -ne 0) { throw 'The upload failed.' }
Write-Host 'Uploaded.'
