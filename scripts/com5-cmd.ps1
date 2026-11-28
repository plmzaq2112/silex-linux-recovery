param([Parameter(Mandatory=$true)][string]$Cmd, [int]$WaitMs=1500)
$port = New-Object System.IO.Ports.SerialPort('COM5',115200,'None',8,'One')
$port.ReadTimeout = 3000
$port.NewLine = "`n"
try {
  $port.Open()
  $port.DiscardInBuffer()
  $port.WriteLine($Cmd)
  Start-Sleep -Milliseconds $WaitMs
  $out = $port.ReadExisting()
  [Console]::WriteLine($out)
} finally {
  if ($port.IsOpen) { $port.Close() }
}
