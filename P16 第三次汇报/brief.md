# 第三阶段实验总结简报

本文件是演示内容、叙事和视觉范围的约定来源。先完成这里，再修改 slides.md；主要观点、页数或风格改变时，先更新本文件。

## 沟通契约

- 用途：第三阶段实验总结
- 听众：计网课程师生
- 场景与时长：约 10 分钟，现场主讲
- 页数：16
- 目标结果：根据抓包解释TCP传输
- 核心结论：序号与确认贯穿连接、交付、恢复和拥塞控制
- 叙事模式：instructional
- 视觉风格：tech
- 导航：top
- 交付物：Markdown、网页、可编辑 PPTX

## 内容约束

- 必须保留：四项实验、过渡页及致谢
- 必须排除：不编造研究结果、文献、数据和图片路径
- 来源边界：本人四份报告和实测图

## 逐页计划

| 页 | 角色 | 叙事阶段 | 主要观点 | 证据或来源 | 布局 |
| --- | --- | --- | --- | --- | --- |
| 1 | cover | 引入 | TCP可靠传输机制 | 无 | cover |
| 2 | toc | 引入 | 目录 | 无 | toc |
| 3 | section | 实验1 | 连接管理 | P11/report.md | section |
| 4 | content | 实验1 | 三次握手让双方确认各自的起始序号 | P11/report.md | default |
| 5 | content | 实验1 | 两个方向分别关闭，连接才算结束 | P11/report.md | compare |
| 6 | section | 实验2 | 字节流传输 | P13/report.md | section |
| 7 | content | 实验2 | TCP按字节交付，应用自己判断何时读完 | P13/report.md | compare |
| 8 | content | 实验2 | 无丢包时，三种组合都完整传输了4 MiB | P13/report.md | default |
| 9 | section | 实验3 | 丢包恢复 | P14/report.md | section |
| 10 | content | 实验3 | 累计确认号停在第一个缺口 | P14/report.md | compare |
| 11 | content | 实验3 | 重传536字节后，确认号前进了多少？ | P14/report.md | default |
| 12 | section | 实验4 | 拥塞控制 | P15/report.md | section |
| 13 | content | 实验4 | NewReno根据确认和丢包调整发送量 | P15/report.md | default |
| 14 | content | 实验4 | 2%随机丢包下的拥塞窗口变化 | P15/report.md | image-right |
| 15 | content | 实验4 | 调试体会：用序号判断一次恢复何时结束 | P15/report.md | default |
| 16 | closing | 实验4 | 谢谢大家 | 无 | end |
