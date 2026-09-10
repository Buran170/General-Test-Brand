/**
 * 极简静态文件服务器（零依赖，仅用 Node 内置模块）
 *
 * 为什么需要它：
 *   1) Web Serial (navigator.serial)、Clipboard、getUserMedia 等 API 只在「安全上下文」
 *      中可用。file:// 打开时浏览器经常直接屏蔽，本页的串口功能就用不了；
 *      http://127.0.0.1 / http://localhost 属于安全上下文，最稳妥。
 *   2) 端口固定 5500，与 .vscode/launch.json 里的 url 一一对应。
 *   3) 打印 SERVER_READY 供 VS Code 的 preLaunchTask 判定「服务器已就绪」。
 *
 * 手动运行：node .vscode/serve.mjs "e:\General Test Brand"
 */
import { createServer } from 'node:http';
import { readFile, stat } from 'node:fs/promises';
import { extname, join, normalize, resolve, sep } from 'node:path';

const PORT = 5500;
const HOST = '127.0.0.1';
const ROOT = resolve(process.argv[2] || process.cwd());

const MIME = {
  '.html': 'text/html; charset=utf-8',
  '.htm': 'text/html; charset=utf-8',
  '.js': 'text/javascript; charset=utf-8',
  '.mjs': 'text/javascript; charset=utf-8',
  '.css': 'text/css; charset=utf-8',
  '.json': 'application/json; charset=utf-8',
  '.map': 'application/json; charset=utf-8',
  '.svg': 'image/svg+xml',
  '.png': 'image/png',
  '.jpg': 'image/jpeg',
  '.jpeg': 'image/jpeg',
  '.gif': 'image/gif',
  '.webp': 'image/webp',
  '.ico': 'image/x-icon',
  '.woff': 'font/woff',
  '.woff2': 'font/woff2',
  '.ttf': 'font/ttf',
  '.txt': 'text/plain; charset=utf-8',
  '.md': 'text/plain; charset=utf-8'
};

function send(res, status, body, type = 'text/plain; charset=utf-8') {
  const buf = Buffer.isBuffer(body) ? body : Buffer.from(String(body), 'utf8');
  res.writeHead(status, {
    'Content-Type': type,
    'Content-Length': buf.length,
    'Cache-Control': 'no-store'
  });
  res.end(buf);
}

const server = createServer(async (req, res) => {
  if (req.method !== 'GET' && req.method !== 'HEAD') {
    return send(res, 405, '405 Method Not Allowed');
  }

  try {
    const urlPath = decodeURIComponent(new URL(req.url, `http://${HOST}`).pathname);
    let filePath = normalize(join(ROOT, urlPath));

    // 阻止 ../ 越界访问
    if (filePath !== ROOT && !filePath.startsWith(ROOT + sep)) {
      return send(res, 403, '403 Forbidden');
    }

    let info = await stat(filePath).catch(() => null);
    if (info?.isDirectory()) {
      filePath = join(filePath, 'index.html');
      info = await stat(filePath).catch(() => null);
    }
    if (!info?.isFile()) {
      return send(res, 404, `404 Not Found: ${urlPath}`);
    }

    const body = await readFile(filePath);
    res.writeHead(200, {
      'Content-Type': MIME[extname(filePath).toLowerCase()] || 'application/octet-stream',
      'Content-Length': body.length,
      'Cache-Control': 'no-store'
    });
    res.end(req.method === 'HEAD' ? undefined : body);
  } catch (err) {
    send(res, 500, `500 Internal Server Error\n${err?.stack || err}`);
  }
});

server.on('error', (err) => {
  if (err.code === 'EADDRINUSE') {
    console.error(`[serve] 端口 ${PORT} 已被占用：请关闭上一次的调试会话或占用该端口的程序后重试。`);
  } else {
    console.error('[serve]', err);
  }
  process.exit(1);
});

server.listen(PORT, HOST, () => {
  console.log(`[serve] 根目录: ${ROOT}`);
  console.log(`[serve] SERVER_READY http://${HOST}:${PORT}/index.html`);
});
