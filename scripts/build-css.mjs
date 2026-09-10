/**
 * 构建并内联 Tailwind CSS
 * ========================
 * 背景：本项目的分发形态是「单个 index.html，双击即用」，所以编译产物不能拆成
 * 独立的 .css 文件，而是内联回 index.html 的 <!-- tailwind:start/end --> 标记之间。
 *
 * 流程：
 *   1) 读 index.html，剔除标记之间的旧产物，得到「纯源码」；
 *   2) 用 Tailwind(PostCSS) 扫描纯源码，按需生成 CSS；
 *   3) 把产物写回标记之间，并另存一份到 build/tailwind.css 便于排查。
 *
 * 第 1 步至关重要：若把已内联的 CSS 也交给扫描器，Tailwind 会从生成的
 * 选择器里反过来「读」出类名再生成一遍，属于自我反馈，会让产物滚雪球式膨胀。
 *
 * 用法：npm run build:css
 */
import { readFile, writeFile, mkdir } from 'node:fs/promises';
import { dirname, resolve } from 'node:path';
import { fileURLToPath } from 'node:url';
import postcss from 'postcss';
import tailwindcss from 'tailwindcss';
import autoprefixer from 'autoprefixer';
import cssnano from 'cssnano';
import baseConfig from '../tailwind.config.js';

const ROOT = resolve(dirname(fileURLToPath(import.meta.url)), '..');
const HTML_PATH = resolve(ROOT, 'index.html');
const CSS_IN = resolve(ROOT, 'src', 'tailwind.css');
const CSS_OUT = resolve(ROOT, 'build', 'tailwind.css');

const START = '<!-- tailwind:start -->';
const END = '<!-- tailwind:end -->';

const html = await readFile(HTML_PATH, 'utf8');

const startIdx = html.indexOf(START);
const endIdx = html.indexOf(END);
if (startIdx < 0 || endIdx < 0 || endIdx < startIdx) {
  console.error(`[build:css] index.html 中找不到标记对：${START} / ${END}`);
  process.exit(1);
}

// 标记之间是上一次的产物，扫描时必须排除
const source = html.slice(0, startIdx) + html.slice(endIdx + END.length);

const result = await postcss([
  tailwindcss({
    ...baseConfig,
    // 用 raw content 直接喂源码，省去写临时文件；
    // extension 必须是 'html'，否则提取器不按 HTML 规则切分 class。
    content: [{ raw: source, extension: 'html' }]
  }),
  // 移除 Tailwind preflight 里的 -webkit-text-size-adjust。
  //
  // 为什么可以移除：该属性只对 iOS Safari（横屏文字自动放大）有意义，而本页面依赖
  // Web Serial，只有桌面版 Chrome / Edge 能运行（README 已注明），iOS / Safari 打开
  // 根本无法使用串口功能。另外页面已带 <meta name="viewport" width=device-width>，
  // 移动端文字自动放大本身也已被抑制。Chrome 54+ 用的是无前缀写法，Tailwind 又只输出
  // 了带前缀的这条，所以在目标浏览器上它**本就是一条不生效的声明**，删除属无副作用。
  //
  // 顺带解决编辑器的残留提示。已用探针穷尽验证：这条属性无论怎么写，
  // VS Code 的兼容性检查都恰好会报 1 条（只写前缀→要求补标准属性；只写标准属性→
  // 要求补前缀；两者都写→报「text-size-adjust 不被 Firefox/Safari 支持」；
  // 连 -moz- 一起写亦然），且该检查不读 .browserslistrc、也不受 css.validate /
  // html.validate.styles 控制。唯一出路是让它不出现。
  {
    postcssPlugin: 'drop-dead-text-size-adjust',
    Declaration(decl) {
      if (decl.prop === '-webkit-text-size-adjust') decl.remove();
    }
  },
  // 厂商前缀。Tailwind v3 官方要求 tailwindcss + autoprefixer 成对使用，
  // 原先的 Play CDN 内部也带 autoprefixer；漏掉它会导致 -webkit- 等前缀缺失，
  // 相对原版是真实的浏览器兼容性回退（实测已修掉 user-select 那条提示）。
  autoprefixer(),
  // 压缩：与原先 Play CDN 注入的压缩产物体量对齐
  cssnano({ preset: 'default' })
]).process(await readFile(CSS_IN, 'utf8'), { from: CSS_IN });

const css = result.css.trim();

if (/<\/style/i.test(css)) {
  console.error('[build:css] 生成的 CSS 中出现 "</style"，会截断 HTML，已中止。');
  process.exit(1);
}

await mkdir(dirname(CSS_OUT), { recursive: true });
await writeFile(CSS_OUT, css, 'utf8');

const block = `${START}\n    <style>\n${css}\n    </style>\n${END}`;
const next = html.slice(0, startIdx) + block + html.slice(endIdx + END.length);

if (next === html) {
  console.log(`[build:css] 产物无变化（${css.length} 字节），index.html 未改动。`);
} else {
  await writeFile(HTML_PATH, next, 'utf8');
  console.log(`[build:css] 已生成 ${css.length} 字节 CSS 并内联进 index.html。`);
}

// 顺手提示：产物里是否还残留 CDN 引用
if (/cdn\.tailwindcss\.com/.test(next)) {
  console.warn('[build:css] 警告：index.html 中仍存在 cdn.tailwindcss.com 引用，请删除。');
}
