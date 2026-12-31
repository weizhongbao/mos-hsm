/* SPDX-License-Identifier: LicenseRef-MITNC-1.0 */
#include "../mos_shell.h"
#include "../mos_cfg_ab.h"
#include "../../mos_common/mos_param.h"
#include "../../mos_common/mos_retry.h"
#include "../../mos_common/mos_recorder.h"
#include <string.h>

#if !MOS_COMMON_ENABLE_PARAM || !MOS_COMMON_ENABLE_RETRY || !MOS_COMMON_ENABLE_RECORDER
#error "mos_services_template requires MOS_COMMON_ENABLE_PARAM, MOS_COMMON_ENABLE_RETRY, and MOS_COMMON_ENABLE_RECORDER"
#endif

/* 一个控制 AO 独占本对象和 shell；其他 AO 通过事件请求改参数/读记录。
 * 初始化 A/B 时 payload_size 必须与本配置一致；不要直接套用到现有板级配置。 */
typedef struct {
    int32_t gain;   /* 校准倍率 ppm。 */
    uint16_t rate;  /* 采样周期 ms。 */
    uint8_t addr;   /* 总线地址。 */
    uint8_t ntc;    /* NTC 开关，0/1。 */
} services_config_t;
typedef struct {
    services_config_t config;  /* 当前配置，应用从这里读取。 */
    services_config_t scratch; /* 参数事务临时镜像。 */
    mos_param_t params;        /* 固定表参数管理器。 */
    mos_retry_t retry;          /* 当前事务的有限退避。 */
    mos_recorder_t recorder;    /* 最近故障记录。 */
    mos_record_t records[16];   /* 定长存储，满时覆盖最旧条目。 */
} mos_services_template_t;
static const mos_param_desc_t fields[] = {
    MOS_PARAM_FIELD(services_config_t, gain, MOS_PARAM_I32, 900000, 1100000, 1000000, false),
    MOS_PARAM_FIELD(services_config_t, rate, MOS_PARAM_U16, 10, 60000, 100, false),
    MOS_PARAM_FIELD(services_config_t, addr, MOS_PARAM_U8, 1, 247, 1, false),
    MOS_PARAM_FIELD(services_config_t, ntc, MOS_PARAM_BOOL, 0, 1, 1, false)
};
/* 把整个应用 struct 存入已初始化且布局匹配的 A/B 实例。 */
static int save_ab(void *context, const void *image, size_t size)
{
    (void)context;
    if(size != sizeof(services_config_t)) { return MOS_PARAM_ERR_ARG; }
    switch(mos_cfg_ab_save(image)) {
        case MOS_CFG_AB_OK:        return MOS_PARAM_OK;
        case MOS_CFG_AB_ERR_ARG:   return MOS_PARAM_ERR_ARG;
        case MOS_CFG_AB_ERR_CHECK: return MOS_PARAM_ERR_CHECK;
        case MOS_CFG_AB_ERR_STORE:
        case MOS_CFG_AB_ERR_SIZE:
        default:                   return MOS_PARAM_ERR_STORE;
    }
}
/* A/B 回退得到的有效记录可接受；默认值绝不能冒充持久化成功。 */
static int load_ab(void *context, void *image, size_t size)
{
    const void *payload;
    (void)context;
    if(size != sizeof(services_config_t)) { return MOS_PARAM_ERR_ARG; }
    payload = mos_cfg_ab_read();
    if(payload == NULL || !mos_cfg_ab_from_flash()) { return MOS_PARAM_ERR_STORE; }
    memcpy(image, payload, size);
    return MOS_PARAM_OK;
}
/* 可将这一条命令并入应用命令表，shell->user 指向 services。 */
static int services_param_command(mos_shell_t *shell, int argc, char **argv)
{
    mos_services_template_t *s = (mos_services_template_t *)shell->user;
    int result = MOS_PARAM_ERR_ARG;
    int index;
    int32_t value;
    uint16_t i;
    if(s == NULL || argc < 2) { return result; }
    if(argc == 2 && strcmp(argv[1], "list") == 0) {
        for(i = 0u; i < s->params.count; i++) {
            if(mos_param_get(&s->params, i, &value) != 0) { return MOS_PARAM_ERR_ARG; }
            mos_shell_printf(shell, "%s=%ld\r\n", fields[i].name, (long)value);
        }
        return 0;
    }
    if(argc == 3 && strcmp(argv[1], "get") == 0) {
        index = mos_param_find(&s->params, argv[2]);
        if(index >= 0) {
            result = mos_param_get(&s->params, (uint16_t)index, &value);
            if(result == 0) { mos_shell_printf(shell, "%ld\r\n", (long)value); }
        }
    }
    else if(argc == 4 && strcmp(argv[1], "set") == 0)
        { result = mos_param_set_text(&s->params, argv[2], argv[3]); }
    else if(argc == 2 && strcmp(argv[1], "save") == 0)
        { result = mos_param_save(&s->params); }
    else if(argc == 2 && strcmp(argv[1], "load") == 0)
        { result = mos_param_load(&s->params); }
    else if(argc == 2 && strcmp(argv[1], "default") == 0)
        { result = mos_param_defaults(&s->params); }
    mos_shell_printf(shell, "param rc=%d dirty=%u\r\n", result, (unsigned)s->params.dirty);
    return result;
}
static const mos_shell_cmd_t commands[] = {
    { "param", "param list|get|set|save|load|default", "Fixed-table parameters", services_param_command }
};
/* 仅绑定内存和 shell，不自动写 Flash；应用显式调用 load/save 并处理返回码。 */
bool mos_services_template_init(mos_services_template_t *s, mos_shell_t *shell)
{
    if(s == NULL || shell == NULL) { return false; }
    memset(s, 0, sizeof(*s));
    s->config.gain = 1000000; s->config.rate = 100; s->config.addr = 1; s->config.ntc = 1;
    if(!mos_param_init(&s->params, fields, 4, &s->config, &s->scratch, sizeof(s->config), NULL) ||
       !mos_retry_init(&s->retry, 3, 20, 500, 2) ||
       !mos_recorder_init(&s->recorder, s->records, 16)) { return false; }
    mos_param_bind_store(&s->params, save_ab, load_ab, NULL);
    mos_shell_bind(shell, commands, 1, s);
    return true;
}
/* 返回重试许可，delay_ms 交给 AO 的 mos_post_later；句柄为 0 时须停止事务。
 * 每个新事务/成功完成后调用 mos_retry_reset；耗尽后冻结最后 16 条故障。 */
bool mos_services_template_failed(mos_services_template_t *s, uint32_t now_ms,
                                  uint32_t error, uint32_t *delay_ms)
{
    mos_record_t record;
    if(s == NULL || delay_ms == NULL) { return false; }
    record.time_ms = now_ms; record.code = 1; record.source = 1;
    record.arg0 = error; record.arg1 = s->retry.used;
    (void)mos_recorder_put(&s->recorder, &record);
    if(mos_retry_fail(&s->retry, delay_ms)) { return true; }
    mos_recorder_freeze(&s->recorder, true);
    return false;
}
