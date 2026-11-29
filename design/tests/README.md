# 原型交互回归

检查日期：2026-11-20。

## 执行结果

执行项目实际 HTML 入口引用的 `prototype/shared.js`，派发 DOM 点击、键盘与指针事件，并使用受控时钟验证异步状态。

首次运行 22 项，14 项通过、8 项失败。修复后原 22 项全部通过，再补充 6 项边界回归，最终 **28/28 通过**，没有捕获到脚本运行错误。

| 已复现的问题 | 修复行为 |
|---|---|
| 摸摸后的表情恢复定时器打断拖动姿态 | 拖动开始清理旧表情定时器 |
| 后台分钟刷新替换被捕获的拖动节点 | 拖动期间延后重绘，落位或丢失捕获后提交更新 |
| 关闭并重开窗口丢失内容滚动位置 | 离开窗口和重绘前保存对应分段位置 |
| 点击桌面工作区空白无法收起菜单 | 空白点击关闭菜单，提醒不自动完成或隐藏 |
| 菜单 Esc 后焦点回到错误控件 | 返回打开菜单的原入口 |
| 打开菜单停止休息计时、丢失休息窗口 | 菜单叠加于原窗口，计时继续，关闭菜单回到原窗口 |
| 后台刷新丢失展开状态和未选事项 | 保存逐项确认草稿并恢复到最新待回应列表 |
| 到期恢复提醒时重绘移除确认框 | 确认框打开时延后重绘，关闭后更新并恢复焦点 |

新增边界：菜单开着时倒计时结束不自动完成或抢焦点；辅助窗口菜单返回；菜单键盘首尾循环；受控几何下拖动边界；指针捕获丢失；右键快捷菜单的返回路径。

覆盖入口：`index.html`、`prototype/desktop.html`、`prototype/main.html`、`prototype/empty.html`、`prototype/micro.html`、`prototype/tray.html`、`prototype/onboarding.html`。

## 验证范围与限制

这不是浏览器渲染或三平台原生实测。

- Chromium 启动尝试被系统拒绝：Mach rendezvous 的 `bootstrap_check_in` 返回 Permission denied。
- 浏览器访问宿主不可用；计算机操作工具未获准操作 Edge 或 Open Design，因此未能直接操作实际预览。
- DOM 测试使用 jsdom。窗口矩形、指针捕获和 dialog 的原生部分由测试环境建模；因此不能证明实际像素命中、操作系统指针捕获、视觉边界或浏览器原生焦点/对话框完全正确。
- 受控时钟用于检查逻辑时序，不模拟系统睡眠、真实离席或后台节流。
- macOS、Windows、Linux 的系统托盘、透明窗口、置顶、穿透与跨屏交互仍需对应宿主实测，本次没有验证它们。

## 复现方式

使用 `package.json` 与 `package-lock.json` 锁定的开发依赖（仅测试用，非产品运行时依赖）和符合 engines 的 Node.js：

```sh
npm --prefix design/tests ci
npm --prefix design/tests test
```

CI 在 `prototype-interaction` 任务中运行同一命令（issue #177）。本次实际使用 Node.js 26.12.0，本地核查时依赖仅安装在系统临时目录，使用以下调用运行相同测试：

```sh
NODE_PATH=/tmp/movebit-interaction-check/node_modules node tests/interaction.test.cjs
```

测试读取实际入口与脚本，不改写或导出产品状态，不访问外部网址，不接触用户真实浏览器数据。
