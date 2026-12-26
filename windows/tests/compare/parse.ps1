# Parses PowerShell files and flags syntax that Windows PowerShell 5.1 cannot read.
param([Parameter(ValueFromRemainingArguments = $true)][string[]]$Files)
$bad = 0
foreach ($f in $Files) {
    $tokens = $null; $errors = $null
    [void][System.Management.Automation.Language.Parser]::ParseFile((Resolve-Path $f).Path, [ref]$tokens, [ref]$errors)
    # Syntax that only PowerShell 7 reads: these scripts must run in Windows PowerShell 5.1.
    $seven = @($tokens | Where-Object { $_.Kind -in 'QuestionQuestion', 'QuestionQuestionEquals', 'QuestionDot', 'QuestionLBracket', 'AndAnd', 'OrOr', 'QuestionMark' -and -not ($_.Kind -eq 'QuestionMark' -and $_.Text -eq '?' -and $_.TokenFlags -band [Management.Automation.Language.TokenFlags]::CommandName) })
    $ternary = @([System.Management.Automation.Language.Parser]::ParseFile((Resolve-Path $f).Path, [ref]$null, [ref]$null).FindAll({ $args[0].GetType().Name -eq 'TernaryExpressionAst' }, $true))
    '{0}: {1} parse errors, {2} PowerShell-7-only tokens, {3} ternaries' -f $f, $errors.Count, $seven.Count, $ternary.Count
    foreach ($e in $errors) { '    line {0}: {1}' -f $e.Extent.StartLineNumber, $e.Message }
    foreach ($t in $seven) { '    line {0}: {1} ({2})' -f $t.Extent.StartLineNumber, $t.Text, $t.Kind }
    $bad += $errors.Count + $seven.Count + $ternary.Count
}
exit [int]($bad -gt 0)
