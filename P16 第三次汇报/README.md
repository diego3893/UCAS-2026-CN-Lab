# 国科大 · 组会汇报

当前起步稿 8 页，含待补充标记。需要 Node.js 22.18 或以上。

## 1. 定义演示

先编辑 brief.md，填写听众、目标结果、核心结论、来源边界和逐页计划。叙事模式与视觉风格相互独立；可用模式和具体顺序见主题技能中的 references/narratives.md。信息不足时保留 [待补充]，不要编造内容。

```bash
npm install
npm run brief:check
```

## 2. 启动预览

```bash
npm run dev
```

打开终端地址。Slidev 是网页幻灯片；编辑 slides.md 并保存，网页自动更新。图片放在 public/，以 /filename.png 引用。每页末尾的 HTML 注释是讲稿，按 P 查看。

## 3. 交给 AI 修改

提供真实材料、brief.md 和 slides.md，描述“第几页、改什么、希望怎样展示”。请 AI 按简报和逐页计划组织内容、复用已有布局、保留来源；不要编造数据，不用缩小字号塞内容。

## 4. 逐页检查与导出

```bash
npx playwright install chromium
npm run brief:check
npm run check
npm run build
npm run export
npm run verify:pptx
```

检查器自动启动独立预览，输出 .slidev-check/slides/index.html、report.json 和逐页截图，完成后关闭预览。若已有 Chrome，可用 `npm run check -- --browser chrome`。根据报告修改后重跑；检查器不验证研究事实或 PPTX 兼容性。

网页构建在 dist/。npm run export 默认生成可编辑的 slides.pptx；npm run verify:pptx 核对页数、每页原生文字与标题，拒绝整页图片。需要 PDF 时运行 npm run export:pdf，生成 slides.pdf。验证脚本不检查视觉排版；复杂公式、渐变与裁切可能转成图片，需检查实际 PPTX。修改源稿后须重新构建或导出。

网页内置 /export 页的 PPTX 按钮仍导出整页图片。需要可编辑 PPTX 时使用 npm run export。

本演示使用非官方社区主题 [slidev-theme-ucas](https://github.com/RoxyXu151/slidev-theme-ucas)。原模板素材权利说明见 [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md)。
