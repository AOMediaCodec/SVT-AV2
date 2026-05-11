/*
* Copyright(c) 2019 Intel Corporation
*
* This source code is subject to the terms of the BSD 2 Clause License and
* the Alliance for Open Media Patent License 1.0. If the BSD 2 Clause License
* was not distributed with this source code in the LICENSE file, you can
* obtain it at https://www.aomedia.org/license/software-license. If the Alliance for Open
* Media Patent License 1.0 was not distributed with this source code in the
* PATENTS file, you can obtain it at https://www.aomedia.org/license/patent-license.
*/

#ifndef SVT_AV2_ERROR_CODES_H
#define SVT_AV2_ERROR_CODES_H

#ifdef __cplusplus
extern "C" {
#endif // __cplusplus

#define CHECK_REPORT_ERROR(cond, app_callback_ptr, errorCode)                         \
    if (!(cond)) {                                                                    \
        (app_callback_ptr)->error_handler(((app_callback_ptr)->handle), (errorCode)); \
        while (1) {}                                                                  \
    }
#define CHECK_REPORT_ERROR_NC(app_callback_ptr, errorCode)                            \
    {                                                                                 \
        (app_callback_ptr)->error_handler(((app_callback_ptr)->handle), (errorCode)); \
        while (1) {}                                                                  \
    }

typedef enum ENCODER_ERROR_CODES {

    SVT_ENC_CL_ERROR2 = 0x0501,

    SVT_ENC_EC_ERROR2  = 0x0701,
    SVT_ENC_EC_ERROR29 = 0x0722,
    SVT_ENC_RC_ERROR2  = 0x1401,
    //SVT_ENC_PM_ERRORS                  = 0x1300,

    SVT_ENC_PM_ERROR1    = 0x1301,
    SVT_ENC_PM_ERROR4    = 0x1304,
    SVT_ENC_PM_ERROR5    = 0x1305,
    SVT_ENC_PM_ERROR6    = 0x1306,
    SVT_ENC_PM_ERROR7    = 0x1307,
    SVT_ENC_PM_ERROR8    = 0x1308,
    SVT_ENC_PM_ERROR9    = 0x1309,
    SVT_ENC_PM_ERROR10   = 0x130a,
    SVT_ENC_ROB_OF_ERROR = 0x1601,
    //SVT_ENC_PD_ERRORS                  = 0x2100,
    SVT_ENC_PD_ERROR1 = 0x2100,
    SVT_ENC_PD_ERROR2 = 0x2101,
    SVT_ENC_PD_ERROR3 = 0x2102,
    SVT_ENC_PD_ERROR5 = 0x2104,
    SVT_ENC_PD_ERROR7 = 0x2106,
    SVT_ENC_PD_ERROR8 = 0x2107,
} ENCODER_ERROR_CODES;

#ifdef __cplusplus
}
#endif // __cplusplus

#endif // SVT_AV2_ERROR_CODES_H
