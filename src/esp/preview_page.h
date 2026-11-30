#ifndef PREVIEW_PAGE_H
#define PREVIEW_PAGE_H

static const char PREVIEW_PAGE[] PROGMEM = R"page(
<!doctype html>
<html lang="zh-CN">
<head>
<meta charset="utf-8">
<meta name="viewport" content="width=device-width,initial-scale=1">
<title>MindPaw 摄像头</title>
<style>
:root { color-scheme: dark; font-family: system-ui, sans-serif; }
body { margin: 0; background: #171c23; color: #edf0f4; }
main { max-width: 640px; margin: 0 auto; padding: 24px 18px; }
figure { margin: 16px 0; background: #0c1015; aspect-ratio: 4/3; display: grid; place-items: center; }
img { width: 100%; height: 100%; object-fit: contain; }
button { padding: 10px 18px; border: 0; border-radius: 8px; background: #6cb4ff; color: #07111d; font-size: 1rem; }
#state { min-height: 1.6em; color: #aee5c2; }
.error { color: #ffbd9d !important; }
dl { display: grid; grid-template-columns: 1fr 1fr; gap: 8px 16px; }
dt { color: #adb9ca; } dd { margin: 0; text-align: right; }
</style>
</head>
<body>
<main>
<h1>MindPaw 摄像头</h1>
<button id="toggle" type="button">暂停预览</button>
<p id="state" role="status">正在连接视频流</p>
<figure><img id="frame" alt="摄像头实时画面" hidden></figure>
<dl>
<dt>ESP8266 发送帧率</dt><dd id="stream-fps">—</dd>
<dt>帧编号</dt><dd id="id">—</dd>
<dt>JPEG 大小</dt><dd id="size">—</dd>
<dt>I²C 探测往返</dt><dd id="i2c-hello">—</dd>
<dt>采集命令往返</dt><dd id="i2c-capture">—</dd>
<dt>其中 STM32 采集</dt><dd id="capture-ms">—</dd>
<dt>读取帧信息</dt><dd id="i2c-info">—</dd>
<dt>I²C 图像分块接收</dt><dd id="i2c-frame">—</dd>
<dt>释放帧请求</dt><dd id="i2c-release">—</dd>
<dt>JPEG 起止标记校验</dt><dd id="jpeg-check">—</dd>
<dt>ESP8266 取帧总耗时</dt><dd id="frame-acquire">—</dd>
<dt>视频帧写入 TCP</dt><dd id="stream-write">—</dd>
<dt>PCLK</dt><dd id="pclk">—</dd>
<dt>错误次数</dt><dd id="errors">—</dd>
</dl>
<p><a href="/status">诊断 JSON</a></p>
</main>
<script>
const $ = id => document.getElementById(id);
const frame = $('frame');
const toggle = $('toggle');
let playing = true;
let reconnectTimer;
let connectedAt;
function state(text, error = false) { $('state').textContent = text; $('state').classList.toggle('error', error); }
const formatUs = us => Number.isFinite(us) ? (us / 1000).toFixed(2) + ' ms' : '—';
async function updateStatus() {
  const info = await fetch('/status', {cache:'no-store'}).then(r => r.json());
  const interval = info.stream_frame_interval_us;
  $('stream-fps').textContent = interval > 0 ? (1e6 / interval).toFixed(1) + ' fps' : '—';
  $('id').textContent = info.frame_id || '—';
  $('size').textContent = info.frame_bytes ? info.frame_bytes + ' B' : '—';
  const hasFrame = Boolean(info.frame_id);
  $('i2c-hello').textContent = formatUs(hasFrame ? info.i2c_hello_rtt_us : null);
  $('i2c-capture').textContent = formatUs(hasFrame ? info.i2c_capture_rtt_us : null);
  $('capture-ms').textContent = hasFrame ? info.capture_ms + ' ms' : '—';
  $('i2c-info').textContent = formatUs(hasFrame ? info.i2c_frame_info_us : null);
  $('i2c-frame').textContent = formatUs(hasFrame ? info.i2c_frame_read_us : null);
  $('i2c-release').textContent = formatUs(hasFrame ? info.i2c_release_us : null);
  $('jpeg-check').textContent = formatUs(hasFrame ? info.jpeg_check_us : null);
  $('frame-acquire').textContent = formatUs(hasFrame ? info.frame_acquire_us : null);
  $('stream-write').textContent = formatUs(info.stream_write_us || null);
  $('pclk').textContent = info.pclk_hz ? (info.pclk_hz / 1e6).toFixed(2) + ' MHz' : '—';
  $('errors').textContent = info.errors;
  if (playing) {
    if (!info.streaming) {
      if (Date.now() - connectedAt >= 2000) reconnectStream();
    } else if (info.ok) {
      state('正在预览');
    } else if (info.code === 'WAITING_FOR_FIRST_FRAME') {
      state('正在等待第一帧');
    } else {
      state(info.code + ' · ' + info.reason +
        '（detail=' + info.detail + '，aux=' + info.aux + '）', true);
    }
  }
}
function connectStream() {
  if (!playing) return;
  connectedAt = Date.now();
  frame.hidden = false;
  frame.src = '/stream?t=' + Date.now();
}

function reconnectStream() {
  if (!playing || !frame.hasAttribute('src')) return;
  clearTimeout(reconnectTimer);
  state('视频流已断开，正在重连', true);
  reconnectTimer = setTimeout(connectStream, 1000);
}

frame.addEventListener('error', reconnectStream);

toggle.onclick = () => {
  playing = !playing;
  toggle.textContent = playing ? '暂停预览' : '继续预览';
  clearTimeout(reconnectTimer);
  if (playing) {
    state('正在连接视频流');
    connectStream();
  } else {
    frame.removeAttribute('src');
    frame.hidden = true;
    state('预览已暂停');
  }
};

window.addEventListener('pagehide', () => {
  clearTimeout(reconnectTimer);
  frame.removeAttribute('src');
});
window.addEventListener('pageshow', event => {
  if (event.persisted) connectStream();
});

async function pollStatus() {
  try {
    await updateStatus();
  } catch (error) {
    if (playing) state('无法获取摄像头状态', true);
  }
  setTimeout(pollStatus, 1500);
}

connectStream();
pollStatus();
</script>
</body>
</html>
)page";

#endif
