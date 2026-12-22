<#
.SYNOPSIS  Creates the key that signs update information (once; again only to add or replace a key).
.DESCRIPTION
  The private key goes into your Windows certificate store (Cert:\CurrentUser\My, not exportable) and
  into a backup file encrypted with a password you type. The public key is written to
  shell/src/update_keys.h; commit that file and build, and installed copies accept updates signed
  with this key. Without the key AND its backup, installed copies can only be updated by hand: keep
  the backup file in another place than this computer, and never in the repository.
  Restore on another computer: Import-PfxCertificate -FilePath <backup> -CertStoreLocation Cert:\CurrentUser\My -Password (Read-Host -AsSecureString)
.PARAMETER Backup    the backup file to create (.pfx), outside the repository
.PARAMETER KeysFile  the source file that lists the public keys
.PARAMETER Password  asked for when left out
#>
param(
  [Parameter(Mandatory)] [string] $Backup,
  [string] $KeysFile,
  [securestring] $Password
)
$ErrorActionPreference = 'Stop'
# (Not a default above: Windows PowerShell with -File has no $PSScriptRoot there.)
if (-not $KeysFile) { $KeysFile = Join-Path $PSScriptRoot '..\..\shell\src\update_keys.h' }
$Backup = $ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($Backup)
$KeysFile = (Resolve-Path $KeysFile).Path
if (Test-Path $Backup) { throw "$Backup exists already; choose another name." }
if (-not (Test-Path (Split-Path $Backup))) { throw "No folder $(Split-Path $Backup)" }
$repo = [IO.Path]::GetFullPath((Join-Path $PSScriptRoot '..\..')).TrimEnd('\') + '\'
if ($Backup.StartsWith($repo, [StringComparison]::OrdinalIgnoreCase)) { throw 'Keep the backup outside the repository.' }

$text = [IO.File]::ReadAllText($KeysFile)
$block = [regex]::Match($text, '(?s)(// ZHUIN-KEYS-BEGIN\r?\n)(.*?)([ \t]*// ZHUIN-KEYS-END)')
if (-not $block.Success) { throw "No ZHUIN-KEYS block in $KeysFile" }
$keys = @([regex]::Matches($block.Groups[2].Value, '\{([1-9][0-9]*), "([0-9a-f]{128})"\}'))
$id = 1
foreach ($k in $keys) { $id = [Math]::Max($id, [int]$k.Groups[1].Value + 1) }

if (-not $Password) {
  $Password = Read-Host 'Password for the backup file (at least 12 characters)' -AsSecureString
  $again = Read-Host 'The same password again' -AsSecureString
  $plain = { param($s) (New-Object Management.Automation.PSCredential 'x', $s).GetNetworkCredential().Password }
  if ((& $plain $Password) -cne (& $plain $again)) { throw 'The passwords differ. Nothing was created.' }
}
if ($Password.Length -lt 12) { throw 'The password is too short. Nothing was created.' }

$store = 'Cert:\CurrentUser\My'
$cert = New-SelfSignedCertificate -Subject "CN=Zhuin update key $id" -KeyAlgorithm ECDSA_nistP256 -KeyUsage DigitalSignature `
  -KeyExportPolicy Exportable -CertStoreLocation $store -NotAfter (Get-Date).AddYears(30)
try {
  Export-PfxCertificate -Cert $cert -FilePath $Backup -Password $Password -CryptoAlgorithmOption AES256_SHA256 | Out-Null
  # The backup must be readable before it is relied on.
  $read = (Get-PfxData -FilePath $Backup -Password $Password).EndEntityCertificates
  if (@($read).Count -ne 1 -or $read[0].Thumbprint -ne $cert.Thumbprint) { throw 'The backup file cannot be read back.' }
} catch {
  Remove-Item "$store\$($cert.Thumbprint)" -DeleteKey -ErrorAction SilentlyContinue
  Remove-Item $Backup -ErrorAction SilentlyContinue
  throw
}
# The copy in the store comes from the backup, and cannot be exported again.
Remove-Item "$store\$($cert.Thumbprint)" -DeleteKey
$cert = Import-PfxCertificate -FilePath $Backup -CertStoreLocation $store -Password $Password

$public = [Security.Cryptography.X509Certificates.ECDsaCertificateExtensions]::GetECDsaPublicKey($cert).ExportParameters($false)
$xy = -join (($public.Q.X + $public.Q.Y) | ForEach-Object { $_.ToString('x2') })
if ($xy.Length -ne 128) { throw 'Unexpected public key.' }
$nl = if ($text.Contains("`r`n")) { "`r`n" } else { "`n" }
$lines = @($keys | ForEach-Object { "    $($_.Value)," }) + "    {$id, `"$xy`"},"
$new = $text.Substring(0, $block.Groups[2].Index) + ($lines -join $nl) + $nl + $text.Substring($block.Groups[3].Index)
[IO.File]::WriteAllText($KeysFile, $new, (New-Object Text.UTF8Encoding $false))
Write-Host "Key $id created. Backup: $Backup"
Write-Host "Copy the backup to another place (a USB drive, a password manager) and remember its password."
Write-Host "Public key added to $KeysFile"
