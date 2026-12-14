# 按键服务示例

## 目标
演示一个按键主动对象如何完成去抖、短按、长按和双击判断。

## 状态设计
- `IDLE`：空闲，等待按下
- `DEBOUNCE_DOWN`：按下去抖
- `PRESSED`：稳定按下
- `DEBOUNCE_UP`：抬起去抖
- `WAIT_DOUBLE`：等待第二次点击

## 事件定义
- `EVT_KEY_SCAN`：扫描定时器触发
- `EVT_KEY_STABLE_DOWN`：确认按下
- `EVT_KEY_STABLE_UP`：确认抬起
- `EVT_KEY_LONG_TIMEOUT`：长按超时
- `EVT_KEY_DOUBLE_TIMEOUT`：双击等待超时

## 事件流
1. 扫描定时器周期投递 `EVT_KEY_SCAN`。
2. `IDLE` 发现稳定按下后进入 `DEBOUNCE_DOWN`。
3. `DEBOUNCE_DOWN` 稳定后进入 `PRESSED`，并启动长按定时器。
4. `PRESSED` 若超时则上报长按事件，否则抬起后进入 `WAIT_DOUBLE`。
5. `WAIT_DOUBLE` 在超时前再次按下则认定双击。

