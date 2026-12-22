[CmdletBinding()]
param (
    [Parameter(Mandatory=$true, ValueFromPipeline=$true)][System.IO.FileInfo]$File,
    [Parameter(Mandatory=$true)][string]$Version,
    [Parameter(Mandatory=$false)][switch]$Dynamic,
    [Parameter(Mandatory=$false)][System.UInt32]$Threads
)

if ($Version -notin @("20b", "30", "40", "41", "50", "51")) {
	return
}

# dimhotepus: For now Shader Model 4+ targets compile the legacy (SM2/3) HLSL of stdshaders in fxc backwards compatibility mode (/Gec).
$extraArgs = @()
if ($Version -in @("40", "41", "50", "51")) {
	$extraArgs += "/Gec"
}

$fileList = $File.OpenText()
while ($null -ne ($line = $fileList.ReadLine())) {
	if ($line -match '^\s*$' -or $line -match '^\s*//') {
		continue
	}

	# ShaderCompile2 doesn't like shader model 1.x
	# It crashes on .psh/.vsh and builds _ps11/_vs11 sources as 2.0 over the real shader of the same name replacing them
	if ($line -match '\.(psh|vsh)\s*$' -or $line -match '_(ps|vs)11\.fxc') {
		continue
	}

	if ($Dynamic) {
		& "$PSScriptRoot\ShaderCompile2" @extraArgs "-dynamic" "-ver" $Version "-shaderpath" $File.DirectoryName $line
		continue
	}

	if ($Threads -ne 0) {
		& "$PSScriptRoot\ShaderCompile2" @extraArgs "-threads" $Threads "-ver" $Version "-shaderpath" $File.DirectoryName $line
		continue
	}

	& "$PSScriptRoot\ShaderCompile2" @extraArgs "-ver" $Version "-shaderpath" $File.DirectoryName $line
}
$fileList.Close()
