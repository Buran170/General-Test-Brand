/** @type {import('tailwindcss').Config} */
module.exports = {
  // 页面用 <html class="light|dark"> 切换主题，必须用 class 策略（默认是 media）
  darkMode: 'class',

  // 供编辑器 Tailwind IntelliSense 补全使用。
  // 注意：真正的构建入口是 `npm run build:css`，它会以「剔除已内联产物后的源码」
  // 作为扫描内容来调用本配置；不要直接手工执行 tailwindcss CLI。
  content: ['./index.html'],

  theme: {
    extend: {
      fontFamily: { sans: ['Inter', 'sans-serif'] }
    }
  },

  plugins: []
};
