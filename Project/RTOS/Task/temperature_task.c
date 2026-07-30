/*!
 * \file      temperature_task.c
 *
 * \brief     Temperature task for STTS22H (I2C)
 *
 * Control flow matches the original STTS751 task:
 *   init/probe retry → on success period 30s → on fail clear status and re-init;
 *   after >10 consecutive init failures, park task with portMAX_DELAY.
 * Only the on-bus device access (address / registers / conversion) changed.
 *
 * Revised BSD License
 * Copyright Semtech Corporation 2019. All rights reserved.
 *
 * Redistribution and use in source and binary forms, with or without
 * modification, are permitted provided that the following conditions are met:
 *     * Redistributions of source code must retain the above copyright
 *       notice, this list of conditions and the following disclaimer.
 *     * Redistributions in binary form must reproduce the above copyright
 *       notice, this list of conditions and the following disclaimer in the
 *       documentation and/or other materials provided with the distribution.
 *     * Neither the name of the Semtech corporation nor the
 *       names of its contributors may be used to endorse or promote products
 *       derived from this software without specific prior written permission.
 *
 * THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS "AS IS"
 * AND ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE
 * IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE
 * ARE DISCLAIMED. IN NO EVENT SHALL SEMTECH S.A. BE LIABLE FOR ANY DIRECT,
 * INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR CONSEQUENTIAL DAMAGES
 * (INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS OR SERVICES;
 * LOSS OF USE, DATA, OR PROFITS; OR BUSINESS INTERRUPTION) HOWEVER CAUSED AND
 * ON ANY THEORY OF LIABILITY, WHETHER IN CONTRACT, STRICT LIABILITY, OR TORT
 * (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY OUT OF THE USE OF THIS
 * SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.
 */

/* -------------------------------------------------------------------------- */
/* --- DEPENDENCIES --------------------------------------------------------- */
#include "temperature_task.h"

#include "global.h"
#include "FreeRTOS.h"
#include "task.h"

#include "custom_bus.h"

/* -------------------------------------------------------------------------- */
/* --- CONSTANTS, TYPES, ENUMS & STRUCTS ------------------------------------ */
#define TEMPERATURE_GET_PERIOD_MS ( 30000 )

/* STTS22H: Addr pin to GND → 8-bit write address 0x7E */
#define STTS22H_I2C_ADDR ( 0x7E )

#define STTS22H_REG_WHOAMI     ( 0x01 )
#define STTS22H_REG_CTRL       ( 0x04 )
#define STTS22H_REG_STATUS     ( 0x05 )
#define STTS22H_REG_TEMP_L_OUT ( 0x06 )

#define STTS22H_WHOAMI_VALUE ( 0xA0 )

#define STTS22H_CTRL_IF_ADD_INC   ( 1u << 3 )
#define STTS22H_CTRL_TIME_OUT_DIS ( 1u << 1 )
#define STTS22H_CTRL_ONE_SHOT     ( 1u << 0 )

#define STTS22H_STATUS_BUSY ( 1u << 0 )

#define STTS22H_CONV_TIMEOUT_MS   ( 100 )
#define STTS22H_ONESHOT_SETTLE_MS ( 2 )

/* -------------------------------------------------------------------------- */
/* --- VARIABLES ------------------------------------------------------------ */
static float temperature        = 0.0f;
static bool  temperature_status = false;
static bool  i2c_ready          = false;

/* -------------------------------------------------------------------------- */
/* --- PRIVATE FUNCTIONS ---------------------------------------------------- */

static bool stts22h_bus_init( void )
{
    if( i2c_ready == true )
    {
        return true;
    }

    if( BSP_I2C1_Init( ) != BSP_ERROR_NONE )
    {
        return false;
    }

    i2c_ready = true;
    return true;
}

static bool stts22h_check_id( void )
{
    uint8_t whoami = 0;

    if( BSP_I2C1_ReadReg( STTS22H_I2C_ADDR, STTS22H_REG_WHOAMI, &whoami, 1 ) != BSP_ERROR_NONE )
    {
        return false;
    }

    return ( whoami == STTS22H_WHOAMI_VALUE );
}

/**
 * @brief Trigger one-shot conversion and read temperature in °C
 *        (replaces STTS751_TEMP_Enable + STTS751_TEMP_GetTemperature)
 */
static bool stts22h_read_temperature_celsius( float* value )
{
    uint8_t ctrl;
    uint8_t status = STTS22H_STATUS_BUSY;
    uint8_t raw[2];
    int16_t raw_temp;
    uint8_t wait_ms;

    /* Power-down before starting a new one-shot (datasheet operating-mode note) */
    ctrl = 0;
    if( BSP_I2C1_WriteReg( STTS22H_I2C_ADDR, STTS22H_REG_CTRL, &ctrl, 1 ) != BSP_ERROR_NONE )
    {
        return false;
    }

    /* IF_ADD_INC + disable SMBus timeout + one-shot */
    ctrl = ( uint8_t )( STTS22H_CTRL_IF_ADD_INC | STTS22H_CTRL_TIME_OUT_DIS | STTS22H_CTRL_ONE_SHOT );
    if( BSP_I2C1_WriteReg( STTS22H_I2C_ADDR, STTS22H_REG_CTRL, &ctrl, 1 ) != BSP_ERROR_NONE )
    {
        return false;
    }

    /* Allow BUSY to assert before first STATUS poll */
    vTaskDelay( pdMS_TO_TICKS( STTS22H_ONESHOT_SETTLE_MS ) );

    for( wait_ms = 0; wait_ms < STTS22H_CONV_TIMEOUT_MS; wait_ms++ )
    {
        if( BSP_I2C1_ReadReg( STTS22H_I2C_ADDR, STTS22H_REG_STATUS, &status, 1 ) != BSP_ERROR_NONE )
        {
            return false;
        }
        if( ( status & STTS22H_STATUS_BUSY ) == 0 )
        {
            break;
        }
        vTaskDelay( pdMS_TO_TICKS( 1 ) );
    }

    if( ( status & STTS22H_STATUS_BUSY ) != 0 )
    {
        return false;
    }

    /* TEMP_L_OUT then TEMP_H_OUT (auto-increment), 16-bit two's complement / 100 */
    if( BSP_I2C1_ReadReg( STTS22H_I2C_ADDR, STTS22H_REG_TEMP_L_OUT, raw, 2 ) != BSP_ERROR_NONE )
    {
        return false;
    }

    raw_temp = ( int16_t )( ( ( uint16_t ) raw[1] << 8 ) | raw[0] );
    *value   = ( float ) raw_temp / 100.0f;
    return true;
}

/* -------------------------------------------------------------------------- */
/* --- PUBLIC FUNCTIONS ----------------------------------------------------- */

/**
 * @brief Temperature task, manage init and periodic read of STTS22H
 *
 * Same state machine as original STTS751 task.
 *
 * @param argument not use
 */
void temperature_task__start( void* argument )
{
    UNUSED( argument );  // Task without argument - avoid warning

    uint8_t count_fail = 0;

    temperature_status = false;
    for( ;; )
    {
        if( temperature_status == false )
        {
            bool status = true;

            /* Original: alternate 0x72/0x76. STTS22H has single Addr=GND address. */
            if( ( status == true ) && ( stts22h_bus_init( ) == false ) )
            {
                status = false;
            }

            if( ( status == true ) && ( stts22h_check_id( ) == false ) )
            {
                status = false;
            }

            if( ( status == true ) && ( stts22h_read_temperature_celsius( &temperature ) == false ) )
            {
                status = false;
            }

            temperature_status = status;

            if( status == false )
            {
                count_fail += 1;

                if( count_fail > 10 )
                {
                    // Infinite wait ! temperature sensor is HS
                    vTaskDelay( portMAX_DELAY );
                }
                else
                {
                    vTaskDelay( pdMS_TO_TICKS( 100 ) );
                }
            }
            else
            {
                // succeed to read temperature
                count_fail = 0;
                vTaskDelay( pdMS_TO_TICKS( TEMPERATURE_GET_PERIOD_MS ) );
            }
        }
        else
        {
            // init is ok, periodic read
            if( stts22h_read_temperature_celsius( &temperature ) == false )
            {
                temperature_status = false;
            }

            vTaskDelay( pdMS_TO_TICKS( TEMPERATURE_GET_PERIOD_MS ) );
        }
    }
}

/**
 * @brief return temperature value
 *
 * @param value temperature in celcius
 * @return true valid temperature in param value
 * @return false not valid temperature available
 */
bool temperature_task__get_temperature_celsius( float* value )
{
    if( temperature_status == true )
    {
        *value = temperature;
    }

    return temperature_status;
}

/* --- EOF ------------------------------------------------------------------ */
