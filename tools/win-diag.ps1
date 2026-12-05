# SPDX-License-Identifier: Apache-2.0
# usbnic Windows diagnostics: read-only, no admin needed.
# Paste the whole block into PowerShell with the probe plugged in.
# The output goes to the clipboard and to $env:TEMP\probe-diag.txt.
& {
  "=== OS"
  Get-CimInstance Win32_OperatingSystem | Select-Object Caption, Version, BuildNumber | Format-List | Out-String

  "=== Device nodes"
  $devs = Get-PnpDevice -PresentOnly | Where-Object InstanceId -match 'VID_CAFE'
  foreach ($d in $devs) {
    "--- $($d.InstanceId)  [$($d.Status)] $($d.FriendlyName)"
    Get-PnpDeviceProperty -InstanceId $d.InstanceId -KeyName `
      DEVPKEY_Device_ProblemCode, DEVPKEY_Device_ProblemStatus, DEVPKEY_Device_DriverInfPath,
      DEVPKEY_Device_DriverVersion, DEVPKEY_Device_DriverProvider, DEVPKEY_Device_Service,
      DEVPKEY_Device_CompatibleIds, DEVPKEY_Device_HardwareIds, DEVPKEY_Device_InstallState `
      -ErrorAction SilentlyContinue | Format-Table KeyName, Data -AutoSize -Wrap | Out-String -Width 200
  }

  "=== Kernel-PnP events for VID_CAFE (newest first)"
  Get-WinEvent -LogName 'Microsoft-Windows-Kernel-PnP/Configuration' -MaxEvents 300 -ErrorAction SilentlyContinue |
    Where-Object Message -match 'VID_CAFE' | Select-Object -First 12 TimeCreated, Id, LevelDisplayName, Message |
    Format-List | Out-String -Width 200

  "=== System log: NCM / device setup / policy (last 2 h)"
  Get-WinEvent -FilterHashtable @{LogName = 'System'; StartTime = (Get-Date).AddHours(-2)} -ErrorAction SilentlyContinue |
    Where-Object { $_.ProviderName -match 'UsbNcm|NDIS|DeviceSetup|UserPnp|Kernel-PnP|DriverFrameworks' -or $_.Message -match 'CAFE|NCM' } |
    Select-Object -First 15 TimeCreated, ProviderName, Id, Message | Format-List | Out-String -Width 200

  "=== Device installation policy"
  foreach ($k in 'HKLM:\SOFTWARE\Policies\Microsoft\Windows\DeviceInstall\Restrictions',
                 'HKLM:\SOFTWARE\Policies\Microsoft\Windows\Network Connections') {
    "--- $k"
    if (Test-Path $k) { Get-ItemProperty $k | Out-String -Width 200 } else { "(not set)" }
  }

  "=== Network adapters"
  Get-NetAdapter -IncludeHidden -ErrorAction SilentlyContinue |
    Format-Table Name, InterfaceDescription, Status, DriverFileName -AutoSize | Out-String -Width 200
} | Tee-Object -FilePath "$env:TEMP\probe-diag.txt" | Out-Null
Get-Content "$env:TEMP\probe-diag.txt" | Set-Clipboard
"Saved to $env:TEMP\probe-diag.txt and copied to the clipboard."
