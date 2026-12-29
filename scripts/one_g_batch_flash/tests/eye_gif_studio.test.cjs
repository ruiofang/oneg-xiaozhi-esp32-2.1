// Run with Node.js, Playwright and Chromium. No network or connected board needed.
'use strict';
const assert = require('node:assert/strict');
const fs = require('node:fs');
const path = require('node:path');
const {pathToFileURL} = require('node:url');
const {chromium} = require('playwright');

const html = process.argv[2] || path.join(__dirname, '../../../docs/ONE-G/tools/eye_gif_studio.html');
const dir = process.env.GIF_TEST_OUTPUT;
if (dir) fs.mkdirSync(dir, {recursive: true});

async function test(browser) {
    const page = await browser.newPage({locale: 'zh-CN', viewport: {width: 1180, height: 1050}, reducedMotion: 'reduce'});
    const errors = [];
    page.on('pageerror', error => errors.push(error.message));
    page.on('dialog', dialog => dialog.accept());
    await page.goto(pathToFileURL(path.resolve(html)).href);
    const select = async (id, value) => {
        await page.selectOption('#' + id, value);
        await idle();
    };
    const idle = () => page.waitForFunction(() => !busy && frameRequest === 0);
    const download = async (id, filename) => {
        const event = page.waitForEvent('download');
        await page.click('#' + id);
        const file = await event;
        const bytes = fs.readFileSync(await file.path());
        if (dir) fs.writeFileSync(path.join(dir, filename), bytes);
        await idle();
        return bytes;
    };
    const upload = async (id, name, mimeType, buffer) => {
        await page.setInputFiles('#' + id, {name, mimeType, buffer});
        await idle();
    };
    const previewSize = () => page.evaluate(() => [preview.width, preview.height]);
    const assertSize = (data, w, h) => {
        assert.equal(data.subarray(0, 6).toString(), 'GIF89a');
        assert.deepEqual([data.readUInt16LE(6), data.readUInt16LE(8)], [w, h]);
        assert.equal(data[data.length - 1], 59);
    };
    // Use a full-bleed image with distinct corners to detect clipping or rotation.
    const png = Buffer.from(await page.evaluate(() => {
        const canvas = document.createElement('canvas');
        canvas.width = 320;
        canvas.height = 240;
        const ctx = canvas.getContext('2d');
        ['red', 'lime', 'blue', 'white'].forEach((color, i) => {
            ctx.fillStyle = color;
            ctx.fillRect((i % 2) * 160, Math.floor(i / 2) * 120, 160, 120);
        });
        return canvas.toDataURL().split(',')[1];
    }), 'base64');
    const pixel = (x, y) => page.evaluate(([x, y]) =>
        Array.from(previewContext.getImageData(x, y, 1, 1).data.slice(0, 3)), [x, y]);
    const black = [0, 0, 0], red = [255, 0, 0];
    assert.deepEqual(await previewSize(), [160, 160]);
    assert.equal(await page.inputValue('#scale'), '100');
    assert.equal(await page.isVisible('#usb-controls'), false);
    const initial = JSON.parse(await download('save-settings', 'default.json'));
    await select('screen', 'st7789-portrait');
    await select('rotation', '90');
    assert.deepEqual(await previewSize(), [320, 240]);
    assert.equal(await page.inputValue('#screen'), 'st7789-landscape');
    assert.equal(await page.inputValue('#art-rotation'), '0');
    assert.equal(await page.inputValue('#layout'), 'dual');
    const turned = await page.evaluate(() => preview.toDataURL());
    await select('screen', 'st7789-portrait');
    assert.equal(await page.inputValue('#rotation'), '0');
    await select('screen', 'st7789-landscape');
    assert.equal(await page.inputValue('#rotation'), '90');
    assert.equal(turned, await page.evaluate(() => preview.toDataURL()));
    assert.equal(await page.inputValue('#layout'), 'dual');
    assert.deepEqual(await previewSize(), [320, 240]);
    await page.click('#inset');
    await page.click('#frame-details summary');
    await idle();
    assert.equal(await page.innerText('#frame-size'), '288 × 216 px');
    if (dir) {
        await page.screenshot({path: path.join(dir, 'studio.png'), fullPage: true});
        await download('save-settings', 'centered.json');
    }
    const wide = await download('download', 'wide.gif');
    assertSize(wide, 320, 240);
    await page.check('#device-size');
    const device = await download('download', 'device.gif');
    assertSize(device, 213, 160);
    await page.uncheck('#device-size');
    for (const width of [320, 390, 440, 441, 680, 681, 768, 940, 941, 1024, 1180]) {
        await page.setViewportSize({width, height: width < 681 ? 844 : 1050});
        await page.evaluate(() => window.scrollTo(0, 0));
        assert.equal(await page.evaluate(() => document.documentElement.scrollWidth), width);
        const rect = await page.locator('#preview').boundingBox();
        assert(Math.abs(rect.width * 0.75 - rect.height) < 1);
        if (dir && [390, 1180].includes(width)) {
            await page.screenshot({path: path.join(dir, 'landscape-' + width + '.png')});
        }
    }
    await page.fill('#offset-x', '4');
    await page.fill('#offset-y', '-3');
    const settings = await download('save-settings', 'wide.json');
    assert.equal(JSON.parse(settings).screenRotation, 90);
    assert.equal(JSON.parse(settings).artRotation, 0);
    assert.deepEqual(JSON.parse(settings).framing, {scale: 90, offsetX: 4, offsetY: -3});
    await page.click('#scale-reset');
    await upload('settings-file', 'saved.json', 'application/json', settings);
    assert.deepEqual(await page.evaluate(() => framing), JSON.parse(settings).framing);
    const invalid = JSON.parse(settings);
    invalid.framing.offsetX = 17;
    await upload('settings-file', 'bad.json', 'application/json', Buffer.from(JSON.stringify(invalid)));
    assert.equal(await page.getAttribute('#status', 'data-error'), 'true');
    assert.deepEqual(await page.evaluate(() => framing), JSON.parse(settings).framing);
    await upload('image-file', 'happy.png', 'image/png', png);
    assert.equal(await page.isVisible('#transport'), false);
    assert.deepEqual(await pixel(19, 9), black);
    assert.deepEqual(await pixel(20, 9), red);
    assert.deepEqual(await pixel(307, 224), [255, 255, 255]);
    assert.deepEqual(await pixel(308, 224), black);
    assert.deepEqual(await pixel(307, 225), black);
    assertSize(await download('download', 'offset.gif'), 320, 240);
    await page.check('#device-size');
    const shifted = await download('download', 'shifted.gif');
    await page.click('#center');
    await idle();
    assert.deepEqual(await pixel(15, 12), black);
    assert.deepEqual(await pixel(16, 12), red);
    assert.deepEqual(await pixel(303, 227), [255, 255, 255]);
    assert.deepEqual(await pixel(304, 227), black);
    await page.uncheck('#guide');
    const fill = await download('download', 'fill.gif');
    assertSize(fill, 213, 160);
    assert(!fill.equals(shifted));
    await page.check('#guide');
    await page.uncheck('#device-size');

    // Record the real Qt bridge arguments without opening a serial port.
    await page.evaluate(async () => {
        window.oneGDesktopBridge = Promise.resolve({
            devices(cb) { cb(JSON.stringify([{serial: 'fake', port: 'mock'}])); },
            start(action, serial, target, body, layout, cb) {
                window.lastWrite = {action, serial, target, body, layout};
                cb('{"id":1}');
            },
            status(cb) { cb('{"id":1,"running":false,"message":"done","error":false}'); },
        });
        await refreshUsb();
    });
    const write = async (layout, data) => {
        await page.click('#usb-flash');
        await idle();
        assert.deepEqual(await page.evaluate(() => window.lastWrite), {
            action: 'flash', serial: 'fake', target: 'happy', body: data.toString('base64'), layout,
        });
    };
    await write('dual', fill);
    await select('usb-layout', 'single');
    await write('single', fill);
    await select('usb-layout', '');
    await page.check('#device-size');
    await select('rotation', '270');
    assert.deepEqual(await previewSize(), [320, 240]);
    assert.deepEqual(await pixel(16, 12), red);
    assert((await download('download', 'landscape270.gif')).equals(fill));
    await select('rotation', '0');
    assert.deepEqual(await previewSize(), [240, 320]);
    assert.equal(await page.inputValue('#screen'), 'st7789-portrait');
    assert.deepEqual(await pixel(22, 90), red);
    await select('rotation', '180');
    assert.deepEqual(await pixel(22, 90), red);
    await select('art-rotation', '90');
    assert.deepEqual(await previewSize(), [240, 320]);
    assert.deepEqual(await pixel(16, 20), [0, 0, 255]);
    assertSize(await download('download', 'portrait.gif'), 160, 213);
    await select('art-rotation', '270');
    assert.deepEqual(await pixel(16, 20), [0, 255, 0]);
    await select('art-rotation', '0');
    await select('rotation', '90');
    await write('dual', fill);
    await select('screen', 'st7789-square');
    await select('rotation', '0');
    assert.deepEqual(await previewSize(), [240, 240]);
    assertSize(await download('download', 'square.gif'), 160, 160);
    await select('screen', 'gc9a01');
    assert.deepEqual(await pixel(22, 42), black);
    // Sample inside the antialiased circular boundary.
    assert.deepEqual(await pixel(14, 115), red);
    assertSize(await download('download', 'round.gif'), 160, 160);
    await select('screen', 'gc9d01');
    assert.equal(await page.isVisible('#device-size'), false);
    await page.fill('#offset-x', '8');
    assert(await page.isDisabled('#offset-y'));
    await page.click('#center');
    await select('screen', 'st7789-landscape');
    await page.click('#scale-reset');
    await upload('image-file', 'animated.gif', 'image/gif', wide);
    assert.deepEqual(await page.evaluate(() => [imported.format, imported.frames.length, imported.duration]), ['GIF', 72, 3.6]);
    await page.fill('#scale', '80');
    const animation = await download('download', 'animated.gif');
    assertSize(animation, 213, 160);
    await select('rotation', '0');
    await select('rotation', '270');
    assert((await download('download', 'animated270.gif')).equals(animation));
    await page.click('#template-mode');
    await page.fill('[data-key=background]', '#2255dd');
    assertSize(await download('download', 'color.gif'), 213, 160);
    await select('layout', 'single');
    await select('screen', 'st7789-portrait');
    await select('screen', 'st7789-landscape');
    assert.equal(await page.inputValue('#layout'), 'single');
    await select('art-rotation', '270');
    const corrected = await download('save-settings', 'corrected.json');
    await select('art-rotation', '0');
    await upload('settings-file', 'corrected.json', 'application/json', corrected);
    assert.equal(await page.inputValue('#rotation'), '90');
    assert.equal(await page.inputValue('#art-rotation'), '270');
    delete initial.framing;
    delete initial.screenRotation;
    delete initial.artRotation;
    initial.version = 1;
    for (const format of ['ruio-cat-eye-gif', 'one-g-cat-eye-gif']) {
        await upload('settings-file', 'old.json', 'application/json', Buffer.from(JSON.stringify({...initial, format})));
        assert.deepEqual(await page.evaluate(() => framing), {scale: 100, offsetX: 0, offsetY: 0});
        assert.deepEqual(await previewSize(), [160, 160]);
    }
    for (const [screen, rotation] of [['st7789-portrait', 90], ['st7789-landscape', 0]]) {
        const legacy = {...initial, screen, rotation};
        await upload('settings-file', 'old.json', 'application/json', Buffer.from(JSON.stringify(legacy)));
        assert.deepEqual(await previewSize(), [320, 240]);
        assert.equal(await page.inputValue('#rotation'), '90');
        assert.equal(await page.inputValue('#art-rotation'), '0');
    }
    // A square PNG with top and bottom markers used to turn sideways at 90°.
    const square = Buffer.from(await page.evaluate(() => {
        const c = document.createElement('canvas');
        c.width = c.height = 1254;
        const ctx = c.getContext('2d');
        ctx.fillStyle = 'red';
        ctx.fillRect(0, 0, 1254, 627);
        ctx.fillStyle = 'lime';
        ctx.fillRect(0, 627, 1254, 627);
        return c.toDataURL().split(',')[1];
    }), 'base64');
    await select('screen', 'st7789-portrait');
    await upload('image-file', 'happy.png', 'image/png', square);
    await page.fill('#scale', '68');
    await select('rotation', '90');
    assert.equal(await page.innerText('#frame-size'), '218 × 164 px');
    assert.deepEqual(await pixel(160, 85), red);
    assert.deepEqual(await pixel(160, 155), [0, 255, 0]);
    const upright = await download('download', 'upright.gif');
    assertSize(upright, 213, 160);
    await select('rotation', '270');
    await write('single', upright);
    // Freeze a PNG and a different animated template, save/reload, then send one USB job.
    await page.click('#batch-add');
    await idle();
    await page.click('#batch-add');
    await idle();
    assert.equal(await page.locator('#batch-list li').count(), 1);
    await page.click('#template-mode');
    await select('preset', 'sad');
    await page.fill('#scale', '92');
    await page.click('#batch-add');
    await idle();
    assert.equal(await page.locator('#batch-list li').count(), 2);
    const bundle = await download('batch-save', 'pair.ogeyes');
    const end = bundle.indexOf(10, 12);
    assert.equal(bundle.subarray(0,12).toString(), 'ONEG-EYES-1\n');
    const rows = JSON.parse(bundle.subarray(12, end).toString());
    assert.deepEqual(rows[0], ['single','happy',upright.length]);
    assert.deepEqual(rows[1].slice(0,2), ['single','sad']);
    assert(bundle.subarray(end+1, end+1+upright.length).equals(upright));
    await page.locator('#batch-list button').first().click();
    assert.equal(await page.locator('#batch-list li').count(), 1);
    await upload('batch-file','broken.ogeyes','application/octet-stream',bundle.subarray(0,-3));
    assert.equal(await page.locator('#batch-list li').count(), 1);
    await page.click('#batch-clear');
    await upload('batch-file','pair.ogeyes','application/octet-stream',bundle);
    assert.equal(await page.locator('#batch-list li').count(), 2);
    if (dir) await page.screenshot({path:path.join(dir,'batch.png')});
    await page.click('#usb-flash-batch');
    await idle();
    assert.deepEqual(await page.evaluate(()=>window.lastWrite), {
        action:'flash-batch', serial:'fake', target:'', layout:'', body:bundle.toString('base64'),
    });
    assert.equal(await page.locator('#batch-list li').count(), 2);
    await page.setViewportSize({width: 390, height:844});
    assert(await page.evaluate(()=>document.documentElement.scrollWidth<=innerWidth));
    assert.deepEqual(errors, []);
}

(async () => {
    const browser = await chromium.launch({executablePath: process.env.CHROME_BIN, headless: true, args: ['--disable-gpu']});
    try {
        await test(browser);
        console.log('PASS: template, PNG, GIF, five screens, offsets, rotation, JSON, downloads and simulated desktop USB');
    } finally {
        await browser.close();
    }
})().catch(error => { console.error(error); process.exitCode = 1; });
