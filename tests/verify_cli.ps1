param(
    [Parameter(Mandatory = $true)][string]$Exe,
    [Parameter(Mandatory = $true)][string]$Vst3,
    [string]$Output = (Join-Path $env:TEMP 'zorovstviewer-cli-test'),
    [string]$LayoutContract = ''
)

$ErrorActionPreference = 'Stop'
New-Item -ItemType Directory -Force -Path $Output | Out-Null
$report = Join-Path $Output 'report.json'
$state = Join-Path $Output 'state.vst3state'
$snapshot = Join-Path $Output 'snapshot.png'
$boxEditorProof = Join-Path $Output 'box-editor.png'
$fullAudit = Join-Path $Output 'full-audit'
Remove-Item $report, $state, $snapshot, ($snapshot + '.proof.json') -Force -ErrorAction SilentlyContinue
Remove-Item $boxEditorProof -Force -ErrorAction SilentlyContinue

$headless = Start-Process -FilePath $Exe -ArgumentList @(
    ('"' + $Vst3 + '"'), '--no-window', '--diagnose',
    ('--json-report="' + $report + '"'), ('--save-state="' + $state + '"')
) -Wait -PassThru
if ($headless.ExitCode -ne 0) { throw "Headless diagnosis failed with exit code $($headless.ExitCode)" }
if ((Get-Item $report).Length -le 0) { throw 'JSON report is empty' }
if ((Get-Item $state).Length -le 0) { throw 'State file is empty' }

$capture = Start-Process -FilePath $Exe -ArgumentList @(
    ('"' + $Vst3 + '"'), ('--screenshot="' + $snapshot + '"')
) -Wait -PassThru
if ($capture.ExitCode -ne 0) { throw "Snapshot failed with exit code $($capture.ExitCode)" }
$proof = Get-Content -Raw ($snapshot + '.proof.json') | ConvertFrom-Json
if (-not $proof.visual_content_valid -or -not $proof.png_written) { throw 'Snapshot proof validation failed' }
if ($proof.width -le 1 -or $proof.height -le 1) { throw 'Snapshot dimensions are invalid' }

$editorCapture = Start-Process -FilePath $Exe -ArgumentList @(
    ('"' + $Vst3 + '"'), ('--box-editor-proof="' + $boxEditorProof + '"')
) -Wait -PassThru
if ($editorCapture.ExitCode -ne 0) { throw "Box editor proof failed with exit code $($editorCapture.ExitCode)" }
if (-not (Test-Path $boxEditorProof) -or (Get-Item $boxEditorProof).Length -le 0) { throw 'Box editor UI proof is missing' }

$invalid = Start-Process -FilePath $Exe -ArgumentList @(
    'missing-plugin.vst3', '--no-window'
) -Wait -PassThru
if ($invalid.ExitCode -eq 0) { throw 'Invalid plugin path incorrectly returned success' }

$isolatedArgs = @(('"' + $Vst3 + '"'), ('--isolated-audit="' + $fullAudit + '"'))
if ($LayoutContract) { $isolatedArgs += ('--layout-contract="' + $LayoutContract + '"') }
$isolated = Start-Process -FilePath $Exe -ArgumentList $isolatedArgs -Wait -PassThru
if ($isolated.ExitCode -notin @(0, 2, 3)) { throw "Isolated audit worker failed with exit code $($isolated.ExitCode)" }
if (-not (Test-Path (Join-Path $fullAudit 'reports/isolation.json'))) { throw 'Isolation proof is missing' }
if (-not (Test-Path (Join-Path $fullAudit 'reports/full-audit/index.html'))) { throw 'Full audit gallery is missing' }
$matrix = Get-Content -Raw (Join-Path $fullAudit 'reports/full-audit/processing_matrix.json') | ConvertFrom-Json
if ($matrix.combinations -ne 20) { throw 'Processing matrix did not run all 20 combinations' }
$logPointer = Get-Content -Raw (Join-Path $fullAudit 'reports/full-audit/persistent_log.json') | ConvertFrom-Json
if (-not (Test-Path $logPointer.history)) { throw 'Persistent plugin history is missing' }
if (-not (Test-Path (Join-Path $fullAudit 'reports/full-audit/combo_debug_overlay.png'))) { throw 'Combo-pack overlay is missing' }
$overlayProof = Get-Content -Raw (Join-Path $fullAudit 'reports/full-audit/combo_debug_overlay.json') | ConvertFrom-Json
if ($overlayProof.required_inner_box_layers -ne 5 -or $overlayProof.rendered_inner_box_layers -ne 5) { throw 'Five-layer box audit is incomplete' }
if (@($overlayProof.layers).Count -ne 5) { throw 'Box audit layer manifest does not contain five inner layers' }
if (-not $overlayProof.all_layer_colours_present) { throw 'One or more box audit colours are absent from the rendered PNG' }
foreach ($layer in $overlayProof.layers) {
    if ($layer.box_count -lt 1) { throw "Box audit layer $($layer.level) has no rendered boxes" }
    if ($layer.rendered_pixels -lt 1) { throw "Box audit layer $($layer.level) did not reach the rendered PNG" }
    if (-not (Test-Path (Join-Path $fullAudit ('reports/full-audit/' + $layer.solo_image)))) { throw "Solo proof image is missing for $($layer.level)" }
}
$boxRoot = Join-Path $fullAudit 'reports/full-audit'
foreach ($artifact in @('layout_contract.json','layout_combo_audit.json','layout_geometry.json','layout_regression.json','layout_regression_overlay.png','responsive_size_proof.json','responsive_default_overlay.png')) {
    if (-not (Test-Path (Join-Path $boxRoot $artifact))) { throw "Audit artifact is missing: $artifact" }
}
$layoutAudit = Get-Content -Raw (Join-Path $boxRoot 'layout_combo_audit.json') | ConvertFrom-Json
if ($layoutAudit.required_inner_box_layers -ne 5) { throw 'Semantic layout audit did not require all five inner layers' }
if ($LayoutContract -and -not $layoutAudit.contract_declared) { throw 'Supplied layout contract was not used as a declared semantic contract' }
if (-not (Test-Path $logPointer.layout_contract)) { throw 'Stable per-plugin layout contract is missing' }

Write-Output "PASS: report, state, $($proof.width)x$($proof.height) snapshot, visual contract editor, isolated audit, five-layer proof, responsive proof, and history created in $Output"
