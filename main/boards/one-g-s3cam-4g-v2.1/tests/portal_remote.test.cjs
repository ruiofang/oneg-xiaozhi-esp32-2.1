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
// Read esp_app_desc_t from the candidate image, so the simulated device and
// the upgrade confirmation always report the version that was actually built.
assert.equal(app.readUInt32LE(32), 0xabcd5432);
const appVersion = app.subarray(48, 80).toString('utf8').split('\0')[0];
const appHash = app.subarray(176, 208).toString('hex');
assert(appVersion && appVersion === JSON.parse(fs.readFileSync(path.join(build, 'project_description.json'), 'utf8')).project_version,
       'Firmware version must match the configured project version');
const firmwareLabel = '当前运行版本 ' + appVersion + ' · 应用标识 ' + appHash.slice(0, 8);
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
    let stc = 'car1', lastLight;
    let config = {
        remote_mode: transport === 'ble' ? 'ble' : 'web',
        ble_available: true, pin_set: true, default_pin: transport === 'first',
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
        case '/firmware/status': return reply({ phase: 'idle', running: { version: appVersion, elf_sha256: appHash } });
        case '/advanced/config': return reply({ ota_auto: false });
        case '/hardware/config':
            return reply({ panel: 0, modem, dual_screen: false, layout_available: true, doll_available: !modem });
        case '/wake-word/config': return reply({ text: '你好小美', command: 'ni hao xiao mei' });
        case '/doll/port': {
            assert(post && !modem);
            const data = req.postDataJSON();
            if (data.action === 'foil') return reply({ok:true,ready:true,down:false,baseline:10000,count:10050,presses:3});
            if (data.mode === 4) return reply({ok:true,channel:data.channel,ms:data.action==='vibrate'?260:0});
            if (data.action === 'probe') {
                assert.deepEqual(data, { action: 'probe' });
                if (stc === 'offline') return route.fulfill({ status: 500, body: 'STC 无回复。请检查 H6。' });
                if (stc === 'vib1') return reply({ ok: true, build: '20261229-vib1', max_effect: 3,
                    vib_mask: 1, input_mask: 2, rgb_mask: 0, spin_mask: 0, enable_mask: 0, levels: 0, io_events: true });
                return reply({ ok: true, build: (stc === 'rgb1' ? '20261229-' : '20261228-') + stc, rgb_mask: stc === 'car1' ? 0 : 1,
                               max_effect: stc === 'rgb1' ? 3 : stc === 'car3' ? 2 : 0,
                               input_mask: 0, spin_mask: 0, enable_mask: 0, levels: 0 });
            }
            if (stc === 'car1') return route.fulfill({ status: 500, body: 'STC 未应用设置，rgb_mask 要求 1，实读 0。' });
            if (stc === 'lost') return route.abort();
            if (data.mode === 1 && data.effect !== undefined) {
                lastLight = {ok:true, ...data, count:data.led_count};
                if (data.effect === 2) Object.assign(lastLight, {on_ms:data.rise_ms,off_ms:data.fall_ms});
            }
            return reply(data.mode === 1 ? lastLight : {ok:true, ...data});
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
    assert.equal(await page.textContent('#firmware-version'), firmwareLabel);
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
            await probe('rgb1', /20261229-rgb1.*自定义呼吸和闪烁时间/);
            assert(!await ch1.getByText(/每次进入有效电平/).isVisible());
            const time = key => ch1.locator('[name='+key+']');
            const period = ch1.locator('.light-period');
            const capture = async name => {
                assert(await page.evaluate(()=>document.documentElement.scrollWidth<=innerWidth));
                await page.setViewportSize({width:320,height:568});
                assert(await page.evaluate(()=>document.documentElement.scrollWidth<=innerWidth));
                await page.setViewportSize(viewport);
                if (process.env.SENSOR_SHOT && transport==='ble') {
                    await page.setViewportSize({width:414,height:1300});
                    await ch1.evaluate(el=>el.scrollIntoView({block:'center'}));
                    await ch1.screenshot({path:path.join(process.env.SENSOR_SHOT,name+'.png')});
                    await page.setViewportSize(viewport);
                }
            };
            await time('effect').selectOption('1');
            await time('brightness').fill('30');
            await testLight(/流动彩虹.*亮度 30%/);
            await capture('rgb-rainbow');
            await time('effect').selectOption('2');
            assert.equal(await time('rise_ms').inputValue(),'1000');
            assert(!await time('on_ms').isVisible());
            await time('rise_ms').fill('650');
            await time('fall_ms').fill('1350');
            assert.equal(await period.textContent(), '每轮 2000 ms · 0.5 Hz');
            await testLight(/呼吸灯.*RGB.*亮度 30%.*渐亮 650 ms，渐暗 1350 ms/);
            await capture('rgb-breathe');
            await time('effect').selectOption('3');
            assert(!await time('rise_ms').isVisible());
            await time('on_ms').fill('200');
            await time('off_ms').fill('299');
            assert.match(await period.textContent(),/至少 500/);
            assert(!await page.locator('#doll-form').evaluate(el=>el.checkValidity()));
            const before = calls.filter(x=>x==='POST /doll/port').length;
            await ch1.getByRole('button',{name:'试灯'}).click();
            assert.equal(calls.filter(x=>x==='POST /doll/port').length,before);
            await time('off_ms').fill('800');
            assert.equal(await period.textContent(), '每轮 1000 ms · 1 Hz');
            await testLight(/闪烁灯.*亮灯 200 ms，灭灯 800 ms/);
            await capture('rgb-blink');
            await time('effect').selectOption('2');
            assert.equal(await time('rise_ms').inputValue(),'650');
            await ch1.getByRole('button',{name:'读取灯光'}).click();
            await ch1.locator('.port-result').filter({hasText:/闪烁灯.*亮灯 200 ms/}).waitFor();
            await ch1.getByRole('button', {name: '关灯'}).click();
            await ch1.locator('.port-result').filter({hasText: /亮度 0%/}).waitFor();
            assert.equal(await ch1.locator('[name=effect]').inputValue(), '2');
            stc = 'lost';
            await testLight(/未收到主控/);
        }
        if (transport === 'web') {
            const ch1 = page.locator('.doll-channel').nth(0);
            const ch2 = page.locator('.doll-channel').nth(1);
            const foil = page.locator('#foil-card');
            await foil.locator('summary').click();
            assert.equal(await page.inputValue('#foil-mode'),'0');
            await page.selectOption('#foil-mode','1');
            assert(await page.isDisabled('#foil-read'));
            await page.fill('#foil-threshold','2.1');
            await ch1.locator('summary').click();
            await ch1.locator('[name=mode]').selectOption('4');
            await ch1.locator('[name=vib_ms]').fill('260');
            await ch2.locator('summary').click();
            await ch2.locator('[name=mode]').selectOption('2');
            for (const p of [foil, ch2]) {
                await p.locator('[name=vib_target]').selectOption('1');
                assert(await p.locator('[name=io_target] option').nth(1).isDisabled());
            }
            await foil.locator('[name=io_action]').selectOption('5');
            const restart=page.waitForResponse('**/reboot');
            await page.click('#doll-save');
            await restart;
            assert.equal(saved.foil.threshold,21);
            assert.equal(saved.foil.vib_target,1);
            assert.equal(saved.foil.io_action,5);
            assert.equal(saved.channels[0].vib_ms,260);
            assert.equal(saved.channels[1].vib_target,1);
            stc = 'vib1';
            await visit();
            await page.click('#doll-tab-button');
            await page.click('#stc-check');
            await page.locator('#stc-check-result').filter({ hasText: /20261229-vib1.*CH1 震动、CH2 输入.*设置一致/ }).waitFor();
            await foil.locator('summary').click();
            await page.click('#foil-read');
            await page.locator('#foil-result').filter({hasText:/累计 3 次.*0.5%/}).waitFor();
            await ch1.locator('summary').click();
            await ch1.getByText('试震一次',{exact:true}).click();
            await ch1.locator('.port-result').filter({hasText:/260 ms/}).waitFor();
            await ch1.getByText('停止震动',{exact:true}).click();
            await ch1.locator('.port-result').filter({hasText:'已停止'}).waitFor();
            if(process.env.SENSOR_SHOT) await foil.screenshot({path:path.join(process.env.SENSOR_SHOT,'foil.png')});
        }
        await page.click('#remote-settings summary');
        assert.equal(await page.isChecked('#remote-ble'), transport === 'ble');
        assert.equal(await page.isChecked('#remote-lan'), transport !== 'ble');
        if (transport === 'first') {
            if (process.env.SENSOR_SHOT) await page.locator('#remote-settings').screenshot({
                path:path.join(process.env.SENSOR_SHOT,'default-code.png')
            });
            await page.check('#remote-ble');
            assert.match(await page.getAttribute('#remote-pin','placeholder'),/123456/);
            assert(await page.locator('#doll-form').evaluate(el => el.checkValidity()));
            await page.fill('#remote-pin', '000012');
            assert(!await page.locator('#doll-form').evaluate(el => el.checkValidity()));
            // A bad remote PIN must never block the separate Wi-Fi form.
        } else if (transport === 'ble') {
            await page.check('#remote-lan');
            const panel = n => page.locator('.doll-channel').nth(n-1);
            const field = (n,key) => panel(n).locator('[name='+key+']');
            for (const i of [2,3]) {
                await panel(i).locator('summary').click();
                await field(i,'mode').selectOption('2');
                await field(i,'io_action').selectOption('1');
                assert.deepEqual(await field(i,'io_target').evaluate(el=>Array.from(el.options,o=>o.disabled)),[false,true,true,i===3,false]);
                await field(i,'io_target').selectOption('4');
            }
            await page.click('#doll-save');
            assert.match(await panel(3).locator('.port-result').textContent(),/其他输入占用/);
            await field(3,'io_action').selectOption('5');
            assert(!await field(3,'io_target').isVisible());
            await field(3,'io_action').selectOption('3');
            await field(3,'active_level').selectOption('1');
            await field(2,'io_type').selectOption('1');
            await field(2,'active_deg').fill('45');
            await panel(4).locator('summary').click();
            await field(4,'max_deg').fill('40');
            await page.click('#doll-save');
            assert.match(await panel(2).locator('.port-result').textContent(),/限位/);
            await field(4,'max_deg').fill('90');
            const reboot = page.waitForResponse('**/reboot');
            await page.click('#doll-save');
            await reboot;
            assert(await page.isDisabled('#stc-check'));
            assert(await page.isDisabled('#doll-save'));
            assert.equal(await page.locator('.port-result').first().textContent(), '');
            assert.equal(saved.remote_mode, 'web');
            assert.equal(saved.channels[0].effect, 2);
            assert.equal(saved.channels[0].brightness, 30);
            for (const [key,value] of Object.entries({rise_ms:650,fall_ms:1350,on_ms:200,off_ms:800}))
                assert.equal(saved.channels[0][key],value);
            assert.equal(saved.channels[1].active_deg,45);
            assert.equal(saved.channels[1].io_target,4);
            assert.equal(saved.channels[2].active_level,1);
            assert(!('control_pin' in saved));
            config.remote_mode = 'ble';
            await visit();
            assert.equal(await page.locator('.doll-channel [name=effect]').first().inputValue(), '2');
            assert.equal(await field(1,'fall_ms').inputValue(),'1350');
            assert.equal(await field(1,'off_ms').inputValue(),'800');
            await page.click('#doll-tab-button');
            assert.equal(await field(2,'io_type').inputValue(),'1');
            assert.equal(await field(3,'io_action').inputValue(),'3');
            if (process.env.SENSOR_SHOT) {
                await page.setViewportSize({width:414,height:1100});
                for (const i of [2,3]) {
                    await panel(i).locator('summary').click();
                    await panel(i).screenshot({path:path.join(process.env.SENSOR_SHOT,'input'+i+'.png')});
                }
                await page.setViewportSize(viewport);
            }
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
    let config = {car_mode: false, car_speed: 25, remote_mode: 'web', ble_available: true, pin_set:true,
        channels: [1,2,3,4].map(channel => ({
            channel, mode: 0, wheel: 0, pin: 'P2' + (channel-1), role: 5-channel,
            stop_us: 1500, span_us: 300, spin_reversed: false, reversed: false, release_after_motion: true,
            min_deg: -90, max_deg: 90, low_us: 500, center_us: 1500, high_us: 2500, amplitude_deg: 30,
            hold_ms: 400, count: 3, led_count: 60, r: 255, g: 128, b: 0, brightness: 30, effect: 1, custom_name: '',
        }))};
    const calls = [];
    let fault = false, armDelay = 0, scanning = false, scanPolls = 0;
    let saveError = '', reboots = 0;
    await page.route('**/*', async route => {
        const req = route.request(), path = new URL(req.url()).pathname;
        if (path === '/') return route.fulfill({body: portal, contentType: 'text/html; charset=utf-8'});
        if (path === '/scan' && scanning) {
            ++scanPolls;
            return route.fulfill({json:{aps:[], scanning:true}});
        }
        if (path === '/doll/config') {
            if (req.method() !== 'POST') return route.fulfill({json: config});
            if (saveError) return route.fulfill({status: 500, body: saveError});
            config = {...config, ...req.postDataJSON()};
            return route.fulfill({json: {success: true}});
        }
        if (path === '/reboot') ++reboots;
        if (path === '/doll/drive') {
            const data = req.postDataJSON();
            calls.push(data);
            if (data.action === 'speed') {
                config.car_speed=data.speed;
                return route.fulfill({json:{ok:true,speed:data.speed}});
            }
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
        assert(calls.slice(end).every(req=>req.action==='speed'), 'no motion after stop');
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
    assert.equal(await field(3,'effect').inputValue(),'1');
    assert.equal(await field(3,'brightness').inputValue(),'30');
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
    assert.equal(await page.inputValue('#car-speed'),'26');
    await page.waitForFunction(()=>document.querySelector('#drive-save').textContent.includes('已保存 26%'));
    assert.equal(calls.filter(x=>x.action==='speed').length,1);
    assert.equal(config.car_speed,26);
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
    assert.equal(await page.inputValue('#drive-speed'),'26');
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

    // Reproduce a two-wheel build with touch feedback and a rainbow strip.
    // A failed write must keep the form editable without initiating a reboot.
    await page.click('#doll-tab-button');
    await page.check('#car-mode');
    await page.click('#car-two');
    for (const [n, mode] of [[3, '4'], [4, '1']]) {
        await panel(n).locator('summary').click();
        await field(n, 'mode').selectOption(mode);
    }
    await field(4, 'effect').selectOption('1');
    await field(4, 'led_count').fill('60');
    await field(4, 'brightness').fill('30');
    await page.click('#foil-card summary');
    await page.selectOption('#foil-mode', '1');
    await page.fill('#foil-threshold', '1.5');
    await page.selectOption('#foil-rule [name=io_action]', '0');
    await page.selectOption('#foil-rule [name=vib_target]', '3');
    const before = reboots;
    saveError = '主控配置区可用空间不足（0x1105）';
    await page.click('#doll-save');
    await page.locator('#doll-status').filter({hasText: saveError}).waitFor();
    assert.equal(reboots, before);
    assert(await page.isEnabled('#doll-save'));
    assert.equal(await page.inputValue('#foil-rule [name=vib_target]'), '3');
    saveError = '';
    await save();
    assert.deepEqual(config.channels.map(c => c.mode), [3, 3, 4, 1]);
    assert.deepEqual(config.channels.slice(0, 2).map(c => c.wheel), [1, 2]);
    assert.equal(config.foil.threshold, 15);
    assert.equal(config.foil.io_action, 0);
    assert.equal(config.foil.vib_target, 3);
    assert.equal(config.channels[3].brightness, 30);
    assert.equal(config.channels[3].led_count, 60);
    assert.equal(config.channels[3].effect, 1);
    await go();
    await page.click('#doll-tab-button');
    assert.equal(await page.inputValue('#foil-rule [name=vib_target]'), '3');
    await page.close();
    console.log('AP driver, lockout, 2/4 wheels, stop, IO1 + CH3 vibration + CH4 RGB save/retry passed');
}

async function firmwareUpload(browser) {
    // Exercise the AP upload using the actual candidate image. Never send a
    // request to a device. A simulated reboot initially reports the old slot.
    const page = await phone(browser);
    const target = { version: appVersion, address: 0x350000, elf_sha256: appHash };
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
    assert.equal(await page.textContent('#firmware-version'), firmwareLabel);
    await page.close();
    console.log('AP firmware form, retry and restart identity passed', received, 'bytes', firmwareLabel);
}

async function bleErrors(browser) {
    for (const test of ['unsupported','cancel','disconnect','wrongService']) {
        const page = await phone(browser);
        await page.addInitScript(test => {
            let onDisconnect;
            const bluetooth = {
                requestDevice() {
                    if (test === 'cancel') throw new DOMException('Cancelled','NotFoundError');
                    return {
                        name:'ONE-G-024A',
                        addEventListener(_,fn) { onDisconnect=fn; },
                        removeEventListener() { onDisconnect=null; },
                        gatt:{
                            connected:false,
                            async connect() { this.connected=true;return this; },
                            async getPrimaryService() {
                                if(test==='disconnect'){
                                    this.connected=false;
                                    onDisconnect();
                                    throw new DOMException('Disconnect','NetworkError');
                                }
                                throw new DOMException('No service','NotFoundError');
                            },
                            disconnect() { this.connected=false; },
                        },
                    };
                },
            };
            Object.defineProperty(navigator,'bluetooth',{value:test==='unsupported'?undefined:bluetooth});
        },test);
        await page.route('**/*',route=>route.fulfill({body:gunzipSync(control),contentType:'text/html'}));
        await page.goto('https://fixture.invalid/');
        if(test!=='unsupported') await page.click('#pair');
        await page.waitForSelector('#status.error');
        const expected={unsupported:'未启用网页蓝牙',cancel:'未选中设备',disconnect:'配对时连接断开',wrongService:'未找到 ONE-G'};
        assert((await page.innerText('#status')).includes(expected[test]));
        assert.equal(await page.isDisabled('#pair'),test==='unsupported');
        assert(!await page.isVisible('main'));
        assert(await page.evaluate(()=>!device && !rx && !tx && !waiting && !cancelSetup));
        await page.close();
    }
    console.log('BLE unsupported, chooser cancellation, early disconnect and missing service passed');
}

async function remote(browser, ble, modes) {
    const page = await phone(browser);
    const commands = [], unexpected = [];
    let config = 'CFG ' + modes + (modes.includes('L') ? ' 25' : ' 0');
    let arm = 0;
    let fault = '';
    const renewals = [];
    const sequences = [];
    const token = 'd'.repeat(32);
    if (ble) {
        await page.exposeFunction('notifyRemote', cmd => {
            commands.push(cmd);
            if(cmd.startsWith('SPEED ')){
                config='CFG '+modes+' '+cmd.split(' ')[1];
                return 'OK '+cmd;
            }
            return cmd === 'CFG' ? config : cmd === 'I 4' ? 'I 4 0' : 'OK ' + cmd[0];
        });
        await page.addInitScript(simulatePrompt => {
            const uuid = i => '6e40000' + i + '-b5a3-f393-e0a9-e50e24dcca9e';
            let onNotify, disconnected, writing=false;
            window.setupAttempts={subscribe:0,config:0};
            const tx = {
                addEventListener(event, fn) { if (event === 'characteristicvaluechanged') onNotify = fn; },
                removeEventListener() { onNotify = null; },
                async startNotifications() {
                    if(++window.setupAttempts.subscribe===1 && simulatePrompt)
                        throw new DOMException('Authentication required','NetworkError');
                },
            };
            const service = {
                getCharacteristic(id) {
                    if (id === uuid(3)) return tx;
                    if (id !== uuid(2)) throw Error('Wrong NUS RX');
                    return {
                        async writeValueWithResponse(bytes) {
                            if (bytes.length > 20) throw Error('Too long');
                            const cmd = new TextDecoder().decode(bytes);
                            if (cmd==='CFG' && ++window.setupAttempts.config===1 && simulatePrompt)
                                throw new DOMException('Insufficient encryption','NetworkError');
                            if (writing) throw Error('Overlapping ATT writes');
                            writing=true;
                            const reply = await window.notifyRemote(cmd);
                            tx.value=new DataView(new TextEncoder().encode(reply+'\n').buffer);
                            onNotify({target:tx});
                            await new Promise(r=>setTimeout(r,8));
                            writing=false;
                        },
                    };
                },
            };
            Object.defineProperty(navigator, 'bluetooth', { value: {
                requestDevice(options) {
                    if (options.filters[0].services[0] !== uuid(1)) throw Error('Wrong advertised service');
                    if (options.filters[1].namePrefix!=='ONE-G-' || options.optionalServices[0]!==uuid(1))
                        throw Error('No discovery by name');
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
        },modes==='LRBI');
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
        if (cmd.startsWith('SPEED ')) {
            config='CFG '+modes+' '+cmd.split(' ')[1];
            return reply('OK '+cmd);
        }
        if (cmd === 'ARM') {sequences.length=0;return reply(String(++arm));}
        if (/^[DV] /.test(cmd)) {
            if(headers['x-drive'] !== String(arm)) return reply('ERR EXPIRED', 409);
            sequences.push(Number(headers['x-drive-seq']));
        }
        if (cmd.startsWith('D ') && fault) {
            if (fault === 'expired') return reply('ERR EXPIRED',409);
            if (fault === 'board') return reply('ERR BOARD');
            if (fault === 'lost') return route.abort();
            renewals.push(Date.now());
            const delay = fault==='slow'?290:fault==='oneLate' && sequences.length!==3?22:460;
            return setTimeout(()=>reply('OK D').catch(()=>{}),delay);
        }
        if (cmd === 'I 4') return reply('I 4 0');
        if (cmd === 'CLOSE') return reply('OK CLOSE');
        return reply('OK ' + cmd[0]);
    });
    await page.goto(ble ? 'https://fixture.invalid/' : 'http://192.168.1.88/');
    assert.equal(await page.isVisible('#auth'), !ble);
    assert.equal(await page.isVisible('#pair-panel'), ble);
    if (ble) {
        if (process.env.SCREEN_DIR && modes==='LRBI') await page.screenshot({
            path:path.join(process.env.SCREEN_DIR,'ble-setup.png'), fullPage:true,
        });
        await page.click('#pair');
    }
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
    if(ble && modes==='LRBI') {
        assert.deepEqual(await page.evaluate(()=>window.setupAttempts),{subscribe:2,config:2});
        assert.deepEqual(commands,['CFG']);
    }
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
        if (modes === 'LRRL') {
            await page.locator('#speed').fill('34');
            await page.locator('#speed').fill('87');
            await page.waitForFunction(()=>document.querySelector('#speed-save').textContent.includes('已保存 87%'));
            assert.deepEqual(commands.filter(c=>c.startsWith('SPEED ')),['SPEED 87']);
            assert.equal(config,'CFG LRRL 87');
            await page.locator('#speed').fill('87');
            await pause(450);
            assert.equal(commands.filter(c=>c.startsWith('SPEED ')).length,1);
        }
        if (!ble && modes === 'LRBI') {
            fault = 'oneLate';
            await page.locator('#speed').fill('65');
            const start=commands.length;
            await button.hover();
            await page.mouse.down();
            await pause(1200);
            assert(sequences.length>=7);
            assert.deepEqual(sequences,sequences.map((_,i)=>i+1));
            assert.deepEqual(commands.slice(start),['ARM',...sequences.map(()=>'D F 65')]);
            assert((await page.innerText('#status')).includes('松开停车'));
            await page.mouse.up();
            await page.waitForFunction(()=>document.querySelector('#status').textContent.includes('已确认停车'));
            assert.equal(commands.at(-1),'S');
            await page.waitForFunction(()=>document.querySelector('#speed-save').textContent.includes('已保存 65%'));
            assert.equal(commands.at(-1),'SPEED 65');
            renewals.length=0;
            fault = 'slow';
            await button.hover();
            await page.mouse.down();
            await pause(1000);
            await page.mouse.up();
            await page.waitForFunction(()=>document.querySelector('#status').textContent.includes('已确认停车'));
            assert(renewals.length >= 3 && renewals[2]-renewals[1]<400);
            fault = 'timeout';
            await button.hover();
            await page.mouse.down();
            await page.waitForFunction(()=>hold?.pending?.size===2);
            await page.mouse.up();
            await page.waitForFunction(()=>document.querySelector('#status').textContent.includes('已确认停车'));
            assert.equal(commands.at(-1),'S');
            const afterStop=commands.length;
            await pause(530);
            assert.equal(commands.length,afterStop);
            assert.equal(sequences.length,2);
            for (const [kind,reason] of Object.entries({expired:'已过期',board:'扩展板未确认',lost:'局域网请求失败',timeout:'350 毫秒'})) {
                fault = kind;
                await button.hover();
                await page.mouse.down();
                await page.waitForFunction(reason => {
                    const text = document.querySelector('#status').textContent;
                    return text.includes(reason) && text.includes('已确认停车');
                },reason);
                await page.mouse.up();
                const end = commands.length;
                await pause(240);
                assert.equal(commands.length,end);
                assert.equal(commands.at(-1),'S');
            }
            fault = '';
        }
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
    if (modes.includes('H')) {
        await page.getByText('震动一次',{exact:true}).click();
        await pause(75);
        assert.equal(commands.at(-1),'H 1 1');
        await page.getByText('停止震动',{exact:true}).click();
        await pause(75);
        assert.equal(commands.at(-1),'H 1 0');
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
        assert.equal(commands.at(-1), 'V 2 50');
        await page.mouse.up();
        await pause(75);
        assert.equal(commands.at(-1), 'S');
    }
    if (modes.includes('B')) {
        const light = page.locator('#channels article').filter({hasText:'WS2812'});
        const time = name=>light.locator('[name='+name+']');
        const apply = light.getByText('点亮',{exact:true});
        const sendLight = async expected=>{
            await apply.click();
            await pause(75);
            assert.equal(commands.at(-1),expected);
            assert(expected.length<=20);
        };
        assert.equal(await light.locator('select').inputValue(), '1');
        assert(!await page.isVisible('#channels [type=color]'));
        await sendLight('L 3 ff8000 30 1');
        await page.selectOption('#channels select','0');
        await sendLight('L 3 ff8000 30');
        await page.selectOption('#channels select', '2');
        await page.locator('#channels [type=color]').fill('#22d3ab');
        await sendLight('L 3222d3ab1e03e803e8');
        await time('rise_ms').fill('30000');
        await time('fall_ms').fill('30000');
        await sendLight('L 3222d3ab1e75307530');
        await page.selectOption('#channels select','3');
        assert(!await time('rise_ms').isVisible());
        await time('on_ms').fill('99');
        assert(await apply.isDisabled());
        await time('on_ms').fill('200');
        await time('off_ms').fill('250');
        assert(await apply.isDisabled());
        await time('off_ms').fill('800');
        assert.equal(await light.locator('.light-time output').textContent(),'每轮 1000 ms · 1 Hz');
        await sendLight('L 3322d3ab1e00c80320');
        for (const width of [320, 1040, 390]) {
            await page.setViewportSize({width,height:844});
            assert(await page.evaluate(()=>document.documentElement.scrollWidth<=innerWidth));
        }
        if (process.env.SENSOR_SHOT && !ble && modes==='LRBI')
            await light.screenshot({path:path.join(process.env.SENSOR_SHOT,'rgb-remote.png')});
        if (process.env.SCREEN_DIR) await page.screenshot({
            path: path.join(process.env.SCREEN_DIR, (ble ? 'ble-' : 'lan-') + modes + '-ports.png'), fullPage: true,
        });
        await page.selectOption('#channels select','2');
        assert.equal(await time('fall_ms').inputValue(),'30000');
        await time('rise_ms').fill('');
        assert(await apply.isDisabled());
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
        await bleErrors(browser);
        for (const ble of [false, true]) {
            for (const modes of ['LRBI', 'PVBI', 'LRRL', 'HIII']) await remote(browser, ble, modes);
        }
        assert.deepEqual(errors, []);
    } finally {
        await browser.close();
    }
})().catch(error => { console.error(errors, error); process.exitCode = 1; });
