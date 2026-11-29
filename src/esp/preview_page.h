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
<button id="capture">抓拍一帧</button>
<p id="state" role="status">等待抓拍</p>
<figure><img id="frame" alt="等待摄像头图像" hidden></figure>
<dl>
<dt>帧编号</dt><dd id="id">—</dd>
<dt>JPEG 大小</dt><dd id="size">—</dd>
<dt>STM32 采集耗时</dt><dd id="capture-ms">—</dd>
<dt>PCLK</dt><dd id="pclk">—</dd>
<dt>错误次数</dt><dd id="errors">—</dd>
</dl>
<p><a href="/status">诊断 JSON</a></p>
</main>
<script>
const $ = id => document.getElementById(id);
let currentUrl = null;
function state(text, error = false) { $('state').textContent = text; $('state').classList.toggle('error', error); }
async function updateStatus() {
  const info = await fetch('/status', {cache:'no-store'}).then(r => r.json());
  $('id').textContent = info.frame_id || '—';
  $('size').textContent = info.frame_bytes ? info.frame_bytes + ' B' : '—';
  $('capture-ms').textContent = info.capture_ms ? info.capture_ms + ' ms' : '—';
  $('pclk').textContent = info.pclk_hz ? (info.pclk_hz / 1e6).toFixed(2) + ' MHz' : '—';
  $('errors').textContent = info.errors;
  return info;
}
$('capture').onclick = async () => {
  $('capture').disabled = true;
  state('正在采集并传输 JPEG …');
  try {
    const reply = await fetch('/capture', {method:'POST', cache:'no-store'});
    if (!reply.ok) {
      const info = await updateStatus();
      throw new Error(info.code + ' · ' + info.reason +
        '（detail=' + info.detail + '，aux=' + info.aux + '）');
    }
    const image = await fetch('/jpg?ts=' + Date.now(), {cache:'no-store'});
    if (!image.ok) throw new Error('JPEG 暂不可用');
    const url = URL.createObjectURL(await image.blob());
    const candidate = new Image();
    candidate.src = url;
    try {
      await candidate.decode();
    } catch (error) {
      URL.revokeObjectURL(url);
      throw error;
    }
    $('frame').src = url;
    $('frame').hidden = false;
    if (currentUrl) URL.revokeObjectURL(currentUrl);
    currentUrl = url;
    state('已显示最新 JPEG');
    await updateStatus();
  } catch (error) {
    state(error.message, true);
    await updateStatus().catch(() => {});
  } finally {
    $('capture').disabled = false;
  }
};
updateStatus().catch(() => state('ESP8266 尚未连接', true));
</script>
</body>
</html>
)page";

#endif
