# 传感器采样示例

## 目标
演示一个周期性采样的主动对象如何管理采样、滤波、上报和低功耗切换。

## 状态设计
- `SLEEP`：低功耗等待
- `SAMPLE`：触发采样
- `FILTER`：数据滤波
- `REPORT`：上报结果

## 事件定义
- `EVT_SAMPLE_TICK`：采样定时器到期
- `EVT_ADC_DONE`：ADC 完成
- `EVT_REPORT_DONE`：上报完成
- `EVT_POWER_LOW`：低电量提示

## 事件流
1. `EVT_SAMPLE_TICK` 触发 `SAMPLE`。
2. ADC 完成后投递 `EVT_ADC_DONE`。
3. `FILTER` 整理数据后进入 `REPORT`。
4. 上报完成后返回 `SLEEP`。
5. 若收到 `EVT_POWER_LOW`，提前降低采样频率或直接进入省电策略。

