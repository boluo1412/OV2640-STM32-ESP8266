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
  h1 { font-size: 1.5rem; margin: 0 0 16px; }
  figure { margin: 0; background: #0c1015; aspect-ratio: 4/3; display: grid; place-items: center; }
  img { width: 100%; height: 100%; object-fit: contain; }
  #state { margin: 14px 0; min-height: 1.6em; color: #aee5c2; }
  #state.error { color: #ffbd9d; }
  dl { display: grid; grid-template-columns: 1fr 1fr; gap: 8px 16px; margin: 12px 0; }
  dt { color: #adb9ca; }
  dd { margin: 0; font-variant-numeric: tabular-nums; text-align: right; }
  a { color: #afd2ff; }
</style>
</head>
<body>
<main>
  <h1>MindPaw 摄像头</h1>
  <figure><img id="frame" alt="等待摄像头图像" hidden></figure>
  <p id="state" role="status" aria-live="polite">正在连接 ESP …</p>
  <dl>
    <dt>链路接收帧率</dt><dd id="link">—</dd>
    <dt>浏览器显示帧率</dt><dd id="preview">—</dd>
    <dt>JPEG 大小</dt><dd id="size">—</dd>
    <dt>传感器帧率估算</dt><dd id="sensor">—</dd>
    <dt>STM32 采集耗时</dt><dd id="capture">—</dd>
    <dt>输入 PCLK 估算</dt><dd id="pclk">—</dd>
    <dt>UART 波特率</dt><dd id="baud">—</dd>
    <dt>UART JPEG 接收耗时</dt><dd id="uart">—</dd>
    <dt>累计链路错误</dt><dd id="errors">—</dd>
  </dl>
  <a href="/status">诊断 JSON</a>
</main>
<script>
const el = id => document.getElementById(id);
let lastId = "";
let currentUrl = null;
let shown = [];
let nextStatus = 0;
let previewPeriod = 334;

function statusText(message, error) {
  el("state").textContent = message;
  el("state").classList.toggle("error", error);
}

async function fetchLocal(path, handler) {
  const controller = new AbortController();
  const timeout = setTimeout(() => controller.abort(), 4000);
  try {
    const reply = await fetch(path, { cache: "no-store", signal: controller.signal });
    return await handler(reply);
  } finally {
    clearTimeout(timeout);
  }
}

async function updateStatus() {
  await fetchLocal("/status", async reply => {
    if (!reply.ok) throw new Error("HTTP 状态 " + reply.status);
    const info = await reply.json();
    previewPeriod = info.preview_period_ms;
    el("link").textContent = (info.link_millifps / 1000).toFixed(1) + " fps";
    el("size").textContent = info.frame_bytes ? info.frame_bytes + " B" : "—";
    el("sensor").textContent = info.sensor_vsync_ms ? (1000 / info.sensor_vsync_ms).toFixed(1) + " fps" : "—";
    el("capture").textContent = info.frame_id ? info.capture_ms + " ms" : "—";
    el("pclk").textContent = info.pclk_hz ? (info.pclk_hz / 1e6).toFixed(2) + " MHz" : "—";
    el("baud").textContent = info.uart_baud + " baud";
    el("uart").textContent = info.frame_id ? info.uart_rx_ms + " ms" : "—";
    el("errors").textContent = info.errors;
    if (info.ok) {
      statusText("已接收 JPEG", false);
    } else if (info.code === "OK") {
      statusText("最近一帧已过期，等待新帧", true);
    } else if (info.code === "WAITING_FOR_FIRST_FRAME") {
      statusText(info.reason, false);
    } else {
      const hex = n => "0x" + n.toString(16).toUpperCase();
      statusText(info.code + " · " + info.reason + "（" +
                 hex(info.detail) + " / " + hex(info.aux) + "）", true);
    }
  });
}

async function updateFrame() {
  await fetchLocal("/jpg?since=" + encodeURIComponent(lastId), async reply => {
    if (reply.status === 204 || reply.status === 503) return;
    if (!reply.ok) throw new Error("JPEG 请求返回 HTTP " + reply.status);
    const frameId = reply.headers.get("X-Frame-Id");
    if (!frameId) throw new Error("JPEG 回复缺少帧序号");
    const url = URL.createObjectURL(await reply.blob());
    try {
      const candidate = new Image();
      candidate.src = url;
      await candidate.decode();
    } catch (error) {
      URL.revokeObjectURL(url);
      throw new Error("浏览器无法解码收到的 JPEG");
    }
    el("frame").src = url;
    el("frame").hidden = false;
    if (currentUrl) URL.revokeObjectURL(currentUrl);
    currentUrl = url;
    lastId = frameId;
    shown.push(performance.now());
  });
}

async function refresh() {
  const start = performance.now();
  try {
    if (start >= nextStatus) {
      nextStatus = start + 1000;
      await updateStatus();
    }
    await updateFrame();
  } catch (error) {
    statusText("预览请求失败 · " + error.message, true);
  }
  const now = performance.now();
  shown = shown.filter(time => time > now - 5000);
  el("preview").textContent = (shown.length / 5).toFixed(1) + " fps";
  setTimeout(refresh, Math.max(0, start + previewPeriod - now));
}
refresh();
</script>
</body>
</html>
)page";

#endif

