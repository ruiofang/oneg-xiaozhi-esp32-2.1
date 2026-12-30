"""ONE-G UART over Ubuntu BlueZ. A session owns one selected peripheral only."""
import asyncio
from contextlib import suppress
import re
from time import monotonic

from dbus_fast import BusType, DBusError, Message, MessageType, Variant
from dbus_fast.aio import MessageBus
from dbus_fast.service import ServiceInterface, method


DEVICE = 'org.bluez.Device1'
ADAPTER = 'org.bluez.Adapter1'
CHAR = 'org.bluez.GattCharacteristic1'
SERVICE = 'org.bluez.GattService1'
AGENT = 'org.bluez.AgentManager1'
AGENT_PATH = '/com/oneg/Pairing'
PROPS = 'org.freedesktop.DBus.Properties'
NUS = '6e400001-b5a3-f393-e0a9-e50e24dcca9e'
RX = NUS.replace('0001-', '0002-')
TX = NUS.replace('0001-', '0003-')
NAME = re.compile(r'ONE-G-[A-F0-9]{4}')
CFG = re.compile(r'CFG [PLRVBIH]{4} (0|[1-9][0-9]?|100)')
PIN = re.compile(r'[1-9][0-9]{5}')


class ConnectionProblem(Exception):
    """Safe to display in the local control page."""


class BluezProblem(ConnectionProblem):
    def __init__(self, member, name):
        self.name = name.rsplit('.', 1)[-1]
        hint = {
            'NotReady': '请打开 Ubuntu 蓝牙开关',
            'ServiceUnknown': '系统蓝牙服务未运行，请检查 bluetooth 服务',
            'AccessDenied': '当前用户无权使用系统蓝牙，请在桌面普通用户会话中运行',
            'NotAuthorized': '请检查蓝牙权限，关闭占用本机蓝牙的其他程序',
            'AuthenticationFailed': '配对失败，请核对六位控制码和主控版本。若系统留有旧配对，仅忽略这台 ONE-G 后重新扫描',
            'AuthenticationCanceled': '配对已取消，请断开其他客户端后重新扫描',
            'AuthenticationRejected': '配对被拒绝，请核对控制码并重新扫描',
            'AuthenticationTimeout': '配对超时，请确认设备在附近并正常联网',
            'AlreadyExists': '系统中已有旧配对，请在蓝牙设置中仅忽略这台 ONE-G 后再扫描',
            'InProgress': '系统正在处理另一条蓝牙请求，请稍后重试',
            'DoesNotExist': '设备已不在附近，请重新扫描',
            'UnknownObject': '蓝牙设备已离开，请重新扫描',
            'NotConnected': '蓝牙连接已中断，请重新扫描',
        }.get(self.name, '请断开手机等其他客户端，核对主控的蓝牙模式后重新扫描')
        super().__init__(f'{hint}（{member} · {self.name}）')


def prop(d, key, default=None):
    return d[key].value if key in d else default


def match_device(props):
    name = prop(props, 'Name', '')
    addr = prop(props, 'Address', '').replace(':', '').upper()
    return (NAME.fullmatch(name) and addr.endswith(name[-4:]) and
            NUS in prop(props, 'UUIDs', []) and prop(props, 'AddressType') == 'public')


class OneGAgent(ServiceInterface):
    """Not the default desktop agent. Never accept Just Works or an unrelated PIN request."""
    def __init__(self, path, pin):
        super().__init__('org.bluez.Agent1')
        self.path = path
        self.pin = pin

    @staticmethod
    def reject():
        raise DBusError('org.bluez.Error.Rejected', 'Expected ONE-G passkey entry')

    @method()
    def RequestPasskey(self, device: 'o') -> 'u':
        if self.path != device or self.pin is None:
            self.reject()
        value, self.pin = self.pin, None
        return int(value)

    @method()
    def AuthorizeService(self, device: 'o', uuid: 's'):
        if device != self.path or uuid.lower() != NUS:
            self.reject()

    @method()
    def RequestConfirmation(self, device: 'o', passkey: 'u'):
        self.reject()

    @method()
    def RequestAuthorization(self, device: 'o'):
        self.reject()

    @method()
    def RequestPinCode(self, device: 'o') -> 's':
        self.reject()

    @method()
    def Release(self):
        self.pin = None

    @method()
    def Cancel(self):
        self.pin = None


class Radio:
    def __init__(self, status=lambda message: None):
        self.status = status
        self.bus = None
        self.candidates = {}
        self.path = self.tx = self.rx = ''
        self.registered = self.started = self.notifying = False
        self.lost = asyncio.Event()
        self.ready = False
        self.answer = None
        self.agent = None
        self.seen = set()

    async def open(self):
        try:
            self.bus = await asyncio.wait_for(MessageBus(bus_type=BusType.SYSTEM).connect(), 5)
            self.bus.add_message_handler(self.on_message)
            for interface in [PROPS, 'org.freedesktop.DBus.ObjectManager']:
                rule = f"type='signal',sender='org.bluez',interface='{interface}'"
                result = await self.bus.call(Message(destination='org.freedesktop.DBus',
                    path='/org/freedesktop/DBus', interface='org.freedesktop.DBus',
                    member='AddMatch', signature='s', body=[rule]))
                if result.message_type == MessageType.ERROR:
                    raise BluezProblem('AddMatch', result.error_name)
        except (OSError, asyncio.TimeoutError, EOFError) as exc:
            raise ConnectionProblem('无法访问 Ubuntu 系统蓝牙，请检查 BlueZ 服务和桌面权限') from exc

    async def call(self, path, interface, member, sig='', body=None, timeout=6):
        message = Message(destination='org.bluez', path=path, interface=interface,
                          member=member, signature=sig, body=body or [])
        try:
            result = await asyncio.wait_for(self.bus.call(message), timeout)
        except asyncio.TimeoutError as exc:
            raise ConnectionProblem(f'蓝牙请求超时（{member}），请检查主控后重试') from exc
        if result.message_type == MessageType.ERROR:
            raise BluezProblem(member, result.error_name)
        return result.body[0] if result.body else None

    async def objects(self):
        return await self.call('/', 'org.freedesktop.DBus.ObjectManager', 'GetManagedObjects')

    def on_message(self, msg):
        if msg.message_type != MessageType.SIGNAL:
            return
        if msg.member == 'InterfacesAdded' and DEVICE in msg.body[1]:
            self.seen.add(msg.body[0])
        elif msg.member == 'InterfacesRemoved' and msg.body[0] == self.path and DEVICE in msg.body[1]:
            self.dropped()
        elif msg.interface == PROPS and msg.member == 'PropertiesChanged':
            iface, fields, _ = msg.body
            if iface == DEVICE:
                if 'RSSI' in fields or 'ManufacturerData' in fields or 'ServiceData' in fields:
                    self.seen.add(msg.path)
                if msg.path == self.path and prop(fields, 'Connected') is False:
                    self.dropped()
            if (self.tx and msg.path == self.tx and iface == CHAR and 'Value' in fields and
                    self.answer and not self.answer.done()):
                text = bytes(prop(fields, 'Value')).decode('ascii', errors='replace').strip()
                if text.startswith('ERR ') or self.accepts(text):
                    self.answer.set_result(text)

    def dropped(self):
        self.ready = False
        self.lost.set()
        if self.answer and not self.answer.done():
            self.answer.cancel()

    async def scan(self, name=None, seconds=5):
        if self.started:
            raise ConnectionProblem('请先断开连接再扫描')
        objects = await self.objects()
        adapters = [p for p, o in objects.items() if ADAPTER in o and prop(o[ADAPTER], 'Powered')]
        if not adapters:
            raise ConnectionProblem('没有已开启的蓝牙适配器，请打开 Ubuntu 蓝牙')
        self.candidates.clear()
        self.seen.clear()
        self.status('正在搜索附近的 ONE-G…')
        adapter = adapters[0]
        await self.call(adapter, ADAPTER, 'SetDiscoveryFilter', 'a{sv}', [{
            'Transport': Variant('s','le'), 'UUIDs': Variant('as',[NUS]),
            'DuplicateData': Variant('b', True)}])
        await self.call(adapter, ADAPTER, 'StartDiscovery')
        try:
            until = monotonic() + seconds
            while True:
                await asyncio.sleep(0.45)
                for path, obj in (await self.objects()).items():
                    d = obj.get(DEVICE, {})
                    if (not path.startswith(adapter + '/') or not match_device(d) or
                            prop(d, 'Connected') or (path not in self.seen and 'RSSI' not in d)):
                        continue
                    target = prop(d, 'Name')
                    if name and target != name:
                        continue
                    self.candidates[path] = (target, prop(d, 'Address'))
                if monotonic() >= until or (name and self.candidates):
                    break
        finally:
            with suppress(Exception):
                await self.call(adapter, ADAPTER, 'StopDiscovery', timeout=3)
        if not self.candidates:
            raise ConnectionProblem('未收到 ONE-G 串口广播。请在主控选蓝牙并联网待机，断开手机后重新扫描')
        return [{'id': str(i), 'name': n, 'address': a}
                for i, (n, a) in enumerate(self.candidates.values())]

    async def connect(self, choice, pin):
        if self.started or self.path or not PIN.fullmatch(pin):
            raise ConnectionProblem('请先选设备，输入六位控制码')
        matches = [item for idx,item in enumerate(self.candidates.items()) if str(idx) == choice]
        if len(matches) != 1:
            raise ConnectionProblem('设备列表已变化，请重新扫描')
        path, (name, address) = matches[0]
        d = (await self.objects()).get(path, {}).get(DEVICE, {})
        if not match_device(d) or (prop(d, 'Name'),prop(d, 'Address')) != (name, address):
            raise ConnectionProblem('未找到选中的 ONE-G，请重新扫描')
        if prop(d, 'Connected'):
            raise ConnectionProblem('设备已被其他程序连接，请先断开原连接')
        self.path = path
        self.lost.clear()
        self.agent = OneGAgent(path, pin)
        self.bus.export(AGENT_PATH, self.agent)
        await self.call('/org/bluez', AGENT, 'RegisterAgent', 'os', [AGENT_PATH,'KeyboardOnly'])
        self.registered = True
        self.started = True
        paired = prop(d, 'Paired', False)
        self.status(('正在连接 ' if paired else '正在配对 ')+name)
        await self.call(path, DEVICE, 'Connect' if paired else 'Pair', timeout=26)
        self.agent.pin = None
        self.status('正在查找 BLE 串口…')
        for _ in range(70):
            objs = await self.objects()
            props = objs.get(path, {}).get(DEVICE, {})
            if self.lost.is_set() or not prop(props,'Connected'):
                raise ConnectionProblem('蓝牙连接已断开，请检查控制码和主控版本')
            if prop(props,'ServicesResolved'):
                break
            await asyncio.sleep(.12)
        else:
            raise ConnectionProblem('蓝牙服务发现超时，请重新扫描')
        services = [p for p,o in objs.items() if p.startswith(path+'/') and
                    prop(o.get(SERVICE,{}),'UUID') == NUS]
        if len(services) != 1:
            raise ConnectionProblem('未找到 ONE-G BLE 串口服务，请核对主控版本')
        chars = {prop(o[CHAR],'UUID'):p for p,o in objs.items() if CHAR in o
                 and p.startswith(services[0]+'/') and prop(o[CHAR],'Service') == services[0]}
        self.tx, self.rx = chars.get(TX), chars.get(RX)
        if (not self.tx or not self.rx or 'notify' not in prop(objs[self.tx][CHAR],'Flags',[]) or
                'write' not in prop(objs[self.rx][CHAR],'Flags',[])):
            raise ConnectionProblem('串口特征不完整，请检查设备型号或固件')
        self.status('正在订阅回执并读取通道配置…')
        await self.call(self.tx, CHAR, 'StartNotify')
        self.notifying = True
        self.ready = True
        config = await self.command('CFG')
        if not CFG.fullmatch(config):
            raise ConnectionProblem('设备配置回复格式错误')
        return {'name':name, 'config':config}

    async def command(self, command):
        if not self.ready or self.lost.is_set() or self.answer is not None:
            raise ConnectionProblem('蓝牙忙或已断开')
        if not re.fullmatch(r'[A-Za-z0-9 -]{1,20}', command):
            raise ConnectionProblem('指令格式错误')
        op = command.split(' ',1)[0]
        if op not in ('CFG','S','D','V','M','H','I','A','L','T','SPEED'):
            raise ConnectionProblem('不支持这条指令')
        expected = 'OK '+(command if op == 'SPEED' else op)
        def accepts(text):
            if op == 'CFG':
                return bool(CFG.fullmatch(text))
            if op == 'I':
                return text in (command+' 0',command+' 1')
            return text == expected
        self.accepts = accepts
        self.answer = asyncio.get_running_loop().create_future()
        async def write_and_confirm():
            await self.call(self.rx,CHAR,'WriteValue','aya{sv}',
                            [command.encode('ascii'),{'type':Variant('s','request')}])
            return await self.answer
        try:
            # BlueZ can deliver the notification before WriteValue returns.
            # On ambiguity close the session, never retry a motion.
            return await asyncio.wait_for(write_and_confirm(), 5 if op=='CFG' else 2)
        except asyncio.CancelledError:
            if self.lost.is_set():
                raise ConnectionProblem('蓝牙连接中断') from None
            raise
        except asyncio.TimeoutError as exc:
            self.ready = False
            raise ConnectionProblem('蓝牙未确认，请核对车辆状态后重新连接') from exc
        finally:
            self.answer.cancel()
            self.answer = None

    async def close(self):
        self.ready = False
        if not self.bus:
            return
        if self.agent:
            self.agent.pin = None
        if self.notifying:
            with suppress(Exception):
                await self.call(self.tx,CHAR,'StopNotify',timeout=2)
        if self.started and not self.lost.is_set():
            # Only release the connection this application requested.
            with suppress(Exception):
                await self.call(self.path,DEVICE,'Disconnect',timeout=4)
        if self.registered:
            with suppress(Exception):
                await self.call('/org/bluez',AGENT,'UnregisterAgent','o',[AGENT_PATH],timeout=2)
        self.bus.disconnect()
        self.bus = None

