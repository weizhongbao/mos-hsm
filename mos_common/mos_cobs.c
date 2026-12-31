/* SPDX-License-Identifier: LicenseRef-MITNC-1.0 */
#include "mos_cobs.h"

#if MOS_COMMON_ENABLE_COBS

#include <string.h>

size_t mos_cobs_encode(const uint8_t *input, size_t length, uint8_t *output,
                       size_t output_size)
{
    size_t input_index;
    size_t output_index = 1u;
    size_t code_index = 0u;
    uint16_t code = 1u;
    bool code_open = true;

    if((output == NULL) || (output_size == 0u) ||
       ((input == NULL) && (length != 0u)))
    {
        return 0u;
    }

    for(input_index = 0u; input_index < length; ++input_index)
    {
        if(input[input_index] == 0u)
        {
            output[code_index] = (uint8_t)code;
            if(output_index >= output_size)
            {
                return 0u;
            }
            code_index = output_index++;
            code = 1u;
            code_open = true;
        }
        else
        {
            if(output_index >= output_size)
            {
                return 0u;
            }
            output[output_index++] = input[input_index];
            ++code;
            if(code == 0xFFu)
            {
                output[code_index] = 0xFFu;
                code = 1u;
                if(input_index + 1u < length)
                {
                    if(output_index >= output_size)
                    {
                        return 0u;
                    }
                    code_index = output_index++;
                    code_open = true;
                }
                else
                {
                    code_open = false;
                }
            }
        }
    }

    if(code_open)
    {
        output[code_index] = (uint8_t)code;
    }
    return output_index;
}

size_t mos_cobs_decode(const uint8_t *input, size_t length, uint8_t *output,
                       size_t output_size)
{
    size_t input_index = 0u;
    size_t output_index = 0u;

    if((input == NULL) || ((output == NULL) && (output_size != 0u)))
    {
        return 0u;
    }

    while(input_index < length)
    {
        uint8_t code = input[input_index++];
        size_t copy_length;
        size_t byte_index;

        if(code == 0u)
        {
            return 0u;
        }
        copy_length = (size_t)code - 1u;
        if((copy_length > (length - input_index)) ||
           (copy_length > (output_size - output_index)))
        {
            return 0u;
        }
        for(byte_index = 0u; byte_index < copy_length; ++byte_index)
        {
            uint8_t byte = input[input_index++];
            if(byte == 0u)
            {
                return 0u;
            }
            output[output_index++] = byte;
        }
        if((code != 0xFFu) && (input_index < length))
        {
            if(output_index >= output_size)
            {
                return 0u;
            }
            output[output_index++] = 0u;
        }
    }
    return output_index;
}

void mos_cobs_decoder_init(mos_cobs_decoder_t *d, uint8_t *buffer,
                           size_t buffer_size)
{
    if(d == NULL)
    {
        return;
    }
    memset(d, 0, sizeof(*d));
    d->buffer = buffer;
    d->buffer_size = buffer_size;
    d->valid = (buffer != NULL) && (buffer_size != 0u) ? 1u : 0u;
}

static void priv_reset_frame(mos_cobs_decoder_t *d)
{
    d->length = 0u;
    d->block_remaining = 0u;
    d->pending_zero = 0u;
    d->frame_active = 0u;
}

static mos_cobs_status_t priv_fail(mos_cobs_decoder_t *d)
{
    d->errors++;
    d->discarding = 1u;
    priv_reset_frame(d);
    return MOS_COBS_ERROR;
}

static bool priv_append(mos_cobs_decoder_t *d, uint8_t byte)
{
    if(d->length >= d->buffer_size)
    {
        return false;
    }
    d->buffer[d->length++] = byte;
    return true;
}

mos_cobs_status_t mos_cobs_decoder_feed(mos_cobs_decoder_t *d, uint8_t byte)
{
    if((d == NULL) || (d->valid == 0u))
    {
        return MOS_COBS_ERROR;
    }
    if(d->frame_ready != 0u)
    {
        return MOS_COBS_BUSY;
    }

    if(byte == 0u)
    {
        if(d->discarding != 0u)
        {
            d->discarding = 0u;
            priv_reset_frame(d);
            return MOS_COBS_ERROR;
        }
        if(d->frame_active == 0u)
        {
            return MOS_COBS_NEED_MORE;
        }
        if(d->block_remaining != 0u)
        {
            (void)priv_fail(d);
            d->discarding = 0u;
            return MOS_COBS_ERROR;
        }
        d->ready_length = d->length;
        d->frame_ready = 1u;
        d->frames++;
        priv_reset_frame(d);
        return MOS_COBS_FRAME_READY;
    }

    if(d->discarding != 0u)
    {
        return MOS_COBS_NEED_MORE;
    }

    d->frame_active = 1u;
    if(d->block_remaining == 0u)
    {
        if((d->pending_zero != 0u) && !priv_append(d, 0u))
        {
            return priv_fail(d);
        }
        d->pending_zero = (byte != 0xFFu) ? 1u : 0u;
        d->block_remaining = (size_t)byte - 1u;
        return MOS_COBS_NEED_MORE;
    }

    if(!priv_append(d, byte))
    {
        return priv_fail(d);
    }
    d->block_remaining--;
    return MOS_COBS_NEED_MORE;
}

void mos_cobs_decoder_release(mos_cobs_decoder_t *d)
{
    if(d == NULL)
    {
        return;
    }
    d->frame_ready = 0u;
    d->ready_length = 0u;
}

const uint8_t *mos_cobs_decoder_frame(const mos_cobs_decoder_t *d,
                                      size_t *length)
{
    if(length != NULL)
    {
        *length = ((d != NULL) && (d->frame_ready != 0u)) ? d->ready_length : 0u;
    }
    return ((d != NULL) && (d->frame_ready != 0u)) ? d->buffer : NULL;
}

#else

typedef int mos_cobs_unused_t;

#endif /* MOS_COMMON_ENABLE_COBS */
