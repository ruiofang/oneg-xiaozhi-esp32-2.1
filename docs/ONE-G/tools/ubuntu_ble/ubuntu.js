// Loaded only from the Ubuntu launcher's private loopback URL.
window.oneGUbuntu = (() => {
  const el = id => document.getElementById(id);
  const socket = new WebSocket('ws://' + location.host + location.pathname + 'ble');
  const calls = new Map();
  let seq = 0, show, onLost, linked = false, scanning = false, connecting = false;
  function ready() {
    const running = socket.readyState === WebSocket.OPEN;
    el('scan').disabled = !running || scanning || connecting;
    el('devices').disabled = !running || scanning || connecting || !el('devices').options.length;
    el('pair').disabled = el('devices').disabled || !el('devices').value;
  }
  function rpc(op, fields, timeout) {
    return new Promise((resolve,reject) => {
      if (socket.readyState !== WebSocket.OPEN) {
        reject(Error('本机程序已关闭，请重新启动 ONE-G-BLE'));
        return;
      }
      const id = ++seq;
      const timer = setTimeout(() => {
        calls.delete(id);
        reject(Error('蓝牙等待超时，请检查设备后重新连接'));
        // A timed out movement must never be replayed on a new connection.
        if (op === 'send' || op === 'connect') {
          const notify = onLost;
          linked = true;
          disconnect();
          if (notify) notify();
        }
      },timeout);
      calls.set(id, {resolve,reject,timer});
      socket.send(JSON.stringify({op,id,...fields}));
    });
  }
  function lost() {
    linked = false;
    const notify = onLost;
    onLost = null;
    if (notify) notify();
  }
  function disconnect() {
    onLost = null;
    if (!linked) return;
    linked = false;
    rpc('disconnect',{},8000).catch(()=>{});
  }
  socket.onmessage = event => {
    const data = JSON.parse(event.data);
    if (data.lost) {
      lost();
      show('蓝牙已断开，请先确认车辆停稳，再重新扫描',true);
      ready();
      return;
    }
    if (data.status) { show(data.status); return; }
    const job = calls.get(data.id);
    if (!job) return;
    calls.delete(data.id);
    clearTimeout(job.timer);
    if (data.disconnected) lost();
    if (data.error) job.reject(Error(data.error));
    else job.resolve(data.value);
  };
  window.addEventListener('pagehide', () => socket.close());
  socket.onopen = () => {
    ready();
    show('Ubuntu 蓝牙已就绪，请扫描设备');
  };
  socket.onclose = () => {
    for (const job of calls.values()) {
      clearTimeout(job.timer);
      job.reject(Error('本机连接已关闭'));
    }
    calls.clear();
    lost();
    ready();
    show('本机连接已关闭，请只保留一个窗口并重新启动 ONE-G-BLE',true);
  };
  async function scan() {
    if (scanning || connecting || linked) return;
    scanning = true;
    const choices = el('devices');
    choices.replaceChildren();
    ready();
    show('正在搜索附近的 ONE-G…');
    try {
      const results = await rpc('scan',{},16000);
      for (const d of results) choices.add(new Option(d.name+'  ·  '+d.address,d.id));
      show('已找到 '+results.length+' 台，请核对名称并输入控制码');
    } catch (e) { show(e.message,true); }
    finally { scanning = false; ready(); }
  }
  function setup(status) {
    show = status;
    document.title = 'ONE-G · Ubuntu 蓝牙遥控';
    document.querySelector('header h1 span').textContent = 'Ubuntu 蓝牙遥控';
    el('pair-panel').innerHTML =
      '<div class="row"><h2>连接 ONE-G</h2><button id="scan">扫描设备</button></div>'+
      '<p>主控选择蓝牙模式，联网后断开手机遥控。直接在这里连接，无需先在系统设置中配对。</p>'+
      '<label for="devices">附近设备</label><select id="devices"></select>'+
      '<label for="local-pin">六位控制码</label>'+
      '<input id="local-pin" type="password" inputmode="numeric" maxlength="6" autocomplete="off" placeholder="初始码 123456，改过请用新码">'+
      '<button type="button" id="pair" class="primary">配对并连接</button>'+
      '<p id="bt-tip">首次连接仅读取通道配置。关闭本页会断开蓝牙。</p>';
    el('scan').onclick = scan;
    el('local-pin').onkeydown = e => { if (e.key === 'Enter') el('pair').click(); };
    show('正在连接本机蓝牙工具…');
    ready();
  }
  async function connect(status,offline) {
    const pin=el('local-pin');
    if(!/^[1-9][0-9]{5}$/.test(pin.value)) {
      pin.focus();
      throw Error('请输入六位数字控制码');
    }
    connecting=true;
    ready();
    const result=rpc('connect',{choice:el('devices').value,pin:pin.value},45000);
    pin.value='';
    try {
      const device=await result;
      onLost=offline;
      linked=true;
      return device;
    } finally { connecting=false; }
  }
  async function send(command,timeout) {
    if (!linked) throw Error('请重新连接蓝牙');
    const reply=await rpc('send',{command,at:Date.now()},timeout);
    if (reply.startsWith('ERR')) throw Error(messages[reply]||reply);
    return reply;
  }
  return {setup,connect,send,disconnect,ready};
})();
