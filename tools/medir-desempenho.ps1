<#
PTZ Studio para OBS - medição do OBS Studio no PC da transmissão.

Mede o processo do OBS (obs64.exe) por alguns segundos: CPU, memória, GPU e quantidade de threads.
Cada execução vira uma linha em "medicoes-ptz.csv" (abre no Excel), e no fim aparece a
comparação percentual com o cenário "sem plug-in".

Como usar (PowerShell, na pasta deste arquivo):
    powershell -ExecutionPolicy Bypass -File .\medir-desempenho.ps1 -Cenario "1 - OBS sem plug-in"
    powershell -ExecutionPolicy Bypass -File .\medir-desempenho.ps1 -Cenario "2 - Plug-in, painel fechado"
    ... (um cenário de cada vez, com o OBS aberto e a mesma cena/fontes em todos)

Opções: -Segundos 60 (padrão)  -Arquivo caminho\do\arquivo.csv
#>
param(
    [Parameter(Mandatory = $true)][string]$Cenario,
    [int]$Segundos = 60,
    [string]$Arquivo = (Join-Path $PSScriptRoot 'medicoes-ptz.csv'),
    [string]$Processo = 'obs64'
)

$ErrorActionPreference = 'Stop'
$proc = Get-Process $Processo -ErrorAction SilentlyContinue | Select-Object -First 1
if (-not $proc) {
    Write-Host 'O OBS Studio (obs64.exe) não está aberto. Abra o OBS e rode de novo.' -ForegroundColor Red
    exit 1
}
$obsPid = $proc.Id
$nucleos = [Environment]::ProcessorCount
Write-Host ("Medindo '{0}' por {1} s (OBS pid {2}, {3} núcleos lógicos). Não mexa no PC..." -f $Cenario, $Segundos, $obsPid, $nucleos)

function Ler-Gpu([int]$id) {
    # Classe WMI (nome igual em qualquer idioma do Windows): soma dos motores 3D da GPU usados pelo OBS.
    try {
        $s = Get-CimInstance Win32_PerfFormattedData_GPUPerformanceCounters_GPUEngine -ErrorAction Stop |
            Where-Object { $_.Name -like "pid_$($id)_*engtype_3D" } |
            Measure-Object -Property UtilizationPercentage -Sum
        return [double]$s.Sum
    } catch { return $null }
}

$cpu = New-Object System.Collections.Generic.List[double]
$ram = New-Object System.Collections.Generic.List[double]
$priv = New-Object System.Collections.Generic.List[double]
$thr = New-Object System.Collections.Generic.List[double]
$gpu = New-Object System.Collections.Generic.List[double]

$prevCpu = $proc.TotalProcessorTime.TotalSeconds
$prevT = Get-Date
$fim = (Get-Date).AddSeconds($Segundos)
while ((Get-Date) -lt $fim) {
    Start-Sleep -Milliseconds 1000
    $p = Get-Process -Id $obsPid -ErrorAction SilentlyContinue
    if (-not $p) { Write-Host 'O OBS foi fechado durante a medição.' -ForegroundColor Red; break }
    $agora = Get-Date
    $c = $p.TotalProcessorTime.TotalSeconds
    $cpu.Add((($c - $prevCpu) / ($agora - $prevT).TotalSeconds) / $nucleos * 100)
    $prevCpu = $c
    $prevT = $agora
    $ram.Add($p.WorkingSet64 / 1MB)
    $priv.Add($p.PrivateMemorySize64 / 1MB)
    $thr.Add($p.Threads.Count)
    $g = Ler-Gpu $obsPid
    if ($null -ne $g) { $gpu.Add($g) }
}

function Media($l) { if ($l.Count -gt 0) { ($l | Measure-Object -Average).Average } else { [double]::NaN } }
function Pico($l) { if ($l.Count -gt 0) { ($l | Measure-Object -Maximum).Maximum } else { [double]::NaN } }
$inv = [Globalization.CultureInfo]::InvariantCulture
function F($v, $d = 2) { if ([double]::IsNaN([double]$v)) { '' } else { ([double]$v).ToString("F$d", $inv) } }

$linha = [pscustomobject][ordered]@{
    Data            = (Get-Date).ToString('yyyy-MM-dd HH:mm')
    Cenario         = $Cenario
    Segundos        = $cpu.Count
    CPU_media_pct   = F (Media $cpu) 3
    CPU_pico_pct    = F (Pico $cpu) 3
    RAM_media_MB    = F (Media $ram) 1
    RAM_privada_MB  = F (Media $priv) 1
    GPU_3D_media_pct = F (Media $gpu) 2
    Threads_media   = F (Media $thr) 0
}
$linha | Export-Csv -Path $Arquivo -Append -NoTypeInformation -Encoding UTF8 -Delimiter ';'
Write-Host ''
Write-Host ('Gravado em {0}' -f $Arquivo) -ForegroundColor Green

# Comparação com o cenário sem plug-in (ou com o primeiro cenário medido)
$todas = @(Import-Csv -Path $Arquivo -Delimiter ';')
$base = $todas | Where-Object { $_.Cenario -match 'sem plug' } | Select-Object -Last 1
if (-not $base) { $base = $todas[0] }
function Num($s) { if ([string]::IsNullOrEmpty($s)) { [double]::NaN } else { [double]::Parse($s, $inv) } }
function Dif($v, $b) {
    $v = Num $v; $b = Num $b
    if ([double]::IsNaN($v) -or [double]::IsNaN($b)) { return '' }
    $txt = ($v - $b).ToString('+0.000;-0.000;0.000', $inv)
    if ($b -ne 0) { $txt += ' (' + (($v - $b) / $b * 100).ToString('+0.0;-0.0;0.0', $inv) + '%)' }
    return $txt
}
Write-Host ''
Write-Host ("Comparação com: {0}" -f $base.Cenario) -ForegroundColor Cyan
$todas | ForEach-Object {
    [pscustomobject][ordered]@{
        Cenario       = $_.Cenario
        'CPU %'       = $_.CPU_media_pct
        'Dif. CPU'    = Dif $_.CPU_media_pct $base.CPU_media_pct
        'RAM MB'      = $_.RAM_media_MB
        'Dif. RAM'    = Dif $_.RAM_media_MB $base.RAM_media_MB
        'GPU %'       = $_.GPU_3D_media_pct
        'Dif. GPU'    = Dif $_.GPU_3D_media_pct $base.GPU_3D_media_pct
        Threads       = $_.Threads_media
    }
} | Format-Table -AutoSize
Write-Host 'Anote também no OBS (Docks > Estatísticas): tempo médio de renderização, quadros perdidos por'
Write-Host 'atraso de renderização e quadros pulados por atraso de codificação.'
