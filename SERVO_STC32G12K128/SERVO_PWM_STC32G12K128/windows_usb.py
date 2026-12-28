"""Windows 10+ USB discovery for the STC32G12K128. No driver replacement."""

import ctypes as ct
from ctypes import wintypes as wt
import re
import time
from uuid import UUID


def _key(guid, pid):
    # DEVPROPKEY is {GUID fmtid; DWORD pid;} in devpkey.h.
    return UUID(guid).bytes_le + pid.to_bytes(4, "little")


_INSTANCE = _key("78c34fc8-104a-4aca-9ea4-524d52996e57", 256)
_LOCATION = _key("a45c254e-df1c-4efd-8020-67d146a850e0", 37)


def _property(fn, target, key):
    kind = wt.DWORD()
    value = ct.create_unicode_buffer(4096)
    length = wt.DWORD(ct.sizeof(value))
    if fn(target, key, ct.byref(kind), value, ct.byref(length), 0):
        return ""
    return value.value  # First location from the multi-string.


def usb_location(path, usb_id):
    """Return the physical USB device's full PCI/root/hub path, ignoring child interfaces."""
    cfg = ct.windll.cfgmgr32
    device = _property(cfg.CM_Get_Device_Interface_PropertyW, path, _INSTANCE)
    return instance_location(device, usb_id)


def instance_location(device, usb_id):
    cfg = ct.windll.cfgmgr32
    node = wt.DWORD()
    if not device or cfg.CM_Locate_DevNodeW(ct.byref(node), device, 0):
        return ""
    prefix = "USB\\VID_%04X&PID_%04X\\" % usb_id
    for _ in range(6):
        identity = _property(cfg.CM_Get_DevNode_PropertyW, node, _INSTANCE).upper()
        if identity.startswith(prefix):
            return _property(cfg.CM_Get_DevNode_PropertyW, node, _LOCATION).upper()
        parent = wt.DWORD()
        if cfg.CM_Get_Parent(ct.byref(parent), node, 0):
            break
        node = parent
    return ""


def cdc_ports(usb_id):
    """Only present COM interfaces whose Windows instance ID matches the STC CDC."""
    import winreg
    from serial.tools.list_ports import comports
    ports = {p.device.upper(): "" for p in comports()
             if (p.vid, p.pid) == usb_id and re.fullmatch(r"COM[1-9][0-9]*", p.device, re.I)}
    if not ports:
        return ports
    # Look up the USB instance of each present COM device. Phantom serial
    # ports may reuse COM numbers, so also require a live Configuration Manager node.
    prefix = "VID_%04X&PID_%04X" % usb_id
    with winreg.OpenKey(winreg.HKEY_LOCAL_MACHINE, r"SYSTEM\CurrentControlSet\Enum\USB") as root:
        for i in range(winreg.QueryInfoKey(root)[0]):
            model = winreg.EnumKey(root, i)
            if model.upper() != prefix and not model.upper().startswith(prefix + "&MI_"):
                continue
            with winreg.OpenKey(root, model) as group:
                for j in range(winreg.QueryInfoKey(group)[0]):
                    serial = winreg.EnumKey(group, j)
                    try:
                        with winreg.OpenKey(group, serial + r"\Device Parameters") as key:
                            port = winreg.QueryValueEx(key, "PortName")[0].upper()
                    except OSError:
                        continue
                    if port in ports:
                        instance = "\\".join(("USB", model, serial))
                        ports[port] = instance_location(instance, usb_id) or ports[port]
    return ports


def wait_for_writer(port, hid, timeout):
    import stc
    target = cdc_ports(stc.CDC_USB_ID).get(port.upper())
    if not target:
        raise ValueError("无法确认 STC 串口的 USB 位置。请按住 SW1 重新上电，改用 USB Writer")
    stc.cdc_isp(port)
    end = time.monotonic() + timeout
    while time.monotonic() < end:
        devices = [dev for dev in hid.enumerate(*stc.USB_ID)
                   if usb_location(dev["path"].decode("utf-8"), stc.USB_ID) == target]
        if devices:
            return devices
        time.sleep(0.15)
    raise ValueError(f"{port} 未在同一 USB 位置切换至下载模式。请用 SW1 重新上电")


def writer_report_size(path):
    """Windows WriteFile expects exactly OutputReportByteLength, including report ID."""
    kernel = ct.windll.kernel32
    hid = ct.windll.hid
    open_device = kernel.CreateFileW
    open_device.restype = wt.HANDLE
    handle = open_device(path, 0, 3, None, 3, 0, None)  # Query only, share read/write.
    if handle == wt.HANDLE(-1).value:
        raise OSError("无法打开 USB Writer 获取 HID 报告大小")
    data = ct.c_void_p()
    try:
        hid.HidD_GetPreparsedData.restype = ct.c_ubyte
        if not hid.HidD_GetPreparsedData(wt.HANDLE(handle), ct.byref(data)):
            raise OSError("无法读取 USB Writer HID 描述符")
        # HIDP_CAPS starts with Usage, UsagePage, Input/OutputReportByteLength.
        caps = (ct.c_ushort * 32)()
        if hid.HidP_GetCaps(data, ct.byref(caps)) != 0x00110000 or caps[3] not in (65, 129):
            raise ValueError("USB Writer 的 HID 报告长度不受支持")
        return caps[3] - 1
    finally:
        if data.value:
            hid.HidD_FreePreparsedData(data)
        kernel.CloseHandle(wt.HANDLE(handle))


def write_reports(handle, frame, size):
    """A 64-byte programming payload plus framing spans two 64-byte USB packets."""
    for offset in range(1, len(frame), size):
        report = b"\0" + frame[offset:offset + size].ljust(size, b"\0")
        if handle.write(report) != len(report):
            raise ValueError("Windows HID 报告发送不完整")
