# Windows checklist (T1–T11)

A manual run on a Windows 10 (2004+) or 11 PC as a **normal user**. Do it per release, and after any change the host can see on USB (IDs, `bcdDevice`, strings, descriptors, NTB profiles, addressing). The release gate is a **managed** PC (endpoint security, VPN). A home PC result doesn't count for that.

Phase 2 image: `probe`, names `probe.usb` and `probe-xxxx.local` (`xxxx` = last four hex digits of the USB serial number / UID). The address is per device, a `/30` from the chip ID: the PC's adapter gets `10.2xx.yyy.2`, the device is `10.2xx.yyy.1` (shown on the page and in `Get-NetIPAddress` below). USB strings: manufacturer `usbnic`, product `usbnic probe`, network interface `probe network` (Windows shows the adapter as "usbnic probe network").

## Before plugging in

Note the OS build, the security software and the VPN client in general terms (the page has fields for them).

## Steps

Plug the device in and wait for the LED to turn green (lease given). **The first plug of a new or renamed device on a PC takes about 30 s** before the lease (Windows' one-time device setup; every later plug is immediate): wait a minute before judging the LED. Then run in PowerShell:

```powershell
# T1/T2: enumeration and in-box driver
Get-PnpDevice -PresentOnly | ? InstanceId -match 'VID_CAFE' | ft Status,Class,FriendlyName,InstanceId
Get-NetAdapter | ? DriverFileName -eq 'UsbNcm.sys' | fl Name,InterfaceDescription,DriverFileName,Status

# T4/T5: address, default route unchanged (the adapter is found by its driver)
$a = @(Get-NetAdapter | ? DriverFileName -eq 'UsbNcm.sys')
if ($a.Count -ne 1) { throw "expected one UsbNcm adapter, found $($a.Count): is the device plugged in and green? (unplug other USB-NCM devices)" }
$a = $a[0].Name
Get-NetIPAddress -InterfaceAlias $a -AddressFamily IPv4
Get-NetRoute -DestinationPrefix 0.0.0.0/0 | ft ifAlias,NextHop,RouteMetric

# T6/T8: reachability and names (device = the adapter's address with .1 at the end)
$dev = (Get-NetIPAddress -InterfaceAlias $a -AddressFamily IPv4).IPAddress -replace '\.2$', '.1'
Test-NetConnection $dev -Port 80
Resolve-DnsName probe.usb -Type A
Resolve-DnsName probe-xxxx.local -Type A
```

Open in **Edge and Chrome**: `http://<device address>/`, `http://probe.usb/`, `http://probe-xxxx.local/`. On the probe page, run the download test (4096 KB) and the upload test. Then open the system page (the gear at the top right, or `/system`) and run the CSRF self-test (click it twice). Back on the probe page, fill in the Results box and press **Copy results as JSON** (it includes the CSRF result from the system page).

If anything fails, also run `tools/win-diag.ps1` (read-only, no admin; paste it into PowerShell). If the network never came up, plug the device into a Linux PC afterwards and save `http://probe.usb/api/bb1.txt` or `http://<device address>/api/bb1.txt` (the flight recorder of the Windows session; on Linux, `ip -4 addr` shows the PC's `.2` address).

| ID | Check | Pass when |
|---|---|---|
| T1 | Enumeration | device appears, no prompt, no admin request |
| T2 | Driver | adapter uses `UsbNcm.sys` (in-box), status Up |
| T3 | Endpoint security | no block, no popup (note any) |
| T4 | DHCP | adapter has `10.2xx.yyy.2/30` within seconds |
| T5 | Routes/DNS safety | default route unchanged; internet and VPN still work while plugged in and after unplug (a VPN "reconnecting" message on plug/unplug is expected, see windows-notes.md §5) |
| T6 | HTTP by IP | page loads in both browsers |
| T7 | Proxy | system page, "How this page was reached": proxy check pass (nonce matched) |
| T8 | Names | `probe.usb` and `probe-xxxx.local` resolve and load |
| T9 | Throughput | download ≥ 450 KiB/s with CRC OK, upload ≥ 400 KB/s (typical: 480–700 KiB/s down, 500 KB/s up; the page uses the same thresholds) |
| T10 | CSRF | self-test on the system page PASS, also on the second click |
| T11 | DNS leakage | system page, Diagnostics, "DNS queries for other names" lists foreign lookups, all answered REFUSED; nothing forwarded |

Report the JSON, the PowerShell output and any popups. Do not attach logs that name internal hosts or domains to public issues; summarise them instead.
