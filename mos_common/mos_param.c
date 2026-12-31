/* SPDX-License-Identifier: LicenseRef-MITNC-1.0 */
#include "mos_param.h"

#include <limits.h>
#include <string.h>

#if MOS_COMMON_ENABLE_PARAM

/*
 * 字段宽度按逻辑类型取，不依赖 packed。读写一律 memcpy，
 * 避免 image 因对齐不足时直接转型。
 */
static size_t field_size(mos_param_type_t type)
{
    switch(type)
    {
        case MOS_PARAM_U8:
        case MOS_PARAM_BOOL:
            return sizeof(uint8_t);
        case MOS_PARAM_U16:
            return sizeof(uint16_t);
        case MOS_PARAM_I32:
            return sizeof(int32_t);
        default:
            return 0u;
    }
}

/* 按描述符类型从可能未对齐的镜像读取字段；初始化已验证偏移和类型。 */
static int32_t read_value(const uint8_t *image, const mos_param_desc_t *d)
{
    uint8_t u8;
    uint16_t u16;
    int32_t i32;

    if(d->type == MOS_PARAM_U8 || d->type == MOS_PARAM_BOOL)
    {
        memcpy(&u8, image + d->offset, sizeof(u8));
        return u8;
    }
    if(d->type == MOS_PARAM_U16)
    {
        memcpy(&u16, image + d->offset, sizeof(u16));
        return u16;
    }
    memcpy(&i32, image + d->offset, sizeof(i32));
    return i32;
}

/* 将已通过范围检查的值按字段宽度写入镜像，避免未对齐指针解引用。 */
static void write_value(uint8_t *image, const mos_param_desc_t *d, int32_t value)
{
    uint8_t u8 = (uint8_t)value;
    uint16_t u16 = (uint16_t)value;

    if(d->type == MOS_PARAM_U8 || d->type == MOS_PARAM_BOOL)
    {
        memcpy(image + d->offset, &u8, sizeof(u8));
    }
    else if(d->type == MOS_PARAM_U16)
    {
        memcpy(image + d->offset, &u16, sizeof(u16));
    }
    else
    {
        memcpy(image + d->offset, &value, sizeof(value));
    }
}

/* 先逐字段范围，再跑可选的跨字段 check。 */
static bool valid_image(const mos_param_t *p, const uint8_t *image)
{
    uint16_t i;

    for(i = 0u; i < p->count; i++)
    {
        int32_t v = read_value(image, &p->table[i]);
        if(v < p->table[i].minimum || v > p->table[i].maximum)
        {
            return false;
        }
    }
    return p->check == NULL || p->check(image, p->size);
}

/*
 * 绑定描述表与 image/scratch 双缓冲。校验：image 与 scratch 不重叠、
 * 字段名非空不重名、偏移宽度落在 size 内、min<=default<=max、无符号
 * 类型范围不超界、字段区间互不重叠；全部通过且当前镜像合法才写入 p。
 */
bool mos_param_init(mos_param_t *p, const mos_param_desc_t *table, uint16_t count,
                    void *image, void *scratch, size_t size, mos_param_check_fn check)
{
    mos_param_t candidate;
    uint16_t i, j;
    uintptr_t a = (uintptr_t)image, b = (uintptr_t)scratch;

    if(p == NULL || table == NULL || count == 0u || image == NULL ||
       scratch == NULL || size == 0u || (a < b ? b - a : a - b) < size)
    {
        return false;
    }

    for(i = 0u; i < count; i++)
    {
        const mos_param_desc_t *d = &table[i];
        size_t width = field_size(d->type);

        if(d->name == NULL || d->name[0] == '\0' || width == 0u ||
           d->offset > size || width > size - d->offset ||
           d->minimum > d->maximum || d->default_value < d->minimum ||
           d->default_value > d->maximum)
        {
            return false;
        }
        /* 无符号类型的描述范围不得超出该 C 类型能表示的值。 */
        if(d->type != MOS_PARAM_I32 &&
           (d->minimum < 0 || d->maximum >
           (d->type == MOS_PARAM_BOOL ? 1 : d->type == MOS_PARAM_U8 ? 255 : 65535)))
        {
            return false;
        }
        for(j = 0u; j < i; j++)
        {
            if(strcmp(d->name, table[j].name) == 0 ||
               (d->offset < table[j].offset + field_size(table[j].type) &&
                table[j].offset < d->offset + width))
            {
                return false;
            }
        }
    }

    memset(&candidate, 0, sizeof(candidate));
    candidate.table = table;
    candidate.count = count;
    candidate.image = (uint8_t *)image;
    candidate.scratch = (uint8_t *)scratch;
    candidate.size = size;
    candidate.check = check;
    candidate.dirty = true;
    if(!valid_image(&candidate, candidate.image))
    {
        return false;
    }
    *p = candidate;
    return true;
}

/* 按名字线性查表，返回字段下标；找不到或参数非法返回 MOS_PARAM_ERR_ARG。 */
int mos_param_find(const mos_param_t *p, const char *name)
{
    uint16_t i;

    if(p == NULL || name == NULL)
    {
        return MOS_PARAM_ERR_ARG;
    }
    for(i = 0u; i < p->count; i++)
    {
        if(strcmp(name, p->table[i].name) == 0)
        {
            return (int)i;
        }
    }
    return MOS_PARAM_ERR_ARG;
}

/* 按下标读字段当前值到 *value；越界或空指针返回 MOS_PARAM_ERR_ARG。 */
int mos_param_get(const mos_param_t *p, uint16_t index, int32_t *value)
{
    if(p == NULL || value == NULL || index >= p->count)
    {
        return MOS_PARAM_ERR_ARG;
    }
    *value = read_value(p->image, &p->table[index]);
    return MOS_PARAM_OK;
}

/*
 * 事务式写字段：先查只读与范围，再写入 scratch 跑整表校验；
 * 通过才回拷 image 并置 dirty，任何一步失败 image 都不变。
 */
int mos_param_set(mos_param_t *p, uint16_t index, int32_t value)
{
    const mos_param_desc_t *d;

    if(p == NULL || index >= p->count)
    {
        return MOS_PARAM_ERR_ARG;
    }
    d = &p->table[index];
    if(d->readonly)
    {
        return MOS_PARAM_ERR_READONLY;
    }
    if(value < d->minimum || value > d->maximum)
    {
        return MOS_PARAM_ERR_RANGE;
    }

    memcpy(p->scratch, p->image, p->size);
    write_value(p->scratch, d, value);
    if(!valid_image(p, p->scratch))
    {
        return MOS_PARAM_ERR_CHECK;
    }
    /* 值未变则保持 dirty 原状，避免无意义的“已改未存”标记。 */
    if(memcmp(p->scratch, p->image, p->size) != 0)
    {
        memcpy(p->image, p->scratch, p->size);
        p->dirty = true;
    }
    return MOS_PARAM_OK;
}

/*
 * 手写十进制解析，不依赖 strtol/errno。先按无符号幅度累加，
 * 再套符号；INT32_MIN 单独处理（幅度 2147483648）。
 */
int mos_param_set_text(mos_param_t *p, const char *name, const char *text)
{
    int index = mos_param_find(p, name);
    bool negative = false;
    uint32_t magnitude = 0u, limit;
    int32_t value;

    if(index < 0)
    {
        return index;
    }
    if(text == NULL)
    {
        return MOS_PARAM_ERR_TEXT;
    }
    if(*text == '-' || *text == '+')
    {
        negative = *text == '-';
        text++;
    }
    if(*text == '\0')
    {
        return MOS_PARAM_ERR_TEXT;
    }

    limit = negative ? UINT32_C(2147483648) : UINT32_C(2147483647);
    while(*text != '\0')
    {
        uint32_t digit;

        if(*text < '0' || *text > '9')
        {
            return MOS_PARAM_ERR_TEXT;
        }
        digit = (uint32_t)(*text++ - '0');
        if(magnitude > (limit - digit) / 10u)
        {
            return MOS_PARAM_ERR_TEXT;
        }
        magnitude = magnitude * 10u + digit;
    }

    value = negative ? (magnitude == UINT32_C(2147483648) ?
            INT32_MIN : -(int32_t)magnitude) : (int32_t)magnitude;
    return mos_param_set(p, (uint16_t)index, value);
}

/* 全部字段恢复默认值：经 scratch 校验通过才生效，镜像有变化则置 dirty。 */
int mos_param_defaults(mos_param_t *p)
{
    uint16_t i;

    if(p == NULL || p->image == NULL)
    {
        return MOS_PARAM_ERR_ARG;
    }
    memcpy(p->scratch, p->image, p->size);
    for(i = 0u; i < p->count; i++)
    {
        write_value(p->scratch, &p->table[i], p->table[i].default_value);
    }
    if(!valid_image(p, p->scratch))
    {
        return MOS_PARAM_ERR_CHECK;
    }
    if(memcmp(p->image, p->scratch, p->size) != 0)
    {
        memcpy(p->image, p->scratch, p->size);
        p->dirty = true;
    }
    return MOS_PARAM_OK;
}

/* 绑定持久化回调 save/load 及其上下文；未绑定前 save/load 返回 ERR_STORE。 */
void mos_param_bind_store(mos_param_t *p, mos_param_save_fn save,
                          mos_param_load_fn load, void *context)
{
    if(p != NULL)
    {
        p->save = save;
        p->load = load;
        p->context = context;
    }
}

/* 校验镜像后回调 save 落盘；返回值 >=0（含正数告警）均视为成功并清 dirty。 */
int mos_param_save(mos_param_t *p)
{
    int result;

    if(p == NULL || p->image == NULL)
    {
        return MOS_PARAM_ERR_ARG;
    }
    if(p->save == NULL)
    {
        return MOS_PARAM_ERR_STORE;
    }
    if(!valid_image(p, p->image))
    {
        return MOS_PARAM_ERR_CHECK;
    }
    result = p->save(p->context, p->image, p->size);
    /* 正数告警也算已经落盘，必须清 dirty，否则上层会以为没写上。 */
    if(result >= 0)
    {
        p->dirty = false;
    }
    return result;
}

/* 先载入 scratch，回调返回 0 且整表校验通过才替换 image 并清 dirty。 */
int mos_param_load(mos_param_t *p)
{
    int result;

    if(p == NULL || p->image == NULL)
    {
        return MOS_PARAM_ERR_ARG;
    }
    if(p->load == NULL)
    {
        return MOS_PARAM_ERR_STORE;
    }

    memcpy(p->scratch, p->image, p->size);
    result = p->load(p->context, p->scratch, p->size);
    if(result != 0)
    {
        return result;
    }
    if(!valid_image(p, p->scratch))
    {
        return MOS_PARAM_ERR_CHECK;
    }
    memcpy(p->image, p->scratch, p->size);
    p->dirty = false;
    return MOS_PARAM_OK;
}

#endif /* MOS_COMMON_ENABLE_PARAM */
