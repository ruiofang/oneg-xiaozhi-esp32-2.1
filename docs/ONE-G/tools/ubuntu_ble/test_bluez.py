"""Offline tests. Substitute only the bus, keep the actual agent and RPCs."""
import asyncio
from types import SimpleNamespace
import time
import unittest

from aiohttp import ClientSession, WSServerHandshakeError
from dbus_fast import DBusError, MessageType, Variant

from one_g_bluez import ADAPTER, DEVICE, CHAR, SERVICE, NUS, RX, TX, PROPS, OneGAgent, Radio, ConnectionProblem
from ubuntu_ble import Controller

AD = '/org/bluez/hci0'
DEV = AD + '/dev_11_22_33_44_AB_CD'
SVC = DEV + '/service01'
NAME = 'ONE-G-ABCD'


class FakeRadio(Radio):
    last = None
    speed = 50

    def __init__(self, status):
        super().__init__(status)
        FakeRadio.last = self
        self.connected = False
        self.sent = []
        self.events = []
        self.wrong_config = False

    async def scan(self,name=None,seconds=0.05):
        return await super().scan(name,seconds)

    async def open(self):
        self.bus = self

    def export(self, path, agent):
        assert agent.path == DEV

    def disconnect(self):
        self.events.append('closed')

    async def objects(self):
        dev = {'Name':Variant('s',NAME),'Address':Variant('s','11:22:33:44:AB:CD'),
               'AddressType':Variant('s','public'),'UUIDs':Variant('as',[NUS]),
               'RSSI':Variant('n',-44),'Connected':Variant('b',self.connected),
               'ServicesResolved':Variant('b',self.connected)}
        return {AD:{ADAPTER:{'Powered':Variant('b',True)}},DEV:{DEVICE:dev},
            DEV+'2':{DEVICE:{**dev,'Address':Variant('s','11:22:33:44:AA:BB')}},
            DEV+'3':{DEVICE:{k:v for k,v in dev.items() if k!='RSSI'}},
            SVC:{SERVICE:{'UUID':Variant('s',NUS)}},
            SVC+'/tx':{CHAR:{'UUID':Variant('s',TX),'Service':Variant('o',SVC),'Flags':Variant('as',['notify'])}},
            SVC+'/rx':{CHAR:{'UUID':Variant('s',RX),'Service':Variant('o',SVC),'Flags':Variant('as',['write'])}}}

    async def call(self, path, interface, member, sig='',body=None,timeout=6):
        self.events.append(member)
        if member == 'RegisterAgent':
            assert body[1]=='KeyboardOnly'
        elif member == 'Pair':
            assert path == DEV
            valid=self.agent.pin == '123456'
            self.agent.RequestPasskey(DEV)
            if not valid:
                raise ConnectionProblem('测试控制码错误')
            self.connected=True
        elif member == 'Disconnect':
            self.connected=False
        elif member == 'WriteValue':
            assert self.notifying and path == SVC+'/rx' and body[1]['type'].value == 'request'
            cmd = body[0].decode()
            self.sent.append(cmd)
            if cmd == 'CFG':
                answer = f'CFG LRIB {self.speed}'
            elif cmd.startswith('SPEED '):
                FakeRadio.speed=int(cmd[6:])
                answer = 'OK '+cmd
            elif cmd.startswith('I '):
                answer=cmd+' 0'
            else:
                answer='OK '+cmd[0]
            # The early notification must not allow an overlapping write.
            for reply in ['OK SPEED 20', 'OK L', answer]:
                self.on_message(SimpleNamespace(message_type=MessageType.SIGNAL,
                    interface=PROPS, member='PropertiesChanged', path=SVC+'/tx',
                    body=[CHAR,{'Value':Variant('ay',(reply+'\n').encode())},[]]))
            await asyncio.sleep(.01)


class TestBLE(unittest.IsolatedAsyncioTestCase):
    async def test_matching_and_session(self):
        FakeRadio.speed=50
        radio=FakeRadio(lambda text:None)
        await radio.open()
        results=await radio.scan(NAME,1)
        self.assertEqual([i['name'] for i in results],[NAME])
        info=await radio.connect('0','123456')
        self.assertEqual(info['config'],'CFG LRIB 50')
        self.assertEqual(radio.sent,['CFG'])
        self.assertIsNone(radio.agent.pin)
        self.assertEqual(await radio.command('S'),'OK S')
        self.assertEqual(await radio.command('SPEED 24'),'OK SPEED 24')
        self.assertEqual(await radio.command('CFG'),'CFG LRIB 24')
        self.assertEqual(await radio.command('I 3'),'I 3 0')
        with self.assertRaises(ConnectionProblem):
            await radio.command('S\nD F 99')
        await radio.close()
        self.assertEqual(radio.events[-4:],['StopNotify','Disconnect','UnregisterAgent','closed'])

    async def test_scope(self):
        agent=OneGAgent(DEV,'123456')
        with self.assertRaises(DBusError):
            agent.RequestPasskey(DEV+'2')
        with self.assertRaises(DBusError):
            agent.RequestConfirmation(DEV,123456)
        with self.assertRaises(DBusError):
            agent.AuthorizeService(DEV,'unexpected')
        agent.RequestPasskey(DEV)
        with self.assertRaises(DBusError):
            agent.RequestPasskey(DEV)

    async def test_stale_press(self):
        srv=Controller(FakeRadio)
        srv.radio=FakeRadio(None)
        srv.radio.ready=True
        srv.radio.notifying=True
        srv.radio.rx=SVC+'/rx'
        srv.radio.tx=SVC+'/tx'
        self.assertEqual(await srv.dispatch({'op':'send','at':time.time()*1000-500,'command':'D F 50'},None),'ERR EXPIRED')
        self.assertFalse(srv.radio.sent)
        self.assertEqual(await srv.dispatch({'op':'send','at':0,'command':'S'},None),'OK S')

    async def test_loopback_scope_and_cleanup(self):
        srv=Controller(FakeRadio)
        root=await srv.start()
        base='http://'+srv.host
        try:
            async with ClientSession() as client:
                async with client.get(base+'/') as res:
                    self.assertEqual(res.status,404)
                async with client.get(root,headers={'Host':'example.invalid'}) as res:
                    self.assertEqual(res.status,403)
                async with client.get(root) as res:
                    self.assertEqual(res.headers['Cache-Control'],'no-store')
                    self.assertIn('window.oneGUbuntu =',await res.text())
                with self.assertRaises(WSServerHandshakeError):
                    await client.ws_connect(root+'ble',origin='https://example.invalid')
                async with client.ws_connect(root+'ble',origin=base) as ws:
                    with self.assertRaises(WSServerHandshakeError):
                        await client.ws_connect(root+'ble',origin=base)
                    async def rpc(data):
                        await ws.send_json({**data,'id':1})
                        while True:
                            r=await ws.receive_json(timeout=2)
                            if 'status' not in r:return r
                    self.assertEqual(len((await rpc({'op':'scan'}))['value']),1)
                    self.assertIn('error',await rpc({'op':'connect','pin':'345678','choice':'0'}))
                    self.assertTrue('closed' in FakeRadio.last.events)
                    await rpc({'op':'scan'})
                    await rpc({'op':'connect','pin':'123456','choice':'0'})
                    self.assertEqual(FakeRadio.last.sent,['CFG'])
                await asyncio.sleep(.1)
                self.assertFalse(FakeRadio.last.connected)
        finally:
            await srv.stop()


if __name__ == '__main__':
    unittest.main()
