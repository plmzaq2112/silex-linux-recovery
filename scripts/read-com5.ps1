$port = New-Object System.IO.Ports.SerialPort('COM5',115200,'None',8,'One')
$port.ReadTimeout = 2000
$port.NewLine = "`n"
try {
  $port.Open()
  Start-Sleep -Milliseconds 800
  $buf = $port.ReadExisting()
  if ($buf) { [Console]::WriteLine($buf) } else { [Console]::WriteLine('NO_DATA') }
} finally {
  if ($port.IsOpen) { $port.Close() }
}
