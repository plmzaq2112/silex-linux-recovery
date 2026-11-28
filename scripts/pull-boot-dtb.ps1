$outFile = "C:\Users\31806\Documents\AI_Project\Redmi_9A\silex-linux-recovery\dist\boot-current.dtb.b64"
Remove-Item $outFile -ErrorAction SilentlyContinue
$chunk = 4096
$size = 49400
$offset = 0
while ($offset -lt $size) {
  $n = [Math]::Min($chunk, $size - $offset)
  $cmd = "dd if=/tmp/boot.dtb bs=1 skip=$offset count=$n 2>/dev/null | base64 -w0; echo __END__"
  $port = New-Object System.IO.Ports.SerialPort('COM5',115200,'None',8,'One')
  $port.ReadTimeout = 3000
  $port.NewLine = "`n"
  try {
    $port.Open()
    $port.DiscardInBuffer()
    $port.WriteLine($cmd)
    Start-Sleep -Milliseconds 1500
    $buf = ""
    for ($i=0; $i -lt 20; $i++) {
      Start-Sleep -Milliseconds 200
      $buf += $port.ReadExisting()
      if ($buf -match "__END__") { break }
    }
  } finally { if ($port.IsOpen) { $port.Close() } }
  # extract base64 line - find long base64 string before __END__
  $m = [regex]::Match($buf, '(?m)([A-Za-z0-9+/=]{20,})\s*__END__')
  if (-not $m.Success) { Write-Error "Failed at offset $offset"; exit 1 }
  Add-Content -Path $outFile -Value $m.Groups[1].Value -NoNewline
  $offset += $n
  Write-Host "ok $offset / $size"
}
Write-Host "done"
