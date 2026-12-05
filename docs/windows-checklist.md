# Windows checklist (T1–T11)

A manual run on a Windows 10 (2004+) or 11 PC as a **normal user**. Do it per release, and after any change the host can see on USB (IDs, strings, descriptors, NTB profiles, addressing). The release gate is a **managed** PC (endpoint security, VPN). A home PC result doesn't count for that.

Phase 1 image: `probe`, device `192.168.7.1`, names `probe.usb` and `fpga-probe-xxxx.local` (`xxxx` = last four hex digits of the USB serial number / UID).

## Before plugging in

Note the OS build, the security software and the VPN client in general terms (the page has fields for them).

## Steps

Plug the device in and wait for the LED to turn green (lease given). Then run in PowerShell:

```powershell
# T1/T2: enumeration and in-box driver
Get-PnpDevice -PresentOnly | ? InstanceId -match 'VID_CAFE' | ft Status,Class,FriendlyName,InstanceId
Get-NetAdapter | ? InterfaceDescription -match 'NCM|USB' | fl Name,InterfaceDescription,DriverFileName,Status

# T4/T5: address, default route unchanged
$a = (Get-NetAdapter | ? InterfaceDescription -match 'NCM').Name
Get-NetIPAddress -InterfaceAlias $a -AddressFamily IPv4
Get-NetRoute -DestinationPrefix 0.0.0.0/0 | ft ifAlias,NextHop,RouteMetric

# T6/T8: reachability and names
Test-NetConnection 192.168.7.1 -Port 80
Resolve-DnsName probe.usb -Type A
Resolve-DnsName fpga-probe-xxxx.local -Type A
```

Open in **Edge and Chrome**: `http://192.168.7.1/`, `http://probe.usb/`, `http://fpga-probe-xxxx.local/`. On the page, run the download test (4096 KB), the upload test and the CSRF self-test (click it twice). Fill in the Results box and press **Copy results as JSON**.

If anything fails, also run `tools/win-diag.ps1` (read-only, no admin; paste it into PowerShell). If the network never came up, plug the device into a Linux PC afterwards and save `http://192.168.7.1/api/bb1.txt` (the flight recorder of the Windows session).

| ID | Check | Pass when |
|---|---|---|
| T1 | Enumeration | device appears, no prompt, no admin request |
| T2 | Driver | adapter uses `UsbNcm.sys` (in-box), status Up |
| T3 | Endpoint security | no block, no popup (note any) |
| T4 | DHCP | adapter has `192.168.7.2` within seconds |
| T5 | Routes/DNS safety | default route unchanged; internet and VPN still work while plugged in and after unplug (a VPN "reconnecting" message on plug/unplug is expected, see windows-notes.md §5) |
| T6 | HTTP by IP | page loads in both browsers |
| T7 | Proxy | page shows the nonce check as matched |
| T8 | Names | `probe.usb` and `fpga-probe-xxxx.local` resolve and load |
| T9 | Throughput | download ≥ 450 KiB/s with CRC OK, upload ≥ 400 KB/s (typical: 500–700 KiB/s down, 500 KB/s up; the page labels a download under 500 KiB/s FAIL, which is too strict, so judge by this table) |
| T10 | CSRF | self-test PASS, also on the second click |
| T11 | DNS leakage | "DNS queries for other names" on the page lists foreign lookups, all answered REFUSED; nothing forwarded |

Report the JSON, the PowerShell output and any popups. Do not attach logs that name internal hosts or domains to public issues; summarise them instead.
