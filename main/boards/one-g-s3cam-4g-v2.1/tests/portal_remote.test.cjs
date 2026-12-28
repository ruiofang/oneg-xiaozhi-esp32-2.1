// Build V2.1 first. With Playwright installed, run node tests/portal_remote.test.cjs
// from this board directory. BUILD_DIR and CHROME_BIN may override the defaults.
// All HTTP traffic and Bluetooth device calls are simulated locally.
const fs = require('node:fs');
const path = require('node:path');
const assert = require('node:assert/strict');
const { gunzipSync } = require('node:zlib');
const { chromium } = require('playwright');

const build = process.env.BUILD_DIR || path.resolve(__dirname, '../../../../build');
const embedded = name => fs.readFileSync(path.join(build, 'one_g_wifi_portal', name));
const app = fs.readFileSync(path.join(build, 'xiaozhi.bin'));
const portal = embedded('one_g_provisioning.html');
const control = embedded('one_g_control.html.gz');
assert(app.includes(portal) && app.includes(control), 'Rebuild firmware before testing the pages');
assert(gunzipSync(control).equals(embedded('one_g_control.html')));
const errors = [];
const viewport = { width: 390, height: 844 };
const pause = ms => new Promise(resolve => setTimeout(resolve, ms));

async function phone(browser) {
    const page = await browser.newPage({ viewport, locale: 'zh-CN', hasTouch: true });
    page.setDefaultTimeout(5000);
    page.on('pageerror', e => errors.push(e.message));
    return page;
}

async function setup(browser, transport) {
    const page = await phone(browser);
    const modem = transport === 'modem';
    const lan = transport === 'web';
    const calls = [];
    let job, attempts = 0, polls = 0, restarts = 0, saved;
    let stc = 'car1';
    let config = {
        remote_mode: transport === 'ble' ? 'ble' : 'web',
        ble_available: true, pin_set: transport !== 'first',
        channels: [1, 2, 3, 4].map(channel => ({
            channel, mode: 0, wheel: 0, pin: 'P2' + (channel - 1), role: 5 - channel,
            min_deg: -90, max_deg: 90, low_us: 500, center_us: 1500, high_us: 2500,
            count: 3, amplitude_deg: 30, hold_ms: 400, release_after_motion: true,
            led_count: 60, r: 255, g: 128, b: 0, brightness: 0, custom_name: '',
        })),
    };
    if (transport === 'first' || transport === 'ble') config.channels[0].mode = 1;
    await page.route('**/*', route => {
        const req = route.request(), url = new URL(req.url()), endpoint = url.pathname;
        const post = req.method() === 'POST';
        const reply = json => route.fulfill({ json });
        calls.push(req.method() + ' ' + endpoint);
        switch (endpoint) {
        case '/': return route.fulfill({ body: portal, contentType: 'text/html; charset=utf-8' });
        case '/saved/list': return reply(['测试热点', '5G-router']);
        case '/scan': return reply(post ? { success: true } : {
            scanning: false, support_5g: false, aps: [{ ssid: '客厅 Wi-Fi', rssi: -35, authmode: 3 }],
        });
        case '/firmware/status': return reply({ phase: 'idle', running: { version: '2.1.3' } });
        case '/advanced/config': return reply({ ota_auto: false });
        case '/hardware/config':
            return reply({ panel: 0, modem, dual_screen: false, layout_available: true, doll_available: !modem });
        case '/wake-word/config': return reply({ text: '你好小美', command: 'ni hao xiao mei' });
        case '/doll/port': {
            assert(post && !modem);
            const data = req.postDataJSON();
            if (data.action === 'probe') {
                assert.deepEqual(data, { action: 'probe' });
                if (stc === 'offline') return route.fulfill({ status: 500, body: 'STC 无回复。请检查 H6。' });
                return reply({ ok: true, build: '20261228-' + stc, rgb_mask: stc === 'car1' ? 0 : 1,
                               max_effect: stc === 'car3' ? 2 : 0,
                               input_mask: 0, spin_mask: 0, enable_mask: 0, levels: 0 });
            }
            if (stc === 'car1') return route.fulfill({ status: 500, body: 'STC 未应用设置，rgb_mask 要求 1，实读 0。' });
            if (stc === 'lost') return route.abort();
            return reply({ ok: true, ...data, count: data.led_count });
        }
        case '/doll/config':
            if (!post) return reply(config);
            saved = req.postDataJSON();
            config = { ...config, ...saved, pin_set: !!saved.control_pin || config.pin_set };
            delete config.control_pin;
            return reply({ success: true });
        case '/reboot': return reply({ success: true });
        case '/submit':
            job = req.postDataJSON();
            attempts++;
            polls = 0;
            // Simulate the AP leaving the current channel before the ACK arrives.
            if (attempts === 2 && transport === 'ble') return route.abort();
            return reply({ success: true });
        case '/submit/status':
            if (!job || job.request_id !== url.searchParams.get('id')) return reply({ status: 'unknown' });
            if (attempts === 1) return reply({ status: 'failed', error: 'authentication' });
            if (!polls++) return reply({ status: 'connecting', stage: 'obtaining_ip' });
            return reply({ status: 'connected', id: job.request_id, lan_ip: lan ? '192.168.1.88' : '' });
        case '/submit/restart':
            if (job.request_id !== url.searchParams.get('id') || !post) return route.abort();
            return reply({ success: ++restarts > 1 });
        default: return route.fulfill({ status: 404 });
        }
    });
    const visit = async () => {
        await page.goto('http://192.168.4.1/');
        await page.waitForSelector('#hardware-save:enabled', { state: 'attached' });
        if (!modem) await page.waitForSelector('#doll-tab-button:enabled');
    };
    await visit();
    assert(await page.isVisible('#wifiForm'));
    assert.equal(await page.locator('.saved-network').count(), 2);
    assert.equal(await page.isVisible('#doll-tab-button'), !modem);
    assert(!await page.isVisible('#drive-tab-button'));
    assert.equal(calls.includes('GET /doll/config'), !modem);
    assert(!calls.includes('POST /doll/port'), 'Opening the AP must not query or change the STC');
    await page.click('[aria-controls=firmware-tab]');
    assert(await page.isVisible('#firmware-file'));
    assert.match(await page.textContent('#firmware-version'), /2\.1\.3/);
    await page.click('[aria-controls=hardware-tab]');
    assert.equal(await page.inputValue('#hardware-uart'), String(modem));
    if (!modem) {
        await page.click('#doll-tab-button');
        if (transport === 'first' || transport === 'ble') {
            const ch1 = page.locator('.doll-channel').first();
            const probe = async (version, message) => {
                stc = version;
                await page.click('#stc-check');
                await page.locator('#stc-check-result').filter({ hasText: message }).waitFor();
            };
            await probe('car1', /20261228-car1.*升级/);
            await ch1.locator('summary').click();
            const testLight = async expected => {
                await ch1.getByRole('button', { name: '试灯' }).click();
                await ch1.locator('.port-result').filter({ hasText: expected }).waitFor();
            };
            await testLight(/rgb_mask 要求 1，实读 0/);
            await probe('offline', /STC 无回复.*H6/);
            await probe('car2', /20261228-car2.*CH1 灯带.*设置一致/);
            await ch1.locator('[name=brightness]').fill('50');
            await testLight(/60 颗.*亮度 50%/);
            assert.equal(await ch1.locator('[name=effect]').inputValue(), '0');
            await probe('car3', /car3.*支持流动彩虹/);
            await ch1.locator('[name=effect]').selectOption('1');
            assert(!await ch1.locator('[name=color]').isVisible());
            await testLight(/流动彩虹.*亮度 50%/);
            await ch1.locator('[name=effect]').selectOption('2');
            assert(await ch1.locator('[name=color]').isVisible());
            await testLight(/呼吸灯.*RGB.*亮度 50%/);
            await ch1.getByRole('button', {name: '关灯'}).click();
            await ch1.locator('.port-result').filter({hasText: /亮度 0%/}).waitFor();
            assert.equal(await ch1.locator('[name=effect]').inputValue(), '2');
            stc = 'lost';
            await testLight(/未收到主控/);
        }
        await page.click('#remote-settings summary');
        assert.equal(await page.isChecked('#remote-ble'), transport === 'ble');
        assert.equal(await page.isChecked('#remote-lan'), transport !== 'ble');
        if (transport === 'first') {
            await page.check('#remote-ble');
            assert(!await page.locator('#doll-form').evaluate(el => el.checkValidity()));
            await page.fill('#remote-pin', '000012');
            assert(!await page.locator('#doll-form').evaluate(el => el.checkValidity()));
            // A bad remote PIN must never block the separate Wi-Fi form.
        } else if (transport === 'ble') {
            await page.check('#remote-lan');
            const reboot = page.waitForResponse('**/reboot');
            await page.click('#doll-save');
            await reboot;
            assert(await page.isDisabled('#stc-check'));
            assert(await page.isDisabled('#doll-save'));
            assert.equal(await page.locator('.port-result').first().textContent(), '');
            assert.equal(saved.remote_mode, 'web');
            assert.equal(saved.channels[0].effect, 2);
            assert.equal(saved.channels[0].brightness, 50);
            assert(!('control_pin' in saved));
            config.remote_mode = 'ble';
            await visit();
            assert.equal(await page.locator('.doll-channel [name=effect]').first().inputValue(), '2');
        }
    }
    await page.click('[aria-controls=wifi-tab]');
    const refresh = page.waitForResponse(r => r.url().endsWith('/scan') && r.request().method() === 'POST');
    await page.click('#scan-refresh');
    await refresh;
    await page.click('#ap_list button');
    assert.equal(await page.inputValue('#ssid'), '客厅 Wi-Fi');
    await page.fill('#password', 'wrong-password');
    await page.tap('#button');
    await page.waitForFunction(() => document.querySelector('#error').textContent.length > 0);
    assert.equal(restarts, 0);
    await page.fill('#password', 'fixture-password');
    await page.tap('#button');
    await page.waitForSelector('#wifi-restart-retry');
    assert.deepEqual(job, { ssid: '客厅 Wi-Fi', password: 'fixture-password', request_id: job.request_id });
    assert.match(job.request_id, /^[a-z0-9-]{8,32}$/);
    assert.equal(attempts, 2);
    assert.equal(await page.isVisible('#lan-address'), lan);
    if (lan) assert.match(await page.textContent('#lan-address'), /http:\/\/192\.168\.1\.88\//);
    await page.click('#wifi-restart-retry');
    await page.waitForFunction(() => !localStorage.getItem('wifi_provisioning_request'));
    assert.equal(restarts, 2);
    assert(!calls.some(c => /\/(command|session|doll\/drive)$/.test(c)));
    await page.close();
    console.log('AP provisioning passed', transport);
}

async function drivePortal(browser) {
    const page = await phone(browser);
    const endpoints = {
        '/saved/list': [], '/submit/status': {}, '/scan': {aps: [], scanning: false},
        '/advanced/config': {}, '/firmware/status': {phase: 'idle'},
        '/wake-word/config': {text: '你好小美', command: 'ni hao xiao mei'},
        '/hardware/config': {panel: 0, modem: false, dual_screen: false, doll_available: true},
        '/reboot': {success: true},
    };
    let config = {car_mode: false, car_speed: 25, remote_mode: 'web', ble_available: true,
        channels: [1,2,3,4].map(channel => ({
            channel, mode: 0, wheel: 0, pin: 'P2' + (channel-1), role: 5-channel,
            stop_us: 1500, span_us: 300, spin_reversed: false, reversed: false, release_after_motion: true,
            min_deg: -90, max_deg: 90, low_us: 500, center_us: 1500, high_us: 2500, amplitude_deg: 30,
            hold_ms: 400, count: 3, led_count: 60, r: 255, g: 128, b: 0, brightness: 0, custom_name: '',
        }))};
    const calls = [];
    let fault = false, armDelay = 0, scanning = false, scanPolls = 0;
    await page.route('**/*', async route => {
        const req = route.request(), path = new URL(req.url()).pathname;
        if (path === '/') return route.fulfill({body: portal, contentType: 'text/html; charset=utf-8'});
        if (path === '/scan' && scanning) {
            ++scanPolls;
            return route.fulfill({json:{aps:[], scanning:true}});
        }
        if (path === '/doll/config') {
            if (req.method() !== 'POST') return route.fulfill({json: config});
            config = {...config, ...req.postDataJSON()};
            return route.fulfill({json: {success: true}});
        }
        if (path === '/doll/drive') {
            const data = req.postDataJSON();
            calls.push(data);
            if (data.action === 'arm') await pause(armDelay);
            else if (data.action !== 'stop') {
                assert.equal(data.token, 42);
                if (fault) return route.fulfill({status: 500});
            }
            return route.fulfill({json: {ok: true, token: 42, drive_mask: data.action === 'stop' ? 0 : 3}});
        }
        return route.fulfill({json: endpoints[path] || {}});
    });
    const go = async (hash='') => {
        // A real reload simulates a new hotspot session after saving/rebooting.
        await page.goto('about:blank');
        await page.goto('http://192.168.4.1/' + hash);
        await page.waitForSelector('#doll-tab-button:enabled',{state:'attached'});
    };
    const panel = n => page.locator('.doll-channel').nth(n-1);
    const field = (n,name) => panel(n).locator('[name='+name+']');
    const save = async () => {
        const done = page.waitForResponse('**/reboot');
        await page.click('#doll-save');
        await done;
    };
    const press = async name => {
        await page.hover('[data-drive='+name+']');
        await page.mouse.down();
        await pause(65);
    };
    const released = async () => {
        await page.mouse.up();
        await pause(60);
        assert.equal(calls.at(-1).action,'stop');
        const end = calls.length;
        await pause(190);
        assert.equal(calls.length,end);
    };
    await go('#drive');
    assert(await page.isVisible('#wifiForm'));
    assert(!await page.isVisible('#drive-tab-button'));
    await page.click('#doll-tab-button');
    await page.check('#car-mode');
    await page.click('#doll-save');
    assert(await page.isVisible('#car-route.invalid'));
    assert(!config.car_mode);
    await page.click('#car-two');
    assert(await field(2,'spin_reversed').isChecked());
    await panel(1).locator('summary').click();
    await field(1, 'stop_us').fill('1495');
    await field(1, 'span_us').fill('275');
    for (const i of [3,4]) {
        await panel(i).locator('summary').click();
        await field(i,'mode').selectOption(String(i-2));
    }
    await field(3,'effect').selectOption('1');
    await field(3,'brightness').fill('8');
    await page.click('#car-four');
    assert.equal(await field(3,'mode').inputValue(), '1');
    assert(!await page.isVisible('#drive-pad'));
    assert(!await page.isVisible('#open-drive'));
    await save();
    assert.deepEqual(config.channels.map(c => c.mode), [3,3,1,2]);
    assert.equal(config.channels[2].effect,1);
    await go();
    assert(await page.isVisible('#wifiForm'));
    await page.click('#drive-tab-button');
    assert(await page.isVisible('#drive-pad'));
    assert.equal(new URL(page.url()).hash, '#drive');
    for (const hidden of ['#doll-form', '.portal-actions','.tabs','#wifiForm']) assert(!await page.isVisible(hidden));
    assert.equal(calls.length,0);
    assert.match(await page.textContent('#drive-roles'), /左轮 CH1.*右轮 CH2/);
    for(const [width,height] of [[320,568],[568,320],[844,390],[390,844]]) {
        await page.setViewportSize({width,height});
        assert(await page.evaluate(()=>document.documentElement.scrollWidth<=innerWidth));
        const pad = await page.locator('#drive-pad').boundingBox();
        assert(pad.y+pad.height<=height, 'driver pad must fit without scrolling');
        assert(await page.locator('#drive-pad button').evaluateAll(buttons => buttons.every(button => {
            const r = button.getBoundingClientRect();
            return button.contains(document.elementFromPoint(r.x+r.width/2,r.y+r.height/2));
        })), 'no portal overlay may intercept a drive button');
        if (process.env.SCREEN_DIR) await page.screenshot({path: path.join(process.env.SCREEN_DIR,'hotspot-'+width+'.png')});
    }
    await press('forward');
    await pause(310);
    assert(calls.filter(x=>x.action==='forward').length>=2);
    assert.deepEqual(calls[0], {action:'arm'});
    assert.deepEqual(calls[1], {action:'forward',token:42,speed:25});
    await released();
    await page.locator('#drive-speed').focus();
    await page.keyboard.press('ArrowRight');
    assert.equal(await page.textContent('#drive-speed-text'),'26%');
    await press('forward_right');
    assert.equal(calls.at(-1).speed,26);
    await page.evaluate(()=>document.querySelector('#drive-back').click());
    await released();
    assert(await page.isVisible('#doll-form'));
    assert.equal(await page.inputValue('#car-speed'),'25');
    await panel(1).locator('summary').click();
    await field(1,'stop_us').fill('1500');
    assert(!await page.isVisible('#open-drive'));
    await page.click('#drive-tab-button');
    assert(!await page.isVisible('#drive-pad'));
    assert.match(await page.textContent('#drive-status'), /保存/);
    await page.click('#drive-back');
    await field(1,'stop_us').fill('1495');
    await page.click('#remote-settings summary');
    if (process.env.SCREEN_DIR) {
        await page.setViewportSize({width:390,height:1900});
        await page.screenshot({path:path.join(process.env.SCREEN_DIR,'car-config.png'),fullPage:true});
        await panel(1).locator('summary').click();
        for (const i of [3,4]) await panel(i).locator('summary').click();
        await page.locator('#doll-channels').screenshot({path:path.join(process.env.SCREEN_DIR,'ports-preview.png')});
        await page.setViewportSize(viewport);
    }
    await page.click('#open-drive');
    await press('backward');
    await page.evaluate(()=>document.querySelector('#drive-wifi').click());
    await released();
    assert(await page.isVisible('#wifiForm'));
    assert.equal(new URL(page.url()).hash, '');
    // A bookmark in an already-open portal is a same-document navigation.
    await page.evaluate(()=>{location.hash='drive'});
    await page.waitForSelector('#drive-pad:visible');
    await press('forward');
    await page.goBack();
    await page.waitForSelector('#wifiForm:visible');
    await released();
    const stopped = calls.length;
    await page.goForward();
    await page.waitForSelector('#drive-pad:visible');
    assert.equal(calls.length,stopped);
    scanning = true;
    await go('#drive');
    assert(scanPolls < 4, 'a drive link should not wait for the entire Wi-Fi scan');
    scanning = false;
    assert(await page.isVisible('#drive-pad'));
    assert.equal(await page.inputValue('#drive-speed'),'25');
    armDelay = 150;
    await press('left');
    await released();
    assert.equal(calls.at(-2).action,'arm');
    armDelay = 0;
    fault = true;
    await press('right');
    await released();
    assert.match(await page.textContent('#drive-status'), /中断/);
    fault = false;
    await page.click('#drive-back');
    for (const i of [3,4]) {
        await panel(i).locator('summary').click();
        await field(i,'mode').selectOption('0');
    }
    await page.click('#car-four');
    await field(3,'wheel').selectOption('2');
    await field(4,'wheel').selectOption('1');
    await save();
    await go('#drive');
    assert.deepEqual(config.channels.map(c=>c.wheel), [1,2,2,1]);
    assert.equal(await page.textContent('#drive-type'), '四轮差速');
    assert.match(await page.textContent('#drive-roles'), /左轮 CH1、CH4.*右轮 CH2、CH3/);
    await page.click('#car-stop');
    await page.waitForFunction(()=>document.querySelector('#drive-status').textContent.includes('已确认停车'));
    await page.click('#drive-back');
    await page.uncheck('#car-mode');
    await save();
    await go('#drive');
    assert(await page.isVisible('#wifiForm'));
    assert(!await page.isVisible('#drive-tab-button'));
    await page.close();
    console.log('AP independent driver, lockout, light config, 2/4 wheels and stop passed');
}

async function firmwareUpload(browser) {
    // Exercise the AP upload using the actual candidate image. Never send a
    // request to a device. A simulated reboot initially reports the old slot.
    const page = await phone(browser);
    const target = { version: '2.1.3', address: 0x350000, elf_sha256: app.subarray(176, 208).toString('hex') };
    const status = {
        device_id: 'fixture', phase: 'idle', block_size: 4096, max_size: 0x330000,
        running: { ...target, address: 0x20000, elf_sha256: '0'.repeat(64) },
    };
    const chunks = [];
    let id, received = 0, retries = 0;
    await page.route('**/*', route => {
        const req = route.request(), url = new URL(req.url()), params = url.searchParams;
        const reply = json => route.fulfill({ json });
        switch (url.pathname) {
        case '/': return route.fulfill({ body: portal, contentType: 'text/html; charset=utf-8' });
        case '/submit/status': return reply({ status: 'unknown' });
        case '/firmware/status': return reply(status);
        case '/saved/list': return reply([]);
        case '/scan': return reply({ scanning: false, aps: [] });
        case '/firmware/upload': {
            id ||= params.get('id');
            const offset = Number(params.get('offset'));
            const body = req.postDataBuffer();
            if (params.get('id') !== id || Number(params.get('total')) !== app.length ||
                offset !== received || !body?.equals(app.subarray(offset, offset + 4096))) {
                errors.push('unexpected upload data at ' + offset);
                return route.fulfill({ status: 400 });
            }
            if (offset === 4096 && !retries++) return route.abort();
            chunks.push(body);
            received += body.length;
            return reply({ received });
        }
        case '/firmware/finish':
            if (params.get('id') !== id || received !== app.length) return route.fulfill({ status: 409 });
            return reply({ ...status, phase: 'ready', target, received, total: app.length });
        case '/reboot': return reply({ success: true });
        case '/hardware/config': return reply({ panel: 0, modem: false, dual_screen: false });
        default: return reply({});
        }
    });
    await page.goto('http://192.168.4.1/#firmware');
    await page.setInputFiles('#firmware-file', { name: 'servo_pwm.hex', mimeType: 'text/plain', buffer: app.subarray(0, 50) });
    assert(await page.isDisabled('#firmware-upload'));
    await page.setInputFiles('#firmware-file', path.join(build, 'xiaozhi.bin'));
    await page.click('#firmware-upload');
    await page.waitForSelector('#firmware-reboot:visible', { timeout: 30000 });
    assert.equal(retries, 2);
    assert(Buffer.concat(chunks).equals(app));
    const reboot = page.waitForResponse('**/reboot');
    await page.click('#firmware-reboot');
    await reboot;
    await page.reload();
    await page.waitForFunction(() => document.querySelector('#firmware-status').textContent.includes('尚未确认运行'));
    status.running = target;
    await page.reload();
    await page.waitForFunction(() => document.querySelector('#firmware-status').textContent.includes('已确认设备正在运行'));
    await page.close();
    console.log('AP firmware form, retry and restart identity passed', received, 'bytes');
}

async function remote(browser, ble, modes) {
    const page = await phone(browser);
    const commands = [], unexpected = [];
    const config = 'CFG ' + modes + (modes.includes('L') ? ' 25' : ' 0');
    let arm = 0;
    const token = 'd'.repeat(32);
    if (ble) {
        await page.exposeFunction('notifyRemote', cmd => {
            commands.push(cmd);
            return cmd === 'CFG' ? config : cmd === 'I 4' ? 'I 4 0' : 'OK ' + cmd[0];
        });
        await page.addInitScript(() => {
            const uuid = i => '6e40000' + i + '-b5a3-f393-e0a9-e50e24dcca9e';
            let onNotify, disconnected;
            const service = {
                getCharacteristic(id) {
                    if (id === uuid(3)) return {
                        addEventListener(event, fn) { if (event === 'characteristicvaluechanged') onNotify = fn; },
                        startNotifications() {},
                    };
                    if (id !== uuid(2)) throw Error('Wrong NUS RX');
                    return {
                        async writeValueWithResponse(bytes) {
                            if (bytes.length > 20) throw Error('Too long');
                            const reply = await window.notifyRemote(new TextDecoder().decode(bytes));
                            onNotify({ target: { value: new DataView(new TextEncoder().encode(reply + '\n').buffer) } });
                        },
                    };
                },
            };
            Object.defineProperty(navigator, 'bluetooth', { value: {
                requestDevice(options) {
                    if (options.filters[0].services[0] !== uuid(1)) throw Error('Wrong advertised service');
                    return {
                        name: 'ONE-G-DA09',
                        addEventListener(event, fn) { if (event === 'gattserverdisconnected') disconnected = fn; },
                        removeEventListener() { disconnected = null; },
                        gatt: {
                            connected: true, connect() { return this; },
                            disconnect() { this.connected = false; if (disconnected) disconnected(); },
                            getPrimaryService(id) { if (id !== uuid(1)) throw Error('Wrong service'); return service; },
                        },
                    };
                },
            } });
        });
    }
    await page.route('**/*', route => {
        const req = route.request(), endpoint = new URL(req.url()).pathname, headers = req.headers();
        const reply = (body, status = 200) => route.fulfill({ body, status, contentType: 'text/plain' });
        if (endpoint === '/') return route.fulfill({ body: gunzipSync(control), contentType: 'text/html' });
        if (!ble && endpoint === '/session') {
            return headers['x-one-g-pin'] === '745102' ? reply(token) : reply('ERR PIN', 403);
        }
        if (ble || endpoint !== '/command' || headers['x-one-g-key'] !== token) {
            unexpected.push(endpoint);
            return reply('ERR LOGIN', 403);
        }
        const cmd = req.postData();
        commands.push(cmd);
        if (cmd === 'CFG') return reply(config);
        if (cmd === 'ARM') return reply(String(++arm));
        if (/^[DV] /.test(cmd) && headers['x-drive'] !== String(arm)) return reply('ERR EXPIRED', 409);
        if (cmd === 'I 4') return reply('I 4 0');
        if (cmd === 'CLOSE') return reply('OK CLOSE');
        return reply('OK ' + cmd[0]);
    });
    await page.goto(ble ? 'https://fixture.invalid/' : 'http://192.168.1.88/');
    assert.equal(await page.isVisible('#auth'), !ble);
    assert.equal(await page.isVisible('#pair-panel'), ble);
    if (ble) await page.click('#pair');
    else {
        await page.fill('#pin', '110110');
        await page.click('#connect');
        await page.waitForSelector('#status.error');
        assert.equal(commands.length, 0);
        await page.fill('#pin', '745102');
        await page.click('#connect');
    }
    await page.waitForSelector('main:visible');
    assert.equal(commands[0], 'CFG');
    assert.equal(await page.isVisible('#car'), modes.includes('L'));
    assert.equal(await page.isVisible('#accessories'), !modes.includes('L'));
    assert.equal(await page.isVisible('#remote-views'), modes.includes('L') && /[^LR]/.test(modes));
    assert.equal(await page.isVisible('#doll'), modes.includes('P'));
    assert.equal(await page.locator('#channels article').count(), modes.replace(/[LR]/g, '').length);
    for (const width of [320, 1040, 390]) {
        await page.setViewportSize({ width, height: 844 });
        assert(await page.evaluate(() => document.documentElement.scrollWidth <= innerWidth));
    }
    if (process.env.SCREEN_DIR) await page.screenshot({
        path: path.join(process.env.SCREEN_DIR, (ble ? 'ble-' : 'lan-') + modes + '.png'), fullPage: true,
    });
    if (modes.includes('L')) {
        assert.equal(await page.locator('#drive-type').textContent(), modes === 'LRRL' ? '四轮差速' : '两轮差速');
        assert(!await page.isVisible('#channels'));
        for (const [width,height] of [[320,500],[320,568],[568,320],[844,390],[390,844]]) {
            await page.setViewportSize({width,height});
            const pad = await page.locator('#pad').boundingBox();
            assert(pad.y+pad.height<=height, 'driver pad cut off at '+width+'x'+height+' ('+(pad.y+pad.height)+')');
            assert(await page.locator('#pad button').evaluateAll(buttons => buttons.every(button => {
                const r = button.getBoundingClientRect();
                return button.contains(document.elementFromPoint(r.x+r.width/2,r.y+r.height/2));
            })));
            if (process.env.SCREEN_DIR && modes === 'LRBI' && !ble)
                await page.screenshot({path:path.join(process.env.SCREEN_DIR,'phone-'+height+'.png')});
        }
        const button = page.locator('[data-dir="F"]');
        const rect = await button.boundingBox();
        const cdp = await page.context().newCDPSession(page);
        await cdp.send('Input.dispatchTouchEvent', { type: 'touchStart', touchPoints: [
            { x: rect.x + rect.width / 2, y: rect.y + rect.height / 2 },
        ] });
        await pause(380);
        assert(commands.filter(cmd => cmd === 'D F 25').length >= 2);
        await cdp.send('Input.dispatchTouchEvent', { type: 'touchEnd', touchPoints: [] });
        await page.waitForFunction(() => document.getElementById('status').textContent.includes('已确认停车'));
        assert.equal(commands.at(-1), 'S');
        const n = commands.length;
        await pause(420);
        assert.equal(commands.length, n);
        await button.hover();
        await page.mouse.down();
        await pause(70);
        await page.evaluate(() => window.dispatchEvent(new Event('pagehide')));
        await page.mouse.up();
        await pause(70);
        assert.equal(commands.at(-1), 'S');
        assert.equal(commands.includes('ARM'), !ble);
        if (/[^LR]/.test(modes)) {
            await button.hover();
            await page.mouse.down();
            await pause(70);
            await page.evaluate(() => document.getElementById('show-accessories').click());
            await page.mouse.up();
            await page.waitForFunction(() => document.getElementById('status').textContent.includes('已确认停车'));
            assert.equal(commands.at(-1), 'S');
            const stopped = commands.length;
            await pause(200);
            assert.equal(commands.length, stopped);
            assert(!await page.isVisible('#pad'));
            assert(await page.isVisible('#channels'));
            await page.click('#show-car');
            assert(await page.isVisible('#pad'));
            await page.click('#show-accessories');
        }
    }
    if (modes.includes('P')) {
        await page.click('[data-motion=all]');
        await pause(75);
        assert.equal(commands.at(-1), 'M all');
        await page.getByText('执行', { exact: true }).click();
        await pause(75);
        assert.equal(commands.at(-1), 'A 1 0');
        await page.getByText('正转', { exact: true }).hover();
        await page.mouse.down();
        await pause(75);
        assert.equal(commands.at(-1), 'V 2 15');
        await page.mouse.up();
        await pause(75);
        assert.equal(commands.at(-1), 'S');
    }
    if (modes.includes('B')) {
        await page.getByText('点亮', { exact: true }).click();
        await pause(75);
        assert.equal(commands.at(-1), 'L 3 ff8000 10');
        await page.selectOption('#channels select', '1');
        assert(!await page.isVisible('#channels [type=color]'));
        await page.getByText('点亮', { exact: true }).click();
        await pause(75);
        assert.equal(commands.at(-1), 'L 3 ff8000 10 1');
        await page.selectOption('#channels select', '2');
        await page.locator('#channels [type=color]').fill('#22d3ab');
        await page.getByText('点亮', { exact: true }).click();
        await pause(75);
        assert.equal(commands.at(-1), 'L 3 22d3ab 10 2');
        if (process.env.SCREEN_DIR) await page.screenshot({
            path: path.join(process.env.SCREEN_DIR, (ble ? 'ble-' : 'lan-') + modes + '-ports.png'), fullPage: true,
        });
        await page.getByText('关灯', {exact:true}).click();
        await pause(75);
        assert.equal(commands.at(-1), 'L 3 000000 0');
        await page.getByText('读取电平', { exact: true }).click();
        await page.waitForFunction(() => document.querySelector('#status').textContent.includes('低电平'));
        assert.equal(commands.at(-1), 'I 4');
    }
    await page.click('#disconnect');
    await page.waitForSelector('#login:visible');
    await pause(70);
    if (!ble) assert.equal(commands.at(-1), 'CLOSE');
    assert.deepEqual(unexpected, []);
    await page.close();
    console.log(ble ? 'BLE' : 'LAN', modes, 'passed', commands.length, 'commands');
}

(async () => {
    const browser = await chromium.launch({ executablePath: process.env.CHROME_BIN, headless: true });
    try {
        for (const mode of ['first', 'web', 'ble', 'modem']) await setup(browser, mode);
        await firmwareUpload(browser);
        await drivePortal(browser);
        for (const ble of [false, true]) {
            for (const modes of ['LRBI', 'PVBI', 'LRRL']) await remote(browser, ble, modes);
        }
        assert.deepEqual(errors, []);
    } finally {
        await browser.close();
    }
})().catch(error => { console.error(errors, error); process.exitCode = 1; });
