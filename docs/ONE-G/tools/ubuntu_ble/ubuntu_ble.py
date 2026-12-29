"""Local ONE-G remote using BlueZ. No network listener other than loopback."""
import argparse
import asyncio
from contextlib import suppress
import getpass
import hashlib
import json
from pathlib import Path
import secrets
import signal
import shutil
import subprocess
import os
import sys
import time
import webbrowser

from aiohttp import web, WSMsgType
from one_g_bluez import ConnectionProblem, Radio, NAME

HERE = Path(__file__).resolve().parent


def controller():
    template = HERE / 'ONE-G-手机遥控.html'
    if not template.is_file():
        template = HERE.parent / 'ONE-G-手机遥控.html'
    if not template.is_file():
        template = HERE.parents[3] / 'main/boards/one-g-s3cam-4g-v2.1/one_g_control.html'
    original = template.read_text(encoding='utf-8')
    if 'window.oneGUbuntu' not in original or original.count('<script>') != 1:
        raise ConnectionProblem('请使用新版完整 Ubuntu 蓝牙工具包')
    adapter = (HERE/'ubuntu.js').read_text(encoding='utf-8')
    return original.replace('<script>', '<script>\n'+adapter+'\n</script>\n<script>'), hashlib.sha256(original.encode()).hexdigest()


class Controller:
    def __init__(self, radio_factory=Radio):
        self.radio_factory = radio_factory
        self.html, self.digest = controller()
        self.path = '/' + secrets.token_urlsafe(24) + '/'
        self.host = ''
        self.client = None
        self.radio = None
        self.lost_task = None
        self.closed_at = None
        self.opened = False

    async def index(self, request):
        if request.host != self.host:
            raise web.HTTPForbidden()
        return web.Response(text=self.html, content_type='text/html', headers={
            'Cache-Control':'no-store', 'Referrer-Policy':'no-referrer', 'X-Frame-Options':'DENY',
            'Content-Security-Policy':"default-src 'none'; style-src 'unsafe-inline'; "
            f"script-src 'unsafe-inline'; connect-src ws://{self.host}; frame-ancestors 'none'; base-uri 'none'",
        })

    async def release(self):
        if self.lost_task:
            self.lost_task.cancel()
            self.lost_task = None
        if self.radio:
            radio, self.radio = self.radio, None
            await radio.close()

    async def monitor(self, radio, ws):
        await radio.lost.wait()
        if self.radio is radio and not ws.closed:
            await ws.send_json({'lost':True})

    async def dispatch(self, message, ws):
        op = message.get('op')
        if op == 'disconnect':
            await self.release()
            return True
        if op == 'scan':
            await self.release()
            def status(note):
                if not ws.closed:
                    asyncio.create_task(ws.send_json({'status':note}))
            self.radio = self.radio_factory(status)
            await self.radio.open()
            return await self.radio.scan()
        if not self.radio:
            raise ConnectionProblem('请先扫描设备')
        if op == 'connect':
            info = await self.radio.connect(str(message.get('choice','')),str(message.pop('pin','')))
            self.lost_task = asyncio.create_task(self.monitor(self.radio,ws))
            return info
        if op != 'send':
            raise ConnectionProblem('未知操作')
        cmd = message.get('command','')
        # Never forward stale commands buffered while a tab or the system slept.
        if cmd != 'S':
            age = time.time_ns()//1_000_000 - int(message.get('at',0))
            if not -100 <= age <= (180 if cmd.startswith(('D ','V ')) else 1200):
                return 'ERR EXPIRED'
        return await self.radio.command(cmd)

    async def socket(self, request):
        if request.host != self.host or request.headers.get('Origin') != 'http://'+self.host:
            raise web.HTTPForbidden()
        if self.client is not None:
            raise web.HTTPConflict()
        ws = web.WebSocketResponse(heartbeat=12, max_msg_size=1024, compress=False)
        self.client = ws
        self.opened = True
        self.closed_at = None
        try:
            await ws.prepare(request)
            async for packet in ws:
                if packet.type != WSMsgType.TEXT:
                    break
                data = {}
                try:
                    data = json.loads(packet.data)
                    if not isinstance(data,dict) or not isinstance(data.get('id'),int):
                        break
                    value = await self.dispatch(data,ws)
                    reply = {'id':data['id'], 'value':value}
                except (ConnectionProblem, OSError, EOFError, ValueError, TypeError,
                        AttributeError, asyncio.TimeoutError) as exc:
                    reason = str(exc) if isinstance(exc,ConnectionProblem) else '蓝牙请求失败，请确认系统蓝牙后重新扫描'
                    await self.release()
                    if not isinstance(data,dict):
                        break
                    reply = {'id':data.get('id'), 'error':reason}
                    if data.get('op') == 'send':
                        reply['disconnected'] = True
                await ws.send_json(reply)
        finally:
            # A closing tab can cancel this request while the radio is releasing.
            try:
                await asyncio.shield(self.release())
            finally:
                self.client = None
                self.closed_at = time.monotonic()
        return ws

    async def start(self):
        app = web.Application(client_max_size=1024)
        app.router.add_get(self.path,self.index)
        app.router.add_get(self.path+'ble',self.socket)
        # The random launch path, host check and websocket Origin bind a single
        # tab. Do not persist the address or PIN in an HTTP access log.
        self.runner = web.AppRunner(app,access_log=None,handler_cancellation=True)
        await self.runner.setup()
        site = web.TCPSite(self.runner,'127.0.0.1',0)
        await site.start()
        self.host = '127.0.0.1:'+str(self.runner.addresses[0][1])
        return 'http://'+self.host+self.path

    async def stop(self):
        if self.client is not None:
            await self.client.close()
        await self.runner.cleanup()
        await self.release()


async def launch(no_browser):
    service = Controller()
    address = await service.start()
    print('浏览器打开以下本机地址，关闭遥控页后程序会退出。',flush=True)
    print(address,flush=True)
    if not no_browser:
        # Avoid passing the one-file bundle's temporary libraries into xdg-open.
        env = os.environ.copy()
        if getattr(sys, 'frozen', False):
            if 'LD_LIBRARY_PATH_ORIG' in env:
                env['LD_LIBRARY_PATH'] = env['LD_LIBRARY_PATH_ORIG']
            else:
                env.pop('LD_LIBRARY_PATH',None)
        if shutil.which('xdg-open'):
            subprocess.Popen(['xdg-open',address],env=env)
        else:
            asyncio.create_task(asyncio.to_thread(webbrowser.open_new_tab,address))
    done = asyncio.Event()
    loop = asyncio.get_running_loop()
    for sig in (signal.SIGTERM,signal.SIGINT):
        loop.add_signal_handler(sig,done.set)
    deadline = loop.time()+120
    try:
        while not done.is_set():
            if service.closed_at is not None and time.monotonic()-service.closed_at >= 4:
                break
            if not service.opened and loop.time() >= deadline:
                break
            await asyncio.sleep(.5)
    finally:
        await service.stop()


async def read_config(name):
    if not NAME.fullmatch(name):
        raise ConnectionProblem('设备名称示例 ONE-G-024A')
    session = Radio(lambda s:print(s,flush=True))
    try:
        await session.open()
        nearby = await session.scan(name,15)
        if len(nearby)!=1:
            raise ConnectionProblem('发现同名设备，请运行图形界面并按地址选择')
        pin = getpass.getpass('六位控制码（不回显） ')
        result = await session.connect(nearby[0]['id'],pin)
        print(result['name'],result['config'])
    finally:
        await session.close()


def main():
    parser=argparse.ArgumentParser(description='ONE-G Ubuntu 蓝牙遥控')
    group=parser.add_mutually_exclusive_group()
    group.add_argument('--check',action='store_true',help='检查内置网页，不扫描或连接')
    group.add_argument('--no-browser',action='store_true',help='打印本机网址，手动打开')
    group.add_argument('--read-config',metavar='ONE-G-XXXX',help='仅配对并读取 CFG，之后断开')
    args=parser.parse_args()
    try:
        if args.check:
            html,digest=controller()
            if html.count('window.oneGUbuntu =')!=1:
                raise ConnectionProblem('Ubuntu 组件不匹配')
            print('ONE-G Ubuntu 蓝牙遥控 · BlueZ · 页面完整 · 未连接设备')
            print('控制页 SHA-256',digest)
        elif args.read_config:
            asyncio.run(read_config(args.read_config))
        else:
            asyncio.run(launch(args.no_browser))
    except ConnectionProblem as exc:
        parser.exit(1,str(exc)+'\n')


if __name__=='__main__':
    main()
