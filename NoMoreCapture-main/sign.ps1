# sign.ps1 —— 给 JiYuBlind 的 exe / 注入载荷 DLL 做 Authenticode 签名。
#
# 证书二选一：
#   PFX 文件：  $env:JYB_SIGN_PFX = "D:\certs\jygbl.pfx"
#               $env:JYB_SIGN_PASSWORD = "..."
#   证书库指纹：$env:JYB_SIGN_THUMBPRINT = "ABCDEF..."
#
# 用法：
#   powershell -ExecutionPolicy Bypass -File sign.ps1 -Path x64\Release\JiYuBlind.exe
#   powershell -ExecutionPolicy Bypass -File sign.ps1 -Path payload_out\x64\payload64.dll
#
# 构建集成：payload.vcxproj / NoMoreCapture.vcxproj 在检测到上面两个环境变量之一时，
# 会自动调用本脚本。payload DLL 必须在复制成 .bin / 嵌入 exe 之前签名，否则内嵌的
# 那一份仍然是未签名版本。
#
# 没有证书时脚本会直接报错，不会静默跳过——避免“以为签了其实没签”。

param(
    [Parameter(Mandatory = $true, Position = 0)]
    [string[]]$Path,

    [string]$Pfx = $env:JYB_SIGN_PFX,
    [string]$PfxPassword = $env:JYB_SIGN_PASSWORD,
    [string]$Thumbprint = $env:JYB_SIGN_THUMBPRINT,
    [string]$TimestampUrl = "http://timestamp.digicert.com",
    [switch]$SkipVerify
)

$ErrorActionPreference = "Stop"

function Find-SignTool {
    $cmd = Get-Command signtool.exe -ErrorAction SilentlyContinue
    if ($cmd) { return $cmd.Source }

    $roots = @()
    if (${env:ProgramFiles(x86)}) {
        $roots += (Join-Path ${env:ProgramFiles(x86)} "Windows Kits\10\bin")
    }
    if ($env:ProgramFiles) {
        $roots += (Join-Path $env:ProgramFiles "Windows Kits\10\bin")
    }

    foreach ($root in $roots) {
        if (-not (Test-Path $root)) { continue }
        $hit = Get-ChildItem -Path $root -Recurse -Filter signtool.exe -ErrorAction SilentlyContinue |
               Where-Object { $_.FullName -match '\\x64\\signtool\.exe$' } |
               Sort-Object FullName -Descending |
               Select-Object -First 1
        if ($hit) { return $hit.FullName }
    }
    throw "找不到 signtool.exe：请安装 Windows SDK，或在 VS 开发者命令提示符里运行。"
}

$signTool = Find-SignTool

$files = @($Path | Where-Object { $_ } | ForEach-Object {
    (Resolve-Path -LiteralPath $_ -ErrorAction Stop).Path
})
if ($files.Count -eq 0) {
    throw "没有可签名的文件。"
}

if ($Pfx) {
    if (-not (Test-Path -LiteralPath $Pfx)) { throw "PFX 不存在：$Pfx" }
    $certArgs = @("/f", (Resolve-Path -LiteralPath $Pfx).Path)
    if ($PfxPassword) { $certArgs += @("/p", $PfxPassword) }
} elseif ($Thumbprint) {
    $certArgs = @("/sha1", ($Thumbprint -replace '\s', ''))
} else {
    throw "未配置签名证书：设置 JYB_SIGN_PFX（可选 JYB_SIGN_PASSWORD），或 JYB_SIGN_THUMBPRINT。"
}

$common = @("sign", "/fd", "SHA256", "/td", "SHA256", "/tr", $TimestampUrl, "/v")

foreach ($file in $files) {
    Write-Host "==> 签名 $file"
    & $signTool @common @certArgs $file
    if ($LASTEXITCODE -ne 0) {
        throw "签名失败：$file（signtool exit $LASTEXITCODE）"
    }

    if (-not $SkipVerify) {
        & $signTool verify /pa $file | Out-Null
        if ($LASTEXITCODE -ne 0) {
            throw "验签失败：$file（自签名测试证书可加 -SkipVerify）"
        }
    }
    Write-Host "    OK"
}

Write-Host "全部签名完成：$($files.Count) 个文件"
