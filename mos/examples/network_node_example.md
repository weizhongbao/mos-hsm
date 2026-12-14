# 网络节点示例

## 目标
演示一个带重连与心跳监测的网络节点如何用 `mos` 组织链路状态。

## 状态设计
- `OFFLINE`：未连网
- `JOINING`：正在入网
- `ONLINE`：在线可收发
- `DEGRADED`：链路异常但尚未完全掉线

## 事件定义
- `EVT_LINK_UP`：链路建立
- `EVT_LINK_DOWN`：链路断开
- `EVT_JOIN_OK`：入网成功
- `EVT_JOIN_FAIL`：入网失败
- `EVT_HEARTBEAT_TIMEOUT`：心跳超时
- `EVT_RECONNECT_TIMER`：重连定时器到期

## 事件流
1. `OFFLINE` 收到 `EVT_LINK_UP` 后进入 `JOINING`。
2. `JOINING` 成功后进入 `ONLINE`，失败则回到 `OFFLINE`。
3. `ONLINE` 若心跳超时，先降级到 `DEGRADED`。
4. `DEGRADED` 若恢复则回到 `ONLINE`，否则最终回到 `OFFLINE`。
5. `OFFLINE` 通过重连定时器发起下一轮尝试。

